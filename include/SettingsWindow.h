#pragma once

#include "Theme.h"

#include <QString>
#include <QVariant>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class ThemeWipe;

// Values the settings window shows. The defaults are the app's defaults, which
// "Reset to default" writes back.
struct AppSettings
{
    int maxItems = 100;
    int maxImages = 25;
    bool autoPaste = true;
    QString pasteKeys = QStringLiteral("ctrl+v");
    QString theme = QStringLiteral("dark");
    int opacity = 100;
    QString fontFamily; // empty = the system font
    int fontSize = 0;   // 0 = the system size
};

// The settings window (gear button in the popup, the app grid's "Clipboard
// Settings", clipboard-linux --settings). It only shows values and reports
// edits: Daemon writes them to the settings file and applies them at once, so
// what is shown is always what the app reads.
class SettingsWindow : public QWidget
{
    Q_OBJECT

public:
    explicit SettingsWindow(QWidget *parent = nullptr);

    // Shows values without reporting them as edits.
    void setValues(const AppSettings &values);

    // Shows the window and asks for focus (see X11Activation).
    void present();

    // Takes Theme::colors(); when shown, the new colours sweep in from the
    // top-left corner.
    void applyTheme();

    // The popup's font and background opacity, so the choice shows here too.
    void setTextFont(const QFont &font);
    void setOpacity(int percent);

    // Asks whether to reset although that deletes history, because it lowers
    // the history limits; resetConfirmed() is a yes.
    void askReset();

signals:
    // key is the settings file key, e.g. "history/maxItems".
    void changed(const QString &key, const QVariant &value);
    void resetRequested();
    void resetConfirmed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void fitOpacityLabel();

    QStyle *m_style = nullptr;
    QPushButton *m_reset = nullptr;
    QPushButton *m_close = nullptr;
    int m_opacityPercent = Theme::MaxOpacity;
    ThemeWipe *m_wipe = nullptr;
    int m_savedMaxItems = 0;
    int m_savedMaxImages = 0;
    QSpinBox *m_maxItems;
    QSpinBox *m_maxImages;
    QCheckBox *m_autoPaste;
    QComboBox *m_pasteKeys;
    QComboBox *m_theme;
    QSlider *m_opacity;
    QLabel *m_opacityLabel;
    QComboBox *m_fontFamily;
    QSpinBox *m_fontSize;
};
