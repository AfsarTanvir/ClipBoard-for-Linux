#pragma once

#include "ClipboardWatcher.h"
#include "HistoryModel.h"
#include "HistoryStore.h"
#include "Paster.h"
#include "PopupWindow.h"
#include "SettingsWindow.h"
#include "SystemColorScheme.h"
#include "UpdateChecker.h"
#include "UpdateInstaller.h"

#include <QObject>
#include <QTimer>
#include <QVariantMap>

#include <optional>

// The background service. Owns the history, the clipboard watcher and the
// popup, and exposes commands on the session D-Bus, which is how GNOME
// keyboard shortcuts and the command line talk to the running instance:
//
//   gdbus call --session --dest io.github.afsartanvir.ClipboardLinux
//       --object-path /ClipboardLinux
//       --method io.github.afsartanvir.ClipboardLinux.Toggle
class Daemon : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.afsartanvir.ClipboardLinux")

public:
    static constexpr const char *ServiceName = "io.github.afsartanvir.ClipboardLinux";
    static constexpr const char *ObjectPath = "/ClipboardLinux";
    static constexpr const char *InterfaceName = "io.github.afsartanvir.ClipboardLinux";

    explicit Daemon(const QString &dbPath, QObject *parent = nullptr);

    // Opens the database and claims the D-Bus name. Returns false if that
    // fails, e.g. because another instance is already running.
    bool start();

    // D-Bus methods (PascalCase is the D-Bus naming convention).
public slots:
    Q_SCRIPTABLE void Toggle();
    Q_SCRIPTABLE void Show();
    // Pastes the item at position number (1 = newest). Returns false if
    // there is no such item.
    Q_SCRIPTABLE bool PasteIndex(int number);
    Q_SCRIPTABLE void ClearAll();
    Q_SCRIPTABLE void ShowSettings();
    Q_SCRIPTABLE void Quit();

private:
    // maxImages is the history/maxImages setting, -1 if it can't be read.
    Daemon(const QString &dbPath, int maxImages, QObject *parent);

    void pasteItem(qint64 id);
    void saveImage(const QByteArray &data);
    void clear(HistoryFilterModel::Filter filter);
    void togglePin(qint64 id);
    std::optional<ClipItem> findItem(qint64 id) const;
    void setUpShortcutsOnce();
    void reportUpdate();
    void installUpdate();
    // Reads the look and paste settings and applies them.
    void applyLook();
    void applyFont();
    void applyMaxItems();
    void applyMaxImages();
    void setDark(bool dark);
    AppSettings currentSettings() const;
    // An edit in the settings window; saveSettings() writes and applies it.
    void changeSetting(const QString &key, const QVariant &value);
    void saveSettings();
    void requestReset();
    void declineReset();
    bool deletesUnexpectedly(const QString &key, int limit) const;
    void answerDelete(bool confirmed);
    void resetSettings();

    HistoryStore m_store;
    ClipboardWatcher m_watcher;
    HistoryModel m_model;
    PopupWindow m_popup;
    SystemColorScheme m_colorScheme;
    SettingsWindow m_settingsWindow;
    Paster m_paster;
    UpdateChecker m_updates;
    UpdateInstaller m_installer;
    bool m_updateRefused = false; // no password given, once
    bool m_updateFailed = false; // then the next try is in the browser
    bool m_autoPaste = true;
    QTimer m_saveTimer;
    bool m_quitting = false; // no more edits are saved
    QVariantMap m_unsaved; // edits waiting for m_saveTimer
    QVariantMap m_heldLimits; // history limits waiting for an answer
    bool m_followSystem = false; // appearance/theme=system
};
