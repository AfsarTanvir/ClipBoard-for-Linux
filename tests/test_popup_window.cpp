#include "HistoryModel.h"
#include "HistoryStore.h"
#include "ItemDelegate.h"
#include "PopupWindow.h"
#include "Theme.h"

#include <QApplication>
#include <QListView>
#include <QMap>
#include <QPainter>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTest>

// The popup, on Qt's offscreen platform. That platform has no window manager
// to move windows (startSystemMove() fails), so dragging is not tested here.
class TestPopupWindow : public QObject
{
    Q_OBJECT

private slots:
    void popupHoldsItsHeaderAtEverySize_data()
    {
        QTest::addColumn<QString>("family");
        QTest::addColumn<bool>("update");
        for (const bool update : {false, true}) {
            const char *with = update ? " with update" : "";
            QTest::addRow("default%s", with) << QString() << update;
            QTest::addRow("wide%s", with) << QStringLiteral("DejaVu Sans") << update;
            QTest::addRow("mono%s", with) << QStringLiteral("DejaVu Sans Mono") << update;
        }
    }

    void popupHoldsItsHeaderAtEverySize()
    {
        QFETCH(QString, family);
        QFETCH(bool, update);
        QTemporaryDir dir;
        HistoryStore store(dir.filePath(QStringLiteral("history.db")));
        QVERIFY(store.open());
        HistoryModel model(&store);
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        for (int size = Theme::MinFontSize; size <= Theme::MaxFontSize; ++size) {
            QApplication::setFont(Theme::font(system, family, size));
            PopupWindow popup(&model);
            if (update)
                popup.setUpdate(QStringLiteral("0.4.1"));
            popup.showPopup();
            QCoreApplication::processEvents();
            for (const QPushButton *b : popup.findChildren<QPushButton *>()) {
                if (b->isHidden())
                    continue; // no update
                const QRect shown(b->mapTo(&popup, QPoint()), b->size());
                const QByteArray where = QStringLiteral("%1 at %2 pt").arg(b->text()).arg(size).toUtf8();
                QVERIFY2(popup.rect().contains(shown), where.constData());
                QVERIFY2(b->width() >= b->sizeHint().width(), where.constData());
            }
        }
    }

    void isWiderOnlyForBigSystemFonts()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        const QSize usual(400, 520);
        QCOMPARE(PopupWindow(&model).size(), usual);
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        QApplication::setFont(Theme::font(system, QString(), Theme::MaxFontSize));
        const QSize big = PopupWindow(&model).size();
        QVERIFY(big.width() > usual.width());
        QCOMPARE(big.height(), usual.height());
    }

    // Changed in GNOME's settings while the app runs.
    void refitsWhenTheSystemFontChanges()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        const QFont system = QApplication::font();
        const auto restore = qScopeGuard([&system] { QApplication::setFont(system); });
        PopupWindow popup(&model);
        popup.setTextFont(Theme::font(system, QString(), 12)); // the list isn't compared
        const QList<QRect> before = layoutOf(popup);
        const QFont big = Theme::font(system, QString(), Theme::MaxFontSize);
        QApplication::setFont(big);
        PopupWindow fresh(&model);
        fresh.setTextFont(Theme::font(system, QString(), 12));
        QTRY_COMPARE(layoutOf(popup), layoutOf(fresh));
        QApplication::setFont(system);
        QTRY_COMPARE(layoutOf(popup), before);
    }

    void showsTheUpdateButtonOnlyForAnUpdate()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        PopupWindow popup(&model);
        QSignalSpy requested(&popup, &PopupWindow::updateRequested);
        auto *update = popup.findChild<QPushButton *>(QStringLiteral("update"));
        QVERIFY(update);
        auto *keys = popup.findChild<QListView *>();
        popup.showPopup();
        QVERIFY(!update->isVisible());
        QTest::keyClick(keys, Qt::Key_U);
        QCOMPARE(requested.count(), 0);

        popup.setUpdate(QStringLiteral("0.4.1"));
        QVERIFY(update->isVisible());
        QVERIFY(update->toolTip().contains(QStringLiteral("0.4.1")));
        QCOMPARE(popup.width(), 400);
        QCoreApplication::processEvents();
        for (const QPushButton *b : popup.findChildren<QPushButton *>())
            QVERIFY(b->width() >= b->sizeHint().width());
        QTest::keyClick(keys, Qt::Key_U);
        QCOMPARE(requested.count(), 1);
        QVERIFY(!popup.isVisible()); // or it would cover the password dialog

        popup.showPopup();
        popup.setUpdating(true);
        QTest::mouseClick(update, Qt::LeftButton);
        QTest::keyClick(keys, Qt::Key_U);
        QCOMPARE(requested.count(), 1);
        popup.setUpdating(false);
        QTest::mouseClick(update, Qt::LeftButton);
        QCOMPARE(requested.count(), 2);
        popup.setUpdate({});
        popup.showPopup();
        QVERIFY(!update->isVisible());
    }

    // The setting is for the copied text: the controls stay as they are.
    void chosenFontChangesOnlyTheCards()
    {
        QTemporaryDir dir;
        HistoryStore store(dir.filePath(QStringLiteral("history.db")));
        QVERIFY(store.open());
        store.addText(QStringLiteral("some text"));
        HistoryModel model(&store);
        model.reload();
        PopupWindow popup(&model);
        popup.showPopup();
        QCoreApplication::processEvents();
        auto *list = popup.findChild<QListView *>();
        const QSize size = popup.size();
        const int cardHeight = list->visualRect(list->model()->index(0, 0)).height();
        QMap<QWidget *, QRect> places;
        QMap<QWidget *, QFont> fonts;
        for (QWidget *child : popup.findChildren<QWidget *>()) {
            if (child != list && !list->isAncestorOf(child)) {
                places.insert(child, child->geometry());
                fonts.insert(child, child->font());
            }
        }

        popup.setTextFont(Theme::font(QApplication::font(), QStringLiteral("DejaVu Serif"), Theme::MaxFontSize));
        QCoreApplication::processEvents();
        QCOMPARE(list->font().family(), QStringLiteral("DejaVu Serif"));
        QCOMPARE(list->font().pointSize(), Theme::MaxFontSize);
        QVERIFY(list->visualRect(list->model()->index(0, 0)).height() > cardHeight);
        QCOMPARE(popup.size(), size);
        for (auto it = places.cbegin(); it != places.cend(); ++it) {
            QCOMPARE(it.key()->geometry(), it.value());
            QCOMPARE(it.key()->font(), fonts.value(it.key()));
        }
    }

    // Laying out a long history for every step of the font size takes long.
    void hiddenPopupTakesTheFontWhenShown()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        PopupWindow popup(&model);
        auto *list = popup.findChild<QListView *>();
        popup.show();
        popup.hide();
        const int before = QFontInfo(list->font()).pixelSize();
        const QFont big = Theme::font(QApplication::font(), QString(), Theme::MaxFontSize);
        popup.setTextFont(big);
        QCOMPARE(QFontInfo(list->font()).pixelSize(), before);
        popup.showPopup();
        QCOMPARE(QFontInfo(list->font()).pixelSize(), QFontInfo(big).pixelSize());
        popup.setTextFont(QApplication::font()); // at once while it shows
        QCOMPARE(QFontInfo(list->font()).pixelSize(), before);
    }

    // setTextFont() does nothing for the font in use, so a new popup must
    // look like one that was given the default font again.
    void startsLaidOutForTheDefaultFont()
    {
        QTemporaryDir dir;
        HistoryStore store(dir.filePath(QStringLiteral("history.db")));
        QVERIFY(store.open());
        for (int i = 0; i < 4; ++i)
            store.addText(QStringLiteral("%1 ").arg(i) + QStringLiteral("some words to wrap ").repeated(3 * i + 1));
        HistoryModel model(&store);
        model.reload();

        PopupWindow fresh(&model);
        fresh.setTextFont(QApplication::font());
        PopupWindow changed(&model);
        changed.setTextFont(Theme::font(QApplication::font(), QString(), Theme::MaxFontSize));
        changed.setTextFont(QApplication::font());
        QCOMPARE(layoutOf(fresh), layoutOf(changed));
    }

    void closesWhenAnotherWindowIsActivated()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        PopupWindow popup(&model);
        popup.showPopup();
        QVERIFY(QTest::qWaitForWindowActive(&popup));
        QWidget other;
        other.show();
        other.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&other));
        QVERIFY(!popup.isVisible());
    }

    // Only a place the user dragged it to is remembered.
    void opensCentredUnlessDragged()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        PopupWindow popup(&model);
        popup.showPopup();
        const QPoint centred = popup.pos();
        const QRect area = QGuiApplication::primaryScreen()->availableGeometry();
        QCOMPARE(popup.geometry().center(), area.center());

        popup.move(area.topLeft());
        popup.showPopup();
        QCOMPARE(popup.pos(), area.topLeft()); // already open: not moved
        popup.hide();
        popup.showPopup();
        QCOMPARE(popup.pos(), centred);
    }

    void badgeHoldsItsDigitAtEverySize_data() { popupHoldsItsHeaderAtEverySize_data(); }

    void badgeHoldsItsDigitAtEverySize()
    {
        QFETCH(QString, family);
        QStandardItemModel model(9, 1);
        ItemDelegate delegate;
        // Half as big again as the setting allows, for desktops that scale
        // text: a point has more pixels there.
        for (int size = Theme::MinFontSize; size <= Theme::MaxFontSize * 3 / 2; ++size) {
            QStyleOptionViewItem option;
            option.font = Theme::font(QApplication::font(), family, 0);
            option.font.setPointSize(size);
            option.rect = QRect(0, 0, 360, 120);
            for (int row = 0; row < model.rowCount(); ++row) {
                QImage image(option.rect.size(), QImage::Format_RGB32);
                image.fill(Theme::colors().window);
                QPainter painter(&image);
                delegate.paint(&painter, option, model.index(row, 0));
                painter.end();

                const QRect badge = badgeIn(image);
                const QByteArray where = QStringLiteral("%1 at %2 pt").arg(row + 1).arg(size).toUtf8();
                QVERIFY2(!badge.isEmpty(), where.constData());
                // The card's plain colour all around the badge.
                const QRect around = badge.adjusted(-1, -1, 1, 1);
                for (int y = around.top(); y <= around.bottom(); ++y) {
                    for (int x = around.left(); x <= around.right(); ++x) {
                        if (!badge.contains(x, y))
                            QVERIFY2(image.pixelColor(x, y) == Theme::colors().card, where.constData());
                    }
                }
            }
        }
    }

private:
    // Where everything in the popup is: its buttons and its cards.
    static QList<QRect> layoutOf(PopupWindow &popup)
    {
        popup.showPopup();
        QCoreApplication::processEvents();
        QList<QRect> rects{QRect(QPoint(), popup.size())};
        for (const QPushButton *b : popup.findChildren<QPushButton *>())
            rects.append(QRect(b->mapTo(&popup, QPoint()), b->size()));
        const auto *list = popup.findChild<QListView *>();
        rects.append(QRect(list->mapTo(&popup, QPoint()), list->size()));
        for (int row = 0; row < list->model()->rowCount(); ++row)
            rects.append(list->visualRect(list->model()->index(row, 0)));
        popup.hide();
        return rects;
    }

    // The smallest rectangle holding every pixel of the badge's colour, in
    // the column left of the text (whose smoothed edges can have it too).
    static QRect badgeIn(const QImage &image)
    {
        constexpr int ColumnWidth = 40;
        QRect badge;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < ColumnWidth; ++x) {
                if (image.pixelColor(x, y) == Theme::colors().badge)
                    badge |= QRect(x, y, 1, 1);
            }
        }
        return badge;
    }
};

QTEST_MAIN(TestPopupWindow)
#include "test_popup_window.moc"
