#include "PopupWindow.h"

#include "HistoryModel.h"
#include "ItemDelegate.h"
#include "Theme.h"
#include "X11Activation.h"

#include <QApplication>
#include <QButtonGroup>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <iterator>
#include <limits>

namespace {

constexpr int PopupWidth = 400;
constexpr int PopupHeight = 520;
constexpr int CornerRadius = 10;
// Second focus request if the window manager had not mapped the popup yet.
constexpr int FocusRetryMs = 150;

// X11 window positions are 16-bit, so no real one is further out.
constexpr int MaxCoordinate = 32767;

using Filter = HistoryFilterModel::Filter;

// The chips at the top, in order, with what the list says when one is empty
// and what the clear button is called there (none: pinned items are only
// removed one by one).
struct FilterChip
{
    Filter filter;
    const char *label;
    const char *emptyText;
    const char *clearLabel;
};

constexpr FilterChip FilterChips[] = {
    {Filter::All, "All", "Nothing here yet.\nCopy some text or an image and it will show up here.",
     "Clear all"},
    {Filter::Text, "Text", "No text yet.", "Clear text"},
    {Filter::Images, "Images", "No images yet.\nTake a screenshot or copy a picture.", "Clear images"},
    {Filter::Pinned, "Pinned", "Nothing pinned.\nPress P on an item to keep it here.", nullptr},
};

const FilterChip &chipFor(Filter filter)
{
    for (const FilterChip &chip : FilterChips) {
        if (chip.filter == filter)
            return chip;
    }
    return FilterChips[0];
}

QString popupStyleSheet()
{
    return QStringLiteral(R"(
        QLabel#title { color: %1; font-weight: 600; font-size: 11pt; }
        QLabel#hint, QLabel#empty { color: %2; }
        QPushButton#clearAll {
            color: %1; background: %3; border: none; border-radius: 4px; padding: 4px 10px;
        }
        QPushButton#clearAll:hover { background: %4; }
        QPushButton#clearAll:disabled { color: %2; }
        QPushButton#chip {
            color: %2; background: transparent; border: 1px solid %5; border-radius: 11px;
            min-height: 20px; padding: 0 12px;
        }
        QPushButton#chip:hover { color: %1; background: %3; }
        QPushButton#chip:checked { color: %6; background: %7; border-color: %7; }
        QListView { background: transparent; border: none; outline: none; }
        QScrollBar:vertical { background: transparent; width: 8px; margin: 2px; }
        QScrollBar::handle:vertical { background: %4; border-radius: 3px; min-height: 30px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }
    )")
        .arg(Theme::Text.name(), Theme::TextDim.name(), Theme::Card.name(),
             Theme::CardSelected.name(), Theme::Border.name(), Theme::OnAccent.name(),
             Theme::Accent.name());
}

// The screen that contains point, or else the one closest to it.
QScreen *nearestScreen(const QPoint &point, QScreen *fallback)
{
    QScreen *nearest = fallback;
    qint64 shortest = std::numeric_limits<qint64>::max();
    for (QScreen *screen : QGuiApplication::screens()) {
        const QRect area = screen->geometry();
        const qint64 dx = qMax(0, qMax(area.left() - point.x(), point.x() - area.right()));
        const qint64 dy = qMax(0, qMax(area.top() - point.y(), point.y() - area.bottom()));
        const qint64 distance = dx * dx + dy * dy;
        if (distance < shortest) {
            shortest = distance;
            nearest = screen;
        }
    }
    return nearest;
}

} // namespace

PopupWindow::PopupWindow(HistoryModel *model, const QString &positionFile, QWidget *parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
    , m_model(model)
    , m_filterModel(new HistoryFilterModel(this))
    , m_positionFile(positionFile)
{
    loadPosition();
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowTitle(QStringLiteral("Clipboard"));
    setFixedSize(PopupWidth, PopupHeight);
    setStyleSheet(popupStyleSheet());
    m_filterModel->setSourceModel(m_model);

    auto *title = new QLabel(QStringLiteral("Clipboard"));
    title->setObjectName(QStringLiteral("title"));

    m_clearAllButton = new QPushButton(QStringLiteral("Clear all"));
    m_clearAllButton->setObjectName(QStringLiteral("clearAll"));
    m_clearAllButton->setFocusPolicy(Qt::NoFocus);
    connect(m_clearAllButton, &QPushButton::clicked, this, &PopupWindow::requestClear);

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addStretch();
    header->addWidget(m_clearAllButton);

    // Filter chips. They never take focus, so the keys keep going to the list.
    m_filterButtons = new QButtonGroup(this);
    auto *chips = new QHBoxLayout;
    chips->setSpacing(6);
    for (const FilterChip &chip : FilterChips) {
        auto *button = new QPushButton(QString::fromUtf8(chip.label));
        button->setObjectName(QStringLiteral("chip"));
        button->setCheckable(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        m_filterButtons->addButton(button, int(chip.filter));
        chips->addWidget(button);
    }
    chips->addStretch();
    m_filterButtons->button(int(Filter::All))->setChecked(true);
    connect(m_filterButtons, &QButtonGroup::idClicked, this,
            [this](int id) { setFilter(Filter(id)); });

    m_list = new QListView;
    m_list->setModel(m_filterModel);
    m_delegate = new ItemDelegate(m_list);
    m_list->setItemDelegate(m_delegate);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Cards are as tall as their content, which depends on the width the
    // text wraps in. The delegate measures as if the scroll bar were always
    // there, so heights don't change when it appears; wordWrap makes the
    // list lay the cards out again whenever its width does change (Adjust
    // alone only reacts to height changes in a vertical list).
    m_list->setUniformItemSizes(false);
    m_list->setResizeMode(QListView::Adjust);
    m_list->setWordWrap(true);
    m_list->setMouseTracking(true);
    m_list->viewport()->setAttribute(Qt::WA_Hover);
    m_list->installEventFilter(this);
    m_list->viewport()->installEventFilter(this);

    m_emptyLabel = new QLabel;
    m_emptyLabel->setObjectName(QStringLiteral("empty"));
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_emptyLabel->setWordWrap(true);
    // The stack gives keyboard focus to the label while a filter is empty,
    // so it needs the same key handling as the list (Esc, Left/Right...).
    m_emptyLabel->installEventFilter(this);

    m_stack = new QStackedWidget;
    m_stack->addWidget(m_list);
    m_stack->addWidget(m_emptyLabel);

    auto *hint = new QLabel(QStringLiteral("Enter paste · P pin · Del remove · ← → filter · Esc close"));
    hint->setObjectName(QStringLiteral("hint"));
    hint->setAlignment(Qt::AlignCenter);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 8, 10);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addLayout(chips);
    layout->addWidget(m_stack, 1);
    layout->addWidget(hint);

    // Switching filters must not move or resize anything: the clear button
    // keeps its space while hidden (Pinned has none, and the header row is
    // as tall as the button), and is as wide as its longest label. Measured
    // here, once it is in the window and gets the style sheet's padding.
    QSizePolicy keepSpace = m_clearAllButton->sizePolicy();
    keepSpace.setRetainSizeWhenHidden(true);
    m_clearAllButton->setSizePolicy(keepSpace);
    m_clearAllButton->ensurePolished();
    int clearWidth = 0;
    for (const FilterChip &chip : FilterChips) {
        if (chip.clearLabel) {
            m_clearAllButton->setText(QString::fromUtf8(chip.clearLabel));
            clearWidth = qMax(clearWidth, m_clearAllButton->sizeHint().width());
        }
    }
    m_clearAllButton->setFixedWidth(clearWidth);

    // Remember the selected row so it survives the model reloading after a
    // pin or delete.
    connect(m_list->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex &current) {
                if (current.isValid())
                    m_lastRow = current.row();
            });
    connect(m_filterModel, &QAbstractItemModel::modelReset, this, [this] {
        // Also drops what the delegate keeps of removed items (a deleted
        // screenshot must not stay in memory).
        m_delegate->clearCache();
        restoreSelection();
        updateEmptyState();
    });
    updateEmptyState();
}

void PopupWindow::showPopup()
{
    moveToPosition();

    // Always open on All, so the numbers on the cards are the ones
    // Ctrl+Alt+1..9 paste.
    setFilter(Filter::All);

    show();
    raise();
    activateWindow();
    X11Activation::activate(this);
    m_list->setFocus();

    // The window manager may not have finished mapping the window when the
    // first request arrives; ask once more if we still are not focused.
    QTimer::singleShot(FocusRetryMs, this, [this] {
        if (isVisible() && !isActiveWindow())
            X11Activation::activate(this);
    });
}

void PopupWindow::toggle()
{
    if (isVisible())
        hide();
    else
        showPopup();
}

bool PopupWindow::eventFilter(QObject *watched, QEvent *event)
{
    if ((watched == m_list || watched == m_emptyLabel) && event->type() == QEvent::KeyPress)
        return handleKey(static_cast<QKeyEvent *>(event));

    if (watched == m_list->viewport()) {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick: { // instead of the second of two quick presses
            // The space below the last card drags the popup, like the space
            // around the list.
            const auto *press = static_cast<QMouseEvent *>(event);
            if (press->button() == Qt::LeftButton
                && !m_list->indexAt(press->position().toPoint()).isValid()) {
                startDrag(press);
                return true;
            }
            break;
        }
        case QEvent::MouseButtonRelease: {
            auto *release = static_cast<QMouseEvent *>(event);
            // A drag that ends over a card must not paste it.
            if (m_drag && release->button() == Qt::LeftButton) {
                finishDrag();
                return true;
            }
            return handleClick(release);
        }
        case QEvent::MouseMove: {
            if (m_drag) {
                updateDrag(static_cast<QMouseEvent *>(event));
                return true;
            }
            // Repaint the card under the pointer, so its hovered pin / cross
            // button highlights. (The list repaints a card the pointer
            // enters or leaves itself.)
            const QPoint pos = static_cast<QMouseEvent *>(event)->position().toPoint();
            const QModelIndex index = m_list->indexAt(pos);
            if (index.isValid())
                m_list->viewport()->update(m_list->visualRect(index));
            break;
        }
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool PopupWindow::handleKey(QKeyEvent *event)
{
    const int row = m_list->currentIndex().row();

    switch (event->key()) {
    case Qt::Key_Escape:
        hide();
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        activateRow(row);
        return true;
    case Qt::Key_Delete:
        if (event->modifiers() & Qt::ControlModifier)
            requestClear();
        else if (row >= 0)
            emit removeRequested(idAt(row));
        return true;
    case Qt::Key_P:
        if (row >= 0)
            emit pinToggleRequested(idAt(row));
        return true;
    case Qt::Key_Left:
    case Qt::Key_Backtab:
        stepFilter(-1);
        return true;
    case Qt::Key_Right:
    case Qt::Key_Tab:
        stepFilter(+1);
        return true;
    default:
        break;
    }

    if (event->key() >= Qt::Key_1 && event->key() <= Qt::Key_9
        && !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        activateRow(event->key() - Qt::Key_1);
        return true;
    }

    // Let the list handle navigation keys; swallow everything else so typing
    // letters does not jump around the list.
    switch (event->key()) {
    case Qt::Key_Up:
    case Qt::Key_Down:
    case Qt::Key_PageUp:
    case Qt::Key_PageDown:
    case Qt::Key_Home:
    case Qt::Key_End:
        return false;
    default:
        return true;
    }
}

bool PopupWindow::handleClick(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return false;

    const QModelIndex index = m_list->indexAt(event->position().toPoint());
    if (!index.isValid())
        return false;

    // The same rect the delegate paints the buttons in.
    const QRect itemRect = ItemDelegate::layoutRect(m_list, m_list->visualRect(index));
    const QPoint pos = event->position().toPoint();
    if (ItemDelegate::pinButtonRect(itemRect).contains(pos))
        emit pinToggleRequested(idAt(index.row()));
    else if (ItemDelegate::deleteButtonRect(itemRect).contains(pos))
        emit removeRequested(idAt(index.row()));
    else
        activateRow(index.row());
    return true;
}

void PopupWindow::startDrag(const QMouseEvent *event, bool centreOnRelease)
{
    m_drag = Drag{event->globalPosition().toPoint(), pos(), centreOnRelease};
}

void PopupWindow::updateDrag(const QMouseEvent *event)
{
    // The release went elsewhere; don't follow a pointer with no button held.
    if (!(event->buttons() & Qt::LeftButton)) {
        finishDrag();
        return;
    }
    const QPoint distance = event->globalPosition().toPoint() - m_drag->pressPos;
    // A click with a slightly shaky hand is not a drag.
    if (!m_drag->moved && distance.manhattanLength() < QApplication::startDragDistance())
        return;
    m_drag->moved = true;
    move(m_drag->windowPos + distance);
}

void PopupWindow::finishDrag()
{
    if (!m_drag)
        return;
    const bool moved = m_drag->moved;
    m_drag.reset();
    if (moved) {
        m_position = pos();
        savePosition();
    }
}

void PopupWindow::loadPosition()
{
    const QSettings file(m_positionFile, QSettings::IniFormat);
    bool xOk = false;
    bool yOk = false;
    const QPoint position(file.value(QStringLiteral("popup/x")).toInt(&xOk),
                          file.value(QStringLiteral("popup/y")).toInt(&yOk));
    const auto isSane = [](int value) { return value >= -MaxCoordinate && value <= MaxCoordinate; };
    if (xOk && yOk && isSane(position.x()) && isSane(position.y()))
        m_position = position;
}

void PopupWindow::savePosition()
{
    QSettings file(m_positionFile, QSettings::IniFormat);
    if (m_position) {
        file.setValue(QStringLiteral("popup/x"), m_position->x());
        file.setValue(QStringLiteral("popup/y"), m_position->y());
    } else {
        file.remove(QStringLiteral("popup/x"));
        file.remove(QStringLiteral("popup/y"));
    }
    file.sync();
    if (file.status() != QSettings::NoError)
        qWarning("PopupWindow: could not save the popup position in %s", qPrintable(m_positionFile));
}

void PopupWindow::moveToPosition()
{
    // Without a position, centre on the primary screen. Under XWayland the
    // cursor position is stale while the pointer is over Wayland windows, so
    // it is not used.
    QScreen *screen = QGuiApplication::primaryScreen();
    if (!screen)
        return;
    if (m_position)
        screen = nearestScreen(QRect(*m_position, size()).center(), screen);

    const QRect area = screen->availableGeometry();
    if (!m_position) {
        move(area.center() - rect().center());
        return;
    }
    // The monitor may be gone or smaller now: keep the popup fully visible.
    // m_position stays as it is, so it is right again when the monitor is back.
    // (Top left wins on a screen smaller than the popup.)
    move(qMax(area.left(), qMin(m_position->x(), area.right() + 1 - width())),
         qMax(area.top(), qMin(m_position->y(), area.bottom() + 1 - height())));
}

void PopupWindow::activateRow(int row)
{
    const qint64 id = idAt(row);
    if (id == 0)
        return;
    // Hide first so focus goes back to the app we are pasting into.
    hide();
    emit pasteRequested(id);
}

void PopupWindow::setFilter(Filter filter)
{
    m_filterModel->setFilter(filter);
    if (QAbstractButton *chip = m_filterButtons->button(int(filter)))
        chip->setChecked(true);
    m_lastRow = 0;
    restoreSelection();
    m_list->scrollToTop();
    updateEmptyState();
}

void PopupWindow::stepFilter(int step)
{
    const int count = int(std::size(FilterChips));
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if (FilterChips[i].filter == m_filterModel->filter())
            current = i;
    }
    setFilter(FilterChips[(current + step + count) % count].filter);
}

void PopupWindow::restoreSelection()
{
    const int count = m_filterModel->rowCount();
    if (count == 0)
        return;
    const int row = qBound(0, m_lastRow, count - 1);
    m_list->setCurrentIndex(m_filterModel->index(row, 0));
}

void PopupWindow::updateEmptyState()
{
    const FilterChip &chip = chipFor(m_filterModel->filter());
    const int rows = m_filterModel->rowCount();
    m_emptyLabel->setText(QString::fromUtf8(chip.emptyText));
    m_stack->setCurrentWidget(rows == 0 ? static_cast<QWidget *>(m_emptyLabel) : m_list);

    // The button clears what the filter shows, and says so: in Images it
    // must not take the text history with it.
    m_clearAllButton->setVisible(chip.clearLabel != nullptr);
    if (chip.clearLabel) {
        m_clearAllButton->setText(QString::fromUtf8(chip.clearLabel));
        m_clearAllButton->setToolTip(m_filterModel->filter() == Filter::All
                                         ? QStringLiteral("Remove everything except pinned items (Ctrl+Delete)")
                                         : QStringLiteral("Remove the items shown here, except pinned ones (Ctrl+Delete)"));
    }
    bool anyUnpinned = false;
    for (int row = 0; row < rows && !anyUnpinned; ++row)
        anyUnpinned = !m_filterModel->index(row, 0).data(HistoryModel::PinnedRole).toBool();
    m_clearAllButton->setEnabled(anyUnpinned);
}

void PopupWindow::requestClear()
{
    if (chipFor(m_filterModel->filter()).clearLabel)
        emit clearRequested(m_filterModel->filter());
}

qint64 PopupWindow::idAt(int row) const
{
    const QModelIndex index = m_filterModel->index(row, 0);
    if (!index.isValid())
        return 0;
    const ClipItem *item = m_model->itemAt(m_filterModel->mapToSource(index).row());
    return item ? item->id : 0;
}

void PopupWindow::changeEvent(QEvent *event)
{
    // Like Windows: clicking anywhere else closes the popup.
    if (event->type() == QEvent::ActivationChange && !isActiveWindow())
        hide();
    QWidget::changeEvent(event);
}

void PopupWindow::hideEvent(QHideEvent *event)
{
    // Closed in the middle of a drag (Esc): no release event will come.
    finishDrag();
    QWidget::hideEvent(event);
}

// Mouse events only get here from places that don't use them: the title, the
// hint, the empty-state text and the space between widgets.
void PopupWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        startDrag(event);
}

void PopupWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_drag)
        updateDrag(event);
}

void PopupWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const bool centre = m_drag && m_drag->centreOnRelease && !m_drag->moved;
    finishDrag();
    if (centre) {
        m_position.reset();
        savePosition();
        moveToPosition();
    }
}

void PopupWindow::mouseDoubleClickEvent(QMouseEvent *event)
{
    // Sent instead of the second of two quick presses, which may also start a
    // drag. Only the top centres the popup: below it, two quick clicks that
    // remove the last item end on the empty-state text.
    if (event->button() == Qt::LeftButton)
        startDrag(event, event->position().y() < m_stack->y());
}

void PopupWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), CornerRadius, CornerRadius);
    painter.fillPath(path, Theme::Window);
    painter.setPen(Theme::Border);
    painter.drawPath(path);
}
