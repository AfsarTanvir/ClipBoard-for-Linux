#pragma once

#include <QDBusVariant>
#include <QObject>
#include <QString>

#include <optional>

// Whether the desktop prefers dark or light, read from the XDG desktop
// portal (org.freedesktop.appearance color-scheme), which GNOME's Settings >
// Appearance switch sets. Qt 6.5+ has QStyleHints::colorScheme(), but not
// 6.4 (Ubuntu 24.04), and under the xcb platform it depends on the platform
// theme, so the portal is asked directly.
class SystemColorScheme : public QObject
{
    Q_OBJECT

public:
    explicit SystemColorScheme(QObject *parent = nullptr);

    // Listens for changes, then asks for the current value without waiting:
    // changed() brings the answer. Listening first means a switch made while
    // the question is out is not lost. At login the portal may not be
    // running yet; D-Bus starts it, and a blocking call would hold up the app.
    // Only the first call does anything.
    void start();

    // The last answer or change; nothing until the portal has answered.
    std::optional<bool> isDark() const { return m_dark; }

    // The portal's value: 1 = prefer dark, 2 = prefer light, 0 = no
    // preference (GNOME's "default", which is light).
    static bool isDarkValue(uint value) { return value == 1; }

signals:
    void changed(bool dark);

private:
    void read(const QString &method);

    // A change signal came in: an answer to the first question is older.
    bool m_changed = false;
    bool m_started = false;
    std::optional<bool> m_dark;

private slots:
    void onSettingChanged(const QString &nameSpace, const QString &key, const QDBusVariant &value);
};
