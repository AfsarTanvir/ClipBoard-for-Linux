#pragma once

#include <QColor>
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

// "dark", "light" or "system" (any case, surrounding spaces ignored);
// nothing for any other text.
std::optional<Mode> modeFromString(const QString &text);

} // namespace Theme
