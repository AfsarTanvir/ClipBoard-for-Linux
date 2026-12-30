# CLAUDE.md

Guidance for Claude Code when working in this repository.

## What this is

`clipboard-linux` is a clipboard history manager for GNOME on Wayland, modelled on the
Windows **Win + V** popup. It keeps text and images. One binary is both the background service (daemon) and its
command-line client. It is written in C++20 with Qt 6 (Widgets, SQL, D-Bus, Network), stores history
in SQLite, and uses libxcb and the kernel's `/dev/uinput` to work around Wayland's limits.

License: GPL-3.0-only ([LICENSE](LICENSE)), copyright Afsar Tanvir and contributors. Code added
here must be compatible with it (no copying from projects under incompatible licenses).

Target platform: Ubuntu 26.04, GNOME 50, Wayland. User-facing setup, usage and settings
are in [README.md](README.md); this file covers how the code works and how to change it.

## Commands

Dependencies (Debian/Ubuntu):

```bash
sudo apt install build-essential cmake pkg-config qt6-base-dev libqt6sql6-sqlite libxcb1-dev
```

Build, test, run:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug     # configure (BUILD_TESTING is ON by default)
cmake --build build -j                           # build app + tests
ctest --test-dir build --output-on-failure       # run all tests
./build/test_history_store duplicateMovesToTop   # run one QtTest function
./build/clipboard-linux                          # run the daemon in the foreground
```

Talking to a running daemon:

```bash
./build/clipboard-linux --paste 2      # paste history item 2 (1 = newest)
./build/clipboard-linux --clear-all    # remove everything except pinned items
./build/clipboard-linux --quit         # stop the daemon
gdbus call --session --dest io.github.afsartanvir.ClipboardLinux \
  --object-path /ClipboardLinux --method io.github.afsartanvir.ClipboardLinux.Toggle
```

Only one daemon can run at a time (see "Single instance" below). If an installed copy is
already running (autostart, `~/.local/bin`, or a system package), stop it with
`clipboard-linux --quit` before starting a build from `./build/`.

Requires Qt 6.4 or newer (`find_package(Qt6 6.4 …)`; Ubuntu 24.04 ships 6.4). The version string comes from
`project(VERSION …)` in CMakeLists.txt via the `APP_VERSION` define (`--version`).

Build the `.deb` packages (Docker, one per Ubuntu release, output in `dist/`):

```bash
packaging/build-deb-docker.sh          # Ubuntu 24.04 and 26.04
packaging/build-deb.sh                 # just the running release (needs dpkg-dev)
```

Bump `project(VERSION …)` before building a release: `apt` skips a package whose version is
already installed.

There is no formatter or linter config; the compiler flags `-Wall -Wextra -Wpedantic` are
the lint, on both the app and the test target. Keep new code warning-free.

## Layout

```
CMakeLists.txt            app target, test target, install rule
include/                  all headers (one class per file)
src/                      matching .cpp files + main.cpp
tests/                    QtTest tests (HistoryStore, Theme, both windows, Daemon, updates) and a
                          Python test of the GNOME shortcut installer
packaging/                udev rule, autostart .desktop, app-grid settings .desktop,
                          GNOME shortcut installer (Python,
                          installed as clipboard-linux-shortcuts), stop-daemon.sh (quit a
                          running daemon and wait, used by both scripts)
packaging/deb/            .deb maintainer scripts: postinst starts the app in every logged-in
                          desktop session (systemd-run --user), prerm stops it on removal.
                          postinst also takes over a per-user install.sh copy: its autostart
                          entry (same name as ours, so it would win), its ~/.local/bin
                          programs and its settings app-grid entry are renamed to
                          *.replaced-by-deb, as that user
packaging/build-deb*.sh   build the .deb with CPack (INSTALL_SYSTEM_FILES=ON, prefix /usr)
install.sh / uninstall.sh per-user install into ~/.local, uses sudo for the udev rule
doc/                      local notes, gitignored, never committed
```

Every new `.h`/`.cpp` must be added to `add_executable(clipboard-linux …)` in
[CMakeLists.txt](CMakeLists.txt) by hand (no globbing). The test target compiles
`src/HistoryStore.cpp` directly and links only `Qt6::Gui` (QImage), `Qt6::Sql` and `Qt6::Test`,
so if `HistoryStore` gains new dependencies, update `test_history_store` too. Configure a
separate folder for development (`-B build-dev`, gitignored like `build/`): `install.sh`
reconfigures `build/` with `BUILD_TESTING=OFF`.

## How it works

### Process start ([src/main.cpp](src/main.cpp))

- **Any command-line argument → client mode.** A `QCoreApplication` (no GUI) parses
  `--paste <n>`, `--clear-all`, `--quit`, `--settings` (plus `--help`, `--version`), makes one
  D-Bus call to the running daemon and exits. `--settings` first starts the daemon (detached)
  if its name isn't on the bus and waits up to 10 s for it, so the app-grid entry always works. The usage is checked before the daemon is contacted. `--quit` returns only
  when the daemon's name is gone (at most 20 s), so another one can be started right away. Exit
  codes: `0` ok (also `--help`/`--version`); `1` unknown option (rejected by
  `QCommandLineParser::process`), daemon not running, call failed, or no such item; `2`
  `--paste` isn't a number of 1 or more, or no action was given (help is printed).
- **No arguments → daemon mode.** Sets `QT_QPA_PLATFORM=xcb` unless the user already set it,
  creates a `QApplication` with `setQuitOnLastWindowClosed(false)` (hiding the popup must not
  quit), and starts `Daemon` with the database at
  `~/.local/share/clipboard-linux/history.db` (`QStandardPaths::GenericDataLocation`).
- `setAppInfo()` sets the organization and application name (both `clipboard-linux`) and the
  version. `QSettings` builds its path from the two names, so it must run before any
  `QSettings` object is created. Without the organization name Qt would use
  "Unknown Organization" and read the wrong file. Earlier builds did exactly that (see
  Settings for how the old file is still honoured).

### Data flow

```
copy in any app
  → QClipboard::dataChanged → ClipboardWatcher::onClipboardChanged
  → textCopied(text) → HistoryStore::addText → changed()
    or imageCopied(bytes) → Daemon::saveImage → worker thread: HistoryStore::prepareImage
       → back on the GUI thread: HistoryStore::addImage(prepared, copiedAt) → changed()
  → HistoryModel::reload (full model reset) → HistoryFilterModel → PopupWindow list repaints

Super+V (GNOME custom shortcut) → gdbus → Daemon::Toggle → PopupWindow::toggle
user picks an item → PopupWindow hides, emits pasteRequested(id)
  → Daemon::pasteItem → ClipboardWatcher::setText, or setImage with the PNG from
    HistoryStore::imageData (clipboard now holds the item)
  → Paster::paste (waits for modifiers to be released, then presses Ctrl+V via uinput)
```

### Classes

**`Daemon`** ([include/Daemon.h](include/Daemon.h), [src/Daemon.cpp](src/Daemon.cpp))
The background service. Owns, by value, the `HistoryStore`, `ClipboardWatcher`,
`HistoryModel`, `PopupWindow` and `Paster`, and wires their signals together in its
constructor. Reads settings there too. `start()` connects to the session bus, claims the
service name, opens the database, reloads the model and exports itself. Private helpers:
`pasteItem(id)`, `togglePin(id)`, `findItem(id)` (a linear search over the model's rows),
`clear(filter)` (the popup's clear button: All → `clearUnpinned()`, Text/Images →
`clearUnpinned(kind)`, Pinned → nothing) and `saveImage(bytes)`. Decoding, hashing and
encoding a 4K screenshot takes about half a second, so `saveImage` runs
`HistoryStore::prepareImage` on `QThreadPool::globalInstance()` and only the database write
comes back to the GUI thread (`QPromise` + `QFuture::then(this, …)`, so a result arriving
after the daemon is gone is dropped). The copy time is taken before the work starts, so the
history order is the copy order even when a later copy is quicker to prepare.

**`ClipboardWatcher`** ([src/ClipboardWatcher.cpp](src/ClipboardWatcher.cpp))
Listens to `QClipboard::dataChanged` for the `Clipboard` mode (not the primary selection) and
emits `textCopied`, or `imageCopied` when `isImageCopy` says the copy is a picture: image data
and either no (or blank) text, or only one address as text: a single word with a URI scheme,
such as `https:`, `file:` or `blob:` (Firefox's "Copy Image", web apps); any HTML must then
contain `<img`. LibreOffice Calc offers a picture of copied cells too, with their text (and a
table as HTML), so those stay text. `imageCopied` carries the raw bytes, not a decoded image
(decoding is the worker thread's job): `image/png` when offered (stored as is), otherwise the
first `image/*` format `QImageReader` can read. `setImagesEnabled(false)` (from
`history/maxImages=0`) skips images entirely; a copy that also has text is then recorded as
text. It drops copies whose
`x-kde-passwordManagerHint` MIME data is `secret` (KeePassXC, Bitwarden, KDE), and file copies
from GNOME Files (`isFileCopy`: URLs plus `x-special/gnome-copied-files`, local or remote,
because Ctrl+C in Files also offers the paths as text). KDE's `application/x-kde4-urilist` is
deliberately not used: KIO adds it to copied web links too. A path copied as plain text, or a
web link, is kept. `setText()`
remembers the text in `m_ownText` so the next change it causes is not reported; this is what
keeps pasting an old item from moving it to the top of the history. `setImage()` offers only
`image/png`. While we own the clipboard, `hasImage()` is false for that (it looks for Qt's own
image format), so the change it causes is not reported; `ownsClipboard()` is checked too, as a
second guard (comparing pixels would mean decoding the image again).

**`HistoryStore`** ([src/HistoryStore.cpp](src/HistoryStore.cpp))
SQLite persistence through Qt SQL. Each instance opens its own named connection
(`history-<uuid>`), so several stores (e.g. in tests) can coexist. Emits `changed()` after every
mutation. Rules:
- `addText` ignores blank text and text longer than `MaxTextLength` (1,000,000 characters).
- Duplicates are detected by a SHA-256 hash of the UTF-8 text (`hash` column, `UNIQUE`); copying
  existing text updates its `created_at` instead of inserting (`ON CONFLICT(hash) DO UPDATE`).
- Images are saved in two steps. The static `prepareImage(bytes)` / `prepareImage(image, png)`
  touches no database, so it runs on a worker thread. It reads the claimed size from the
  header (`QImageReader::size()`) before decoding, so a small file claiming a huge picture is
  never decoded. It refuses images over `MaxImagePixels` (50 MP) or `MaxImageBytes` (32 MiB
  of PNG), keeps PNG bytes as given (other formats are encoded to PNG), and makes a thumbnail
  of at most `ThumbnailMaxSize` (720×280, twice what the popup shows). The hash is `image:` +
  SHA-256 of the size and the ARGB32 pixels, so the same picture re-encoded by another app is
  still a duplicate. `addImage(prepared, copiedAt)` then writes it (`MAX(created_at, …)` on
  conflict, so two copies of one picture finishing out of order keep the newer time). It
  ignores everything when `maxImages` is 0, and an image copied before the last clear of
  images (`m_clearedAt`): it was still being prepared when the user cleared. The inline
  `addImage(QImage, png)` does both steps on the calling thread (tests).
- `items()` never reads the `image`/`thumbnail` BLOBs: `imageData(id)` (for pasting) and
  `thumbnail(id)` (for painting) load one item's data on demand.
- `prune()` keeps the newest `maxImages` unpinned images (minimum 0), then the newest
  `maxUnpinned` unpinned items (minimum 1; images count toward both). Images go first, or the
  overall cut would delete old text to make room for images about to be deleted anyway. It
  runs after an add, after `setPinned`, and in `setMaxUnpinned`/`setMaxImages`. Pinned items
  are never pruned.
- `clearUnpinned()` deletes every unpinned row, `clearUnpinned(kind)` only text or only
  images; `remove(id)` deletes one row, pinned or not.
- Deletes that may be big (clear, a lower limit) run between `startBigDelete()` and `endBigDelete()`:
  SQLite's `secure_delete` writes zeros over deleted data, which takes seconds for many images, so
  they use `FAST` and then give back every free page, which removes the data from the file too.
- `reclaimSpace()` gives free pages back to the disk (`auto_vacuum = INCREMENTAL`): all of them after
  the user deletes something; after an automatic prune only once at least `ReclaimMinPages` (1024) and
  a quarter of the file are free, as free pages are reused. `reclaimStep()` does 512 pages (2 MiB) per
  transaction from a timer, as all at once froze the app for seconds. Qt's driver steps a column-less
  statement only once per `exec()`, and each step frees one page, so it is run once per page.
- `endReclaim()` then truncates the WAL file: until that is written back, both files hold the deleted
  data. A step that is blocked (another program uses the database, or the disk is full) never waits; it
  is tried again after 2 s, then ever later (`nextRetry()`). A new delete goes on at once.
- Moving rows between pages leaves pieces of them in the unused parts, which nothing above clears. So
  2 s after the user's last delete `rewrite()` runs `VACUUM`, if at most 4 MiB is kept (it blocks the
  app); when quitting, if at most 32 MiB is. A bigger history may keep such pieces of deleted texts.
- `temp_store = MEMORY`, or `VACUUM` would copy the history to a file in `/var/tmp`, outside the
  private folder, whose blocks are never wiped.
- Quitting finishes what it can in about 3 s (`finishReclaim()`), `open()` does the rest, but
  doesn't rewrite the file: quitting would be slow every time. The .deb
  scripts wait 15 s for the app to go, `stop-daemon.sh` 8 s.
- `items()` returns everything ordered `created_at DESC, id DESC`. Pinned items are **not**
  sorted to the top; they keep their place by time.

**`HistoryModel`** ([src/HistoryModel.cpp](src/HistoryModel.cpp))
Read-only `QAbstractListModel` caching `QList<ClipItem>`. Roles: `IdRole`, `TextRole`
(also `DisplayRole`, which is "Image W × H" for an image, for screen readers), `PinnedRole`,
`CreatedAtRole`, `IsImageRole`, `ImageSizeRole`, `ThumbnailRole` (a `QImage` loaded from the
store on first paint and kept in a 16 MiB `QCache`; ids are never reused, so entries stay valid
across reloads). `reload()` does a full `beginResetModel`/`endResetModel` on every store change
and drops cached thumbnails of removed items (a deleted screenshot must not stay in memory).
The constructor must not query the
store: the store isn't open yet at that point, and `Daemon::start()` calls `reload()` after
`open()`. Row numbers here are the numbers Ctrl+Alt+N and `PasteIndex` use (row 0 = item 1).

**`HistoryFilterModel`** ([src/HistoryFilterModel.cpp](src/HistoryFilterModel.cpp))
`QSortFilterProxyModel` between `HistoryModel` and the popup's list: `All`, `Text`, `Images` or
`Pinned`. The popup's rows (number badges, keys 1–9) are proxy rows; `PopupWindow::idAt` maps
them to the source. Uses `begin/endFilterChange` on Qt 6.10+ (`invalidateRowsFilter` is
deprecated there) and `invalidateRowsFilter` before.

**`PopupWindow`** ([src/PopupWindow.cpp](src/PopupWindow.cpp))
Frameless, always-on-top `Qt::Tool` window (400×520, wider only when a big system font needs
it (`fitWidth`), rounded, painted in `paintEvent`). Holds a
clear button, a row of filter chips (checkable `QPushButton`s in a `QButtonGroup`, never
focused), a `QListView` over `HistoryFilterModel` in a `QStackedWidget` with an empty-state label
(its text depends on the filter), and a hint line. The clear button follows the filter
(`FilterChip::clearLabel`: "Clear all", "Clear text", "Clear images"; hidden on Pinned) and is
disabled when the filter shows no unpinned item (`updateEmptyState`). It keeps its space while
hidden and has a fixed width (its longest label), so switching filters never moves the layout. The list has
non-uniform item sizes and `ResizeMode::Adjust`, because card heights depend on the width the
text wraps in. All input goes through `eventFilter` → `handleKey` / `handleClick`; the
empty-state label is filtered too, or keys would do nothing while a filter is empty:
- Enter or click pastes; 1–9 (without Ctrl/Alt) pastes that row of the current filter; P
  toggles pin; Delete removes; Ctrl+Delete does what the clear button does (`requestClear`);
  Left/Right and Tab/Shift+Tab switch the filter; Esc hides. Up/Down/Page/Home/End go to the
  list; every other key is swallowed.
- `showPopup` always resets the filter to All, so card numbers match Ctrl+Alt+N.
- It emits `pasteRequested`, `pinToggleRequested`, `removeRequested`, `clearRequested(filter)`
  and never touches the store itself.
- While hidden, `setTextFont()` only remembers the font for `showPopup`: laying out a long history on
  every font size step froze the app. For the same reason the settings window offers at most 1000 items.
- `setTextFont()` is for the copied text, so only the list gets it (and the delegate keeps the info
  line at its usual size). The controls keep the system font: with a 20 pt setting they left room for
  two items. Both fonts are in the style sheet, which a styled widget needs; `event()` rebuilds it and
  refits the buttons when the system font changes (`ApplicationFontChange` never reaches
  `changeEvent()`).
- A mouse move repaints only the cards whose hover state changed, and every model reset
  clears the delegate's caches (`ItemDelegate::clearCache`).
- `activateRow` hides the popup **before** emitting `pasteRequested`, so focus returns to the
  target app before the paste keys are sent.
- It hides itself when it loses activation (click elsewhere), like Windows.
- A left-button press on an empty part (background, title, hint, the list below the cards) calls
  `QWindow::startSystemMove()` (`startDrag`), so the window manager moves the frameless window. It
  swallows the button release, so the drag ends at the first mouse move with no button held
  (`endDragIfReleased`; that is why the labels track the mouse), not at an Enter event, which can
  come before the drag starts. Losing the focus while `m_moving` hides the popup only once it hasn't
  moved for 500 ms: some window managers take the focus during a move, GNOME doesn't. The position
  is kept in `m_movedTo` for the session and used while any screen holds the whole popup.
- `showPopup` otherwise centres on the primary screen (under XWayland the cursor position is stale), then
  focuses via `X11Activation::activate`, retrying once after 150 ms.
- `m_lastRow` keeps the selection across model resets after a pin or delete.

**`ItemDelegate`** ([src/ItemDelegate.cpp](src/ItemDelegate.cpp))
Paints each row as a card, as tall as its content: number badge for rows 1–9 (the column is
kept on every card so content lines up), then the text word-wrapped with `QTextLayout` to at
most `PreviewLines` (3) lines (the first beside the buttons, the rest full width; only the first
1000 characters are laid out) or the thumbnail scaled into the column (at most
`ImageMaxHeight`, never enlarged, checkerboard behind transparency), then a dim info line
(age, image size, character count when truncated), and pin and delete buttons (`ButtonSize`
22). A text line is narrowed to leave room for the buttons while it is above their bottom edge.
`sizeHint` and `paint` use the same helpers (`contentArea`, `preview`, `thumbnailSize`) so
heights match what is painted. Both lay a card out in `layoutRect`: the list's width minus the
scroll bar whether or not it shows, so cards keep their height when the scroll bar appears
(the list would not lay them out again). The static `pinButtonRect` / `deleteButtonRect`,
applied to `layoutRect`, are the hit areas `PopupWindow::handleClick` uses, so painting and
click handling share one geometry. Wrapped text (500 items) and thumbnails smooth-scaled
once to the shown size and device pixel ratio (16 MiB) are cached per item id; the popup
clears both on every history change.

**`Theme`** ([include/Theme.h](include/Theme.h), [src/Theme.cpp](src/Theme.cpp))
Two palettes, `dark()` (Windows 11 clipboard look) and `light()`, including `onAccent` (text on
the selected chip) and the checkerboard colours. `colors()` is the one in use, switched with
`setDark()`. Painting code calls `Theme::colors()` every time it paints, so never cache a colour;
the popup's style sheet holds colour values, so `PopupWindow::applyTheme()` rebuilds it. Use
these colours instead of literals; `test_theme` checks that text on every background has a
contrast of at least 4.5.

**`SystemColorScheme`** ([src/SystemColorScheme.cpp](src/SystemColorScheme.cpp))
Reads `org.freedesktop.appearance color-scheme` from the XDG desktop portal and emits
`changed(dark)`. `start()` subscribes to `SettingChanged` first, then asks asynchronously
(`ReadOne`; `Read` only if the portal lacks `ReadOne`): at login D-Bus may still be starting the
portal, and a blocking call would hold up the app. An answer arriving after a change signal is
ignored. Used for
`appearance/theme=system`. Not `QStyleHints::colorScheme()`: Qt 6.4 lacks it, and under xcb it
depends on the platform theme. Portal value 1 = dark; 0 (GNOME's default) and 2 = light. With no
portal the app stays dark.

**`SettingsWindow`** ([src/SettingsWindow.cpp](src/SettingsWindow.cpp))
A form for every setting in the table below, plus "Reset to default". It only shows values
(`setValues(AppSettings)`, signals blocked) and reports edits (`changed(key, value)`). It must never
delete history by accident, because lowering a limit prunes the store for good:
- The limit boxes report on `editingFinished` (Enter, leaving the box) and when the window closes
  (`hideEvent`), not on each step, and not when only the window loses the focus (`m_windowLeft`): the
  number may be half typed. `ShowSettings` doesn't refill an open window for the same reason. All controls ignore the wheel (no focus from it either); it scrolls the form. `present()` puts the focus
  on Close, not on a limit. While "Reset to default" has the focus an edit waits: a reset replaces
  it, moving on without one saves it (`eventFilter`).
- `LimitBox` turns a number above the maximum into the maximum: `QSpinBox` refuses the last digit, so
  typing 2000 (or 20,000) would leave 200.
- A limit in the file above the usual range raises the box's maximum; showing it capped would make
  the next small edit prune down to the cap.
- The store may use a higher limit than the window shows: everything is kept while the file holds
  something that isn't a number, or it was changed by hand for the next start. A new limit that looks
  like a raise but deletes items (`Daemon::deletesUnexpectedly`) waits in `m_heldLimits` for
  `askDelete()`.
- `Daemon::requestReset` has it ask first (`askReset()`) when the default limits are lower than the
  ones the store uses (`open()`, never `exec()`: the daemon must keep running). A limit not
  saved yet waits in `m_heldLimits`, so saving other edits meanwhile (`ShowSettings`, `Quit`) can't
  prune. Quitting closes the question, which looks like "Cancel", so nothing is saved once
  `m_quitting` is set. `declineReset()` saves it and shows the saved values again: a limit typed but not entered
  goes back, as nobody expects "Cancel" to delete history.

It shows the look it sets: `setTextFont()` and `setOpacity()` get the same values as the popup's.
The font is used only by `CardExample`, one sample card painted by the popup's `ItemDelegate`, of
fixed height. Don't set it on the window: the window would outgrow small screens, and the font
size arrows would move away from the pointer. `fitToScreen()` opens the window at its full height, or
at the screen's with the form scrolling above the buttons. When the system font changes, the window
fits itself again and `PopupWindow::systemFontChanged` makes the daemon apply the text font anew
(`applyFont()`). The opacity is the window's own background.
Colours come from `paletteFor(Theme::colors())`; `applyTheme()` sweeps the new ones in with
`ThemeWipe` when the window is visible (its picture of the old theme is taken with the old palette
switched back on, as painting code uses `Theme::colors()`). `WindowStyle` (Fusion) is set on every
child, because the desktop's style ignores parts of the palette. It makes sliders go where they are clicked (a page
step is the whole 90–100 range) and turns off `SH_ComboBox_Popup`: Fusion's
menu-like drop-downs take their colours from the desktop's `QMenu` palette (dark lists in a light
window) and ignore `maxVisibleItems`. The font list leaves out per-script, emoji and symbol fonts and
names a font from several foundries once; a font in the file that isn't listed is added.

`Daemon::changeSetting` collects edits and `saveSettings()` (80 ms after the last one, and on
`Quit`) writes them to the documented file, which `lookup()` reads first, then reads back and
applies **only what was edited**: `applyMaxItems()` / `applyMaxImages()` for the limits,
`applyLook()` for the rest. An opacity change must not prune to a limit someone lowered in the
file for the next start. Reset writes the defaults instead of removing keys, which would bring back
values from an older settings file. The window opens from the popup's gear button
(`settingsRequested`), D-Bus `ShowSettings`, `--settings`, and the app grid's
`clipboard-linux-settings.desktop` (installed by CMake to `share/applications`, so both the .deb
and `install.sh` get it). Theme `system`: the `SystemColorScheme` handler is connected once and
checks `m_followSystem`; `start()` is idempotent, `isDark()` gives the last portal value, and until
there is one the theme stays as it is.

**`Release`**, **`UpdateChecker`**, **`UpdateInstaller`** ([src/Release.cpp](src/Release.cpp),
[src/UpdateChecker.cpp](src/UpdateChecker.cpp), [src/UpdateInstaller.cpp](src/UpdateInstaller.cpp))
The only code that goes online. `Release::parse` reads GitHub's "latest release" answer strictly: a
package counts only if it is for this Ubuntu version, has a SHA-256 and comes from this project's
releases; otherwise a click opens the release page. `UpdateChecker` asks at most once a day (an hourly
timer looks at the age of `~/.local/state/clipboard-linux/latest-release.json`, GitHub's last answer),
is silent on errors, and stays off while the app's version is unknown, as in `test_daemon`.
`UpdateInstaller` downloads to `~/.cache/clipboard-linux`, checks the hash and calls PackageKit's
`InstallFiles` on the system bus, all on one connection. Not `pkexec apt`: the package's postinst quits
this app, and apt as our child could die with it. `Daemon::installUpdate` decides between install
(only a copy apt knows, `installedFromPackage()`) and browser; after a failure, or when the password was
refused twice (PackageKit doesn't tell a closed dialog from a denied user), the next click goes to the
browser. Turning `update/check` off also stops a running download (`stopDownload()`). The file `updating-to` lets the new version report success after the restart.

**`Paster`** ([src/Paster.cpp](src/Paster.cpp))
Creates a virtual keyboard on `/dev/uinput` once at startup (the compositor needs time to notice
a new device). `paste()` opens the physical keyboards under `/dev/input/event*` (those with A
and Z keys), polls every 10 ms until Ctrl/Alt/Shift/Super are all released (at most 1500 ms),
waits 100 ms more, then presses and releases the configured keys. Without read access to
`/dev/input` (the `input` group) it cannot see held keys and just waits the full 1500 ms.
Without write access to `/dev/uinput`, `isAvailable()` is false and items are only copied.
Only `KEY_LEFTCTRL`, `KEY_LEFTSHIFT`, `KEY_V` and `KEY_INSERT` are registered with
`UI_SET_KEYBIT`; a new paste key combination must register its keys there too.

**`X11Activation`** ([src/X11Activation.cpp](src/X11Activation.cpp))
Sends `_NET_ACTIVE_WINDOW` with source "pager" and no timestamp. Qt's `activateWindow()` sends
a stale timestamp that GNOME's focus-stealing prevention rejects. Does nothing outside X11.

## D-Bus API

Service `io.github.afsartanvir.ClipboardLinux`, object `/ClipboardLinux`, interface
`io.github.afsartanvir.ClipboardLinux` (constants in [include/Daemon.h](include/Daemon.h)).
Methods are the `Q_SCRIPTABLE` public slots, exported with `ExportScriptableSlots`, and use
PascalCase by D-Bus convention:

| Method | Args → result | Effect |
|---|---|---|
| `Toggle` | — | show or hide the popup |
| `Show` | — | show the popup |
| `PasteIndex` | `int number` → `bool` | paste item `number` (1 = newest); `false` if there is no such item |
| `ClearAll` | — | remove all unpinned items |
| `ShowSettings` | — | hide the popup, open the settings window |
| `Quit` | — | quit the daemon |

The same names are hard-coded in the `DBUS_CALL` string of
[packaging/gnome-shortcuts.py](packaging/gnome-shortcuts.py) and in the client code in
`main.cpp`. Renaming a method or the service breaks the installed GNOME shortcuts, so change
them together (users must re-run `install.sh`, or `clipboard-linux-shortcuts install`).

On start, the daemon runs `clipboard-linux-shortcuts install` (next to its binary, GNOME only)
when `~/.local/state/clipboard-linux/notification-shortcut-changes` is missing: that file is
written by every finished shortcut install, so a .deb user gets the shortcuts without a setup step.

**Single instance:** `Daemon::start()` claims the service name before opening the database;
if the name is taken, it logs "already running" and `main` exits with 1.

## Database

`~/.local/share/clipboard-linux/history.db`, WAL mode with `journal_size_limit` 4 MiB (one
large image must not leave the WAL file big), `auto_vacuum = INCREMENTAL` (FULL would move
megabytes of other images on every commit that deletes one; `reclaimSpace()` shrinks the file
once a lot is free), set up in `HistoryStore::open()`. Only the user can read the folder (0700) and the
files (0600); `open()` also corrects installs from before 0.4.0. Schema version 1
(`PRAGMA user_version`):

```sql
CREATE TABLE IF NOT EXISTS items (
  id         INTEGER PRIMARY KEY AUTOINCREMENT,
  content    TEXT    NOT NULL,           -- the text; '' for images
  hash       TEXT    NOT NULL UNIQUE,    -- SHA-256 hex of the UTF-8 text, or 'image:' + pixel hash
  pinned     INTEGER NOT NULL DEFAULT 0,
  created_at INTEGER NOT NULL,           -- ms since epoch; refreshed on re-copy
  -- added by version 1:
  kind       INTEGER NOT NULL DEFAULT 0, -- 0 text, 1 image
  width      INTEGER NOT NULL DEFAULT 0, -- image size in pixels
  height     INTEGER NOT NULL DEFAULT 0,
  thumbnail  BLOB,                       -- at most 720x280, PNG
  image      BLOB                        -- the full image, PNG
);
CREATE INDEX IF NOT EXISTS items_created_at ON items(created_at DESC);
```

`open()` creates the version 0 table (0.1/0.2 had no version) and `migrate()` upgrades it in
one transaction: version 0 → 1 appends the five columns (BLOBs last, so reading the list never
loads image pages, and the thumbnail before the image, so loading it doesn't walk through the
image's pages), then turns on `auto_vacuum` with a one-time `VACUUM` (quick while the
history is text only; a failure there only logs). Older versions of the app still open a
version 1 database; they show images as empty cards. Any further schema change adds a step
to `migrate()`, bumps `SchemaVersion`, and gets a test like `upgradesTextOnlyDatabase`.

## Settings

`~/.config/clipboard-linux/clipboard-linux.conf`, read in the `Daemon` constructor and again
after edits in the settings window (`saveSettings()`); a hand edit of the file needs a
restart. Builds made before the organization name was set read
`~/.config/Unknown Organization/clipboard-linux.conf` instead, so `lookup()` in `Daemon.cpp`
tries the new file, the old file (and the old organization-wide
`~/.config/Unknown Organization.conf`), Qt's organization-wide `~/.config/clipboard-linux.conf`,
then the system-wide files (`/etc/xdg/...`); the first file that has the key decides, and
without one the caller's default applies. A key deleted from the new file therefore comes back
from the old file until that file is deleted. No file is ever moved or rewritten. If the
caller's `isValid` check rejects the deciding value, it is reported, lower files are not used
(so a typo can't bring back an older value) and `Lookup::rejected` lets the caller pick a safe
fallback: `maxItemsSetting()` keeps all history, `maxImagesSetting()` stops saving images
without deleting any, `autoPasteSetting()` turns pasting off. Read new settings through
`setting()` or `lookup()` too. The path
depends on the organization and application names set in `setAppInfo()`; changing either moves
users' settings. `uninstall.sh --purge` deletes this folder, the history folder, the state
folder, `~/.config/clipboard-linux.conf` and the old `Unknown Organization` settings files (honouring `XDG_CONFIG_HOME`,
`XDG_DATA_HOME`, `XDG_STATE_HOME`; as the XDG spec says, the scripts ignore relative
values). `install.sh` and `uninstall.sh` also put the autostart entry under `XDG_CONFIG_HOME`.
Both scripts first run `packaging/stop-daemon.sh`, which asks the daemon to quit over D-Bus
and waits for its name to go, resending Quit (a daemon still starting up owns its name before
it takes commands) and giving up after about 10 s so a hung daemon or bus can't block. It only
uses D-Bus: exit 0 = gone (or not running), 1 = still running, 2 = can't tell (no `gdbus`, or no
session bus, e.g. over SSH). On 1 or 2 install stops with a message, and
`uninstall.sh --purge` refuses before removing anything. Known limit: right after login a
daemon that autostart has launched but that hasn't claimed its D-Bus name yet counts as not
running, so the scripts can race it.

| Key | Default | Meaning |
|---|---|---|
| `history/maxItems` | `100` | unpinned items to keep; numbers below 1 mean 1. A value that isn't a number is reported (`Daemon: ignoring invalid …`) and nothing is pruned until it is fixed |
| `history/maxImages` | `25` | unpinned images to keep (they also count toward `maxItems`); `0` = images are not read or saved. A value that isn't a number is reported, no images are saved and none are pruned (a typo must not start keeping screenshots someone turned off) |
| `paste/auto` | `true` | `false` = only put the item on the clipboard. Accepts true/false, 1/0, yes/no, on/off; anything else counts as off |
| `paste/keys` | `ctrl+v` | `ctrl+v`, `ctrl+shift+v` (terminals) or `shift+insert`; anything else falls back to `ctrl+v` |
| `appearance/opacity` | `100` | popup background opacity in percent; moved into 90–100 (`Theme::clampOpacity`; GNOME doesn't blur behind X11 windows, so lower leaves text on the background under a contrast of 4.5). Cards stay opaque. Not a number: reported, opaque |
| `appearance/fontFamily` | empty | font of the copied text (the popup's list; its controls keep the system font); empty = the app's default (system) font. A family that isn't installed (`QFontDatabase::hasFamily()`) is reported and ignored |
| `appearance/fontSize` | `0` | size of the copied text in points, moved into 8–20 (`Theme::font`); `0` or less = the default size. Not a number: reported, default size |
| `appearance/theme` | `dark` | `dark`, `light` or `system` (follows GNOME's Appearance setting while running); anything else is reported and means dark |
| `update/check` | `true` | ask GitHub once a day for a newer version; `false` = never go online. Same words as `paste/auto`; anything else counts as off |

A new setting should be read in `applyLook()` (or, if applying it can delete something, in its own
function called from `saveSettings()` only when its key was edited), get a control and a default in
`SettingsWindow`/`AppSettings` (and `currentSettings()`, `resetSettings()`), and be documented in the
README's Settings section.

## Why the Wayland workarounds exist (don't "simplify" them away)

Wayland blocks three things a clipboard manager needs:

1. **Reading every copy in the background.** GNOME only lets the focused Wayland window read
   the clipboard, so the daemon runs through XWayland (`QT_QPA_PLATFORM=xcb`), where clipboard
   changes are shared. Switching to the native `wayland` platform stops history recording.
2. **Global shortcuts.** Apps can't grab keys on Wayland, so
   [packaging/gnome-shortcuts.py](packaging/gnome-shortcuts.py) registers GNOME custom shortcuts
   (Super+V → `Toggle`, Ctrl+Alt+1…9 → `PasteIndex n`) that call the daemon with `gdbus`. It
   removes Super+V from GNOME's notification list (`toggle-message-tray`) and adds Super+M only
   if removing Super+V left the list empty. The order matters:
   first the planned changes are written to `….pending`, then the shortcuts are listed and the
   Ctrl+Alt keys assigned, then Super+V is freed and, a second later and once more, assigned; at the
   end the pending record becomes the final one. GNOME refuses a key that is still in use, without
   saying so, and asks again only when the setting changes, so otherwise Super+V could stay dead until
   the next login; for the same reason a key that is already set is cleared and set again. An install
   that didn't finish leaves only the pending record: the app tries again at its next start, and
   uninstall can undo it. It records what it changed (`removed <Super>v`,
   `added <Super>m`) in `~/.local/state/clipboard-linux/notification-shortcut-changes`
   (`XDG_STATE_HOME`, kept apart from the settings so resetting them doesn't lose it); the file
   is written even when empty. `uninstall` undoes only the recorded changes, so the user's own
   bindings stay. Upgrading over an install that predates the record counts as "removed
   Super+V", as that version's uninstall always restored it (whether it added Super+M is
   unknown, so Super+M is left alone). If the record can't be read, install leaves it untouched
   and uninstall treats it as missing; if it can't be written, the script warns and carries on. With no record at
   all, uninstall puts Super+V back only if our shortcuts were still installed (so running it
   twice, or without installing, changes nothing). GNOME's default list is Super+V and Super+M, so on a
   stock setup install drops Super+V and uninstall puts it back.
   The script keeps the user's own custom shortcuts and is safe to run twice.
3. **Pasting into another app.** Apps can't send keys to other windows, so `Paster` uses a
   `/dev/uinput` virtual keyboard. Access comes from the udev rule
   [packaging/60-clipboard-linux-uinput.rules](packaging/60-clipboard-linux-uinput.rules)
   (`uaccess` tag: only the active session's user).

Plus a focus fix: `X11Activation` exists because GNOME otherwise only flashes the popup instead
of focusing it.

## Testing

- Unit tests cover `HistoryStore` and the theme palettes
  ([tests/test_theme.cpp](tests/test_theme.cpp): mode parsing, switching, text contrast, fonts,
  portal values). The store tests are in
  [tests/test_history_store.cpp](tests/test_history_store.cpp) (`QTEST_GUILESS_MAIN`, a fresh
  SQLite file per test in a `QTemporaryDir`). Existing cases: `addsNewestFirst`,
  `ignoresBlankText`, `duplicateMovesToTop`, `capsUnpinnedButKeepsPinned`,
  `clearUnpinnedKeepsPinned`, `removeDeletesOneItem`, `survivesReopen`, `addsImage`,
  `keepsGivenPng`, `textHasNoImageData`, `thumbnailIsSmall`, `duplicateImageMovesToTop`,
  `ignoresNullImage`, `capsImagesButKeepsPinned`, `imagesCountTowardMaxItems`,
  `zeroMaxImagesSavesNone`, `imageSurvivesReopen`, `upgradesTextOnlyDatabase`,
  `pruningImagesKeepsText`, `setMaxImagesPrunes`, `refusesHugeImageBeforeDecoding`,
  `refusesPngOverByteLimit`, `storesOtherFormatsAsPng`, `keepsCopyOrder`,
  `dropsImageCopiedBeforeClear`, `clearsOneKind`, `givesSpaceBackAfterClear`, `emitsChanged`.
  Test images are built in code (`testImage`, `noiseImage`), never read from disk.
- Tests that depend on ordering sleep a few ms (`QThread::msleep(2)`) between adds, because
  order comes from millisecond timestamps.
- Any change to `HistoryStore` behaviour needs a test here.
- [tests/test_settings_window.cpp](tests/test_settings_window.cpp) and
  [tests/test_popup_window.cpp](tests/test_popup_window.cpp) run on Qt's offscreen platform. The
  first sets up a dark desktop palette like GTK's, or theme bugs in drop-downs don't show.
- [tests/test_daemon.cpp](tests/test_daemon.cpp) checks what settings edits do to the history and
  the theme. CTest runs it in `dbus-run-session` with a temporary `HOME`; never run it on the
  session's own bus, where the installed app owns the name.
- [tests/test_updates.cpp](tests/test_updates.cpp) uses a local HTTP server and a fake PackageKit on
  a private bus. Tests never go online. Don't use raw strings with `//` in test files: moc then
  misses the classes below them.
- [tests/test_shortcuts.py](tests/test_shortcuts.py) tests the GNOME shortcut installer with a stand-in
  for `gsettings`, so it never changes the real keybindings.
- The watcher and paste paths have no automated tests; they need a real GNOME
  Wayland session to check by hand (copy text and a screenshot, Super+V, pick an item, see it
  pasted; ← → through the filters). Whether GNOME mirrors image copies between Wayland apps
  and XWayland is part of that check. Say so
  when a change can't be verified in the current environment.

## Conventions

- **Style:** Qt conventions: `m_` member prefix, `QStringLiteral` for string literals,
  `QLatin1String` for comparisons, `#pragma once`, helpers in an anonymous namespace at the top
  of the `.cpp`, `constexpr` named constants for sizes and timings (prefer them in new code;
  layout margins and stylesheet pixel values are still literals). 4-space indent, braces on
  their own line for classes and functions.
- **Comments** explain *why* (platform quirks, ordering constraints), not what the code does.
  Each class header starts with a short comment on its purpose.
- **Errors:** log with `qWarning("Class: …")` and degrade gracefully (e.g. no uinput → copy
  only); don't throw.
- **Ownership:** `Daemon` holds its components by value; widgets are parented to Qt objects.
- **Commits:** Conventional Commits with a scope: `feat(store): …`, `fix(ui): …`,
  `feat(paste): …`, `feat(dbus): …`, `feat(watcher): …`, `feat(packaging): …`, `build: …`,
  `docs: …`. Imperative, lower-case subject; the body explains why.
- User-visible changes (keys, settings, CLI options, install steps) also update
  [README.md](README.md).

## Don't

- Don't run `install.sh`, `uninstall.sh` or `packaging/gnome-shortcuts.py` unless asked: they
  use `sudo`, install a udev rule, and change the user's GNOME keybindings.
- Don't delete or rewrite `~/.local/share/clipboard-linux/history.db`; it is the user's real
  clipboard history. Tests use temporary databases.
- Don't store clipboard content marked secret, and don't log clipboard content.
- Don't commit `build/`, `doc/` or `compile_commands.json` (all gitignored).
