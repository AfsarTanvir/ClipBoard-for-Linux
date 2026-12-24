#include "Theme.h"

namespace Theme {

namespace {

bool g_dark = true;

} // namespace

const Palette &dark()
{
    static const Palette palette{
        .window = QColor(0x20, 0x20, 0x20),
        .border = QColor(0x3a, 0x3a, 0x3a),
        .card = QColor(0x2b, 0x2b, 0x2b),
        .cardHover = QColor(0x33, 0x33, 0x33),
        .cardSelected = QColor(0x3a, 0x3a, 0x3a),
        .badge = QColor(0x40, 0x40, 0x40),
        .text = QColor(0xf3, 0xf3, 0xf3),
        .textDim = QColor(0xa8, 0xa8, 0xa8), // readable on a selected card too
        .accent = QColor(0x4c, 0xc2, 0xff),
        .onAccent = QColor(0x10, 0x10, 0x10),
        .danger = QColor(0xff, 0x6b, 0x6b),
        .checkerLight = QColor(0x3c, 0x3c, 0x3c),
        .checkerDark = QColor(0x30, 0x30, 0x30),
    };
    return palette;
}

// Windows 11 light: cards brighter than the window, a darker blue accent so
// it still reads on white, dim text dark enough for small print.
const Palette &light()
{
    static const Palette palette{
        .window = QColor(0xee, 0xee, 0xee),
        .border = QColor(0xd0, 0xd0, 0xd0),
        .card = QColor(0xfb, 0xfb, 0xfb),
        .cardHover = QColor(0xf3, 0xf3, 0xf3),
        .cardSelected = QColor(0xe4, 0xe4, 0xe4),
        .badge = QColor(0xe0, 0xe0, 0xe0),
        .text = QColor(0x1a, 0x1a, 0x1a),
        .textDim = QColor(0x5c, 0x5c, 0x5c),
        .accent = QColor(0x00, 0x5f, 0xb8),
        .onAccent = QColor(0xff, 0xff, 0xff),
        .danger = QColor(0xc4, 0x2b, 0x1c),
        .checkerLight = QColor(0xff, 0xff, 0xff),
        .checkerDark = QColor(0xe2, 0xe2, 0xe2),
    };
    return palette;
}

const Palette &colors()
{
    return g_dark ? dark() : light();
}

bool isDark()
{
    return g_dark;
}

void setDark(bool dark)
{
    g_dark = dark;
}

int clampOpacity(int percent)
{
    return qBound(MinOpacity, percent, MaxOpacity);
}

QFont font(const QFont &base, const QString &family, int pointSize)
{
    QFont result = base;
    if (!family.trimmed().isEmpty())
        result.setFamilies({family.trimmed()});
    if (pointSize > 0)
        result.setPointSize(qBound(MinFontSize, pointSize, MaxFontSize));
    return result;
}

std::optional<Mode> modeFromString(const QString &text)
{
    const QString word = text.trimmed().toLower();
    if (word == QLatin1String("dark"))
        return Mode::Dark;
    if (word == QLatin1String("light"))
        return Mode::Light;
    if (word == QLatin1String("system"))
        return Mode::System;
    return std::nullopt;
}

} // namespace Theme
