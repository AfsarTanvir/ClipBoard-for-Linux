#include "HistoryModel.h"
#include "HistoryStore.h"
#include "PopupWindow.h"

#include <QApplication>
#include <QFile>
#include <QGuiApplication>
#include <QLabel>
#include <QListView>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

// Where the popup opens and how it is dragged. Runs on Qt's offscreen
// platform, so how GNOME moves the window is not covered.
class TestPopupWindow : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void opensCentred();
    void dragMovesAndIsRemembered();
    void emptyListSpaceDrags();
    void smallMovementIsNotADrag();
    void draggingACardDoesNotMove();
    void buttonsStillClick();
    void dragEndingOverACardDoesNotPaste();
    void closingWhileDraggingKeepsThePlace();
    void doubleClickCentresAgain();
    void offScreenPositionIsPulledBack();
    void positionPastTheSecondScreenStaysThere();
    void unreadablePositionIsCentred();
    void hugePositionIsCentred();
    void clickThenDragFromListSpaceDoesNotPaste();
    void clickThenDragFromTheTitleMoves();
    void doubleClickBelowTheTopKeepsThePlace();
    void lostReleaseEndsTheDrag();

private:
    QString positionFile() const { return m_dir->filePath(QStringLiteral("state/popup.ini")); }
    std::unique_ptr<PopupWindow> openPopup();
    static QRect screenArea() { return QGuiApplication::primaryScreen()->availableGeometry(); }
    static QPoint centred(const PopupWindow &popup)
    {
        return screenArea().center() - popup.rect().center();
    }
    static void press(QWidget *widget, const QPoint &pos) { QTest::mousePress(widget, Qt::LeftButton, {}, pos); }
    // Moves the pointer to a place on the screen with the button held, as
    // seen by the widget that got the press.
    static void dragPointerTo(QWidget *widget, const QPoint &globalPos);
    static void release(QWidget *widget, const QPoint &globalPos)
    {
        QTest::mouseRelease(widget, Qt::LeftButton, {}, widget->mapFromGlobal(globalPos));
    }
    static void drag(QWidget *widget, const QPoint &from, const QPoint &distance);
    // What Qt sends instead of the second press of a double-click.
    static void secondPress(QWidget *widget, const QPoint &pos);
    void applyRemovals(PopupWindow *popup);
    static QWidget *title(const PopupWindow &popup)
    {
        return popup.findChild<QLabel *>(QStringLiteral("title"));
    }
    static QWidget *listArea(const PopupWindow &popup)
    {
        return popup.findChild<QListView *>()->viewport();
    }

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<HistoryStore> m_store;
    std::unique_ptr<HistoryModel> m_model;
};

void TestPopupWindow::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_store = std::make_unique<HistoryStore>(m_dir->filePath(QStringLiteral("history.db")), 100);
    QVERIFY(m_store->open());
    m_store->addText(QStringLiteral("only item"));
    m_model = std::make_unique<HistoryModel>(m_store.get());
    m_model->reload();
}

void TestPopupWindow::cleanup()
{
    m_model.reset();
    m_store.reset();
    m_dir.reset();
}

std::unique_ptr<PopupWindow> TestPopupWindow::openPopup()
{
    auto popup = std::make_unique<PopupWindow>(m_model.get(), positionFile());
    popup->showPopup();
    if (!QTest::qWaitForWindowExposed(popup.get()))
        qWarning("the popup was not shown");
    return popup;
}

void TestPopupWindow::dragPointerTo(QWidget *widget, const QPoint &globalPos)
{
    const QPoint local = widget->mapFromGlobal(globalPos);
    QMouseEvent event(QEvent::MouseMove, local, globalPos, Qt::NoButton, Qt::LeftButton, {});
    QCoreApplication::sendEvent(widget, &event);
}

void TestPopupWindow::drag(QWidget *widget, const QPoint &from, const QPoint &distance)
{
    const QPoint start = widget->mapToGlobal(from);
    press(widget, from);
    dragPointerTo(widget, start + distance / 2);
    dragPointerTo(widget, start + distance);
    release(widget, start + distance);
}

void TestPopupWindow::secondPress(QWidget *widget, const QPoint &pos)
{
    QMouseEvent event(QEvent::MouseButtonDblClick, pos, widget->mapToGlobal(pos), Qt::LeftButton,
                      Qt::LeftButton, {});
    QCoreApplication::sendEvent(widget, &event);
}

// Does what Daemon does when the popup asks to remove items.
void TestPopupWindow::applyRemovals(PopupWindow *popup)
{
    connect(popup, &PopupWindow::removeRequested, m_store.get(), &HistoryStore::remove);
    connect(m_store.get(), &HistoryStore::changed, m_model.get(), &HistoryModel::reload);
}

void TestPopupWindow::opensCentred()
{
    const auto popup = openPopup();
    QCOMPARE(popup->pos(), centred(*popup));
}

void TestPopupWindow::dragMovesAndIsRemembered()
{
    QPoint moved;
    {
        const auto popup = openPopup();
        moved = popup->pos() + QPoint(-60, 40);
        drag(title(*popup), QPoint(5, 5), QPoint(-60, 40));
        QCOMPARE(popup->pos(), moved);

        popup->hide();
        popup->showPopup();
        QCOMPARE(popup->pos(), moved);
    }
    // A new window stands for the app starting again.
    QCOMPARE(openPopup()->pos(), moved);
}

void TestPopupWindow::emptyListSpaceDrags()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    QWidget *area = listArea(*popup);
    drag(area, QPoint(20, area->height() - 10), QPoint(30, -50));
    QCOMPARE(popup->pos(), before + QPoint(30, -50));
}

void TestPopupWindow::smallMovementIsNotADrag()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    drag(title(*popup), QPoint(5, 5), QPoint(2, 2));
    QCOMPARE(popup->pos(), before);
    QVERIFY(!QFile::exists(positionFile()));
}

void TestPopupWindow::draggingACardDoesNotMove()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    QWidget *area = listArea(*popup);
    const QPoint card(20, 20);
    press(area, card);
    dragPointerTo(area, area->mapToGlobal(card + QPoint(0, 60)));
    QCOMPARE(popup->pos(), before);
}

void TestPopupWindow::buttonsStillClick()
{
    const auto popup = openPopup();
    QSignalSpy cleared(popup.get(), &PopupWindow::clearRequested);
    QSignalSpy pasted(popup.get(), &PopupWindow::pasteRequested);
    QTest::mouseClick(popup->findChild<QPushButton *>(QStringLiteral("clearAll")), Qt::LeftButton);
    QCOMPARE(cleared.count(), 1);
    QTest::mouseClick(listArea(*popup), Qt::LeftButton, {}, QPoint(20, 20));
    QCOMPARE(pasted.count(), 1);
}

void TestPopupWindow::dragEndingOverACardDoesNotPaste()
{
    const auto popup = openPopup();
    QSignalSpy pasted(popup.get(), &PopupWindow::pasteRequested);
    QWidget *area = listArea(*popup);
    press(area, QPoint(20, area->height() - 10));
    // Released on the card itself, as when the window can't follow.
    QTest::mouseRelease(area, Qt::LeftButton, {}, QPoint(20, 20));
    QCOMPARE(pasted.count(), 0);
}

void TestPopupWindow::closingWhileDraggingKeepsThePlace()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    QWidget *handle = title(*popup);
    const QPoint start = handle->mapToGlobal(QPoint(5, 5));
    press(handle, QPoint(5, 5));
    dragPointerTo(handle, start + QPoint(25, 25));
    popup->hide();
    popup->showPopup();
    QCOMPARE(popup->pos(), before + QPoint(25, 25));
    // The drag is over: moving the pointer no longer moves the popup.
    dragPointerTo(handle, start + QPoint(70, 70));
    QCOMPARE(popup->pos(), before + QPoint(25, 25));
}

void TestPopupWindow::doubleClickCentresAgain()
{
    const auto popup = openPopup();
    drag(title(*popup), QPoint(5, 5), QPoint(-60, 40));
    QVERIFY(popup->pos() != centred(*popup));
    QTest::mouseDClick(title(*popup), Qt::LeftButton, {}, QPoint(5, 5));
    // mouseDClick leaves the button down; the popup centres on the release.
    QTest::mouseRelease(title(*popup), Qt::LeftButton, {}, QPoint(5, 5));
    QCOMPARE(popup->pos(), centred(*popup));
    QCOMPARE(openPopup()->pos(), centred(*popup));
}

void TestPopupWindow::offScreenPositionIsPulledBack()
{
    {
        QSettings file(positionFile(), QSettings::IniFormat);
        file.setValue(QStringLiteral("popup/x"), -9000);
        file.setValue(QStringLiteral("popup/y"), 9000);
    }
    const auto popup = openPopup();
    QVERIFY(screenArea().contains(popup->geometry()));
    QCOMPARE(popup->geometry().left(), screenArea().left());
    QCOMPARE(popup->geometry().bottom(), screenArea().bottom());
}

void TestPopupWindow::positionPastTheSecondScreenStaysThere()
{
    QCOMPARE(QGuiApplication::screens().size(), 2);
    const QRect second = QGuiApplication::screens().at(1)->availableGeometry();
    {
        // More than half of the popup is past the outer edge.
        QSettings file(positionFile(), QSettings::IniFormat);
        file.setValue(QStringLiteral("popup/x"), second.right() - 100);
        file.setValue(QStringLiteral("popup/y"), 50);
    }
    const auto popup = openPopup();
    QCOMPARE(popup->pos(), QPoint(second.right() + 1 - popup->width(), 50));
}

void TestPopupWindow::unreadablePositionIsCentred()
{
    {
        QSettings file(positionFile(), QSettings::IniFormat);
        file.setValue(QStringLiteral("popup/x"), QStringLiteral("left"));
        file.setValue(QStringLiteral("popup/y"), 10);
    }
    const auto popup = openPopup();
    QCOMPARE(popup->pos(), centred(*popup));
}

void TestPopupWindow::hugePositionIsCentred()
{
    {
        QSettings file(positionFile(), QSettings::IniFormat);
        file.setValue(QStringLiteral("popup/x"), 2147483647);
        file.setValue(QStringLiteral("popup/y"), 10);
    }
    const auto popup = openPopup();
    QCOMPARE(popup->pos(), centred(*popup));
}

void TestPopupWindow::clickThenDragFromListSpaceDoesNotPaste()
{
    const auto popup = openPopup();
    QSignalSpy pasted(popup.get(), &PopupWindow::pasteRequested);
    const QPoint before = popup->pos();
    QWidget *area = listArea(*popup);
    const QPoint blank(20, area->height() - 10);
    const QPoint start = area->mapToGlobal(blank);
    QTest::mouseClick(area, Qt::LeftButton, {}, blank);
    secondPress(area, blank);
    dragPointerTo(area, start + QPoint(30, -50));
    QCOMPARE(popup->pos(), before + QPoint(30, -50));
    // Released on the card itself, as when the window can't follow.
    QTest::mouseRelease(area, Qt::LeftButton, {}, QPoint(20, 20));
    QCOMPARE(pasted.count(), 0);
}

void TestPopupWindow::clickThenDragFromTheTitleMoves()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    QWidget *handle = title(*popup);
    const QPoint start = handle->mapToGlobal(QPoint(5, 5));
    QTest::mouseClick(handle, Qt::LeftButton, {}, QPoint(5, 5));
    secondPress(handle, QPoint(5, 5));
    dragPointerTo(handle, start + QPoint(30, 30));
    release(handle, start + QPoint(30, 30));
    QCOMPARE(popup->pos(), before + QPoint(30, 30));
    QCOMPARE(openPopup()->pos(), before + QPoint(30, 30));
}

void TestPopupWindow::doubleClickBelowTheTopKeepsThePlace()
{
    // Removing the last item with two quick clicks: the second one lands on
    // the empty-state text that took the list's place.
    const auto popup = openPopup();
    applyRemovals(popup.get());
    drag(title(*popup), QPoint(5, 5), QPoint(-60, 40));
    const QPoint placed = popup->pos();
    QTest::keyClick(popup->findChild<QListView *>(), Qt::Key_Delete);
    QWidget *empty = popup->findChild<QLabel *>(QStringLiteral("empty"));
    QVERIFY(empty->isVisible());
    secondPress(empty, QPoint(200, 20));
    release(empty, empty->mapToGlobal(QPoint(200, 20)));
    QCOMPARE(popup->pos(), placed);
    QCOMPARE(openPopup()->pos(), placed);
}

void TestPopupWindow::lostReleaseEndsTheDrag()
{
    const auto popup = openPopup();
    const QPoint before = popup->pos();
    QWidget *area = listArea(*popup);
    const QPoint blank(20, area->height() - 10);
    const QPoint start = area->mapToGlobal(blank);
    press(area, blank);
    dragPointerTo(area, start + QPoint(20, 20));
    // Back over the list with no button held.
    const QPoint hover = start + QPoint(90, 90);
    QMouseEvent move(QEvent::MouseMove, area->mapFromGlobal(hover), hover, Qt::NoButton, Qt::NoButton, {});
    QCoreApplication::sendEvent(area, &move);
    QCOMPARE(popup->pos(), before + QPoint(20, 20));
}

// Two screens side by side; the platform reads them from a file at startup.
int main(int argc, char *argv[])
{
    QTemporaryDir dir;
    QFile config(dir.filePath(QStringLiteral("screens.json")));
    if (!config.open(QIODevice::WriteOnly))
        return 1;
    config.write(R"({"screens": [
        {"name": "one", "x": 0, "y": 0, "width": 800, "height": 800,
         "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1},
        {"name": "two", "x": 800, "y": 0, "width": 800, "height": 800,
         "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1}]})");
    config.close();
    qputenv("QT_QPA_PLATFORM", "offscreen:configfile=" + QFile::encodeName(config.fileName()));

    QApplication app(argc, argv);
    TestPopupWindow test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_popup_window.moc"
