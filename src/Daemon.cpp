#include "Daemon.h"

#include "Theme.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFuture>
#include <QProcess>
#include <QPromise>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>
#include <QThreadPool>

#include <functional>
#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

namespace {

constexpr int DefaultMaxItems = 100;
// Settings window edits are saved and applied this long after the last one.
constexpr int SaveDelayMs = 80;

// Where a setting is looked up; the first file that has the key decides:
//   ~/.config/clipboard-linux/clipboard-linux.conf      the documented file
//   ~/.config/Unknown Organization/clipboard-linux.conf what builds made before
//   ~/.config/Unknown Organization.conf                 the organization name was
//       set read (their file and Qt's organization-wide one), so upgrading keeps
//       those settings
//   ~/.config/clipboard-linux.conf                      Qt's organization-wide file
//   /etc/xdg/clipboard-linux/...                        system-wide files
// If isValid rejects that value it is reported and `rejected` is set, so the
// caller can pick a safe fallback; lower files are not consulted, so a typo
// can't bring back an older value. No file is ever changed.
struct Lookup
{
    QVariant value;
    bool found = false;
    bool rejected = false; // the deciding file's value was refused by isValid
};

Lookup lookup(const QString &key, const std::function<bool(const QVariant &)> &isValid = {})
{
    const QString org = QCoreApplication::organizationName();
    const QString app = QCoreApplication::applicationName();
    QSettings userApp(QSettings::UserScope, org, app);
    userApp.setFallbacksEnabled(false);
    const QSettings oldFile(
        QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
            + QStringLiteral("/Unknown Organization/clipboard-linux.conf"),
        QSettings::IniFormat);
    QSettings oldOrg(QSettings::UserScope, QStringLiteral("Unknown Organization"));
    oldOrg.setFallbacksEnabled(false);
    QSettings userOrg(QSettings::UserScope, org);
    userOrg.setFallbacksEnabled(false);
    const QSettings system(QSettings::SystemScope, org, app);

    Lookup result;
    const QSettings *const sources[] = {&userApp, &oldFile, &oldOrg, &userOrg, &system};
    for (const QSettings *source : sources) {
        if (!source->contains(key))
            continue;
        const QVariant value = source->value(key);
        if (!isValid || isValid(value)) {
            result.value = value;
            result.found = true;
            return result;
        }
        result.rejected = true;
        // "10,20" is read as a list, whose toString() is empty.
        const QString shown = value.typeId() == QMetaType::QStringList
            ? value.toStringList().join(QLatin1Char(','))
            : value.toString();
        qWarning("Daemon: ignoring invalid %s '%s' in %s", qPrintable(key), qPrintable(shown),
                 qPrintable(source->fileName()));
        return result;
    }
    return result;
}

QVariant setting(const QString &key, const QVariant &defaultValue)
{
    const Lookup result = lookup(key);
    return result.found ? result.value : defaultValue;
}

// history/maxItems: numbers below 1 mean 1 (HistoryStore clamps; the
// documented minimum). A value that isn't a number must never prune the
// history, so it keeps it all.
int maxItemsSetting()
{
    const Lookup result = lookup(QStringLiteral("history/maxItems"), [](const QVariant &value) {
        bool ok = false;
        value.toInt(&ok);
        return ok;
    });
    if (result.found)
        return result.value.toInt();
    if (result.rejected) {
        qWarning("Daemon: keeping all history until history/maxItems is fixed");
        return std::numeric_limits<int>::max();
    }
    return DefaultMaxItems;
}

// history/maxImages: unpinned images to keep, 0 = don't save images (numbers
// below 0 mean 0). Returns -1 for a value that isn't a number: images are then
// not saved (a typo must not start keeping screenshots someone meant to turn
// off) but none are deleted either.
int maxImagesSetting()
{
    const Lookup result = lookup(QStringLiteral("history/maxImages"), [](const QVariant &value) {
        bool ok = false;
        value.toInt(&ok);
        return ok;
    });
    if (result.found)
        return qMax(0, result.value.toInt());
    if (result.rejected) {
        qWarning("Daemon: not saving images until history/maxImages is fixed");
        return -1;
    }
    return HistoryStore::DefaultMaxImages;
}

// true/false, 1/0, yes/no or on/off; on by default. A value we can't read
// means off: both switches do something (send keys to another app, go online)
// that a typo must not turn on.
bool switchSetting(const QString &key)
{
    // 1 = on, 0 = off, -1 = not a word we know.
    const auto parse = [](const QVariant &value) {
        const QString text = value.toString().trimmed().toLower();
        for (const QLatin1String word : {QLatin1String("true"), QLatin1String("1"),
                                         QLatin1String("yes"), QLatin1String("on")}) {
            if (text == word)
                return 1;
        }
        for (const QLatin1String word : {QLatin1String("false"), QLatin1String("0"),
                                         QLatin1String("no"), QLatin1String("off")}) {
            if (text == word)
                return 0;
        }
        return -1;
    };
    const Lookup result = lookup(key, [&](const QVariant &value) { return parse(value) != -1; });
    if (result.found)
        return parse(result.value) == 1;
    if (result.rejected) {
        qWarning("Daemon: %s counts as off until it is fixed", qPrintable(key));
        return false;
    }
    return true;
}

bool autoPasteSetting()
{
    return switchSetting(QStringLiteral("paste/auto"));
}

bool checkUpdatesSetting()
{
    return switchSetting(QStringLiteral("update/check"));
}

// Whether apt knows this copy, so installing a package replaces it (not one
// from install.sh or a build folder).
bool installedFromPackage()
{
    return QCoreApplication::applicationDirPath() == QLatin1String("/usr/bin")
        && QFileInfo::exists(QStringLiteral("/var/lib/dpkg/info/clipboard-linux.list"));
}

// ~/.local/state/clipboard-linux. XDG variables only count when absolute, as
// the XDG spec requires.
QString stateFolder()
{
    QString stateHome = qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(stateHome))
        stateHome = QDir::homePath() + QStringLiteral("/.local/state");
    return stateHome + QStringLiteral("/clipboard-linux");
}

// Names the version being installed. The install ends with a restart, so the
// new version tells the user that it worked.
QString updatingFile()
{
    return stateFolder() + QStringLiteral("/updating-to");
}

void notify(const QString &title, const QString &text)
{
    QDBusMessage call = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("Notify"));
    call << QStringLiteral("Clipboard") << 0u << QStringLiteral("edit-paste") << title
         << text.toHtmlEscaped() << QStringList() << QVariantMap() << -1;
    QDBusConnection::sessionBus().asyncCall(call);
}

Theme::Mode themeSetting()
{
    const Lookup result = lookup(QStringLiteral("appearance/theme"), [](const QVariant &value) {
        return Theme::modeFromString(value.toString()).has_value();
    });
    if (result.found)
        return *Theme::modeFromString(result.value.toString());
    if (result.rejected)
        qWarning("Daemon: using the dark theme until appearance/theme is fixed");
    return Theme::Mode::Dark;
}

// Whole percent; out of range is moved into it, not refused.
int opacitySetting()
{
    const Lookup result = lookup(QStringLiteral("appearance/opacity"), [](const QVariant &value) {
        bool ok = false;
        value.toString().trimmed().toInt(&ok);
        return ok;
    });
    if (result.found)
        return Theme::clampOpacity(result.value.toString().trimmed().toInt());
    if (result.rejected)
        qWarning("Daemon: the popup stays opaque until appearance/opacity is fixed");
    return Theme::MaxOpacity;
}

// Empty = the system font. A family that isn't installed is reported and
// the system font is used, rather than whatever Qt would substitute.
QString fontFamilySetting()
{
    const QVariant value = setting(QStringLiteral("appearance/fontFamily"), QString());
    // QSettings reads a value with a comma as a list.
    const QString family = value.toStringList().join(QStringLiteral(", ")).trimmed();
    if (family.isEmpty())
        return {};
    // Not families(): that lists a font from several foundries only as
    // "Name [Foundry]", and hasFamily() knows the plain name too.
    if (!QFontDatabase::hasFamily(family)) {
        qWarning("Daemon: font family \"%s\" is not installed; using the system font",
                 qPrintable(family));
        return {};
    }
    return family;
}

// Points; 0 = the system size. Out of range is moved into it, not refused.
int fontSizeSetting()
{
    const Lookup result = lookup(QStringLiteral("appearance/fontSize"), [](const QVariant &value) {
        bool ok = false;
        value.toString().trimmed().toInt(&ok);
        return ok;
    });
    if (result.found)
        return result.value.toString().trimmed().toInt();
    if (result.rejected)
        qWarning("Daemon: using the system font size until appearance/fontSize is fixed");
    return 0;
}

} // namespace

Daemon::Daemon(const QString &dbPath, QObject *parent)
    : Daemon(dbPath, maxImagesSetting(), parent)
{
}

Daemon::Daemon(const QString &dbPath, int maxImages, QObject *parent)
    : QObject(parent)
    , m_store(dbPath, maxItemsSetting(),
              maxImages < 0 ? std::numeric_limits<int>::max() : maxImages)
    , m_model(&m_store)
    , m_popup(&m_model)
    , m_updates(QVersionNumber::fromString(QCoreApplication::applicationVersion()),
                stateFolder() + QStringLiteral("/latest-release.json"))
    , m_installer(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
                  + QStringLiteral("/clipboard-linux"))
{
    // Connected once; it only counts while the theme follows the system.
    connect(&m_colorScheme, &SystemColorScheme::changed, this, [this](bool dark) {
        if (m_followSystem)
            setDark(dark);
    });
    applyLook();

    // Not even read from the clipboard when they aren't saved.
    m_watcher.setImagesEnabled(maxImages > 0);
    connect(&m_watcher, &ClipboardWatcher::textCopied, &m_store, &HistoryStore::addText);
    connect(&m_watcher, &ClipboardWatcher::imageCopied, this, &Daemon::saveImage);

    connect(&m_popup, &PopupWindow::pasteRequested, this, &Daemon::pasteItem);
    connect(&m_popup, &PopupWindow::pinToggleRequested, this, &Daemon::togglePin);
    connect(&m_popup, &PopupWindow::removeRequested, &m_store, &HistoryStore::remove);
    connect(&m_popup, &PopupWindow::clearRequested, this, &Daemon::clear);
    connect(&m_popup, &PopupWindow::settingsRequested, this, &Daemon::ShowSettings);
    connect(&m_popup, &PopupWindow::systemFontChanged, this, &Daemon::applyFont);

    connect(&m_popup, &PopupWindow::updateRequested, this, &Daemon::installUpdate);
    connect(&m_updates, &UpdateChecker::updateChanged, this, [this] {
        const auto &update = m_updates.update();
        m_popup.setUpdate(update ? update->version.toString() : QString());
    });
    connect(&m_installer, &UpdateInstaller::installing, this, [](const QString &version) {
        QDir().mkpath(stateFolder());
        QFile file(updatingFile());
        if (file.open(QIODevice::WriteOnly))
            file.write(version.toLatin1());
    });
    connect(&m_installer, &UpdateInstaller::installed, this, [this] {
        // Not restarted by the package: the user's session wasn't found.
        m_popup.setUpdating(false);
        m_popup.setUpdate({});
        notify(QStringLiteral("Clipboard is updated"),
               QStringLiteral("The new version starts the next time you log in."));
        QFile::remove(updatingFile());
    });
    connect(&m_installer, &UpdateInstaller::cancelled, this, [this] {
        m_popup.setUpdating(false);
        QFile::remove(updatingFile());
    });
    connect(&m_installer, &UpdateInstaller::notAllowed, this, [this] {
        // Once may be a closed password dialog; twice, the system refuses.
        m_updateFailed = m_updateRefused;
        m_updateRefused = true;
        m_popup.setUpdating(false);
        QFile::remove(updatingFile());
        notify(QStringLiteral("Clipboard was not updated"),
               m_updateFailed
                   ? QStringLiteral("Installing needs an administrator's password. "
                                    "Click Update again to download it in the browser.")
                   : QStringLiteral("Installing needs an administrator's password. "
                                    "Click Update to try again."));
    });
    connect(&m_installer, &UpdateInstaller::failed, this, [this](const QString &reason) {
        m_updateFailed = true;
        m_popup.setUpdating(false);
        QFile::remove(updatingFile());
        notify(QStringLiteral("Clipboard could not be updated"),
               QStringLiteral("Click Update again to download it in the browser. (%1)").arg(reason));
    });

    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(SaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, &Daemon::saveSettings);
    connect(&m_settingsWindow, &SettingsWindow::changed, this, &Daemon::changeSetting);
    connect(&m_settingsWindow, &SettingsWindow::resetRequested, this, &Daemon::requestReset);
    connect(&m_settingsWindow, &SettingsWindow::resetConfirmed, this, &Daemon::resetSettings);
    connect(&m_settingsWindow, &SettingsWindow::resetDeclined, this, &Daemon::declineReset);
    connect(&m_settingsWindow, &SettingsWindow::deleteConfirmed, this, [this] { answerDelete(true); });
    connect(&m_settingsWindow, &SettingsWindow::deleteDeclined, this, [this] { answerDelete(false); });
}

bool Daemon::start()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        qWarning("Daemon: cannot connect to the session D-Bus.");
        return false;
    }

    // Claiming the name first doubles as the single-instance check.
    if (!bus.registerService(QString::fromLatin1(ServiceName))) {
        qWarning("Daemon: clipboard-linux is already running.");
        return false;
    }

    if (!m_store.open())
        return false;
    m_model.reload();

    if (!bus.registerObject(QString::fromLatin1(ObjectPath), this,
                            QDBusConnection::ExportScriptableSlots))
        return false;

    setUpShortcutsOnce();
    reportUpdate();
    m_updates.setEnabled(checkUpdatesSetting());
    return true;
}

void Daemon::Toggle()
{
    m_popup.toggle();
}

void Daemon::Show()
{
    m_popup.showPopup();
}

bool Daemon::PasteIndex(int number)
{
    if (number < 1)
        return false;
    const ClipItem *item = m_model.itemAt(number - 1);
    if (!item)
        return false;
    pasteItem(item->id);
    return true;
}

void Daemon::ClearAll()
{
    m_store.clearUnpinned();
}

void Daemon::Quit()
{
    saveSettings();
    // Quitting closes the windows, which looks like "Cancel" to a reset or
    // the end of an edit. Neither may delete history.
    m_quitting = true;
    QCoreApplication::quit();
}

void Daemon::pasteItem(qint64 id)
{
    const auto item = findItem(id);
    if (!item)
        return;
    if (item->kind == ClipItem::Kind::Image) {
        const QByteArray png = m_store.imageData(id);
        if (png.isEmpty()) {
            qWarning("Daemon: image %lld could not be read from the history", id);
            return;
        }
        m_watcher.setImage(png);
    } else {
        m_watcher.setText(item->text);
    }
    if (m_autoPaste)
        m_paster.paste();
}

void Daemon::saveImage(const QByteArray &data)
{
    // Decoding, hashing and encoding a 4K screenshot takes about half a
    // second (more when it has to be converted to PNG), which would freeze
    // the popup and the shortcuts. So it runs on a worker thread, and only
    // the database write comes back here. The copy time is taken now, so a
    // later copy that is quicker to save still ends up above it.
    const qint64 copiedAt = QDateTime::currentMSecsSinceEpoch();
    auto promise = std::make_shared<QPromise<PreparedImage>>();
    // With `this` as the context, a result that arrives after the daemon is
    // gone (quitting) is dropped instead of used.
    promise->future().then(this, [this, copiedAt](const PreparedImage &image) {
        if (!image.isValid()) {
            qWarning("Daemon: a copied image was not saved: unreadable, or larger than %lld "
                     "pixels or %lld bytes as PNG",
                     HistoryStore::MaxImagePixels, qint64(HistoryStore::MaxImageBytes));
            return;
        }
        m_store.addImage(image, copiedAt);
    });
    QThreadPool::globalInstance()->start([promise, data] {
        promise->start();
        promise->addResult(HistoryStore::prepareImage(data));
        promise->finish();
    });
}

void Daemon::clear(HistoryFilterModel::Filter filter)
{
    // The popup's clear button clears what its filter shows.
    switch (filter) {
    case HistoryFilterModel::Filter::All:
        m_store.clearUnpinned();
        break;
    case HistoryFilterModel::Filter::Text:
        m_store.clearUnpinned(ClipItem::Kind::Text);
        break;
    case HistoryFilterModel::Filter::Images:
        m_store.clearUnpinned(ClipItem::Kind::Image);
        break;
    case HistoryFilterModel::Filter::Pinned:
        break; // pinned items are only ever removed one by one
    }
}

void Daemon::togglePin(qint64 id)
{
    if (const auto item = findItem(id))
        m_store.setPinned(id, !item->pinned);
}

std::optional<ClipItem> Daemon::findItem(qint64 id) const
{
    for (int row = 0; row < m_model.rowCount(); ++row) {
        const ClipItem *item = m_model.itemAt(row);
        if (item->id == id)
            return *item;
    }
    return std::nullopt;
}

void Daemon::setUpShortcutsOnce()
{
    // A .deb install has no per-user setup step, so the app adds the GNOME
    // shortcuts itself when they were never set up for this user. The
    // shortcut script records every install in the state folder, so this
    // runs once. Shortcuts deleted in GNOME Settings stay deleted;
    // "clipboard-linux-shortcuts uninstall" removes the record, so they come
    // back the next time the app starts.
    if (!qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QLatin1String("GNOME"), Qt::CaseInsensitive))
        return;

    if (QFileInfo::exists(stateFolder() + QStringLiteral("/notification-shortcut-changes")))
        return;

    // Installed next to the binary (missing in a development build).
    const QString script = QCoreApplication::applicationDirPath()
        + QStringLiteral("/clipboard-linux-shortcuts");
    if (!QFileInfo(script).isExecutable())
        return;

    if (!QProcess::startDetached(script, {QStringLiteral("install")}))
        qWarning("Daemon: could not run %s to add the GNOME shortcuts", qPrintable(script));
}

// Right after an update: says that it worked.
void Daemon::reportUpdate()
{
    QFile file(updatingFile());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QString version = QString::fromLatin1(file.read(64)).trimmed();
    file.remove();
    if (!version.isEmpty() && version == QCoreApplication::applicationVersion())
        notify(QStringLiteral("Clipboard is updated"), QStringLiteral("This is version %1.").arg(version));
}

void Daemon::installUpdate()
{
    const auto &update = m_updates.update();
    if (!update)
        return;
    if (m_updateFailed || update->package.isEmpty() || !installedFromPackage()) {
        QDesktopServices::openUrl(update->page);
        return;
    }
    m_popup.setUpdating(true);
    m_installer.start(*update);
}

void Daemon::setDark(bool dark)
{
    if (Theme::isDark() == dark)
        return;
    Theme::setDark(dark);
    m_popup.applyTheme();
    m_settingsWindow.applyTheme();
}

void Daemon::applyLook()
{
    m_autoPaste = autoPasteSetting();
    m_paster.setKeys(Paster::keysFromString(
        setting(QStringLiteral("paste/keys"), QStringLiteral("ctrl+v")).toString()));

    const Theme::Mode mode = themeSetting();
    m_followSystem = mode == Theme::Mode::System;
    if (m_followSystem) {
        // Until the portal answers, or for good if there is no portal, the
        // theme stays as it is (dark at the start). Going dark meanwhile
        // would flash when switching from light on a light desktop.
        m_colorScheme.start();
        setDark(m_colorScheme.isDark().value_or(Theme::isDark()));
    } else {
        setDark(mode == Theme::Mode::Dark);
    }
    const int opacity = opacitySetting();
    m_popup.setOpacity(opacity);
    m_settingsWindow.setOpacity(opacity);
    applyFont();
}

// Also when the system font changes: the settings may leave the family or
// the size to it.
void Daemon::applyFont()
{
    const QFont font = Theme::font(QApplication::font(), fontFamilySetting(), fontSizeSetting());
    m_popup.setTextFont(font);
    m_settingsWindow.setTextFont(font);
}

// The history limits are applied only when they are what was edited: applying
// them deletes items, and the file may hold a limit the user changed by hand
// for the next start. The store is open by now (the window can't be shown
// before start()).
void Daemon::applyMaxItems()
{
    const int maxItems = maxItemsSetting();
    if (maxItems != m_store.maxUnpinned())
        m_store.setMaxUnpinned(maxItems);
}

void Daemon::applyMaxImages()
{
    const int setting = maxImagesSetting();
    const int maxImages = setting < 0 ? std::numeric_limits<int>::max() : setting;
    if (maxImages != m_store.maxImages())
        m_store.setMaxImages(maxImages);
    m_watcher.setImagesEnabled(setting > 0);
}

AppSettings Daemon::currentSettings() const
{
    AppSettings values;
    values.maxItems = maxItemsSetting();
    values.maxImages = qMax(0, maxImagesSetting());
    values.autoPaste = autoPasteSetting();
    values.pasteKeys = setting(QStringLiteral("paste/keys"), values.pasteKeys).toString().trimmed().toLower();
    switch (themeSetting()) {
    case Theme::Mode::Dark: values.theme = QStringLiteral("dark"); break;
    case Theme::Mode::Light: values.theme = QStringLiteral("light"); break;
    case Theme::Mode::System: values.theme = QStringLiteral("system"); break;
    }
    values.opacity = opacitySetting();
    values.fontFamily = fontFamilySetting();
    values.fontSize = fontSizeSetting();
    values.checkUpdates = checkUpdatesSetting();
    return values;
}

// Whether a new history limit deletes items although it is higher than the
// one the window shows. The store may use a higher one than that: it keeps
// everything while the file holds something that isn't a number, or the file
// was changed by hand for the next start.
bool Daemon::deletesUnexpectedly(const QString &key, int limit) const
{
    const bool images = key == QLatin1String("history/maxImages");
    if (!images && key != QLatin1String("history/maxItems"))
        return false;
    const AppSettings shown = currentSettings();
    if (limit <= (images ? shown.maxImages : shown.maxItems)
        || limit >= (images ? m_store.maxImages() : m_store.maxUnpinned()))
        return false;
    const QList<ClipItem> items = m_store.items();
    return std::count_if(items.begin(), items.end(), [images](const ClipItem &item) {
        return !item.pinned && (!images || item.kind == ClipItem::Kind::Image);
    }) > limit;
}

void Daemon::answerDelete(bool confirmed)
{
    if (m_quitting)
        return;
    const QVariantMap limits = std::exchange(m_heldLimits, {});
    if (confirmed)
        m_unsaved.insert(limits);
    saveSettings();
    m_settingsWindow.setValues(currentSettings());
}

// A slider sends many steps a second: save and apply once they pause.
void Daemon::changeSetting(const QString &key, const QVariant &value)
{
    if (m_quitting)
        return;
    if (deletesUnexpectedly(key, value.toInt())) {
        m_unsaved.remove(key);
        m_heldLimits.insert(key, value);
        m_settingsWindow.askDelete();
        return;
    }
    m_unsaved.insert(key, value);
    m_saveTimer.start();
}

// Written to the documented file, which lookup() reads first, then read back
// through the usual checks.
void Daemon::saveSettings()
{
    m_saveTimer.stop();
    if (m_unsaved.isEmpty())
        return;
    const QVariantMap edits = std::exchange(m_unsaved, {});

    QSettings settings;
    for (auto it = edits.cbegin(); it != edits.cend(); ++it)
        settings.setValue(it.key(), it.value());
    settings.sync();
    if (settings.status() != QSettings::NoError)
        qWarning("Daemon: could not save the settings to %s", qPrintable(settings.fileName()));

    // Images first, as in HistoryStore::prune(): the other way round, text is
    // deleted to make room for images that go next anyway.
    if (edits.contains(QStringLiteral("history/maxImages")))
        applyMaxImages();
    if (edits.contains(QStringLiteral("history/maxItems")))
        applyMaxItems();
    if (edits.contains(QStringLiteral("update/check"))) {
        const bool check = checkUpdatesSetting();
        m_updates.setEnabled(check);
        if (!check)
            m_installer.stopDownload();
    }
    applyLook();
}

// Asks first if the default limits are lower than the ones in use, as that
// deletes history. The store knows those; the window may show others (a limit
// in the file that isn't a number, or changed by hand for the next start).
void Daemon::requestReset()
{
    // A limit not saved yet waits for the answer, apart from the other edits:
    // saving those meanwhile (ShowSettings, Quit) must not delete anything.
    for (const QString &key : {QStringLiteral("history/maxItems"), QStringLiteral("history/maxImages")}) {
        if (m_unsaved.contains(key))
            m_heldLimits.insert(key, m_unsaved.take(key));
    }
    saveSettings();
    const AppSettings defaults;
    if (m_store.maxUnpinned() > defaults.maxItems || m_store.maxImages() > defaults.maxImages)
        m_settingsWindow.askReset();
    else
        resetSettings();
}

// Everything stays as it was before the click on "Reset to default". A limit
// typed but not entered goes back to the one in use: after "Cancel" nobody
// expects a lower one to delete history.
void Daemon::declineReset()
{
    if (m_quitting)
        return;
    m_unsaved.insert(std::exchange(m_heldLimits, {}));
    saveSettings();
    m_settingsWindow.setValues(currentSettings());
}

// Writes the defaults rather than removing the keys: a removed key would
// come back from an older settings file (see lookup()).
void Daemon::resetSettings()
{
    const AppSettings defaults;
    m_heldLimits.clear();
    m_unsaved = {
        {QStringLiteral("history/maxItems"), defaults.maxItems},
        {QStringLiteral("history/maxImages"), defaults.maxImages},
        {QStringLiteral("paste/auto"), defaults.autoPaste ? QStringLiteral("true") : QStringLiteral("false")},
        {QStringLiteral("paste/keys"), defaults.pasteKeys},
        {QStringLiteral("appearance/theme"), defaults.theme},
        {QStringLiteral("appearance/opacity"), defaults.opacity},
        {QStringLiteral("appearance/fontFamily"), defaults.fontFamily},
        {QStringLiteral("appearance/fontSize"), defaults.fontSize},
        {QStringLiteral("update/check"), defaults.checkUpdates ? QStringLiteral("true") : QStringLiteral("false")},
    };
    saveSettings();
    m_settingsWindow.setValues(currentSettings());
}

void Daemon::ShowSettings()
{
    m_popup.hide();
    saveSettings(); // or the window would show the values before the last edit
    // An open window is up to date, and may hold a limit still being typed.
    if (!m_settingsWindow.isVisible())
        m_settingsWindow.setValues(currentSettings());
    m_settingsWindow.present();
}
