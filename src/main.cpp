#include "Daemon.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusReply>
#include <QElapsedTimer>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

#include <cstdio>

namespace {

void setAppInfo()
{
    // QSettings builds its path from both names. Without an organization
    // name Qt uses "Unknown Organization", so set it to get
    // ~/.config/clipboard-linux/clipboard-linux.conf.
    QCoreApplication::setOrganizationName(QStringLiteral("clipboard-linux"));
    QCoreApplication::setApplicationName(QStringLiteral("clipboard-linux"));
    QCoreApplication::setApplicationVersion(QStringLiteral(APP_VERSION));
}

// How long --settings waits for a service it started.
constexpr int StartTimeoutMs = 10'000;
// How long --quit waits for the service to go; it usually takes no time.
constexpr int QuitTimeoutMs = 20'000;

bool daemonRunning()
{
    QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
    return bus && bus->isServiceRegistered(QString::fromLatin1(Daemon::ServiceName)).value();
}

// Tells one daemon from the next.
QString daemonOwner()
{
    QDBusConnectionInterface *bus = QDBusConnection::sessionBus().interface();
    return bus ? bus->serviceOwner(QString::fromLatin1(Daemon::ServiceName)).value() : QString();
}

// Starts the daemon and waits for it to claim its name.
bool startDaemon()
{
    if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), {})) {
        std::fprintf(stderr, "Could not start clipboard-linux.\n");
        return false;
    }
    QElapsedTimer waited;
    waited.start();
    while (!daemonRunning() && waited.elapsed() < StartTimeoutMs)
        QThread::msleep(100);
    return true;
}

// Sends one command to the running daemon over D-Bus.
int runClient()
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral(
        "Clipboard history manager. Run without arguments to start the background service."));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption pasteOption(QStringLiteral("paste"),
        QStringLiteral("Paste history item <n> (1 = newest)."), QStringLiteral("n"));
    const QCommandLineOption clearAllOption(QStringLiteral("clear-all"),
        QStringLiteral("Remove all items except pinned ones."));
    const QCommandLineOption quitOption(QStringLiteral("quit"),
        QStringLiteral("Stop the background service."));
    const QCommandLineOption settingsOption(QStringLiteral("settings"),
        QStringLiteral("Open the settings window (starts the background service if needed)."));
    parser.addOptions({pasteOption, clearAllOption, quitOption, settingsOption});
    parser.process(*QCoreApplication::instance());

    // Check the usage before contacting the daemon, so a typo is reported
    // as such even when the daemon is not running.
    int number = 0;
    if (parser.isSet(pasteOption)) {
        bool ok = false;
        number = parser.value(pasteOption).toInt(&ok);
        if (!ok || number < 1) {
            std::fprintf(stderr, "--paste needs a number of 1 or more.\n");
            return 2;
        }
    } else if (!parser.isSet(clearAllOption) && !parser.isSet(quitOption)
               && !parser.isSet(settingsOption)) {
        parser.showHelp(2);
    }

    // The app grid's "Clipboard Settings" must work even if the service was
    // stopped: start it, then wait for it to claim its name.
    if (parser.isSet(settingsOption) && !daemonRunning() && !startDaemon())
        return 1;

    QDBusInterface daemon(QString::fromLatin1(Daemon::ServiceName),
                          QString::fromLatin1(Daemon::ObjectPath),
                          QString::fromLatin1(Daemon::InterfaceName),
                          QDBusConnection::sessionBus());
    if (!daemon.isValid()) {
        std::fprintf(stderr, "clipboard-linux is not running.\n");
        return 1;
    }

    QDBusMessage reply;
    if (parser.isSet(pasteOption)) {
        const QDBusReply<bool> pasted = daemon.call(QStringLiteral("PasteIndex"), number);
        if (!pasted.isValid()) {
            std::fprintf(stderr, "%s\n", qPrintable(pasted.error().message()));
            return 1;
        }
        if (!pasted.value()) {
            std::fprintf(stderr, "There is no history item %d.\n", number);
            return 1;
        }
        return 0;
    } else if (parser.isSet(clearAllOption)) {
        reply = daemon.call(QStringLiteral("ClearAll"));
    } else if (parser.isSet(settingsOption)) {
        // A service that has just started owns its name before it exports
        // its object, so the first calls can fail: keep trying a while.
        QElapsedTimer waited;
        waited.start();
        for (;;) {
            reply = daemon.call(QStringLiteral("ShowSettings"));
            if (reply.type() != QDBusMessage::ErrorMessage || waited.elapsed() >= StartTimeoutMs)
                break;
            // It was just quitting.
            if (!daemonRunning() && !startDaemon())
                return 1;
            QThread::msleep(100);
        }
    } else {
        // Returns once it is gone, so a new one can be started right away: it
        // may still be wiping deleted items, and only one can run at a time.
        const QString owner = daemonOwner();
        reply = daemon.call(QStringLiteral("Quit"));
        QElapsedTimer waited;
        waited.start();
        while (reply.type() != QDBusMessage::ErrorMessage && daemonOwner() == owner) {
            if (waited.elapsed() >= QuitTimeoutMs) {
                std::fprintf(stderr, "clipboard-linux is still quitting.\n");
                return 1;
            }
            QThread::msleep(20);
        }
    }

    if (reply.type() == QDBusMessage::ErrorMessage) {
        std::fprintf(stderr, "%s\n", qPrintable(reply.errorMessage()));
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char *argv[])
{
    // Any argument means "send a command to the running instance"; that
    // does not need a GUI connection.
    if (argc > 1) {
        QCoreApplication app(argc, argv);
        setAppInfo();
        return runClient();
    }

    // GNOME on Wayland only lets the focused window read the clipboard.
    // Running through XWayland lets us see every copy, so default to xcb.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "xcb");

    // GNOME shows the settings window under our app-grid entry, not under
    // whatever app launched us (a terminal passes its own desktop file on).
    // Set before QApplication exists: it registers the name with the desktop
    // portal, which refuses a second one.
    QGuiApplication::setDesktopFileName(QStringLiteral("clipboard-linux-settings"));
    qunsetenv("GIO_LAUNCHED_DESKTOP_FILE");
    qunsetenv("GIO_LAUNCHED_DESKTOP_FILE_PID");

    QApplication app(argc, argv);
    setAppInfo();

    // The app lives in the background; hiding the popup must not quit it.
    QApplication::setQuitOnLastWindowClosed(false);

    // ~/.local/share/clipboard-linux/history.db
    const QString dbPath = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/clipboard-linux/history.db");
    Daemon daemon(dbPath);
    if (!daemon.start())
        return 1;

    return QApplication::exec();
}
