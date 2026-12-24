#include "HistoryModel.h"
#include "HistoryStore.h"
#include "ItemDelegate.h"
#include "PopupWindow.h"
#include "Theme.h"

#include <QApplication>
#include <QListView>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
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
        QTest::newRow("default") << QString();
        QTest::newRow("wide") << QStringLiteral("DejaVu Sans");
        QTest::newRow("mono") << QStringLiteral("DejaVu Sans Mono");
    }

    void popupHoldsItsHeaderAtEverySize()
    {
        QFETCH(QString, family);
        QTemporaryDir dir;
        HistoryStore store(dir.filePath(QStringLiteral("history.db")));
        QVERIFY(store.open());
        HistoryModel model(&store);
        PopupWindow popup(&model);
        for (int size = Theme::MinFontSize; size <= Theme::MaxFontSize; ++size) {
            popup.setTextFont(Theme::font(QApplication::font(), family, size));
            popup.showPopup();
            QCoreApplication::processEvents();
            for (const QPushButton *b : popup.findChildren<QPushButton *>()) {
                const QRect shown(b->mapTo(&popup, QPoint()), b->size());
                const QByteArray where = QStringLiteral("%1 at %2 pt").arg(b->text()).arg(size).toUtf8();
                QVERIFY2(popup.rect().contains(shown), where.constData());
                QVERIFY2(b->width() >= b->sizeHint().width(), where.constData());
            }
            popup.hide();
        }
    }

    void isWiderOnlyForBigFonts()
    {
        HistoryStore store(QString{});
        HistoryModel model(&store);
        PopupWindow popup(&model);
        const QSize size = popup.size();
        QCOMPARE(size, QSize(400, 520));
        popup.setTextFont(Theme::font(QApplication::font(), QString(), Theme::MaxFontSize));
        QVERIFY(popup.width() > size.width());
        QCOMPARE(popup.height(), size.height());
        popup.setTextFont(QApplication::font());
        QCOMPARE(popup.size(), size);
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
