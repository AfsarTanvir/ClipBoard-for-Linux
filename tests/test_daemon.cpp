#include "Daemon.h"
#include "HistoryStore.h"
#include "PopupWindow.h"
#include "SettingsWindow.h"
#include "Theme.h"

#include <QApplication>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusVariant>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <limits>
#include <memory>

namespace {

// Long enough for an edit to be saved and applied.
constexpr int SettleMs = 300;

SettingsWindow *settingsWindow()
{
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (auto *window = qobject_cast<SettingsWindow *>(widget))
            return window;
    }
    return nullptr;
}

void clickButton(QMessageBox *question, const QString &text)
{
    for (QPushButton *button : question->findChildren<QPushButton *>()) {
        if (button->text().remove(QLatin1Char('&')) == text) {
            button->click();
            return;
        }
    }
}

} // namespace

// Answers like the desktop portal on a light desktop.
class FakePortal : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Settings")

public slots:
    Q_SCRIPTABLE QDBusVariant ReadOne(const QString &, const QString &)
    {
        if (++asked <= failures)
            sendErrorReply(QDBusError::NoReply);
        return QDBusVariant(QVariant::fromValue(uint(2)));
    }

public:
    // Serves the portal's name until it is destroyed. On a connection of its
    // own, like the real portal: Qt delivers calls to itself differently.
    bool start()
    {
        QDBusConnection bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, Connection);
        return bus.registerObject(Path, this, QDBusConnection::ExportScriptableSlots)
            && bus.registerService(QStringLiteral("org.freedesktop.portal.Desktop"));
    }

    ~FakePortal() override
    {
        QDBusConnection(Connection).unregisterObject(Path);
        QDBusConnection::disconnectFromBus(Connection);
    }

    int asked = 0;
    int failures = 0; // refuses this many calls first

private:
    const QString Connection = QStringLiteral("fake-portal");
    const QString Path = QStringLiteral("/org/freedesktop/portal/desktop");
};

// What settings window edits do to the history and the theme. Needs a session
// bus of its own (CMakeLists.txt runs it in dbus-run-session): on the user's
// bus the installed app owns the name.
class TestDaemon : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QSettings().clear();
        Theme::setDark(true);
        m_dbPath = m_dir->filePath(QStringLiteral("history.db"));
        HistoryStore store(m_dbPath);
        QVERIFY(store.open());
        for (int i = 0; i < 30; ++i)
            store.addText(QStringLiteral("item %1").arg(i));
    }

    void onlyHistoryEditsDeleteHistory()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        SettingsWindow *window = settingsWindow();
        QVERIFY(window);

        // Lowered by hand in the file, for the next start.
        QSettings().setValue(QStringLiteral("history/maxItems"), 5);
        emit window->changed(QStringLiteral("appearance/opacity"), 95);
        QTRY_COMPARE(QSettings().value(QStringLiteral("appearance/opacity")).toInt(), 95);
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), 30);

        // More than the file says, but less than the store keeps: it asks.
        emit window->changed(QStringLiteral("history/maxItems"), 10);
        auto *question = window->findChild<QMessageBox *>();
        QVERIFY(question);
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), 30);
        clickButton(question, QStringLiteral("Delete"));
        QTRY_COMPARE(itemCount(), 10);
    }

    void quitSavesTheLastEdit()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->changed(QStringLiteral("appearance/fontSize"), 15);
        daemon.Quit();
        QCOMPARE(QSettings().value(QStringLiteral("appearance/fontSize")).toInt(), 15);
    }

    void followingALightDesktopFromLightNeverGoesDark()
    {
        FakePortal portal;
        QVERIFY(portal.start());
        QSettings().setValue(QStringLiteral("appearance/theme"), QStringLiteral("light"));
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        QVERIFY(!Theme::isDark());

        emit settingsWindow()->changed(QStringLiteral("appearance/theme"), QStringLiteral("system"));
        QElapsedTimer waited;
        waited.start();
        while (waited.elapsed() < SettleMs) {
            QTest::qWait(1);
            QVERIFY(!Theme::isDark());
        }
        QCOMPARE(portal.asked, 1);
    }

    void asksThePortalAgainAfterAFailure()
    {
        FakePortal portal;
        portal.failures = 1;
        QVERIFY(portal.start());
        QSettings().setValue(QStringLiteral("appearance/theme"), QStringLiteral("system"));
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        QTRY_COMPARE(portal.asked, 1);
        QTest::qWait(SettleMs);
        QVERIFY(Theme::isDark());

        // Choosing it again asks at once, without waiting for the retry.
        emit settingsWindow()->changed(QStringLiteral("appearance/theme"), QStringLiteral("system"));
        QTRY_VERIFY_WITH_TIMEOUT(!Theme::isDark(), 1000);
    }

    void resetKeepsAsMuchTextAsItCan()
    {
        // The newest 100 are 60 images and 40 texts; older texts follow.
        HistoryStore store(m_dbPath, 5000, 500);
        QVERIFY(store.open());
        for (int i = 0; i < 100; ++i)
            store.addText(QStringLiteral("older text %1").arg(i));
        for (int i = 0; i < 60; ++i) {
            QImage image(4, 4, QImage::Format_RGB32);
            image.fill(QColor(i, 0, 0));
            store.addImage(image);
        }
        QSettings().setValue(QStringLiteral("history/maxItems"), 5000);
        QSettings().setValue(QStringLiteral("history/maxImages"), 500);
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->resetConfirmed();
        QCOMPARE(itemCount(), 100); // 25 images and 75 texts
    }

    void resetAsksWhenItWouldDeleteHistory_data()
    {
        QTest::addColumn<QString>("maxImages");
        QTest::newRow("higher limit") << QStringLiteral("200");
        // Shown as "Don't save images", but the store keeps them all.
        QTest::newRow("typo") << QStringLiteral("1OO");
    }

    void resetAsksWhenItWouldDeleteHistory()
    {
        QFETCH(QString, maxImages);
        QSettings().setValue(QStringLiteral("history/maxImages"), maxImages);
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->resetRequested();
        QVERIFY(settingsWindow()->findChild<QMessageBox *>());
        QCOMPARE(QSettings().value(QStringLiteral("history/maxImages")).toString(), maxImages);
    }

    void resetDropsALimitNotYetSaved()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->changed(QStringLiteral("history/maxItems"), 5);
        emit settingsWindow()->resetRequested();
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), 30);
    }

    // Entered just before the click on "Reset to default".
    void limitNotYetSavedWaitsForTheAnswer_data()
    {
        QTest::addColumn<QString>("answer");
        QTest::addColumn<int>("limit");
        QTest::newRow("cancel") << QStringLiteral("Cancel") << 20;
        QTest::newRow("reset") << QStringLiteral("Reset") << 100;
        QTest::newRow("quit") << QString() << 200;
    }

    void limitNotYetSavedWaitsForTheAnswer()
    {
        QFETCH(QString, answer);
        QFETCH(int, limit);
        QSettings().setValue(QStringLiteral("history/maxItems"), 200);
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->changed(QStringLiteral("history/maxItems"), 20);
        emit settingsWindow()->changed(QStringLiteral("appearance/opacity"), 95);
        emit settingsWindow()->resetRequested();
        auto *question = settingsWindow()->findChild<QMessageBox *>();
        QVERIFY(question);
        daemon.ShowSettings(); // from the app grid
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), 30); // nothing is deleted before the answer
        QCOMPARE(QSettings().value(QStringLiteral("appearance/opacity")).toInt(), 95);

        if (answer.isEmpty()) {
            // Quitting closes the question, but only in a running event loop.
            QTimer::singleShot(0, &daemon, &Daemon::Quit);
            QCoreApplication::exec();
        }
        if (!answer.isEmpty())
            clickButton(question, answer);
        QTest::qWait(SettleMs);
        QCOMPARE(QSettings().value(QStringLiteral("history/maxItems")).toInt(), limit);
        QCOMPARE(itemCount(), qMin(30, limit));
        if (!answer.isEmpty())
            QCOMPARE(settingsWindow()->findChildren<QSpinBox *>().at(0)->value(), limit);
    }

    // Looks like a raise, but the store keeps more than the window shows.
    void raisingALimitAsksBeforeDeleting_data()
    {
        QTest::addColumn<QString>("inFile"); // when the app starts
        QTest::addColumn<int>("byHand");     // while it runs, -1 = not
        QTest::addColumn<int>("limit");
        QTest::addColumn<QString>("answer"); // empty: no question expected
        QTest::addColumn<int>("left");
        QTest::newRow("typo, delete") << "1OO" << -1 << 2 << "Delete" << 2;
        QTest::newRow("typo, cancel") << "1OO" << -1 << 2 << "Cancel" << 5;
        QTest::newRow("typo, all fit") << "1OO" << -1 << 5 << "" << 5;
        QTest::newRow("by hand, cancel") << "50" << 1 << 2 << "Cancel" << 5;
        QTest::newRow("really lower") << "50" << -1 << 2 << "" << 2;
    }

    void raisingALimitAsksBeforeDeleting()
    {
        QFETCH(QString, inFile);
        QFETCH(int, byHand);
        QFETCH(int, limit);
        QFETCH(QString, answer);
        QFETCH(int, left);
        {
            HistoryStore store(m_dbPath);
            QVERIFY(store.open());
            store.clearUnpinned();
            for (int i = 1; i <= 5; ++i) {
                QImage image(8, 8, QImage::Format_RGB32);
                image.fill(QColor(i * 20, 0, 0));
                store.addImage(image);
            }
        }
        const QString key = QStringLiteral("history/maxImages");
        QSettings().setValue(key, inFile);
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        if (byHand >= 0)
            QSettings().setValue(key, byHand);
        const QString before = QSettings().value(key).toString();
        daemon.ShowSettings();
        QSpinBox *box = settingsWindow()->findChildren<QSpinBox *>().at(1);
        box->setValue(limit);
        settingsWindow()->close(); // saves it
        auto *question = settingsWindow()->findChild<QMessageBox *>();
        QCOMPARE(question != nullptr, !answer.isEmpty());
        if (question) {
            QTest::qWait(SettleMs);
            QCOMPARE(itemCount(), 5);
            QVERIFY(question->isVisible());
            clickButton(question, answer);
        }
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), left);
        QCOMPARE(QSettings().value(key).toString(),
                 answer == QLatin1String("Cancel") ? before : QString::number(limit));
    }

    // Typed, then opened again from the popup's gear button or the app grid.
    void openingSettingsAgainKeepsATypedLimit()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        daemon.ShowSettings();
        SettingsWindow *window = settingsWindow();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QSpinBox *box = window->findChildren<QSpinBox *>().at(0);
        box->setFocus();
        box->selectAll();
        QTest::keyClicks(box, QStringLiteral("5"));
        daemon.Show();
        QTRY_VERIFY(!window->isActiveWindow());
        daemon.ShowSettings();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTest::qWait(SettleMs);
        QCOMPARE(itemCount(), 30);
        QCOMPARE(box->text(), QStringLiteral("5"));
        QVERIFY(box->hasFocus());
        QTest::keyClicks(box, QStringLiteral("0"));
        window->close();
        QTRY_COMPARE(QSettings().value(QStringLiteral("history/maxItems")).toInt(), 50);
        QCOMPARE(itemCount(), 30);
    }

    // Size and family are left to the system by default.
    void copiedTextFollowsTheSystemFont()
    {
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        daemon.Show(); // a hidden popup takes the font later
        QListView *list = nullptr;
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            if (qobject_cast<PopupWindow *>(widget))
                list = widget->findChild<QListView *>();
        }
        QVERIFY(list);
        QFont big = system;
        big.setPointSize(17);
        QApplication::setFont(big);
        QTRY_COMPARE(list->font().pointSize(), 17);
        QCOMPARE(settingsWindow()->findChild<QWidget *>(QStringLiteral("example"))->font().pointSize(), 17);
    }

    void settingsWindowFollowsTheLook()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->changed(QStringLiteral("appearance/fontSize"), 17);
        auto *example = settingsWindow()->findChild<QWidget *>(QStringLiteral("example"));
        QVERIFY(example);
        QTRY_COMPARE(example->font().pointSize(), 17);
    }

    void resetWritesEveryDefault()
    {
        QSettings().setValue(QStringLiteral("appearance/theme"), QStringLiteral("light"));
        QSettings().setValue(QStringLiteral("history/maxItems"), 40);
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        emit settingsWindow()->resetRequested();
        QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("dark"));
        QCOMPARE(QSettings().value(QStringLiteral("history/maxItems")).toInt(), 100);
        QVERIFY(Theme::isDark());
        QCOMPARE(itemCount(), 30);
    }

    void updateCheckIsSavedAndReset()
    {
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        const QString key = QStringLiteral("update/check");
        emit settingsWindow()->changed(key, QStringLiteral("false"));
        QTRY_COMPARE(QSettings().value(key).toString(), QStringLiteral("false"));
        QCOMPARE(itemCount(), 30);
        emit settingsWindow()->resetRequested();
        QCOMPARE(QSettings().value(key).toString(), QStringLiteral("true"));
    }

    // A typo must not make the app go online.
    void unreadableUpdateCheckIsOff()
    {
        QSettings().setValue(QStringLiteral("update/check"), QStringLiteral("flase"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("ignoring invalid")));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("update/check counts as off")));
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
    }

    // Left by the version that installed this one; reported only once.
    void updateIsReportedOnce()
    {
        const QString folder = QDir::homePath() + QStringLiteral("/.local/state/clipboard-linux");
        QVERIFY(QDir().mkpath(folder));
        QFile file(folder + QStringLiteral("/updating-to"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("9.0.0");
        file.close();
        Daemon daemon(m_dbPath);
        QVERIFY(daemon.start());
        QVERIFY(!file.exists());
    }

    void cleanup()
    {
        QDBusConnection::sessionBus().unregisterObject(QString::fromLatin1(Daemon::ObjectPath));
        QDBusConnection::sessionBus().unregisterService(QString::fromLatin1(Daemon::ServiceName));
    }

private:
    int itemCount() const
    {
        HistoryStore store(m_dbPath, std::numeric_limits<int>::max(), std::numeric_limits<int>::max());
        return store.open() ? int(store.items().size()) : -1;
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_dbPath;
};

int main(int argc, char *argv[])
{
    // Never the user's settings.
    QTemporaryDir home;
    qputenv("HOME", home.path().toLocal8Bit());
    for (const char *name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
        qunsetenv(name);
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("clipboard-linux"));
    QCoreApplication::setApplicationName(QStringLiteral("clipboard-linux"));
    TestDaemon test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_daemon.moc"
