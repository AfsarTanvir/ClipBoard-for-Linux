#include "SystemColorScheme.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QTimer>

#include <optional>

namespace {

constexpr int MaxRetries = 5;
constexpr int RetryMs = 3000;

const QString PortalService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString PortalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString SettingsInterface = QStringLiteral("org.freedesktop.portal.Settings");
const QString AppearanceNamespace = QStringLiteral("org.freedesktop.appearance");
const QString ColorSchemeKey = QStringLiteral("color-scheme");

// Values come wrapped in one variant (ReadOne, SettingChanged) or two (the
// older Read); unwrap until the number shows.
std::optional<uint> unwrap(QVariant value)
{
    for (int depth = 0; depth < 3; ++depth) {
        if (value.userType() == qMetaTypeId<QDBusVariant>())
            value = value.value<QDBusVariant>().variant();
        else if (value.userType() == qMetaTypeId<QDBusArgument>()) {
            QDBusVariant inner;
            value.value<QDBusArgument>() >> inner;
            value = inner.variant();
        } else
            break;
    }
    bool ok = false;
    const uint number = value.toUInt(&ok);
    if (!ok)
        return std::nullopt;
    return number;
}

} // namespace

SystemColorScheme::SystemColorScheme(QObject *parent)
    : QObject(parent)
{
}

void SystemColorScheme::start()
{
    if (m_asking || m_dark)
        return;
    m_asking = true;
    if (!m_listening) {
        m_listening = true;
        QDBusConnection::sessionBus().connect(PortalService, PortalPath, SettingsInterface,
                                              QStringLiteral("SettingChanged"), this,
                                              SLOT(onSettingChanged(QString, QString, QDBusVariant)));
    }
    // ReadOne is newer (portal version 2); Read works everywhere.
    read(QStringLiteral("ReadOne"));
}

void SystemColorScheme::read(const QString &method)
{
    QDBusMessage call = QDBusMessage::createMethodCall(PortalService, PortalPath, SettingsInterface, method);
    call << AppearanceNamespace << ColorSchemeKey;
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, method](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusMessage reply = w->reply();
        if (reply.type() == QDBusMessage::ReplyMessage && !reply.arguments().isEmpty()) {
            if (const std::optional<uint> number = unwrap(reply.arguments().constFirst())) {
                m_asking = false;
                // A change signal that came in meanwhile is newer.
                if (!m_dark) {
                    m_dark = isDarkValue(*number);
                    emit changed(*m_dark);
                }
                return;
            }
        }
        // Only an old portal lacks ReadOne; on a timeout, Read would fail too.
        if (method == QLatin1String("ReadOne")
            && reply.errorName() == QLatin1String("org.freedesktop.DBus.Error.UnknownMethod")) {
            read(QStringLiteral("Read"));
            return;
        }
        // At login the portal may be too slow to answer, or start too late.
        m_asking = false;
        if (++m_failures <= MaxRetries)
            QTimer::singleShot(RetryMs, this, &SystemColorScheme::start);
        else
            qWarning("SystemColorScheme: cannot read the desktop's colour scheme");
    });
}

void SystemColorScheme::onSettingChanged(const QString &nameSpace, const QString &key,
                                         const QDBusVariant &value)
{
    if (nameSpace != AppearanceNamespace || key != ColorSchemeKey)
        return;
    if (const std::optional<uint> number = unwrap(value.variant())) {
        m_dark = isDarkValue(*number);
        emit changed(*m_dark);
    }
}
