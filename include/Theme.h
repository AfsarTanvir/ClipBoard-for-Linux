#pragma once

#include <QColor>
#include <QFont>
#include <QString>

#include <optional>

// Colour palettes for the popup: dark (modelled on the Windows 11 clipboard
// popup) and light. Painting code asks Theme::colors() every time it paints,
// so switching the palette while the app runs only needs a repaint (and the
// popup's style sheet rebuilt, see PopupWindow::applyTheme).
namespace Theme {

struct Palette
{
    QColor window;
    QColor border;
    QColor card;
    QColor cardHover;
    QColor cardSelected;
    QColor badge;
    QColor text;
    QColor textDim;
    QColor accent;
    QColor onAccent; // text on an accent background
    QColor danger;
    // Checkerboard shown through transparent parts of images.
    QColor checkerLight;
    QColor checkerDark;
};

// What the user picked (setting appearance/theme).
enum class Mode { Dark, Light, System };

const Palette &dark();
const Palette &light();

// The palette in use; dark until setDark(false).
const Palette &colors();
bool isDark();
void setDark(bool dark);

// Opacity of the popup's background in percent (setting
// appearance/opacity). GNOME doesn't blur behind X11 windows, so text drawn
// on the background (hint line, chips, empty-state text) sits on whatever is
// behind: at 90% it still has a contrast of 4.5 over black or white in both
// palettes (test_theme checks this). The cards stay opaque.
constexpr int MinOpacity = 90;
constexpr int MaxOpacity = 100;
int clampOpacity(int percent);

// Text size in points (setting appearance/fontSize). The popup keeps its
// height, so a bigger font means fewer cards fit; it only gets wider when its
// buttons need the room.
constexpr int MinFontSize = 8;
constexpr int MaxFontSize = 20;

// The popup's font: base (the system font) with family, unless it is empty,
// and pointSize, unless it is 0 or less (out of range is moved into it).
QFont font(const QFont &base, const QString &family, int pointSize);

// "dark", "light" or "system" (any case, surrounding spaces ignored);
// nothing for any other text.
std::optional<Mode> modeFromString(const QString &text);

} // namespace Theme
