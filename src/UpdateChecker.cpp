#include "UpdateChecker.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>

namespace {

// Not right at login, when the network may not be up yet.
constexpr int FirstCheckMs = 60 * 1000;
// A single 24 h timer would stand still while a laptop sleeps.
constexpr int IntervalMs = 60 * 60 * 1000;
constexpr int TimeoutMs = 30 * 1000;
constexpr qint64 MaxAnswerBytes = 1024 * 1024; // usually about 5 KB

} // namespace

const QUrl UpdateChecker::LatestRelease(
    QStringLiteral("https://api.github.com/repos/AfsarTanvir/ClipBoard-for-Linux/releases/latest"));

UpdateChecker::UpdateChecker(const QVersionNumber &current, const QString &stateFile, const QUrl &source,
                             QObject *parent)
    : QObject(parent)
    , m_current(current)
    , m_stateFile(stateFile)
    , m_source(source)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        m_timer.start(IntervalMs);
        checkIfDue();
    });
}

void UpdateChecker::setEnabled(bool enabled)
{
    enabled = enabled && !m_current.isNull();
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    if (!enabled) {
        m_timer.stop();
        if (m_reply)
            m_reply->abort();
        setUpdate({});
        return;
    }
    QFile last(m_stateFile);
    if (last.open(QIODevice::ReadOnly))
        use(last.read(MaxAnswerBytes));
    m_timer.start(FirstCheckMs);
}

void UpdateChecker::checkIfDue()
{
    if (!m_enabled || m_reply)
        return;
    const QFileInfo last(m_stateFile);
    if (last.exists()) {
        // Negative if the clock was wrong then: ask, or it could take years.
        const qint64 age = last.lastModified().msecsTo(QDateTime::currentDateTime());
        if (age >= 0 && age < DayMs)
            return;
    }

    if (!m_network)
        m_network = new QNetworkAccessManager(this);
    QNetworkRequest request(m_source);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("clipboard-linux/%1").arg(m_current.toString()));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(TimeoutMs);
    QNetworkReply *reply = m_network->get(request);
    m_reply = reply;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received) {
        if (received > MaxAnswerBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] { finished(reply); });
}

void UpdateChecker::finished(QNetworkReply *reply)
{
    reply->deleteLater();
    m_reply = nullptr;
    if (!m_enabled || reply->error() != QNetworkReply::NoError)
        return; // often just offline: not worth a log line every hour

    const QByteArray answer = reply->readAll();
    // Kept also when it isn't understood, or a changed API would be asked
    // every hour.
    QDir().mkpath(QFileInfo(m_stateFile).absolutePath());
    QSaveFile file(m_stateFile);
    if (!file.open(QIODevice::WriteOnly) || file.write(answer) != answer.size() || !file.commit())
        qWarning("UpdateChecker: could not write %s", qPrintable(m_stateFile));
    use(answer);
}

void UpdateChecker::use(const QByteArray &answer)
{
    std::optional<Release> latest = Release::parse(answer, Release::ubuntuVersion(), Release::architecture());
    if (latest && latest->version <= m_current)
        latest.reset();
    setUpdate(latest);
}

void UpdateChecker::setUpdate(const std::optional<Release> &update)
{
    if (update == m_update)
        return;
    m_update = update;
    emit updateChanged();
}
