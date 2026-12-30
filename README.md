# ClipBoard for Linux

A clipboard history manager for Linux (GNOME on Wayland), inspired by the Windows **Win + V** clipboard.

> **Beta:** it works, but has been tested on only a few machines so far.
> Please report problems in [Issues](https://github.com/AfsarTanvir/ClipBoard-for-Linux/issues).

<p align="center">
  <img src="screenshots/images-popup-all.png" alt="The clipboard history popup, opened with Super + V" width="380">
</p>

Your history, including copied pictures and screenshots, stays on your computer. The app goes online
only to look for a new version once a day, which you can [turn off](#updates).

## Features

- Clipboard history that survives reboots (SQLite)
- Images too: screenshots and copied pictures show as thumbnails and paste back as pictures
- **Super + V** opens the history popup
- Filter the popup to **All**, **Text**, **Images** or **Pinned**
- Navigate with the mouse wheel or arrow keys; paste with **Enter** or a click
- **1–9** in the popup pastes that item immediately
- **Ctrl + Alt + 1 … 9** pastes item 1–9 without opening the popup
- Pin items so they are never removed
- Delete a single item, or clear the unpinned items (all of them, or only text or only images)
- Duplicate copies are merged and moved to the top
- Copies marked secret by password managers are never stored
- Copied files (Ctrl + C in Files) are skipped; only text and pictures are kept

## Install (Ubuntu)

For Ubuntu **24.04** or **26.04** with the GNOME desktop.

1. Open the [**latest release**](https://github.com/AfsarTanvir/ClipBoard-for-Linux/releases/latest)
   and download the `.deb` for your Ubuntu version: click its name in the release notes, or under
   **Assets** at the bottom of the page. Not sure which version you have? Run `lsb_release -r`.

   | Your Ubuntu | File |
   |---|---|
   | 24.04 | `clipboard-linux_<version>_ubuntu24.04_amd64.deb` |
   | 26.04 | `clipboard-linux_<version>_ubuntu26.04_amd64.deb` |

   On another Ubuntu version? These packages are made and tested only for 24.04 and 26.04.
   [Open an issue](https://github.com/AfsarTanvir/ClipBoard-for-Linux/issues/new) with the
   output of `lsb_release -d` and we'll help you get it running.

2. Open your **Downloads** folder and double-click the file. App Center opens it: click
   **Install** and enter your password.

   Searching App Center won't find clipboard-linux. It isn't in the Ubuntu store, so it has to
   be opened from the downloaded file.

   If App Center doesn't open the file, install it from a terminal instead, from the folder you
   downloaded it to (keep the `./`):

   ```bash
   cd ~/Downloads   # go to the folder where you downloaded the file
   sudo apt install ./clipboard-linux_*_ubuntu24.04_amd64.deb
   ```

   A last line saying that the download "is performed unsandboxed as root" is only a notice: the
   app is installed.

That's all: there is nothing to set up. The app starts right away and starts again
automatically every time you log in, including after a restart or shutdown. Copy some text or
take a screenshot and press **Super + V**.

It runs in the background with no window. The first time it runs, it adds the
keyboard shortcuts (**Super + V**, **Ctrl + Alt + 1 … 9**) and moves GNOME's notification list
from Super + V to **Super + M**.
If Super + V does nothing, run `clipboard-linux-shortcuts install` (as yourself, not sudo).

**Update:** install the newer `.deb` the same way (double-click, **Install**). The running app is
restarted on the new version; your history, pinned items, settings and shortcuts are kept.

If you installed from source with `install.sh` before, installing the `.deb` replaces that copy:
its login entry and its programs in `~/.local/bin` are renamed to `….replaced-by-deb` (not
deleted), so only the installed version runs. Your history and settings are kept.

**Uninstall:**

```bash
clipboard-linux-shortcuts uninstall     # give Super+V back to GNOME (run as yourself, not sudo)
sudo apt remove clipboard-linux
```

Your history stays in `~/.local/share/clipboard-linux`; delete that folder to remove it too. Do that
also if you cleared a big history right before: the app may not have wiped all of it from the disk yet.

## Build from source

Tested target: Ubuntu 26.04, GNOME 50, Wayland.

```bash
sudo apt install build-essential cmake pkg-config qt6-base-dev libqt6sql6-sqlite libxcb1-dev
./install.sh
```

`install.sh` asks for `sudo` once, to install a udev rule that lets your desktop session use
`/dev/uinput` (needed for automatic pasting). It also:

- installs the app to `~/.local/bin/clipboard-linux`
- starts it at login (`~/.config/autostart/clipboard-linux.desktop`, or under `$XDG_CONFIG_HOME` if set)
- adds the GNOME shortcuts, and takes **Super + V** away from GNOME's notification list (it gets
  **Super + M** if no other shortcut is left; GNOME's default already has Super + M)

To remove everything: `./uninstall.sh` (add `--purge` to also delete your history and settings).
Both scripts stop the running app first. If it doesn't quit within about 10 seconds, `install.sh`
stops and asks you to log out and in (or end it) and run it again, and `--purge` removes
nothing until the app is gone. Run them from a terminal inside your desktop session (they
need `gdbus`, which GNOME includes).
Uninstalling undoes what the installer changed on GNOME's notification-list shortcut: it gives
Super + V back if the installer took it, and removes Super + M only if the installer added it.

Earlier builds read their settings from `~/.config/Unknown Organization/clipboard-linux.conf`
(and `~/.config/Unknown Organization.conf`) by mistake. Those files are still used for any
setting missing from the file above, so upgrading keeps your settings; move them over and
delete them when convenient. If a setting in the file above can't be read, the older files are
not used for it: `maxItems` then keeps all history and `auto` turns pasting off.

## Usage

| Action | Keyboard | Mouse |
|---|---|---|
| Open / close the popup | Super + V, Esc | – |
| Move | ↑ ↓ PgUp PgDn Home End | Wheel |
| Show All / Text / Images / Pinned | ← →, Tab | The buttons at the top |
| Paste the selected item | Enter, or 1–9 | Click |
| Pin / unpin | P | Pin button |
| Remove one item | Delete | ✕ button |
| Clear the unpinned items shown | Ctrl + Delete | "Clear all" / "Clear text" / "Clear images" |
| Paste item N directly | Ctrl + Alt + N | – |
| Open the settings | – | ⚙ button |
| Install an update, if there is one | U | "↑ Update" button |
| Move the popup | – | Drag an empty part (it reopens there until the app restarts) |

The popup always opens on **All**, so the numbers on the cards are the ones Ctrl + Alt + N
pastes. In another filter, 1–9 paste the items as numbered there, and clearing removes only
that kind (in **Text**, only text). Pinned items are never cleared; `--clear-all` clears every
unpinned item.

Command line (talks to the running app):

```bash
clipboard-linux                 # start the background service
clipboard-linux --paste 2       # paste item 2
clipboard-linux --clear-all
clipboard-linux --quit
clipboard-linux --settings      # open the settings window (starts the app if needed)
```

## Settings

Open **Clipboard Settings** from the app grid, the ⚙ button in the popup, or
`clipboard-linux --settings`. Changes apply at once (the two history limits
when you press Enter or leave the box, as lowering them deletes old items). **Reset to default** puts
every setting back, and asks first if that would lower those limits. An example under
**Font size** shows how copied text will look.

The window saves to `~/.config/clipboard-linux/clipboard-linux.conf`. You can also edit that
file by hand (restart the app afterwards):

```ini
[history]
maxItems=100         ; unpinned items to keep (minimum 1; not a number: all kept)
                     ; the window offers up to 1000: far more make the popup slow to open
maxImages=25         ; unpinned images to keep, also counted in maxItems
                     ; (0 = don't save images; not a number: none saved, none deleted)

[paste]
auto=true            ; false = only copy, you press Ctrl+V yourself
                     ; (true/false, yes/no, on/off, 1/0; anything else means off)
keys=ctrl+v          ; ctrl+v | ctrl+shift+v (terminals) | shift+insert

[appearance]
theme=dark           ; dark | light | system (follows Settings > Appearance, also
                     ; when you switch it later; anything else means dark)
opacity=100          ; popup background in percent, 90-100 (cards stay solid)
fontFamily=          ; font of the copied text; empty = the system font; a font that
                     ; isn't installed is ignored
fontSize=0           ; size of the copied text in points, 8-20; 0 = the system size

[update]
check=true           ; ask GitHub once a day for a new version; false = never go online
                     ; (same words as paste/auto; anything else means false)
```

Images are stored as PNG in the history database: a screenshot usually takes 0.1–5 MB, so 25
of them can add up to about 100 MB. Pictures larger than 50 megapixels or 32 MB are not saved.
When images are removed, the file gives the space back once a few megabytes are free.

## Updates

Once a day the app asks GitHub whether there is a newer version. If there is, the popup shows an
**↑ Update** button. A click downloads the package for your Ubuntu version, checks it against its
SHA-256 checksum, and installs it after you enter your password. The app then restarts by itself;
your history and settings stay.

If the app wasn't installed from the `.deb`, or there is no package for your system, the button opens
the download page instead.

The request contains only the app's name and version, never anything you copied. Like every website,
GitHub sees your IP address. To turn it off, untick **Check for new versions once a day** in the
settings; the app then never goes online.

## How it works on Wayland

Wayland deliberately blocks three things a clipboard manager needs, so each one has a workaround:

| Need | Workaround |
|---|---|
| Read every copy in the background | The app runs through XWayland (`QT_QPA_PLATFORM=xcb`), where GNOME shares clipboard changes |
| Global shortcuts | GNOME custom shortcuts call the app over D-Bus (`gdbus call …`) |
| Paste into the other app | A virtual keyboard on `/dev/uinput` presses Ctrl+V |

## Development

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/clipboard-linux
```

Build the `.deb` packages (needs Docker; one per Ubuntu release, written to `dist/`):

```bash
packaging/build-deb-docker.sh            # Ubuntu 24.04 and 26.04
packaging/build-deb-docker.sh 24.04      # one release
packaging/build-deb.sh                   # only for the Ubuntu you're running (needs dpkg-dev)
```

Tech stack: C++20 · Qt 6 (Widgets, SQL, D-Bus) · SQLite · libxcb · Linux uinput

## License

Copyright (C) 2026 Afsar Tanvir and contributors.

ClipBoard for Linux is free software, released under the
[GNU General Public License v3.0](LICENSE) (GPL-3.0-only). You may use, study, change and share
it. If you share or sell a changed or unchanged copy, you must keep this copyright notice and
provide the full source code under the same license.
