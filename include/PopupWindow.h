#pragma once

#include "HistoryFilterModel.h"
#include "Theme.h"

#include <QFont>
#include <QGuiApplication>
#include <QWidget>

#include <optional>

class HistoryModel;
class ItemDelegate;
class QButtonGroup;
class QLabel;
class QListView;
class QPropertyAnimation;
class QPushButton;
class QStackedWidget;
class QTimer;

// The Win+V style popup: a frameless window listing the clipboard history.
//
// Keys:   Up/Down/PgUp/PgDn/Home/End move, Enter pastes, 1-9 paste that item,
//         P pins, Delete removes, Ctrl+Delete clears the unpinned items the
//         filter shows, Left/Right (or Tab) switch between All, Text, Images
//         and Pinned, U installs an update if there is one, Esc closes.
// Mouse:  wheel scrolls, click pastes, the pin / cross buttons pin / remove,
//         the chips at the top filter the list, dragging an empty part moves
//         the popup.
class PopupWindow : public QWidget
{
    Q_OBJECT

public:
    explicit PopupWindow(HistoryModel *model, QWidget *parent = nullptr);

    void showPopup();
    void toggle();
    // Repaints with Theme::colors() after the palette changed.
    void applyTheme();
    // Background opacity in percent, Theme::MinOpacity to MaxOpacity.
    void setOpacity(int percent);
    // Font for the copied text; lays the cards out again. Does
    // nothing if it is the one in use.
    void setTextFont(const QFont &font);
    // Shows the update button for that version; an empty one hides it.
    void setUpdate(const QString &version);
    // The update is being installed: the button can't be used.
    void setUpdating(bool updating);

signals:
    // The desktop's font changed while running; the font given to
    // setTextFont() may be based on it.
    void systemFontChanged();
    void pasteRequested(qint64 id);
    void settingsRequested();
    void updateRequested();
    void pinToggleRequested(qint64 id);
    void removeRequested(qint64 id);
    // Remove the unpinned items the filter shows (all of them for All).
    void clearRequested(HistoryFilterModel::Filter filter);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    bool event(QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    using Filter = HistoryFilterModel::Filter;

    bool handleKey(QKeyEvent *event);
    bool handleClick(QMouseEvent *event);
    void activateRow(int row);
    void setFilter(Filter filter);
    void fitClearButton();
    void fitWidth();
    void useTextFont();
    void stepFilter(int step);
    void restoreSelection();
    void updateEmptyState();
    void requestClear();
    void requestUpdate();
    void showUpdateState();
    qint64 idAt(int row) const;
    void moveToPlace();
    bool startDrag();
    bool endDragIfReleased(const QMouseEvent *event);

    HistoryModel *m_model;
    HistoryFilterModel *m_filterModel;
    QListView *m_list;
    ItemDelegate *m_delegate;
    QLabel *m_emptyLabel;
    QStackedWidget *m_stack;
    QPushButton *m_clearAllButton;
    QPushButton *m_updateButton;
    QString m_updateVersion;
    bool m_updating = false;
    QButtonGroup *m_filterButtons;
    int m_lastRow = 0;
    int m_opacity = Theme::MaxOpacity;
    // Where the user left the popup after dragging it; it then reopens there.
    std::optional<QPoint> m_movedTo;
    bool m_moving = false;  // the window manager is moving the popup
    bool m_dragged = false; // the user moved it since it was shown
    QTimer *m_unfocusedMove = nullptr; // running: lost the focus while moving
    QPropertyAnimation *m_fadeIn = nullptr;
    QFont m_font = QGuiApplication::font();
    bool m_fontPending = false; // m_font waits until the popup is shown
};
