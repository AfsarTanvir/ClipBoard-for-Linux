#pragma once

#include "Release.h"

#include <QCryptographicHash>
#include <QDBusConnection>
#include <QFile>
#include <QObject>
#include <QPointer>

class QDBusObjectPath;
class QNetworkAccessManager;
class QNetworkReply;

// Downloads a release's package, checks its SHA-256 and has PackageKit
// install it; the system asks for the password. PackageKit is a system
// service, so the install goes on when the package's postinst makes this app
// quit to start the new version (with pkexec, apt would be our child and
// could die half-way).
class UpdateInstaller : public QObject
{
    Q_OBJECT

public:
    // folder holds the package while it is installed.
    explicit UpdateInstaller(const QString &folder,
                             const QDBusConnection &bus = QDBusConnection::systemBus(),
                             QObject *parent = nullptr);
    ~UpdateInstaller() override;

    // Does nothing while an install is running.
    void start(const Release &release);
    // Stops a download. Once PackageKit has the package it decides.
    void stopDownload();
    bool isRunning() const { return m_running; }

signals:
    // Downloaded and checked; the password comes next.
    void installing(const QString &version);
    void installed();  // usually not seen: the new version runs by then
    void cancelled();
    // The password dialog was closed, or the system doesn't let this user
    // install packages: PackageKit doesn't tell which.
    void notAllowed();
    void failed(const QString &reason);

private slots: // PackageKit's signals
    void packageKitError(uint code, const QString &details);
    void packageKitFinished(uint exit, uint milliseconds);

private:
    void read();
    void downloaded();
    void install();
    void run(const QDBusObjectPath &transaction);
    void fail(const QString &reason);
    void end();

    QString m_folder;
    QDBusConnection m_bus;
    bool m_running = false;
    Release m_release;
    QNetworkAccessManager *m_network = nullptr;
    QPointer<QNetworkReply> m_reply;
    QFile m_file;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    QString m_transaction; // its D-Bus path
    uint m_errorCode = 0;
    QString m_error;
};
