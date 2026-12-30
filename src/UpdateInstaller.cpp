#include "UpdateInstaller.h"

#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDir>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <limits>

namespace {

constexpr int TimeoutMs = 60 * 1000; // without receiving anything
constexpr qint64 MaxPackageBytes = 100 * 1024 * 1024; // 0.3.0 has 0.13 MB

const QString Service = QStringLiteral("org.freedesktop.PackageKit");
const QString TransactionInterface = QStringLiteral("org.freedesktop.PackageKit.Transaction");

// PkExitEnum and PkErrorEnum of PackageKit.
constexpr uint ExitSuccess = 1;
constexpr uint ExitCancelled = 3;
constexpr uint ErrorTransactionCancelled = 17;
constexpr uint ErrorNotAuthorized = 48;

} // namespace

UpdateInstaller::UpdateInstaller(const QString &folder, const QDBusConnection &bus, QObject *parent)
    : QObject(parent)
    , m_folder(folder)
    , m_bus(bus)
{
    // PackageKit went away without an answer.
    auto *watcher = new QDBusServiceWatcher(Service, m_bus, QDBusServiceWatcher::WatchForUnregistration, this);
    connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
        if (!m_transaction.isEmpty())
            fail(QStringLiteral("PackageKit stopped"));
    });
}

UpdateInstaller::~UpdateInstaller()
{
    // The new version is unpacked by the time its postinst makes us quit.
    if (m_running)
        m_file.remove();
}

void UpdateInstaller::start(const Release &release)
{
    if (m_running)
        return;
    m_running = true;
    m_release = release;
    m_errorCode = 0;
    m_error.clear();
    m_hash.reset();

    QDir().mkpath(m_folder);
    m_file.setFileName(m_folder + QLatin1Char('/') + release.packageName);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fail(m_file.errorString());
        return;
    }
    if (!m_network)
        m_network = new QNetworkAccessManager(this);
    QNetworkRequest request(release.package);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("clipboard-linux"));
    request.setTransferTimeout(TimeoutMs);
    m_reply = m_network->get(request); // follows GitHub's redirect, https only
    connect(m_reply, &QNetworkReply::readyRead, this, &UpdateInstaller::read);
    connect(m_reply, &QNetworkReply::finished, this, &UpdateInstaller::downloaded);
}

void UpdateInstaller::stopDownload()
{
    if (!m_reply)
        return;
    m_reply->disconnect(this);
    m_reply->abort();
    m_reply->deleteLater();
    m_reply = nullptr;
    end();
    emit cancelled();
}

void UpdateInstaller::read()
{
    const QByteArray data = m_reply->readAll();
    m_hash.addData(data);
    if (m_file.write(data) != data.size() || m_file.size() > MaxPackageBytes)
        m_reply->abort();
}

void UpdateInstaller::downloaded()
{
    QNetworkReply *reply = m_reply;
    if (reply->error() == QNetworkReply::NoError)
        read();
    reply->deleteLater();
    m_reply = nullptr;
    const bool written = m_file.flush() && m_file.error() == QFileDevice::NoError;
    m_file.close();
    if (reply->error() != QNetworkReply::NoError)
        fail(reply->errorString());
    else if (!written)
        fail(QStringLiteral("the download could not be saved"));
    else if (m_hash.result().toHex() != m_release.sha256)
        fail(QStringLiteral("the download is damaged"));
    else
        install();
}

// All calls go through one connection: PackageKit takes a transaction's calls
// only from the one that created it.
void UpdateInstaller::install()
{
    emit installing(m_release.version.toString());
    const QDBusMessage create = QDBusMessage::createMethodCall(
        Service, QStringLiteral("/org/freedesktop/PackageKit"), Service, QStringLiteral("CreateTransaction"));
    auto *watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(create), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (reply.isError())
            fail(reply.error().message());
        else
            run(reply.value());
    });
}

void UpdateInstaller::run(const QDBusObjectPath &transaction)
{
    m_transaction = transaction.path();
    m_bus.connect(Service, m_transaction, TransactionInterface, QStringLiteral("ErrorCode"), this,
                  SLOT(packageKitError(uint, QString)));
    m_bus.connect(Service, m_transaction, TransactionInterface, QStringLiteral("Finished"), this,
                  SLOT(packageKitFinished(uint, uint)));

    // Lets the system show its password dialog.
    QDBusMessage hints = QDBusMessage::createMethodCall(Service, m_transaction, TransactionInterface,
                                                        QStringLiteral("SetHints"));
    hints << QStringList{QStringLiteral("interactive=true")};
    m_bus.asyncCall(hints);

    QDBusMessage call = QDBusMessage::createMethodCall(Service, m_transaction, TransactionInterface,
                                                       QStringLiteral("InstallFiles"));
    // No flags: "only trusted" would refuse a package that isn't from an apt
    // repository. The password dialog says that it is a local file.
    call << quint64(0) << QStringList{QFileInfo(m_file).absoluteFilePath()};
    call.setInteractiveAuthorizationAllowed(true);
    // No time limit: the answer may wait for the password.
    auto *watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call, std::numeric_limits<int>::max()), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, path = m_transaction] {
        watcher->deleteLater();
        if (watcher->isError() && m_transaction == path)
            fail(watcher->error().message());
    });
}

void UpdateInstaller::packageKitError(uint code, const QString &details)
{
    m_errorCode = code;
    m_error = details;
}

void UpdateInstaller::packageKitFinished(uint exit, uint)
{
    if (m_transaction.isEmpty())
        return;
    if (exit == ExitSuccess) {
        end();
        emit installed();
    } else if (m_errorCode == ErrorNotAuthorized) {
        end();
        emit notAllowed();
    } else if (exit == ExitCancelled || m_errorCode == ErrorTransactionCancelled) {
        end();
        emit cancelled();
    } else {
        fail(m_error.isEmpty() ? QStringLiteral("PackageKit error %1").arg(exit) : m_error);
    }
}

void UpdateInstaller::fail(const QString &reason)
{
    qWarning("UpdateInstaller: %s", qPrintable(reason));
    end();
    emit failed(reason);
}

void UpdateInstaller::end()
{
    if (!m_transaction.isEmpty()) {
        m_bus.disconnect(Service, m_transaction, TransactionInterface, QStringLiteral("ErrorCode"), this,
                         SLOT(packageKitError(uint, QString)));
        m_bus.disconnect(Service, m_transaction, TransactionInterface, QStringLiteral("Finished"), this,
                         SLOT(packageKitFinished(uint, uint)));
        m_transaction.clear();
    }
    m_file.close();
    m_file.remove();
    m_running = false;
}
