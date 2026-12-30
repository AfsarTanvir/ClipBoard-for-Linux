#include "SettingsWindow.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QTest>
#include <QWheelEvent>

namespace {

// The spin boxes in the order the window shows them.
QSpinBox *maxItemsBox(SettingsWindow &window)
{
    return window.findChildren<QSpinBox *>().at(0);
}

QPushButton *button(QWidget &window, const QString &text)
{
    for (QPushButton *candidate : window.findChildren<QPushButton *>()) {
        if (candidate->text().remove(QLatin1Char('&')) == text)
            return candidate;
    }
    return nullptr;
}

QComboBox *comboWith(SettingsWindow &window, const QString &firstItem)
{
    for (QComboBox *box : window.findChildren<QComboBox *>()) {
        if (box->itemText(0) == firstItem)
            return box;
    }
    return nullptr;
}

// Types a limit, then puts the focus on "Reset to default".
void typeLimitAndGoToReset(SettingsWindow &window, const QString &limit)
{
    window.setValues(AppSettings());
    window.present();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QSpinBox *box = maxItemsBox(window);
    box->setFocus();
    box->selectAll();
    QTest::keyClicks(box, limit);
    button(window, QStringLiteral("Reset to default"))->setFocus();
}

} // namespace

// The settings window, on Qt's offscreen platform.
class TestSettingsWindow : public QObject
{
    Q_OBJECT

private slots:
    // A dark desktop, as GTK's theme sets it up: menus have their own palette.
    void initTestCase()
    {
        QPalette dark(QColor(0x2a, 0x2a, 0x2a));
        dark.setColor(QPalette::Highlight, QColor(0xe9, 0x54, 0x20));
        QApplication::setPalette(dark);
        QApplication::setPalette(dark, "QMenu");
    }

    void init() { Theme::setDark(true); }

    void dropDownsUseTheAppTheme_data()
    {
        QTest::addColumn<bool>("startDark");
        QTest::newRow("light from the start") << false;
        QTest::newRow("switched to light") << true;
    }

    void dropDownsUseTheAppTheme()
    {
        QFETCH(bool, startDark);
        Theme::setDark(startDark);
        SettingsWindow window;
        window.show();
        Theme::setDark(false);
        window.applyTheme();
        for (QComboBox *box : window.findChildren<QComboBox *>()) {
            box->showPopup();
            const QPalette shown = box->view()->palette();
            QCOMPARE(shown.color(QPalette::Base), Theme::light().card);
            QCOMPARE(shown.color(QPalette::Text), Theme::light().text);
            QCOMPARE(shown.color(QPalette::Highlight), Theme::light().accent);
            // What is really painted, at the bottom right of the last row.
            const QImage image = box->view()->viewport()->grab().toImage();
            QCOMPARE(image.pixelColor(image.width() - 3, image.height() - 3), Theme::light().card);
            box->hidePopup();
        }
    }

    void fontListDoesNotCoverTheScreen()
    {
        SettingsWindow window;
        window.show();
        QComboBox *fonts = comboWith(window, QStringLiteral("System font"));
        QVERIFY(fonts);
        for (int i = 0; i < 100; ++i)
            fonts->addItem(QStringLiteral("Font %1").arg(i));
        fonts->showPopup();
        const int row = fonts->view()->sizeHintForRow(0);
        QVERIFY(fonts->view()->height() <= (fonts->maxVisibleItems() + 2) * row);
    }

    void sliderGoesWhereItIsClicked()
    {
        SettingsWindow window;
        window.setValues(AppSettings());
        window.show();
        auto *slider = window.findChild<QSlider *>();
        QVERIFY(slider);
        QSignalSpy changed(&window, &SettingsWindow::changed);
        const auto at = [slider](double part) {
            return QPoint(int(slider->width() * part), slider->height() / 2);
        };
        QTest::mouseClick(slider, Qt::LeftButton, Qt::NoModifier, at(0.5));
        QCOMPARE(slider->value(), 95);
        QCOMPARE(changed.last().at(1).toInt(), 95);
        QTest::mouseClick(slider, Qt::LeftButton, Qt::NoModifier, at(0.2));
        QVERIFY2(qAbs(slider->value() - 92) <= 1, QByteArray::number(slider->value()).constData());

        // Pressing and moving on without letting go keeps following.
        QTest::mousePress(slider, Qt::LeftButton, Qt::NoModifier, at(0.3));
        QTest::mouseMove(slider, at(0.7));
        QTest::mouseRelease(slider, Qt::LeftButton, Qt::NoModifier, at(0.7));
        QVERIFY2(qAbs(slider->value() - 97) <= 1, QByteArray::number(slider->value()).constData());
    }

    void wheelNeverChangesHistoryLimits()
    {
        SettingsWindow window;
        window.setValues(AppSettings());
        QSignalSpy changed(&window, &SettingsWindow::changed);
        window.present();
        QSpinBox *box = maxItemsBox(window);
        QVERIFY(!box->hasFocus()); // typing right after opening changes nothing
        // Or a key pressed after scrolling over the box would change it.
        QVERIFY(!(box->focusPolicy() & (Qt::WheelFocus & ~Qt::StrongFocus)));
        box->setFocus();
        for (QWidget *target : {static_cast<QWidget *>(box), static_cast<QWidget *>(box->findChild<QLineEdit *>())}) {
            const QPointF middle = target->rect().center();
            QWheelEvent wheel(middle, target->mapToGlobal(middle), QPoint(), QPoint(0, -120),
                              Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(target, &wheel);
        }
        QCOMPARE(box->value(), 100);
        window.hide();
        QCOMPARE(changed.count(), 0);
    }

    void switchesTheUpdateCheck()
    {
        SettingsWindow window;
        AppSettings values;
        values.checkUpdates = false;
        window.setValues(values);
        QCheckBox *box = window.findChildren<QCheckBox *>().at(1);
        QVERIFY(!box->isChecked());
        QSignalSpy changed(&window, &SettingsWindow::changed);
        box->click();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toString(), QStringLiteral("update/check"));
        QCOMPARE(changed.at(0).at(1).toString(), QStringLiteral("true"));
    }

    void showsLimitsAboveTheUsualRange()
    {
        SettingsWindow window;
        AppSettings values;
        values.maxItems = 50'000;
        values.maxImages = 2'000;
        window.setValues(values);
        QCOMPARE(maxItemsBox(window)->value(), 50'000);
        QCOMPARE(window.findChildren<QSpinBox *>().at(1)->value(), 2'000);
    }

    // Not 200, which would delete history.
    void tooHighALimitBecomesTheHighest_data()
    {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<int>("value");
        QTest::newRow("too high") << "2000" << 1000;
        QTest::newRow("far too high") << "99999999999" << 1000;
        QTest::newRow("grouped") << "20,000" << 1000;
        QTest::newRow("grouped, five digits") << "12,000" << 1000;
        QTest::newRow("highest") << "1000" << 1000;
        QTest::newRow("usual") << "250" << 250;
        QTest::newRow("too low") << "0" << 500; // back to the one before
    }

    void tooHighALimitBecomesTheHighest()
    {
        QFETCH(QString, typed);
        QFETCH(int, value);
        SettingsWindow window;
        AppSettings values;
        values.maxItems = 500;
        window.setValues(values);
        window.present();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QSpinBox *box = maxItemsBox(window);
        box->setFocus();
        box->selectAll();
        box->setLocale(QLocale(QLocale::English, QLocale::UnitedStates));
        QTest::keyClicks(box, typed);
        window.close();
        QCOMPARE(box->value(), value);
    }

    void resetReplacesTheLimitBeingTyped()
    {
        SettingsWindow window;
        QSignalSpy changed(&window, &SettingsWindow::changed);
        QSignalSpy reset(&window, &SettingsWindow::resetRequested);
        connect(&window, &SettingsWindow::resetRequested, &window,
                [&window] { window.setValues(AppSettings()); }); // as Daemon does
        typeLimitAndGoToReset(window, QStringLiteral("5"));
        QTest::mouseClick(button(window, QStringLiteral("Reset to default")), Qt::LeftButton);
        QCOMPARE(reset.count(), 1);
        QCOMPARE(maxItemsBox(window)->value(), 100);
        button(window, QStringLiteral("Close"))->setFocus();
        QCOMPARE(changed.count(), 0);
    }

    void typedLimitIsSavedWithoutAReset_data()
    {
        QTest::addColumn<QString>("then");
        QTest::newRow("focus moves on") << QStringLiteral("focus");
        QTest::newRow("window closes") << QStringLiteral("close");
    }

    void typedLimitIsSavedWithoutAReset()
    {
        QFETCH(QString, then);
        SettingsWindow window;
        QSignalSpy changed(&window, &SettingsWindow::changed);
        typeLimitAndGoToReset(window, QStringLiteral("500"));
        QCOMPARE(changed.count(), 0); // a reset may follow
        QCOMPARE(maxItemsBox(window)->value(), 500);
        if (then == QLatin1String("close"))
            window.close();
        else
            button(window, QStringLiteral("Close"))->setFocus();
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toString(), QStringLiteral("history/maxItems"));
        QCOMPARE(changed.at(0).at(1).toInt(), 500);
    }

    // Typing 50, interrupted after the 5: that must not delete history.
    void typedLimitWaitsWhileAnotherWindowIsUsed_data()
    {
        QTest::addColumn<bool>("onReset");
        QTest::newRow("in the box") << false;
        QTest::newRow("on the reset button") << true;
    }

    void typedLimitWaitsWhileAnotherWindowIsUsed()
    {
        QFETCH(bool, onReset);
        SettingsWindow window;
        QSignalSpy changed(&window, &SettingsWindow::changed);
        window.setValues(AppSettings());
        window.present();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QSpinBox *box = maxItemsBox(window);
        box->setFocus();
        box->selectAll();
        QTest::keyClicks(box, QStringLiteral("5"));
        if (onReset)
            button(window, QStringLiteral("Reset to default"))->setFocus();
        QWidget other;
        other.show();
        other.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&other));
        QTest::qWait(50);
        QCOMPARE(changed.count(), 0);

        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QCOMPARE(changed.count(), 0);
        if (onReset) {
            button(window, QStringLiteral("Close"))->setFocus(); // moving on saves it
            QCOMPARE(changed.count(), 1);
            return;
        }
        QVERIFY(box->hasFocus());
        QTest::keyClicks(box, QStringLiteral("0"));
        QTest::keyClick(box, Qt::Key_Return);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(1).toInt(), 50);
    }

    void closingSavesTheTypedLimit_data()
    {
        QTest::addColumn<bool>("fromAnotherWindow");
        QTest::newRow("active") << false;
        QTest::newRow("another window is active") << true;
    }

    void closingSavesTheTypedLimit()
    {
        QFETCH(bool, fromAnotherWindow);
        SettingsWindow window;
        window.setValues(AppSettings());
        QSignalSpy changed(&window, &SettingsWindow::changed);
        window.present();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QSpinBox *box = maxItemsBox(window);
        box->setFocus();
        box->selectAll();
        QTest::keyClicks(box, QStringLiteral("50"));
        QWidget other;
        if (fromAnotherWindow) {
            other.show();
            other.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&other));
        }
        window.close();
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(1).toInt(), 50);
    }

    // The question takes the focus from the button; that isn't moving on.
    void typedLimitWaitsForTheAnswer()
    {
        SettingsWindow window;
        QSignalSpy changed(&window, &SettingsWindow::changed);
        connect(&window, &SettingsWindow::resetDeclined, &window,
                [&window] { window.setValues(AppSettings()); }); // as Daemon does
        typeLimitAndGoToReset(window, QStringLiteral("5"));
        window.askReset();
        auto *question = window.findChild<QMessageBox *>();
        QVERIFY(question);
        QVERIFY(QTest::qWaitForWindowActive(question));
        QTest::keyClick(question, Qt::Key_Escape);
        QTRY_VERIFY(!window.findChild<QMessageBox *>());
        QCOMPARE(maxItemsBox(window)->value(), 100);
        button(window, QStringLiteral("Close"))->setFocus();
        QCOMPARE(changed.count(), 0);
    }

    // The example changes, the window and its controls stay where they are.
    void onlyTheExampleShowsTheChosenFont()
    {
        SettingsWindow window;
        window.present();
        auto *example = window.findChild<QWidget *>(QStringLiteral("example"));
        QVERIFY(example);
        // All of it shows, also on a small screen.
        QVERIFY(example->parentWidget()->rect().contains(example->geometry()));
        QVERIFY(window.height() < 660);
        QCOMPARE(window.findChild<QScrollArea *>()->verticalScrollBar()->maximum(), 0);
        const QSize size = window.size();
        const QSize hint = window.sizeHint();
        const QImage before = example->grab().toImage();
        QMap<QWidget *, QRect> places;
        for (QWidget *child : window.findChildren<QWidget *>())
            places.insert(child, child->geometry());

        window.setTextFont(Theme::font(QApplication::font(), QStringLiteral("DejaVu Serif"), Theme::MaxFontSize));
        QTest::qWait(50); // a new layout would happen now
        QCOMPARE(example->font().family(), QStringLiteral("DejaVu Serif"));
        QCOMPARE(example->font().pointSize(), Theme::MaxFontSize);
        QVERIFY(example->grab().toImage() != before);
        QCOMPARE(window.size(), size);
        QCOMPARE(window.sizeHint(), hint);
        for (auto it = places.cbegin(); it != places.cend(); ++it) {
            QCOMPARE(it.key()->geometry(), it.value());
            if (it.key() != example)
                QCOMPARE(it.key()->font(), window.font());
        }

        window.setTextFont(Theme::font(QApplication::font(), QString(), 0));
        QCOMPARE(example->grab().toImage(), before);
    }

    // Nothing is cut off: above and below the text there is only card.
    void exampleShowsAWholeCard()
    {
        SettingsWindow window;
        window.present();
        auto *example = window.findChild<QWidget *>(QStringLiteral("example"));
        QVERIFY(example);
        for (int size = Theme::MinFontSize; size <= Theme::MaxFontSize; ++size) {
            for (const QString &family : {QString(), QStringLiteral("DejaVu Sans Mono")}) {
                window.setTextFont(Theme::font(QApplication::font(), family, size));
                const QImage image = example->grab().toImage();
                for (const int y : {8, image.height() - 9}) {
                    for (int x = 8; x < image.width() - 8; ++x)
                        QVERIFY2(image.pixelColor(x, y) == Theme::colors().card,
                                 qPrintable(QStringLiteral("%1 pt %2 at %3,%4").arg(size).arg(family).arg(x).arg(y)));
                }
            }
        }
    }

    void refitsWhenTheSystemFontChanges()
    {
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        SettingsWindow window;
        window.present();
        QTest::qWait(20);
        QFont bigger = system;
        bigger.setPointSize(12);
        QApplication::setFont(bigger);
        SettingsWindow fresh;
        fresh.present();
        // Not the width: QComboBox keeps its old minimum width, a few pixels less.
        QTRY_COMPARE(window.height(), fresh.height());
        QCOMPARE(window.findChild<QScrollArea *>()->verticalScrollBar()->maximum(), 0);
        auto *example = window.findChild<QWidget *>(QStringLiteral("example"));
        QTRY_VERIFY(example->parentWidget()->rect().contains(example->geometry()));
    }

    // Closed on a big screen, opened on a smaller one.
    void reopensNoTallerThanTheScreen()
    {
        SettingsWindow window;
        const int screenHeight = window.screen()->availableGeometry().height();
        window.resize(500, screenHeight + 300);
        window.present();
        QVERIFY(window.height() <= screenHeight);
        QCOMPARE(window.width(), 500);
    }

    // Changed in GNOME's settings while the app runs, to a size that needs
    // more room than the screen has.
    void fitsABigSystemFont()
    {
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        SettingsWindow window;
        window.present();
        QTest::qWait(20);
        const QSize usual = window.size();
        auto *example = window.findChild<QWidget *>(QStringLiteral("example"));
        const int exampleHeight = example->height();
        auto *bar = window.findChild<QScrollArea *>()->verticalScrollBar();

        QFont big = system;
        big.setPointSize(28);
        QApplication::setFont(big);
        QTRY_VERIFY(example->height() > exampleHeight);
        QTRY_VERIFY(bar->maximum() > 0); // the rest can be reached
        QTRY_VERIFY(window.geometry().bottom() <= window.screen()->availableGeometry().bottom());
        QVERIFY(window.height() <= window.screen()->availableGeometry().height());
        for (const QString &text : {QStringLiteral("Reset to default"), QStringLiteral("Close")}) {
            const QPushButton *b = button(window, text);
            QVERIFY(window.rect().contains(QRect(b->mapTo(&window, QPoint()), b->size())));
        }

        // The keyboard brings a control into view, the wheel only scrolls.
        QVERIFY(QTest::qWaitForWindowActive(&window));
        bar->setValue(0);
        QSpinBox *fontSize = window.findChildren<QSpinBox *>().at(2);
        fontSize->setFocus();
        QVERIFY(bar->value() > 0);
        button(window, QStringLiteral("Close"))->setFocus();
        bar->setValue(0);
        fontSize->setFocus(Qt::MouseFocusReason); // a click must not miss
        QCOMPARE(bar->value(), 0);
        QSignalSpy changed(&window, &SettingsWindow::changed);
        for (QWidget *control : {static_cast<QWidget *>(window.findChild<QSlider *>()),
                                 static_cast<QWidget *>(fontSize),
                                 static_cast<QWidget *>(window.findChildren<QComboBox *>().at(1))}) {
            for (const int delta : {-120, 120}) {
                const QPointF middle = control->rect().center();
                QWheelEvent wheel(middle, control->mapToGlobal(middle), QPoint(), QPoint(0, delta),
                                  Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QApplication::sendEvent(control, &wheel);
            }
        }
        QCOMPARE(changed.count(), 0);

        QApplication::setFont(system);
        QTRY_COMPARE(window.size(), usual);
        QCOMPARE(bar->maximum(), 0);
    }

    void showsTheChosenOpacity()
    {
        SettingsWindow window;
        window.show();
        const auto cornerAlpha = [&window] { return window.grab().toImage().pixelColor(2, 2).alpha(); };
        QCOMPARE(cornerAlpha(), 255);
        window.setOpacity(90);
        QVERIFY(qAbs(cornerAlpha() - 230) <= 1);
    }

    // The new theme sweeps in from the top left, so the bottom right is the
    // last to change.
    void newThemeSweepsIn()
    {
        SettingsWindow window;
        window.show();
        const auto corner = [&window] {
            const QImage image = window.grab().toImage();
            return image.pixelColor(image.width() - 3, image.height() - 3);
        };
        QCOMPARE(corner(), Theme::dark().window);
        Theme::setDark(false);
        window.applyTheme();
        QCOMPARE(corner(), Theme::dark().window);
        QVERIFY(!Theme::isDark());
        QTRY_COMPARE(corner(), Theme::light().window);
    }

    void askingToResetDefaultsToNo()
    {
        SettingsWindow window;
        window.show();
        QSignalSpy confirmed(&window, &SettingsWindow::resetConfirmed);
        QSignalSpy declined(&window, &SettingsWindow::resetDeclined);

        window.askReset();
        auto *question = window.findChild<QMessageBox *>();
        QVERIFY(question);
        QTest::keyClick(question, Qt::Key_Return);
        QTRY_VERIFY(!window.findChild<QMessageBox *>());
        QCOMPARE(confirmed.count(), 0);
        QCOMPARE(declined.count(), 1);

        window.askReset();
        question = window.findChild<QMessageBox *>();
        QVERIFY(question);
        button(*question, QStringLiteral("Reset"))->click();
        QCOMPARE(confirmed.count(), 1);
        QCOMPARE(declined.count(), 1);
    }

    void showsAFontThatIsNotListed()
    {
        SettingsWindow window;
        QComboBox *fonts = comboWith(window, QStringLiteral("System font"));
        QVERIFY(fonts);
        AppSettings values;
        values.fontFamily = QStringLiteral("Noto Sans Some Script");
        window.setValues(values);
        QCOMPARE(fonts->currentText(), values.fontFamily);

        // So going back to the system font is a change, and is reported.
        QSignalSpy changed(&window, &SettingsWindow::changed);
        fonts->setCurrentIndex(0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(1).toString(), QString());
    }
};

QTEST_MAIN(TestSettingsWindow)
#include "test_settings_window.moc"
