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
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>

namespace {

constexpr int MaxItemsLimit = 10'000;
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

SettingsWindow::SettingsWindow(QWidget *parent)
    : QWidget(parent, Qt::Window)
{
    setWindowTitle(QStringLiteral("Clipboard Settings"));
    setAttribute(Qt::WA_TranslucentBackground); // see paintEvent

    // History. The spin boxes report a value only when it is finished (Enter,
    // leaving the box, the arrows): typing 50 must not first prune to 5.
    m_maxItems = new QSpinBox;
    m_maxItems->setRange(1, MaxItemsLimit);
    m_maxItems->setKeyboardTracking(false);
    m_maxImages = new QSpinBox;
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

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close);
    m_reset = buttons->button(QDialogButtonBox::RestoreDefaults);
    m_reset->setText(QStringLiteral("Reset to default"));
    connect(m_reset, &QPushButton::clicked, this,
            &SettingsWindow::resetRequested);
    m_close = buttons->button(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::hide);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(historyBox);
    layout->addWidget(pastingBox);
    layout->addWidget(appearanceBox);
    layout->addStretch();
    layout->addWidget(buttons);

    // Lowering a limit deletes history, so it is saved only once the edit is
    // done (Enter or leaving the box), not on every arrow press. On "Reset to
    // default" it waits: a reset replaces it, moving on without one saves it
    // (see eventFilter).
    for (QSpinBox *box : {m_maxItems, m_maxImages}) {
        connect(box, &QSpinBox::editingFinished, this, [this] {
            if (focusWidget() != m_reset)
                reportLimits();
        });
        box->setFocusPolicy(Qt::StrongFocus); // not by the wheel
        box->installEventFilter(this);
    }
    m_reset->installEventFilter(this);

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

    // As wide as its longest text, so the slider doesn't move with it.
    m_opacityLabel->setMinimumWidth(
        m_opacityLabel->fontMetrics().horizontalAdvance(percent(Theme::MaxOpacity)) + 4);
    m_wipe = new ThemeWipe(this);
    applyTheme();
    connect(m_autoPaste, &QCheckBox::toggled, this, [this](bool on) {
        emit changed(QStringLiteral("paste/auto"), on ? QStringLiteral("true") : QStringLiteral("false"));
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
        QSignalBlocker(m_fontFamily), QSignalBlocker(m_fontSize),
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

void SettingsWindow::paintEvent(QPaintEvent *)
{
    QColor background = Theme::colors().window;
    background.setAlphaF(m_opacityPercent / 100.0);
    QPainter painter(this);
    painter.fillRect(rect(), background);
}

bool SettingsWindow::eventFilter(QObject *watched, QEvent *event)
{
    // "Reset to default" is left without a reset. The question takes the
    // focus too, but its answer isn't known yet.
    if (watched == m_reset && event->type() == QEvent::FocusOut && !m_question)
        reportLimits();
    // The wheel never changes a history limit, even in the box being edited:
    // closing the window saves what the boxes show, and that deletes history.
    if (watched != m_reset && event->type() == QEvent::Wheel) {
        event->ignore();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void SettingsWindow::askReset()
{
    const AppSettings defaults;
    if (m_question)
        return;
    auto *question = new QMessageBox(
        QMessageBox::Warning, QStringLiteral("Reset to default"),
        QStringLiteral("Reset all settings?"), QMessageBox::Cancel, this);
    question->setInformativeText(
        QStringLiteral("This also sets the history limits back to %1 items and %2 images. Older "
                       "unpinned items above them are deleted and can't be brought back.")
            .arg(defaults.maxItems)
            .arg(defaults.maxImages));
    QPushButton *reset = question->addButton(QStringLiteral("Reset"), QMessageBox::DestructiveRole);
    question->setDefaultButton(QMessageBox::Cancel);
    m_question = question;
    connect(question, &QMessageBox::finished, this, [this, question, reset] {
        m_question = nullptr;
        if (question->clickedButton() == reset)
            emit resetConfirmed();
        else
            emit resetDeclined();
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
    // Qt opens windows at most two thirds of the screen high, and the layout's
    // own minimum leaves out wrapped lines: the example would be cut off.
    const int width = qMax(MinWindowWidth, minimumSizeHint().width());
    setMinimumSize(width, layout()->totalHeightForWidth(width));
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
