#include "Release.h"
#include "UpdateChecker.h"
#include "UpdateInstaller.h"

#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDir>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

namespace {

const QByteArray Digest = QByteArray("sha256:") + QByteArray(64, 'a');

// Like GitHub's answer, cut down to what is read.
QByteArray answer(const QByteArray &tag, const QByteArray &digest = Digest,
                  const QByteArray &host = "https://github.com/AfsarTanvir/ClipBoard-for-Linux",
                  const QByteArray &extra = {})
{
    const QByteArray version = tag.mid(1);
    QByteArray assets;
    for (const QByteArray ubuntu : {"24.04", "26.04"}) {
        const QByteArray name = "clipboard-linux_" + version + "_ubuntu" + ubuntu + "_amd64.deb";
        assets += (assets.isEmpty() ? "" : ",") + QByteArray("{\"name\":\"") + name + "\",\"digest\":\"" + digest
            + "\",\"browser_download_url\":\"" + host + "/releases/download/" + tag + "/" + name + "\"}";
    }
    return "{" + extra + "\"tag_name\":\"" + tag
        + "\",\"html_url\":\"https://github.com/AfsarTanvir/ClipBoard-for-Linux/releases/tag/" + tag
        + "\",\"assets\":[" + assets + "]}";
}

} // namespace

// Answers every request with the same body.
class Server : public QTcpServer
{
    Q_OBJECT

public:
    Server()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                request += socket->readAll();
                if (!request.endsWith("\r\n\r\n"))
                    return;
                ++requests;
                if (silent)
                    return;
                socket->write("HTTP/1.1 " + status + "\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        listen(QHostAddress::LocalHost);
    }

    QUrl url() const { return QUrl(QStringLiteral("http://127.0.0.1:%1/x").arg(serverPort())); }

    QByteArray status = "200 OK";
    QByteArray body;
    QByteArray request;
    int requests = 0;
    bool silent = false;
};

// Stands in for PackageKit and its one transaction.
class FakePackageKit : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.PackageKit")

public slots:
    Q_SCRIPTABLE QDBusObjectPath CreateTransaction() { return QDBusObjectPath(QStringLiteral("/1_a")); }
};

class FakeTransaction : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.PackageKit.Transaction")

public slots:
    Q_SCRIPTABLE void SetHints(const QStringList &value) { hints = value; }
    Q_SCRIPTABLE void InstallFiles(qulonglong value, const QStringList &paths)
    {
        flags = value;
        files = paths;
        QFile file(paths.value(0));
        if (file.open(QIODevice::ReadOnly))
            content = file.readAll();
        if (refuse) {
            sendErrorReply(QStringLiteral("org.freedesktop.PackageKit.Transaction.RefusedByPolicy"),
                           QStringLiteral("refused"));
            return;
        }
        if (errorCode)
            emit ErrorCode(errorCode, QStringLiteral("some details"));
        emit Finished(exit, 5);
    }

signals:
    Q_SCRIPTABLE void ErrorCode(uint code, const QString &details);
    Q_SCRIPTABLE void Finished(uint exit, uint runtime);

public:
    QStringList hints;
    QStringList files;
    QByteArray content;
    qulonglong flags = 99;
    uint exit = 1;
    uint errorCode = 0;
    bool refuse = false;
};

// The update check and install, against a server and a PackageKit of its own
// (on a private bus). Never goes online.
class TestUpdates : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { qRegisterMetaType<QDBusObjectPath>(); }

    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        m_state = m_dir->filePath(QStringLiteral("state/latest-release.json"));
    }

    void readsARelease()
    {
        const auto release = Release::parse(answer("v0.4.1"), QStringLiteral("26.04"), QStringLiteral("amd64"));
        QVERIFY(release);
        QCOMPARE(release->version, QVersionNumber(0, 4, 1));
        QCOMPARE(release->packageName, QStringLiteral("clipboard-linux_0.4.1_ubuntu26.04_amd64.deb"));
        QCOMPARE(release->package.fileName(), release->packageName);
        QCOMPARE(release->sha256, QByteArray(64, 'a'));
        QVERIFY(release->page.toString().endsWith(QStringLiteral("/releases/tag/v0.4.1")));
    }

    void refusesWhatIsNotARelease_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("not json") << QByteArray("<html>");
        QTest::newRow("error") << QByteArray("{\"message\":\"API rate limit exceeded\"}");
        QTest::newRow("draft") << answer("v9.0.0", Digest, "https://github.com/AfsarTanvir/ClipBoard-for-Linux", "\"draft\":true,");
        QTest::newRow("preview") << answer("v9.0.0", Digest, "https://github.com/AfsarTanvir/ClipBoard-for-Linux", "\"prerelease\":true,");
        QTest::newRow("beta tag") << answer("v9.0.0-beta");
        QTest::newRow("path in tag") << answer("v../../x");
        QTest::newRow("other page") << QByteArray("{\"tag_name\":\"v9.0.0\",\"html_url\":\"https://example.com/\"}");
    }

    void refusesWhatIsNotARelease()
    {
        QFETCH(QByteArray, json);
        QVERIFY(!Release::parse(json, QStringLiteral("26.04"), QStringLiteral("amd64")));
    }

    // Then a click opens the release page.
    void leavesOutAnUnsafePackage_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("ubuntu");
        QTest::newRow("no checksum") << answer("v0.4.1", "") << QStringLiteral("26.04");
        QTest::newRow("short checksum") << answer("v0.4.1", "sha256:abc") << QStringLiteral("26.04");
        QTest::newRow("other host") << answer("v0.4.1", Digest, "https://example.com") << QStringLiteral("26.04");
        QTest::newRow("other project") << answer("v0.4.1", Digest, "https://github.com/x/y") << QStringLiteral("26.04");
        QTest::newRow("other Ubuntu") << answer("v0.4.1") << QStringLiteral("25.10");
        QTest::newRow("not Ubuntu") << answer("v0.4.1") << QString();
    }

    void leavesOutAnUnsafePackage()
    {
        QFETCH(QByteArray, json);
        QFETCH(QString, ubuntu);
        const auto release = Release::parse(json, ubuntu, QStringLiteral("amd64"));
        QVERIFY(release);
        QVERIFY(release->package.isEmpty());
    }

    void findsOnlyNewerVersions_data()
    {
        QTest::addColumn<QByteArray>("latest");
        QTest::addColumn<bool>("found");
        QTest::newRow("newer") << QByteArray("v0.10.0") << true; // not compared as text
        QTest::newRow("same") << QByteArray("v0.9.0") << false;
        QTest::newRow("older") << QByteArray("v0.8.9") << false;
    }

    void findsOnlyNewerVersions()
    {
        QFETCH(QByteArray, latest);
        QFETCH(bool, found);
        Server server;
        server.body = answer(latest);
        UpdateChecker checker(QVersionNumber(0, 9, 0), m_state, server.url());
        QSignalSpy changed(&checker, &UpdateChecker::updateChanged);
        checker.setEnabled(true);
        checker.checkIfDue();
        QTRY_VERIFY(QFile::exists(m_state));
        QTRY_COMPARE(checker.update().has_value(), found);
        QCOMPARE(changed.count(), found ? 1 : 0);
        QVERIFY(server.request.contains("User-Agent: clipboard-linux/0.9.0\r\n"));

        // Not again today, also after a restart, which still knows the answer.
        checker.checkIfDue();
        UpdateChecker restarted(QVersionNumber(0, 9, 0), m_state, server.url());
        restarted.setEnabled(true);
        QCOMPARE(restarted.update().has_value(), found);
        restarted.checkIfDue();
        QTest::qWait(50);
        QCOMPARE(server.requests, 1);

        // Tomorrow, or if the clock was wrong.
        for (const qint64 age : {qint64(UpdateChecker::DayMs) + 1000, qint64(-3'600'000)}) {
            QFile file(m_state);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::currentDateTime().addMSecs(-age), QFileDevice::FileModificationTime));
            file.close();
            const int before = server.requests;
            restarted.checkIfDue();
            QTRY_COMPARE(server.requests, before + 1);
            QTRY_VERIFY(qAbs(QFileInfo(m_state).lastModified().msecsTo(QDateTime::currentDateTime())) < 10'000);
            QTest::qWait(20);
        }
    }

    void forgetsTheUpdateOnceInstalled()
    {
        QVERIFY(QDir().mkpath(QFileInfo(m_state).path()));
        QFile file(m_state);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(answer("v0.4.1"));
        file.close();
        UpdateChecker checker(QVersionNumber(0, 4, 1), m_state, QUrl());
        checker.setEnabled(true);
        QVERIFY(!checker.update());
    }

    void triesAgainAfterAFailure()
    {
        Server server;
        server.status = "403 rate limit exceeded";
        server.body = "{}";
        UpdateChecker checker(QVersionNumber(0, 1, 0), m_state, server.url());
        checker.setEnabled(true);
        checker.checkIfDue();
        QTRY_COMPARE(server.requests, 1);
        QTest::qWait(50);
        QVERIFY(!QFile::exists(m_state));
        server.status = "200 OK";
        server.body = answer("v0.4.1");
        checker.checkIfDue();
        QTRY_VERIFY(checker.update());
    }

    void neverAsksWhileOff()
    {
        Server server;
        server.body = answer("v9.0.0");
        UpdateChecker off(QVersionNumber(0, 1, 0), m_state, server.url());
        off.checkIfDue();
        UpdateChecker unknown(QVersionNumber(), m_state, server.url());
        unknown.setEnabled(true);
        unknown.checkIfDue();
        QTest::qWait(50);
        QCOMPARE(server.requests, 0);

        // Turned off before the answer comes, and after.
        server.silent = true;
        off.setEnabled(true);
        off.checkIfDue();
        QTRY_COMPARE(server.requests, 1);
        off.setEnabled(false);
        QTest::qWait(50);
        QVERIFY(!QFile::exists(m_state));
        server.silent = false;
        off.setEnabled(true);
        off.checkIfDue();
        QTRY_VERIFY(off.update());
        off.setEnabled(false);
        QVERIFY(!off.update());
    }

    void installs_data()
    {
        QTest::addColumn<uint>("exit");
        QTest::addColumn<uint>("errorCode");
        QTest::addColumn<bool>("refuse");
        QTest::addColumn<QString>("result");
        QTest::newRow("installed") << 1u << 0u << false << QStringLiteral("installed");
        QTest::newRow("password cancelled") << 2u << 48u << false << QStringLiteral("not allowed");
        QTest::newRow("cancelled") << 3u << 0u << false << QStringLiteral("cancelled");
        QTest::newRow("failed") << 2u << 4u << false << QStringLiteral("failed");
        QTest::newRow("refused") << 1u << 0u << true << QStringLiteral("failed");
    }

    void installs()
    {
        QFETCH(uint, exit);
        QFETCH(uint, errorCode);
        QFETCH(bool, refuse);
        QFETCH(QString, result);
        Server server;
        server.body = "a package";
        FakePackageKit kit;
        FakeTransaction transaction;
        transaction.exit = exit;
        transaction.errorCode = errorCode;
        transaction.refuse = refuse;
        // A connection of its own, like the real one.
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("kit"));
        QVERIFY(bus.registerObject(QStringLiteral("/org/freedesktop/PackageKit"), &kit,
                                   QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(QStringLiteral("/1_a"), &transaction, QDBusConnection::ExportScriptableContents));
        QVERIFY(bus.registerService(QStringLiteral("org.freedesktop.PackageKit")));

        UpdateInstaller installer(m_dir->filePath(QStringLiteral("cache")), QDBusConnection::sessionBus());
        QStringList results;
        connect(&installer, &UpdateInstaller::installed, this, [&] { results << QStringLiteral("installed"); });
        connect(&installer, &UpdateInstaller::cancelled, this, [&] { results << QStringLiteral("cancelled"); });
        connect(&installer, &UpdateInstaller::notAllowed, this, [&] { results << QStringLiteral("not allowed"); });
        connect(&installer, &UpdateInstaller::failed, this, [&] { results << QStringLiteral("failed"); });
        installer.start(packageAt(server));
        QTRY_VERIFY(!installer.isRunning());
        QTest::qWait(50);
        QCOMPARE(results, QStringList{result});
        QCOMPARE(transaction.content, server.body);
        QCOMPARE(transaction.flags, 0ull);
        QCOMPARE(transaction.hints, QStringList{QStringLiteral("interactive=true")});
        QVERIFY(QFileInfo(transaction.files.value(0)).isAbsolute());
        QVERIFY(!QFile::exists(transaction.files.value(0)));
        bus.unregisterService(QStringLiteral("org.freedesktop.PackageKit"));
        bus.unregisterObject(QStringLiteral("/1_a"));
        bus.unregisterObject(QStringLiteral("/org/freedesktop/PackageKit"));
        QDBusConnection::disconnectFromBus(QStringLiteral("kit"));
    }

    // PackageKit isn't even there: it must not be reached.
    void refusesADamagedDownload_data()
    {
        QTest::addColumn<QByteArray>("status");
        QTest::addColumn<QString>("reason");
        QTest::newRow("changed") << QByteArray("200 OK") << QStringLiteral("damaged");
        QTest::newRow("missing") << QByteArray("404 Not Found") << QStringLiteral("Not Found");
    }

    void refusesADamagedDownload()
    {
        QFETCH(QByteArray, status);
        QFETCH(QString, reason);
        Server server;
        server.body = "a package";
        Release release = packageAt(server);
        server.body = "another one";
        server.status = status;
        UpdateInstaller installer(m_dir->filePath(QStringLiteral("cache")), QDBusConnection::sessionBus());
        QSignalSpy installing(&installer, &UpdateInstaller::installing);
        QSignalSpy failed(&installer, &UpdateInstaller::failed);
        installer.start(release);
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY2(failed.at(0).at(0).toString().contains(reason), qPrintable(failed.at(0).at(0).toString()));
        QCOMPARE(installing.count(), 0);
        QVERIFY(QDir(m_dir->filePath(QStringLiteral("cache"))).isEmpty());
        QVERIFY(!installer.isRunning());
    }

    // The check was turned off meanwhile.
    void stopsADownload()
    {
        Server server;
        server.body = "a package";
        UpdateInstaller installer(m_dir->filePath(QStringLiteral("cache")), QDBusConnection::sessionBus());
        QSignalSpy installing(&installer, &UpdateInstaller::installing);
        QSignalSpy cancelled(&installer, &UpdateInstaller::cancelled);
        QSignalSpy failed(&installer, &UpdateInstaller::failed);
        installer.stopDownload(); // nothing to stop
        QCOMPARE(cancelled.count(), 0);
        installer.start(packageAt(server));
        installer.stopDownload();
        QCOMPARE(cancelled.count(), 1);
        QVERIFY(!installer.isRunning());
        QTest::qWait(100);
        QCOMPARE(installing.count() + failed.count(), 0);
        QVERIFY(QDir(m_dir->filePath(QStringLiteral("cache"))).isEmpty());

        installer.start(packageAt(server)); // no PackageKit here
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(installing.count(), 1);
        QCOMPARE(installing.at(0).at(0).toString(), QStringLiteral("0.4.1"));
    }

private:
    static Release packageAt(const Server &server)
    {
        Release release;
        release.version = QVersionNumber(0, 4, 1);
        release.package = server.url();
        release.packageName = QStringLiteral("clipboard-linux_0.4.1_ubuntu26.04_amd64.deb");
        release.sha256 = QCryptographicHash::hash(server.body, QCryptographicHash::Sha256).toHex();
        return release;
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_state;
};

QTEST_GUILESS_MAIN(TestUpdates)
#include "test_updates.moc"
