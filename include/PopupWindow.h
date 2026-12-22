#pragma once

#include "HistoryFilterModel.h"

#include <QPoint>
#include <QString>
#include <QWidget>

#include <optional>

class HistoryModel;
class ItemDelegate;
class QButtonGroup;
class QLabel;
class QListView;
class QPushButton;
class QStackedWidget;

// The Win+V style popup: a frameless window listing the clipboard history.
//
// Keys:   Up/Down/PgUp/PgDn/Home/End move, Enter pastes, 1-9 paste that item,
//         P pins, Delete removes, Ctrl+Delete clears the unpinned items the
//         filter shows, Left/Right (or Tab) switch between All, Text, Images
//         and Pinned, Esc closes.
// Mouse:  wheel scrolls, click pastes, the pin / cross buttons pin / remove,
//         the chips at the top filter the list. Dragging any empty space
//         moves the popup, which reopens there; double-clicking the space
//         above the list puts it back in the centre.
class PopupWindow : public QWidget
{
    Q_OBJECT

public:
    // positionFile remembers where the user dragged the popup to.
    PopupWindow(HistoryModel *model, const QString &positionFile, QWidget *parent = nullptr);

    void showPopup();
    void toggle();

signals:
    void pasteRequested(qint64 id);
    void pinToggleRequested(qint64 id);
    void removeRequested(qint64 id);
    // Remove the unpinned items the filter shows (all of them for All).
    void clearRequested(HistoryFilterModel::Filter filter);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    using Filter = HistoryFilterModel::Filter;

    bool handleKey(QKeyEvent *event);
    bool handleClick(QMouseEvent *event);
    void startDrag(const QMouseEvent *event, bool centreOnRelease = false);
    void updateDrag(const QMouseEvent *event);
    void finishDrag();
    void loadPosition();
    void savePosition();
    void moveToPosition();
    void activateRow(int row);
    void setFilter(Filter filter);
    void stepFilter(int step);
    void restoreSelection();
    void updateEmptyState();
    void requestClear();
    qint64 idAt(int row) const;

    HistoryModel *m_model;
    HistoryFilterModel *m_filterModel;
    QListView *m_list;
    ItemDelegate *m_delegate;
    QLabel *m_emptyLabel;
    QStackedWidget *m_stack;
    QPushButton *m_clearAllButton;
    QButtonGroup *m_filterButtons;
    int m_lastRow = 0;

    struct Drag
    {
        QPoint pressPos;  // where the button went down, in screen coordinates
        QPoint windowPos; // where the popup was then
        bool centreOnRelease = false; // unless it moves: a double-click on the top
        bool moved = false;
    };
    std::optional<Drag> m_drag;
    QString m_positionFile;
    std::optional<QPoint> m_position; // where the user put it; none: centred
};
