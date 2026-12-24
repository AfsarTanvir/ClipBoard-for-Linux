#include "SettingsWindow.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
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

    void resettingDropsTheLimitBeingTyped()
    {
        SettingsWindow window;
        window.setValues(AppSettings());
        window.present();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        QSpinBox *box = maxItemsBox(window);
        QSignalSpy changed(&window, &SettingsWindow::changed);
        QSignalSpy reset(&window, &SettingsWindow::resetRequested);
        box->setFocus();
        box->selectAll();
        QTest::keyClicks(box, QStringLiteral("5"));
        QTest::mouseClick(button(window, QStringLiteral("Reset to default")), Qt::LeftButton);
        QCOMPARE(reset.count(), 1);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(box->value(), 100);
    }

    void showsTheChosenFontAndOpacity()
    {
        Theme::setDark(false);
        SettingsWindow window;
        window.show();
        const QSize before = window.size();
        window.setTextFont(Theme::font(QApplication::font(), QStringLiteral("DejaVu Serif"), 18));
        for (QWidget *child : window.findChildren<QWidget *>()) {
            QCOMPARE(child->font().family(), QStringLiteral("DejaVu Serif"));
            QCOMPARE(child->font().pointSize(), 18);
        }
        QVERIFY(window.width() > before.width());
        for (const QPushButton *b : window.findChildren<QPushButton *>())
            QVERIFY(b->width() >= b->sizeHint().width());
        window.setTextFont(Theme::font(QApplication::font(), QString(), 0));
        QVERIFY(qAbs(window.width() - before.width()) <= 2); // small again
        QVERIFY(qAbs(window.height() - before.height()) <= 2);

        const auto cornerAlpha = [&window] { return window.grab().toImage().pixelColor(2, 2).alpha(); };
        QCOMPARE(cornerAlpha(), 255);
        window.setOpacity(90);
        QVERIFY(qAbs(cornerAlpha() - 230) <= 1);
    }

    void askingToResetDefaultsToNo()
    {
        SettingsWindow window;
        window.show();
        QSignalSpy confirmed(&window, &SettingsWindow::resetConfirmed);

        window.askReset();
        auto *question = window.findChild<QMessageBox *>();
        QVERIFY(question);
        QTest::keyClick(question, Qt::Key_Return);
        QTRY_VERIFY(!window.findChild<QMessageBox *>());
        QCOMPARE(confirmed.count(), 0);

        window.askReset();
        question = window.findChild<QMessageBox *>();
        QVERIFY(question);
        button(*question, QStringLiteral("Reset"))->click();
        QCOMPARE(confirmed.count(), 1);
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
