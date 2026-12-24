#include "SettingsWindow.h"

#include "Theme.h"
#include "X11Activation.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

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

} // namespace

SettingsWindow::SettingsWindow(QWidget *parent)
    : QWidget(parent, Qt::Window)
{
    setWindowTitle(QStringLiteral("Clipboard Settings"));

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
    m_opacityLabel = new QLabel(percent(Theme::MaxOpacity));
    m_opacityLabel->setMinimumWidth(m_opacityLabel->fontMetrics().horizontalAdvance(percent(100)) + 4);
    auto *opacityRow = new QHBoxLayout;
    opacityRow->addWidget(m_opacity, 1);
    opacityRow->addWidget(m_opacityLabel);
    m_fontFamily = new QComboBox;
    m_fontFamily->addItem(QStringLiteral("System font"), QString());
    for (const QString &family : QFontDatabase::families())
        m_fontFamily->addItem(family, family);
    m_fontSize = new QSpinBox;
    m_fontSize->setRange(SystemFontSizeSlot, Theme::MaxFontSize);
    m_fontSize->setSpecialValueText(QStringLiteral("System size"));
    m_fontSize->setSuffix(QStringLiteral(" pt"));
    auto *appearance = new QFormLayout;
    appearance->addRow(QStringLiteral("Theme"), m_theme);
    appearance->addRow(QStringLiteral("Background opacity"), opacityRow);
    appearance->addRow(QStringLiteral("Font"), m_fontFamily);
    appearance->addRow(QStringLiteral("Font size"), m_fontSize);
    auto *appearanceBox = new QGroupBox(QStringLiteral("Appearance"));
    appearanceBox->setLayout(appearance);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::RestoreDefaults | QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::RestoreDefaults)->setText(QStringLiteral("Reset to default"));
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this,
            &SettingsWindow::resetRequested);
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::hide);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(historyBox);
    layout->addWidget(pastingBox);
    layout->addWidget(appearanceBox);
    layout->addStretch();
    layout->addWidget(buttons);

    connect(m_maxItems, &QSpinBox::valueChanged, this,
            [this](int value) { emit changed(QStringLiteral("history/maxItems"), value); });
    connect(m_maxImages, &QSpinBox::valueChanged, this,
            [this](int value) { emit changed(QStringLiteral("history/maxImages"), value); });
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
    m_maxItems->setValue(values.maxItems);
    m_maxImages->setValue(values.maxImages);
    m_autoPaste->setChecked(values.autoPaste);
    selectData(m_pasteKeys, values.pasteKeys);
    selectData(m_theme, values.theme);
    m_opacity->setValue(values.opacity);
    m_opacityLabel->setText(percent(m_opacity->value()));
    selectData(m_fontFamily, values.fontFamily);
    m_fontSize->setValue(values.fontSize > 0 ? values.fontSize : SystemFontSizeSlot);
}

void SettingsWindow::present()
{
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
