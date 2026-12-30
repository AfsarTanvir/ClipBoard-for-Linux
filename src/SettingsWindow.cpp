#include "SettingsWindow.h"

#include "HistoryModel.h"
#include "ItemDelegate.h"
#include "Theme.h"
#include "X11Activation.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QPolygonF>
#include <QProxyStyle>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>

namespace {

// The popup lays out every card, so more would make it slow to open.
constexpr int MaxItemsLimit = 1'000;
constexpr int MaxImagesLimit = 500;
constexpr int FocusRetryMs = 150;

// One below the smallest font size: the spin box shows "System size" there.
constexpr int SystemFontSizeSlot = Theme::MinFontSize - 1;

QString percent(int value)
{
    return QStringLiteral("%1%").arg(value);
}

// Selects the item whose data is value; the first one if there is none.
void selectData(QComboBox *box, const QString &value)
{
    const int index = box->findData(value, Qt::UserRole, Qt::MatchFixedString);
    box->setCurrentIndex(qMax(0, index));
}

constexpr int WipeMs = 450;
constexpr int MaxVisibleFonts = 14;
constexpr int MinWindowWidth = 400; // the popup's, so the example wraps text like it
constexpr int TitleBarHeight = 48; // left free on small screens
constexpr int ExampleRadius = 6;
constexpr qreal TallLineHeight = 1.5; // of the font size

// Fonts worth offering for clipboard text: Latin ones, without Noto's one
// font per script (Noto Sans Adlam, Noto Sans Batak...), emoji and symbols.
// A font from several foundries is only listed as "Nimbus Sans [URW]",
// "Nimbus Sans [UKWN]"...; it is offered once, by its plain name.
QStringList readableFamilies()
{
    static const QRegularExpression notoScript(
        QStringLiteral(R"(^Noto (Sans|Serif|Kufi|Naskh|Nastaliq|Looped|Rashi|Music|Color|Znamenny)\b(?! ?(Mono|Display)?$))"));
    static const QRegularExpression foundry(QStringLiteral(R"( \[[^\]]*\]$)"));
    static const QRegularExpression symbols(
        QStringLiteral(R"(Emoji|Symbol|Dingbat|Wingding|Webding|Math|Icons?\b)"),
        QRegularExpression::CaseInsensitiveOption);
    QStringList result;
    for (QString family : QFontDatabase::families(QFontDatabase::Latin)) {
        if (QFontDatabase::isPrivateFamily(family))
            continue;
        family.remove(foundry);
        if (notoScript.match(family).hasMatch() || symbols.match(family).hasMatch())
            continue;
        result << family;
    }
    result.removeDuplicates();
    return result;
}

QPalette paletteFor(const Theme::Palette &c)
{
    QPalette p;
    for (const QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive}) {
        p.setColor(group, QPalette::Window, c.window);
        p.setColor(group, QPalette::WindowText, c.text);
        p.setColor(group, QPalette::Base, c.card);
        p.setColor(group, QPalette::AlternateBase, c.cardHover);
        p.setColor(group, QPalette::Text, c.text);
        p.setColor(group, QPalette::Button, c.card);
        p.setColor(group, QPalette::ButtonText, c.text);
        p.setColor(group, QPalette::Highlight, c.accent);
        p.setColor(group, QPalette::HighlightedText, c.onAccent);
        p.setColor(group, QPalette::ToolTipBase, c.card);
        p.setColor(group, QPalette::ToolTipText, c.text);
        p.setColor(group, QPalette::PlaceholderText, c.textDim);
        p.setColor(group, QPalette::Light, c.cardSelected);
        p.setColor(group, QPalette::Midlight, c.cardHover);
        p.setColor(group, QPalette::Mid, c.border);
        p.setColor(group, QPalette::Dark, c.border);
        p.setColor(group, QPalette::Shadow, c.border);
    }
    p.setColor(QPalette::Disabled, QPalette::Window, c.window);
    p.setColor(QPalette::Disabled, QPalette::Base, c.window);
    p.setColor(QPalette::Disabled, QPalette::Button, c.window);
    for (const QPalette::ColorRole role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, c.textDim);
    return p;
}

// Fusion, with sliders that follow a click and drop-downs as plain lists.
// Fusion shows them as menus, which take their colours from the desktop's menu
// palette (dark lists in a light window) and cover the screen when they are
// long.
class WindowStyle : public QProxyStyle
{
public:
    WindowStyle()
        : QProxyStyle(QStringLiteral("Fusion"))
    {
    }

    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *returnData) const override
    {
        if (hint == SH_ComboBox_Popup)
            return 0;
        // A click on a slider goes where it was clicked, and can be dragged on
        // from there. Otherwise it moves a page, which here is the whole range.
        if (hint == SH_Slider_AbsoluteSetButtons)
            return Qt::LeftButton;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

} // namespace

// Covers the window with a picture of the old theme and shrinks it away
// along a diagonal from the top-left corner, so the new theme sweeps in.
class ThemeWipe : public QWidget
{
public:
    explicit ThemeWipe(QWidget *parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
        m_animation.setStartValue(0.0);
        m_animation.setEndValue(1.0);
        m_animation.setDuration(WipeMs);
        m_animation.setEasingCurve(QEasingCurve::InOutCubic);
        connect(&m_animation, &QVariantAnimation::valueChanged, this, [this] { update(); });
        connect(&m_animation, &QVariantAnimation::finished, this, [this] {
            hide();
            m_old = QPixmap();
        });
    }

    void start(const QPixmap &old)
    {
        m_old = old;
        setGeometry(parentWidget()->rect());
        raise();
        show();
        m_animation.stop();
        m_animation.start();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        // Points with x + y below the front already show the new theme.
        const qreal front = m_animation.currentValue().toReal() * (width() + height());
        QPolygonF oldPart;
        oldPart << QPointF(front, 0) << QPointF(width(), 0) << QPointF(width(), height())
                << QPointF(0, height()) << QPointF(0, front);
        oldPart = oldPart.intersected(QPolygonF(QRectF(rect())));
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath clip;
        clip.addPolygon(oldPart);
        painter.setClipPath(clip);
        // Replace, not blend: the window may be translucent.
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.drawPixmap(0, 0, m_old);
    }

private:
    QPixmap m_old;
    QVariantAnimation m_animation;
};

// One clipboard card in the chosen font, painted by the popup's own delegate.
// Its height never changes: the biggest size fits, smaller text is centred.
class CardExample : public QWidget
{
public:
    explicit CardExample(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("example"));
        setAccessibleName(QStringLiteral("Example"));
        auto *item = new QStandardItem;
        item->setData(QStringLiteral("Copied text"), HistoryModel::TextRole);
        // In the future, so the card always says "Just now".
        item->setData(QDateTime(QDate(9999, 1, 1), QTime(0, 0)).toMSecsSinceEpoch(),
                      HistoryModel::CreatedAtRole);
        m_items.appendRow(item);
        fitHeight();
    }

    void fitHeight()
    {
        // The biggest size, or the system's if that is even bigger, with room
        // for fonts that have taller lines than the system font.
        QFont biggest = Theme::font(QApplication::font(), QString(), Theme::MaxFontSize);
        if (QFontInfo(QApplication::font()).pixelSize() > QFontInfo(biggest).pixelSize())
            biggest = QApplication::font();
        const int tallLine = qRound(TallLineHeight * QFontInfo(biggest).pixelSize());
        setFixedHeight(cardHeight(biggest, MinWindowWidth)
                       + qMax(0, tallLine - QFontMetrics(biggest).lineSpacing()));
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath frame;
        frame.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), ExampleRadius, ExampleRadius);
        painter.fillPath(frame, Theme::colors().card);
        // The delegate's card has the same colour, so its edges don't show.
        QStyleOptionViewItem option;
        option.font = font();
        const int height = cardHeight(option.font, width());
        option.rect = QRect(0, qMax(0, (this->height() - height) / 2), width(), height);
        painter.setClipPath(frame);
        m_delegate.paint(&painter, option, m_items.index(0, 0));
        painter.setClipping(false);
        painter.setPen(Theme::colors().border);
        painter.drawPath(frame);
    }

private:
    int cardHeight(const QFont &font, int width) const
    {
        QStyleOptionViewItem option;
        option.font = font;
        option.rect = QRect(0, 0, width, 0);
        return m_delegate.sizeHint(option, m_items.index(0, 0)).height();
    }

    QStandardItemModel m_items;
    ItemDelegate m_delegate;
};

// Takes a number above the maximum as the maximum. QSpinBox refuses the digit
// that makes it too big: typing 2000 would leave 200, and that deletes items.
class LimitBox : public QSpinBox
{
protected:
    QValidator::State validate(QString &text, int &position) const override
    {
        const QValidator::State state = QSpinBox::validate(text, position);
        return state == QValidator::Invalid && isAbove(text) ? QValidator::Intermediate : state;
    }

    void fixup(QString &text) const override
    {
        if (isAbove(text))
            text = textFromValue(maximum());
        else
            QSpinBox::fixup(text);
    }

private:
    bool isAbove(const QString &text) const
    {
        bool ok = false;
        // QSpinBox reads 20,0 (on the way to 20,000) as 200.
        QString digits = text.trimmed();
        digits.remove(locale().groupSeparator());
        const qlonglong number = locale().toLongLong(digits, &ok);
        return ok && number > maximum();
    }
};

SettingsWindow::SettingsWindow(QWidget *parent)
    : QWidget(parent, Qt::Window)
{
    setWindowTitle(QStringLiteral("Clipboard Settings"));
    setAttribute(Qt::WA_TranslucentBackground); // see paintEvent

    // History. The spin boxes report a value only when it is finished (Enter,
    // leaving the box, the arrows): typing 50 must not first prune to 5.
    m_maxItems = new LimitBox;
    m_maxItems->setRange(1, MaxItemsLimit);
    m_maxItems->setKeyboardTracking(false);
    m_maxImages = new LimitBox;
    m_maxImages->setRange(0, MaxImagesLimit);
    m_maxImages->setSpecialValueText(QStringLiteral("Don't save images"));
    m_maxImages->setKeyboardTracking(false);
    auto *history = new QFormLayout;
    history->addRow(QStringLiteral("Items to keep"), m_maxItems);
    history->addRow(QStringLiteral("Images to keep"), m_maxImages);
    auto *historyNote = new QLabel(QStringLiteral(
        "Pinned items are always kept. Lowering a number deletes the oldest unpinned items."));
    historyNote->setWordWrap(true);
    history->addRow(historyNote);
    auto *historyBox = new QGroupBox(QStringLiteral("History"));
    historyBox->setLayout(history);

    // Pasting.
    m_autoPaste = new QCheckBox(QStringLiteral("Paste the item after choosing it"));
    m_pasteKeys = new QComboBox;
    m_pasteKeys->addItem(QStringLiteral("Ctrl+V"), QStringLiteral("ctrl+v"));
    m_pasteKeys->addItem(QStringLiteral("Ctrl+Shift+V (terminals)"), QStringLiteral("ctrl+shift+v"));
    m_pasteKeys->addItem(QStringLiteral("Shift+Insert"), QStringLiteral("shift+insert"));
    auto *pasting = new QFormLayout;
    pasting->addRow(m_autoPaste);
    pasting->addRow(QStringLiteral("Paste keys"), m_pasteKeys);
    auto *pastingBox = new QGroupBox(QStringLiteral("Pasting"));
    pastingBox->setLayout(pasting);

    // Appearance.
    m_theme = new QComboBox;
    m_theme->addItem(QStringLiteral("Dark"), QStringLiteral("dark"));
    m_theme->addItem(QStringLiteral("Light"), QStringLiteral("light"));
    m_theme->addItem(QStringLiteral("Follow the system"), QStringLiteral("system"));
    m_opacity = new QSlider(Qt::Horizontal);
    m_opacity->setRange(Theme::MinOpacity, Theme::MaxOpacity);
    m_opacity->setPageStep(2); // Page Up / Page Down
    m_opacityLabel = new QLabel(percent(Theme::MaxOpacity));
    auto *opacityRow = new QHBoxLayout;
    opacityRow->addWidget(m_opacity, 1);
    opacityRow->addWidget(m_opacityLabel);
    m_fontFamily = new QComboBox;
    m_fontFamily->addItem(QStringLiteral("System font"), QString());
    m_fontFamily->insertSeparator(1);
    for (const QString &family : readableFamilies())
        m_fontFamily->addItem(family, family);
    m_fontFamily->setMaxVisibleItems(MaxVisibleFonts);
    m_fontSize = new QSpinBox;
    m_fontSize->setRange(SystemFontSizeSlot, Theme::MaxFontSize);
    m_fontSize->setSpecialValueText(QStringLiteral("System size"));
    m_fontSize->setSuffix(QStringLiteral(" pt"));
    auto *appearance = new QFormLayout;
    appearance->addRow(QStringLiteral("Theme"), m_theme);
    appearance->addRow(QStringLiteral("Background opacity"), opacityRow);
    appearance->addRow(QStringLiteral("Font"), m_fontFamily);
    appearance->addRow(QStringLiteral("Font size"), m_fontSize);
    m_example = new CardExample;
    appearance->addRow(m_example);
    auto *appearanceBox = new QGroupBox(QStringLiteral("Appearance"));
    appearanceBox->setLayout(appearance);

    // Updates.
    m_checkUpdates = new QCheckBox(QStringLiteral("Check for new versions once a day"));
    auto *updates = new QVBoxLayout;
    updates->addWidget(m_checkUpdates);
    auto *updatesBox = new QGroupBox(QStringLiteral("Updates"));
    updatesBox->setLayout(updates);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close);
    m_reset = buttons->button(QDialogButtonBox::RestoreDefaults);
    m_reset->setText(QStringLiteral("Reset to default"));
    connect(m_reset, &QPushButton::clicked, this,
            &SettingsWindow::resetRequested);
    m_close = buttons->button(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::hide);

    // Scrolls on a screen too small for it (see fitToScreen); the buttons
    // always show.
    auto *content = new QWidget;
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->addWidget(historyBox);
    contentLayout->addWidget(pastingBox);
    contentLayout->addWidget(appearanceBox);
    contentLayout->addWidget(updatesBox);
    contentLayout->addStretch();
    m_scroll = new QScrollArea;
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setFocusPolicy(Qt::NoFocus);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setWidgetResizable(true);
    m_scroll->setWidget(content);
    // The window paints the background, which may be translucent.
    m_scroll->viewport()->setAutoFillBackground(false);
    content->setAutoFillBackground(false);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_scroll, 1);
    layout->addWidget(buttons);

    // Lowering a limit deletes history, so it is saved only once the edit is
    // done (Enter or leaving the box), not on every arrow press. On "Reset to
    // default" it waits: a reset replaces it, moving on without one saves it.
    // It also waits while another window is used (see eventFilter): the number
    // may be half typed.
    for (QSpinBox *box : {m_maxItems, m_maxImages}) {
        connect(box, &QSpinBox::editingFinished, this, [this] {
            if (focusWidget() != m_reset && !m_windowLeft)
                reportLimits();
        });
    }
    m_savedMaxItems = m_maxItems->value();
    m_savedMaxImages = m_maxImages->value();
    m_reset->installEventFilter(this);
    for (QWidget *control : std::initializer_list<QWidget *>{m_maxItems, m_maxImages, m_autoPaste, m_pasteKeys,
                                                             m_theme, m_opacity, m_fontFamily, m_fontSize,
                                                             m_checkUpdates}) {
        control->setFocusPolicy(Qt::StrongFocus); // not by the wheel
        control->installEventFilter(this);
    }

    // One style for the whole window: the desktop's style ignores parts of the
    // palette (the system's highlight in lists), so the theme wouldn't hold.
    // Combo box pop-ups are created on first use; view() makes them now so
    // they get the style too.
    for (QComboBox *box : findChildren<QComboBox *>())
        box->view();
    m_style = new WindowStyle;
    m_style->setParent(this);
    setStyle(m_style);
    for (QWidget *child : findChildren<QWidget *>())
        child->setStyle(m_style);

    fitToFont();
    m_wipe = new ThemeWipe(this);
    applyTheme();
    connect(m_autoPaste, &QCheckBox::toggled, this, [this](bool on) {
        emit changed(QStringLiteral("paste/auto"), on ? QStringLiteral("true") : QStringLiteral("false"));
    });
    connect(m_checkUpdates, &QCheckBox::toggled, this, [this](bool on) {
        emit changed(QStringLiteral("update/check"), on ? QStringLiteral("true") : QStringLiteral("false"));
    });
    connect(m_pasteKeys, &QComboBox::currentIndexChanged, this, [this] {
        emit changed(QStringLiteral("paste/keys"), m_pasteKeys->currentData());
    });
    connect(m_theme, &QComboBox::currentIndexChanged, this, [this] {
        emit changed(QStringLiteral("appearance/theme"), m_theme->currentData());
    });
    connect(m_opacity, &QSlider::valueChanged, this, [this](int value) {
        m_opacityLabel->setText(percent(value));
        emit changed(QStringLiteral("appearance/opacity"), value);
    });
    connect(m_fontFamily, &QComboBox::currentIndexChanged, this, [this] {
        emit changed(QStringLiteral("appearance/fontFamily"), m_fontFamily->currentData());
    });
    connect(m_fontSize, &QSpinBox::valueChanged, this, [this](int value) {
        emit changed(QStringLiteral("appearance/fontSize"), value == SystemFontSizeSlot ? 0 : value);
    });
}

void SettingsWindow::setValues(const AppSettings &values)
{
    const QSignalBlocker blockers[] = {
        QSignalBlocker(m_maxItems),   QSignalBlocker(m_maxImages), QSignalBlocker(m_autoPaste),
        QSignalBlocker(m_pasteKeys),  QSignalBlocker(m_theme),     QSignalBlocker(m_opacity),
        QSignalBlocker(m_fontFamily), QSignalBlocker(m_fontSize),  QSignalBlocker(m_checkUpdates),
    };
    // The settings file may hold more than the window offers. Showing less
    // than the real limit would make the next small edit delete history.
    m_maxItems->setMaximum(qMax(MaxItemsLimit, values.maxItems));
    m_maxItems->setValue(values.maxItems);
    m_maxImages->setMaximum(qMax(MaxImagesLimit, values.maxImages));
    m_maxImages->setValue(values.maxImages);
    m_savedMaxItems = m_maxItems->value();
    m_savedMaxImages = m_maxImages->value();
    m_autoPaste->setChecked(values.autoPaste);
    selectData(m_pasteKeys, values.pasteKeys);
    m_checkUpdates->setChecked(values.checkUpdates);
    selectData(m_theme, values.theme);
    m_opacity->setValue(values.opacity);
    m_opacityLabel->setText(percent(m_opacity->value()));
    // The file may name an installed font that isn't offered: list it too,
    // so the box shows the font in use and "System font" is a real change.
    if (!values.fontFamily.isEmpty()
        && m_fontFamily->findData(values.fontFamily, Qt::UserRole, Qt::MatchFixedString) < 0)
        m_fontFamily->addItem(values.fontFamily, values.fontFamily);
    selectData(m_fontFamily, values.fontFamily);
    m_fontSize->setValue(values.fontSize > 0 ? values.fontSize : SystemFontSizeSlot);
}

void SettingsWindow::applyTheme()
{
    const QPalette next = paletteFor(Theme::colors());
    if (palette() == next)
        return;
    // Sweep only when the change can be seen; a hidden window just switches.
    const bool animate = isVisible() && !size().isEmpty();
    QPixmap old;
    if (animate) {
        // The background and the example paint with Theme::colors(), which
        // are the new ones already.
        const bool dark = Theme::isDark();
        Theme::setDark(!dark);
        old = grab();
        Theme::setDark(dark);
    }
    setPalette(next);
    if (animate)
        m_wipe->start(old);
}

void SettingsWindow::setTextFont(const QFont &font)
{
    m_example->setFont(font);
}

void SettingsWindow::setOpacity(int percent)
{
    m_opacityPercent = Theme::clampOpacity(percent);
    update();
}

void SettingsWindow::fitToFont()
{
    // As wide as its longest text, so the slider doesn't move with it.
    m_opacityLabel->setMinimumWidth(
        m_opacityLabel->fontMetrics().horizontalAdvance(percent(Theme::MaxOpacity)) + 4);
    m_example->fitHeight();
}

// Shows everything if the screen has the room. Qt opens windows at most two
// thirds of the screen high, and the layout's own minimum leaves out wrapped
// lines, so it is set here.
void SettingsWindow::fitToScreen()
{
    QWidget *content = m_scroll->widget();
    const QMargins margins = layout()->contentsMargins();
    const int sides = margins.left() + margins.right();
    const int buttons = m_close->parentWidget()->sizeHint().height();
    const int around = margins.top() + layout()->spacing() + buttons + margins.bottom();
    const int available = screen()->availableGeometry().height() - TitleBarHeight;

    // Layouts pass a changed size on later; it is needed now.
    for (QGroupBox *box : content->findChildren<QGroupBox *>()) {
        box->layout()->activate();
        box->updateGeometry();
    }
    content->layout()->activate();

    int width = qMax(MinWindowWidth, content->minimumSizeHint().width() + sides);
    width = qMax(width, m_close->parentWidget()->minimumSizeHint().width() + sides);
    int height = content->layout()->totalHeightForWidth(width - sides) + around;
    const bool scrolls = height > available;
    // Not "as needed" otherwise: it would show for a moment while opening.
    m_scroll->setVerticalScrollBarPolicy(scrolls ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    if (scrolls) {
        height = available;
        width += m_scroll->verticalScrollBar()->sizeHint().width();
    }
    setMinimumSize(width, height);
    // It may have been bigger, on a bigger screen.
    if (this->height() > available)
        resize(this->width(), available);
}

bool SettingsWindow::event(QEvent *event)
{
    // The system font changed. Later, once the controls have it too.
    if (event->type() == QEvent::ApplicationFontChange) {
        QTimer::singleShot(0, this, [this] {
            fitToFont();
            fitToScreen();
            resize(minimumSize());
            // It grew downwards: keep the buttons on the screen.
            const int below = geometry().bottom() - screen()->availableGeometry().bottom();
            if (isVisible() && below > 0)
                move(x(), y() - below);
        });
    }
    return QWidget::event(event);
}

void SettingsWindow::reportLimits()
{
    const auto report = [this](const QSpinBox *box, int *saved, const QString &key) {
        if (box->value() == *saved)
            return;
        *saved = box->value();
        emit changed(key, *saved);
    };
    report(m_maxItems, &m_savedMaxItems, QStringLiteral("history/maxItems"));
    report(m_maxImages, &m_savedMaxImages, QStringLiteral("history/maxImages"));
}

// Closing the window finishes an edit. Minimising it (spontaneous) doesn't.
void SettingsWindow::hideEvent(QHideEvent *event)
{
    if (!event->spontaneous() && !m_question) {
        m_maxItems->interpretText();
        m_maxImages->interpretText();
        reportLimits();
    }
    QWidget::hideEvent(event);
}

void SettingsWindow::paintEvent(QPaintEvent *)
{
    QColor background = Theme::colors().window;
    background.setAlphaF(m_opacityPercent / 100.0);
    QPainter painter(this);
    painter.fillRect(rect(), background);
}

bool SettingsWindow::eventFilter(QObject *watched, QEvent *event)
{
    // Before the control sees it: a spin box finishes its edit then, also
    // when only the window loses the focus.
    if (event->type() == QEvent::FocusOut) {
        const Qt::FocusReason reason = static_cast<QFocusEvent *>(event)->reason();
        m_windowLeft = reason == Qt::ActiveWindowFocusReason || reason == Qt::PopupFocusReason;
    } else if (event->type() == QEvent::FocusIn) {
        m_windowLeft = false;
    }
    // "Reset to default" is left without a reset. The question takes the
    // focus too, but its answer isn't known yet.
    if (watched == m_reset && event->type() == QEvent::FocusOut && !m_windowLeft && !m_question)
        reportLimits();
    if (watched != m_reset) {
        // The wheel scrolls the form and never changes a value it passes over.
        // Above all not a history limit, even in the box being edited: closing
        // the window saves what the boxes show, and that deletes history.
        if (event->type() == QEvent::Wheel) {
            event->ignore();
            return true;
        }
        // The scroll area only does this for Tab pressed inside it, not on
        // the buttons below. Not for a click, which would miss a form that
        // moves, nor when the window gets the focus back.
        if (event->type() == QEvent::FocusIn) {
            const Qt::FocusReason reason = static_cast<QFocusEvent *>(event)->reason();
            if (reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason
                || reason == Qt::ShortcutFocusReason || reason == Qt::OtherFocusReason)
                m_scroll->ensureWidgetVisible(static_cast<QWidget *>(watched));
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SettingsWindow::askReset()
{
    const AppSettings defaults;
    ask(QStringLiteral("Reset to default"), QStringLiteral("Reset all settings?"),
        QStringLiteral("This also sets the history limits back to %1 items and %2 images. Older "
                       "unpinned items above them are deleted and can't be brought back.")
            .arg(defaults.maxItems)
            .arg(defaults.maxImages),
        QStringLiteral("Reset"), &SettingsWindow::resetConfirmed, &SettingsWindow::resetDeclined);
}

void SettingsWindow::askDelete()
{
    ask(QStringLiteral("History limit"), QStringLiteral("Delete older items?"),
        QStringLiteral("The history holds more than the new limit allows. Older unpinned items "
                       "above it are deleted and can't be brought back."),
        QStringLiteral("Delete"), &SettingsWindow::deleteConfirmed, &SettingsWindow::deleteDeclined);
}

void SettingsWindow::ask(const QString &title, const QString &text, const QString &details,
                         const QString &action, void (SettingsWindow::*confirmed)(),
                         void (SettingsWindow::*declined)())
{
    if (m_question)
        return;
    auto *question = new QMessageBox(QMessageBox::Warning, title, text, QMessageBox::Cancel, this);
    question->setInformativeText(details);
    QPushButton *accept = question->addButton(action, QMessageBox::DestructiveRole);
    question->setDefaultButton(QMessageBox::Cancel);
    m_question = question;
    connect(question, &QMessageBox::finished, this, [this, question, accept, confirmed, declined] {
        m_question = nullptr;
        emit (this->*(question->clickedButton() == accept ? confirmed : declined))();
    });
    // A window of its own, so it doesn't inherit these.
    question->setPalette(palette());
    question->setStyle(m_style);
    for (QWidget *child : question->findChildren<QWidget *>())
        child->setStyle(m_style);
    question->setAttribute(Qt::WA_DeleteOnClose);
    question->open(); // not exec(): the daemon must keep working meanwhile
}

void SettingsWindow::present()
{
    // Not on the first box, a history limit: a stray key must not change it.
    if (!isVisible())
        m_close->setFocus();
    fitToScreen();
    show();
    raise();
    activateWindow();
    // GNOME may ignore the first request right after the window maps.
    X11Activation::activate(this);
    QTimer::singleShot(FocusRetryMs, this, [this] {
        if (isVisible() && !isActiveWindow())
            X11Activation::activate(this);
    });
}
