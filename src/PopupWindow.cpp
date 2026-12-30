#include "PopupWindow.h"

#include "HistoryModel.h"
#include "ItemDelegate.h"
#include "Theme.h"
#include "X11Activation.h"

#include <QButtonGroup>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QWindow>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <iterator>

namespace {

constexpr int PopupWidth = 400; // wider if a big system font needs it
constexpr int PopupHeight = 520;
constexpr int CornerRadius = 10;
// Second focus request if the window manager had not mapped the popup yet.
constexpr int FocusRetryMs = 150;
constexpr int FadeInMs = 140;
// A popup without the focus that hasn't moved for this long isn't being
// dragged any more.
constexpr int UnfocusedMoveMs = 500;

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

// The title is this much bigger than the rest (11 pt over the usual 9 pt).
constexpr qreal TitleFontScale = 1.2;

// A CSS font-size for font, scaled.
QString cssFontSize(const QFont &font, qreal scale)
{
    if (font.pointSizeF() > 0)
        return QStringLiteral("%1pt").arg(font.pointSizeF() * scale, 0, 'f', 1);
    return QStringLiteral("%1px").arg(qMax(1, qRound(font.pixelSize() * scale)));
}

// textFont is for the copied text; everything else keeps the system font, or
// a big size would leave little room for the items. Both go in the style
// sheet: widgets it styles don't take a font set on their parent or the app.
QString popupStyleSheet(const QFont &textFont)
{
    const QFont font = QGuiApplication::font();
    const auto familyOf = [](const QFont &source) {
        // Quotes, backslashes and braces would end the value early.
        static const QRegularExpression special(QStringLiteral(R"(["\\;{}])"));
        return source.family().remove(special);
    };
    return QStringLiteral(R"(
        * { font-family: "%11"; font-size: %12; }
        QLabel#title { color: %1; font-weight: 600; font-size: %10; }
        QLabel#hint, QLabel#empty { color: %2; }
        QPushButton#clearAll {
            color: %1; background: %3; border: none; border-radius: 4px; padding: 4px 10px;
        }
        QPushButton#clearAll:hover { background: %4; }
        QPushButton#settings {
            color: %2; background: transparent; border: none; border-radius: 4px; padding: 0 6px;
            font-size: %10;
        }
        QPushButton#settings:hover { color: %1; background: %3; }
        QPushButton#clearAll:disabled { color: %2; }
        QPushButton#update {
            color: %6; background: %7; border: none; border-radius: 4px; padding: 4px 8px; font-weight: 600;
        }
        QPushButton#update:disabled { color: %2; background: %3; }
        QPushButton#chip {
            color: %2; background: transparent; border: 1px solid %5; border-radius: 11px;
            min-height: 20px; padding: 0 12px;
        }
        QPushButton#chip:hover { color: %1; background: %3; }
        QPushButton#chip:checked { color: %6; background: %7; border-color: %7; }
        QListView {
            background: transparent; border: none; outline: none;
            font-family: "%8"; font-size: %9;
        }
        QScrollBar:vertical { background: transparent; width: 8px; margin: 2px; }
        QScrollBar::handle:vertical { background: %4; border-radius: 3px; min-height: 30px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }
    )")
        .arg(Theme::colors().text.name(), Theme::colors().textDim.name(), Theme::colors().card.name(),
             Theme::colors().cardSelected.name(), Theme::colors().border.name(), Theme::colors().onAccent.name(),
             Theme::colors().accent.name(), familyOf(textFont), cssFontSize(textFont, 1))
        .arg(cssFontSize(font, TitleFontScale), familyOf(font), cssFontSize(font, 1));
}

} // namespace

PopupWindow::PopupWindow(HistoryModel *model, QWidget *parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint)
    , m_model(model)
    , m_filterModel(new HistoryFilterModel(this))
{
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowTitle(QStringLiteral("Clipboard"));
    setFixedSize(PopupWidth, PopupHeight);
    setStyleSheet(popupStyleSheet(m_font));
    m_filterModel->setSourceModel(m_model);
    m_unfocusedMove = new QTimer(this);
    m_unfocusedMove->setSingleShot(true);
    m_unfocusedMove->setInterval(UnfocusedMoveMs);
    connect(m_unfocusedMove, &QTimer::timeout, this, [this] {
        if (!isActiveWindow())
            hide();
    });
    m_fadeIn = new QPropertyAnimation(this, "windowOpacity", this);
    m_fadeIn->setStartValue(0.0);
    m_fadeIn->setEndValue(1.0);
    m_fadeIn->setDuration(FadeInMs);
    m_fadeIn->setEasingCurve(QEasingCurve::OutCubic);

    auto *title = new QLabel(QStringLiteral("Clipboard"));
    title->setObjectName(QStringLiteral("title"));

    m_clearAllButton = new QPushButton(QStringLiteral("Clear all"));
    m_clearAllButton->setObjectName(QStringLiteral("clearAll"));
    m_clearAllButton->setFocusPolicy(Qt::NoFocus);
    connect(m_clearAllButton, &QPushButton::clicked, this, &PopupWindow::requestClear);

    // A gear sign: the font may lack the icon theme's symbolic gear.
    auto *settingsButton = new QPushButton(QString(QChar(0x2699)));
    settingsButton->setObjectName(QStringLiteral("settings"));
    settingsButton->setToolTip(QStringLiteral("Settings"));
    settingsButton->setAccessibleName(QStringLiteral("Settings"));
    settingsButton->setFocusPolicy(Qt::NoFocus);
    settingsButton->setCursor(Qt::PointingHandCursor);
    connect(settingsButton, &QPushButton::clicked, this, [this] {
        hide();
        emit settingsRequested();
    });

    auto *header = new QHBoxLayout;
    header->addWidget(title);
    header->addStretch();
    // Only there while a newer version is (see setUpdate).
    m_updateButton = new QPushButton(QString(QChar(0x2191)) + QStringLiteral(" Update"));
    m_updateButton->setObjectName(QStringLiteral("update"));
    m_updateButton->setFocusPolicy(Qt::NoFocus);
    m_updateButton->setCursor(Qt::PointingHandCursor);
    m_updateButton->hide();
    connect(m_updateButton, &QPushButton::clicked, this, &PopupWindow::requestUpdate);
    header->addWidget(m_updateButton);
    header->addWidget(settingsButton);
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
    hint->setWordWrap(true); // two lines with a big system font

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 12, 8, 10);
    layout->setSpacing(8);
    layout->addLayout(header);
    layout->addLayout(chips);
    layout->addWidget(m_stack, 1);
    layout->addWidget(hint);

    // Switching filters must not move or resize anything: the clear button
    // keeps its space while hidden (Pinned has none, and the header row is
    // as tall as the button), and is as wide as its longest label.
    QSizePolicy keepSpace = m_clearAllButton->sizePolicy();
    keepSpace.setRetainSizeWhenHidden(true);
    m_clearAllButton->setSizePolicy(keepSpace);
    fitClearButton();
    fitWidth();

    // A drag ends with a mouse move (see endDragIfReleased), so moves with no
    // button held must arrive from everything the popup can be dragged by.
    // The labels pass them on to their parents.
    for (QWidget *widget : {static_cast<QWidget *>(this), static_cast<QWidget *>(title),
                            static_cast<QWidget *>(hint), static_cast<QWidget *>(m_stack),
                            static_cast<QWidget *>(m_emptyLabel)})
        widget->setMouseTracking(true);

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

void PopupWindow::applyTheme()
{
    // The style sheet holds colour values, not references: build it again.
    setStyleSheet(popupStyleSheet(m_font));
    update();
    m_list->viewport()->update();
}

void PopupWindow::setOpacity(int percent)
{
    m_opacity = Theme::clampOpacity(percent);
    update();
}

void PopupWindow::setTextFont(const QFont &font)
{
    if (font == m_font)
        return;
    m_font = font;
    // Laying out a long history takes a while: not for every step of the
    // font size while nobody sees it (see showPopup).
    m_fontPending = !isVisible();
    if (!m_fontPending)
        useTextFont();
}

void PopupWindow::useTextFont()
{
    m_fontPending = false;
    setStyleSheet(popupStyleSheet(m_font));
    // Card heights depend on the font; the delegate caches wrapped text.
    m_delegate->clearCache();
    m_list->doItemsLayout();
    m_list->viewport()->update();
}

// Measured once the button is in the window and gets the style sheet's
// padding, and again when the system font changes.
void PopupWindow::fitClearButton()
{
    const QString current = m_clearAllButton->text();
    m_clearAllButton->ensurePolished();
    m_clearAllButton->setMinimumWidth(0);
    m_clearAllButton->setMaximumWidth(QWIDGETSIZE_MAX);
    int clearWidth = 0;
    for (const FilterChip &chip : FilterChips) {
        if (chip.clearLabel) {
            m_clearAllButton->setText(QString::fromUtf8(chip.clearLabel));
            clearWidth = qMax(clearWidth, m_clearAllButton->sizeHint().width());
        }
    }
    m_clearAllButton->setText(current);
    m_clearAllButton->setFixedWidth(clearWidth);
}

// A big system font makes the header and the chips wider than the popup:
// widen it to hold them. The height stays, the list just shows fewer cards.
void PopupWindow::fitWidth()
{
    // Buttons that are not polished yet, and sizes the layout remembers, are
    // still those of the previous font.
    for (const QPushButton *button : findChildren<QPushButton *>())
        button->ensurePolished();
    layout()->invalidate();
    layout()->activate();
    setFixedSize(qMax(PopupWidth, layout()->totalMinimumSize().width()), PopupHeight);
}

// Where the user dragged the popup last, while a screen still shows all of
// it; otherwise the centre of the primary screen. Under XWayland the cursor
// position is stale while the pointer is over Wayland windows, so it is not
// used.
void PopupWindow::moveToPlace()
{
    if (m_movedTo) {
        const QRect place(*m_movedTo, size());
        const QList<QScreen *> screens = QGuiApplication::screens();
        if (std::any_of(screens.begin(), screens.end(), [&place](const QScreen *screen) {
                return screen->availableGeometry().contains(place);
            })) {
            move(place.topLeft());
            return;
        }
    }
    if (const QScreen *screen = QGuiApplication::primaryScreen())
        move(screen->availableGeometry().center() - rect().center());
}

void PopupWindow::showPopup()
{
    if (m_fontPending)
        useTextFont();
    // Already open: leave it where it is, the user may have dragged it.
    if (!isVisible())
        moveToPlace();

    // Always open on All, so the numbers on the cards are the ones
    // Ctrl+Alt+1..9 paste.
    setFilter(Filter::All);

    // A short fade in; hiding stays instant, so the paste reaches the
    // target app without waiting.
    setWindowOpacity(0.0);
    show();
    raise();
    m_fadeIn->stop();
    m_fadeIn->start();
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
        case QEvent::MouseButtonPress: {
            // The empty area below the cards drags the popup, like the rest
            // of the background.
            const auto *mouse = static_cast<QMouseEvent *>(event);
            m_moving = false; // a new press: whatever was before is over
            if (mouse->button() == Qt::LeftButton
                && !m_list->indexAt(mouse->position().toPoint()).isValid() && startDrag())
                return true;
            break;
        }
        case QEvent::MouseButtonRelease:
            // The end of a drag is not a click on a card.
            if (endDragIfReleased(static_cast<QMouseEvent *>(event)))
                return true;
            return handleClick(static_cast<QMouseEvent *>(event));
        case QEvent::MouseMove: {
            endDragIfReleased(static_cast<QMouseEvent *>(event));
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
    case Qt::Key_U:
        requestUpdate();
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

void PopupWindow::setUpdate(const QString &version)
{
    m_updateVersion = version;
    showUpdateState();
}

void PopupWindow::setUpdating(bool updating)
{
    m_updating = updating;
    showUpdateState();
}

void PopupWindow::showUpdateState()
{
    m_updateButton->setVisible(!m_updateVersion.isEmpty());
    m_updateButton->setEnabled(!m_updating);
    const QString text = m_updating
        ? QStringLiteral("Updating to version %1…").arg(m_updateVersion)
        : QStringLiteral("Version %1 is available. Click to install it (U)").arg(m_updateVersion);
    m_updateButton->setToolTip(text);
    m_updateButton->setAccessibleDescription(text);
    fitWidth(); // a big system font may need more room for it
}

void PopupWindow::requestUpdate()
{
    if (m_updateVersion.isEmpty() || m_updating)
        return;
    hide(); // it stays on top, also of the password dialog
    emit updateRequested();
}

qint64 PopupWindow::idAt(int row) const
{
    const QModelIndex index = m_filterModel->index(row, 0);
    if (!index.isValid())
        return 0;
    const ClipItem *item = m_model->itemAt(m_filterModel->mapToSource(index).row());
    return item ? item->id : 0;
}

// A drag on any empty part (background, title, hint, below the cards) moves
// the popup. The window manager does the move (_NET_WM_MOVERESIZE through
// Qt), so it works for a frameless window under XWayland too.
bool PopupWindow::startDrag()
{
    if (!windowHandle() || !windowHandle()->startSystemMove())
        return false;
    m_moving = true;
    return true;
}

// The window manager keeps the pointer during the move and swallows the
// button release, so usually the first sign that the drag is over is a mouse
// move with no button held. (An Enter event is not one: Qt lets go of the
// pointer to start the move, so an Enter can come before the drag begins.)
bool PopupWindow::endDragIfReleased(const QMouseEvent *event)
{
    if (!m_moving || event->buttons() != Qt::NoButton)
        return false;
    m_moving = false;
    m_unfocusedMove->stop();
    // The move may have taken the focus. Without it the keys do nothing, and
    // a click elsewhere would not close the popup.
    if (!isActiveWindow()) {
        activateWindow();
        X11Activation::activate(this);
    }
    return true;
}

void PopupWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && startDrag()) {
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void PopupWindow::mouseMoveEvent(QMouseEvent *event)
{
    endDragIfReleased(event);
    QWidget::mouseMoveEvent(event);
}

void PopupWindow::mouseReleaseEvent(QMouseEvent *event)
{
    endDragIfReleased(event);
    QWidget::mouseReleaseEvent(event);
}

void PopupWindow::hideEvent(QHideEvent *event)
{
    if (m_dragged)
        m_movedTo = pos();
    m_moving = false;
    m_dragged = false;
    m_unfocusedMove->stop();
    QWidget::hideEvent(event);
}

bool PopupWindow::event(QEvent *event)
{
    // The system font changed; changeEvent() doesn't get this one.
    if (event->type() == QEvent::ApplicationFontChange) {
        applyTheme(); // the font is in the style sheet
        fitClearButton();
        fitWidth();
        m_delegate->clearCache();
        m_list->doItemsLayout();
        emit systemFontChanged();
    }
    return QWidget::event(event);
}

void PopupWindow::changeEvent(QEvent *event)
{
    // Like Windows: clicking anywhere else closes the popup. Some window
    // managers take the focus while they move it (GNOME doesn't); that must
    // not close it. But m_moving may also be left over from a click on the
    // title with no mouse move since, so it only counts while the popup moves.
    if (event->type() == QEvent::ActivationChange && !isActiveWindow()) {
        if (m_moving)
            m_unfocusedMove->start();
        else
            hide();
    }
    QWidget::changeEvent(event);
}

void PopupWindow::moveEvent(QMoveEvent *event)
{
    if (m_moving)
        m_dragged = true; // not at the press: a mere click doesn't move it
    if (m_unfocusedMove->isActive())
        m_unfocusedMove->start();
    QWidget::moveEvent(event);
}

void PopupWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), CornerRadius, CornerRadius);
    QColor background = Theme::colors().window;
    background.setAlphaF(m_opacity / 100.0);
    painter.fillPath(path, background);
    painter.setPen(Theme::colors().border);
    painter.drawPath(path);
}
