#include "SystemColorScheme.h"
#include "Theme.h"

#include <QTest>

#include <cmath>

// Readable text needs this much contrast against its background (WCAG AA
// asks 4.5 for normal text; the dim info line is small, so 4.5 too).
constexpr double MinTextContrast = 4.5;

namespace {

double luminance(const QColor &color)
{
    const auto channel = [](double c) {
        return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF())
        + 0.0722 * channel(color.blueF());
}

double contrast(const QColor &a, const QColor &b)
{
    const double la = luminance(a);
    const double lb = luminance(b);
    return (qMax(la, lb) + 0.05) / (qMin(la, lb) + 0.05);
}

} // namespace

class TestTheme : public QObject
{
    Q_OBJECT

private slots:
    void parsesModes()
    {
        QCOMPARE(Theme::modeFromString(QStringLiteral("dark")), Theme::Mode::Dark);
        QCOMPARE(Theme::modeFromString(QStringLiteral(" Light ")), Theme::Mode::Light);
        QCOMPARE(Theme::modeFromString(QStringLiteral("SYSTEM")), Theme::Mode::System);
        QVERIFY(!Theme::modeFromString(QStringLiteral("blue")));
        QVERIFY(!Theme::modeFromString(QString()));
    }

    void switchesPalette()
    {
        QVERIFY(Theme::isDark());
        QCOMPARE(Theme::colors().window, Theme::dark().window);
        Theme::setDark(false);
        QCOMPARE(Theme::colors().window, Theme::light().window);
        Theme::setDark(true);
        QCOMPARE(Theme::colors().window, Theme::dark().window);
    }

    void textIsReadable_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("dark") << true;
        QTest::newRow("light") << false;
    }

    void textIsReadable()
    {
        QFETCH(bool, dark);
        const Theme::Palette &p = dark ? Theme::dark() : Theme::light();
        for (const QColor &background : {p.window, p.card, p.cardHover, p.cardSelected}) {
            QVERIFY2(contrast(p.text, background) >= MinTextContrast, qPrintable(background.name()));
            QVERIFY2(contrast(p.textDim, background) >= MinTextContrast, qPrintable(background.name()));
        }
        QVERIFY(contrast(p.onAccent, p.accent) >= MinTextContrast);
    }

    void clampsOpacity()
    {
        QCOMPARE(Theme::clampOpacity(95), 95);
        QCOMPARE(Theme::clampOpacity(10), Theme::MinOpacity);
        QCOMPARE(Theme::clampOpacity(-5), Theme::MinOpacity);
        QCOMPARE(Theme::clampOpacity(150), Theme::MaxOpacity);
    }

    // Text on the popup's own background stays readable at the lowest
    // opacity, whether a black or a white window is behind it.
    void textIsReadableWhenTranslucent_data() { textIsReadable_data(); }

    void textIsReadableWhenTranslucent()
    {
        QFETCH(bool, dark);
        const Theme::Palette &p = dark ? Theme::dark() : Theme::light();
        const double alpha = Theme::MinOpacity / 100.0;
        for (const QColor &behind : {QColor(Qt::black), QColor(Qt::white)}) {
            const QColor shown = QColor::fromRgbF(
                float(alpha * p.window.redF() + (1 - alpha) * behind.redF()),
                float(alpha * p.window.greenF() + (1 - alpha) * behind.greenF()),
                float(alpha * p.window.blueF() + (1 - alpha) * behind.blueF()));
            QVERIFY2(contrast(p.text, shown) >= MinTextContrast, qPrintable(shown.name()));
            QVERIFY2(contrast(p.textDim, shown) >= MinTextContrast, qPrintable(shown.name()));
        }
    }

    void buildsFont()
    {
        QFont base(QStringLiteral("Base Sans"));
        base.setPointSize(11);

        const QFont unchanged = Theme::font(base, QString(), 0);
        QCOMPARE(unchanged.family(), QStringLiteral("Base Sans"));
        QCOMPARE(unchanged.pointSize(), 11);

        const QFont chosen = Theme::font(base, QStringLiteral(" Other Serif "), 14);
        QCOMPARE(chosen.family(), QStringLiteral("Other Serif"));
        QCOMPARE(chosen.pointSize(), 14);

        QCOMPARE(Theme::font(base, QString(), 2).pointSize(), Theme::MinFontSize);
        QCOMPARE(Theme::font(base, QString(), 99).pointSize(), Theme::MaxFontSize);
        QCOMPARE(Theme::font(base, QString(), -3).pointSize(), 11);
    }

    void portalValues()
    {
        QVERIFY(SystemColorScheme::isDarkValue(1));
        QVERIFY(!SystemColorScheme::isDarkValue(2));
        QVERIFY(!SystemColorScheme::isDarkValue(0)); // GNOME's "default" is light
    }
};

QTEST_GUILESS_MAIN(TestTheme)
#include "test_theme.moc"
