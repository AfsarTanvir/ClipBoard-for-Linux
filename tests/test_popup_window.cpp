#include "HistoryModel.h"
#include "HistoryStore.h"
#include "PopupWindow.h"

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
    void unreadablePositionIsCentred();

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
    QCOMPARE(popup->pos(), centred(*popup));
    QCOMPARE(openPopup()->pos(), centred(*popup));
}

void TestPopupWindow::offScreenPositionIsPulledBack()
{
    {
        QSettings file(positionFile(), QSettings::IniFormat);
        file.setValue(QStringLiteral("popup/x"), 9000);
        file.setValue(QStringLiteral("popup/y"), -9000);
    }
    const auto popup = openPopup();
    QVERIFY(screenArea().contains(popup->geometry()));
    QCOMPARE(popup->geometry().right(), screenArea().right());
    QCOMPARE(popup->geometry().top(), screenArea().top());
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

QTEST_MAIN(TestPopupWindow)
#include "test_popup_window.moc"
