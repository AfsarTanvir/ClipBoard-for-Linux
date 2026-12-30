#pragma once

#include "Release.h"

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>

#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

// Asks GitHub once a day whether there is a newer version. The request says
// nothing about the user or the clipboard. Failures (offline, for example)
// are silent: it tries again an hour later.
//
// GitHub's last answer is kept in stateFile, whose time is that of the last
// check, so restarts neither ask again nor forget a version found.
class UpdateChecker : public QObject
{
    Q_OBJECT

public:
    static const QUrl LatestRelease;

    UpdateChecker(const QVersionNumber &current, const QString &stateFile,
                  const QUrl &source = LatestRelease, QObject *parent = nullptr);

    // Off until this is called. While off nothing goes online and there is
    // no update. Never turns on when the current version is unknown.
    void setEnabled(bool enabled);

    // A version newer than the current one.
    const std::optional<Release> &update() const { return m_update; }

    // Asks now if the last answer is a day old.
    void checkIfDue();

    static constexpr int DayMs = 24 * 60 * 60 * 1000;

signals:
    void updateChanged();

private:
    void finished(QNetworkReply *reply);
    void use(const QByteArray &answer);
    void setUpdate(const std::optional<Release> &update);

    QVersionNumber m_current;
    QString m_stateFile;
    QUrl m_source;
    bool m_enabled = false;
    QTimer m_timer;
    QNetworkAccessManager *m_network = nullptr; // made for the first check
    QPointer<QNetworkReply> m_reply;
    std::optional<Release> m_update;
};
