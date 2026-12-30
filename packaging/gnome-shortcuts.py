#!/usr/bin/env python3
"""Add or remove the GNOME keyboard shortcuts for clipboard-linux.

    clipboard-linux-shortcuts install     Super+V and Ctrl+Alt+1..9
    clipboard-linux-shortcuts uninstall   remove them and undo what install changed on
                                          GNOME's notification-list shortcut

(Installed as clipboard-linux-shortcuts; packaging/gnome-shortcuts.py in the source.)

GNOME on Wayland does not let apps grab global shortcuts, so we register
"custom shortcuts" (the same as Settings > Keyboard > Custom Shortcuts)
that call the running app over D-Bus.
"""
import ast
import fcntl
import os
import signal
import subprocess
import sys
import time

MEDIA_KEYS = "org.gnome.settings-daemon.plugins.media-keys"
CUSTOM = MEDIA_KEYS + ".custom-keybinding"
BASE_PATH = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/"
OUR_PREFIX = BASE_PATH + "clipboard-linux-"

SHELL_KEYS = "org.gnome.shell.keybindings"
MESSAGE_TRAY = "toggle-message-tray"  # GNOME binds Super+V to the notification list

def xdg_dir(variable, default):
    """An XDG base folder; relative values are ignored, as the XDG spec requires."""
    value = os.environ.get(variable, "")
    return value if os.path.isabs(value) else os.path.expanduser(default)


# Records what install changed on the notification list ("removed <Super>v",
# "added <Super>m"), so uninstall undoes only that and keeps the user's own
# bindings. Kept in the state folder, apart from the settings, so resetting
# the settings does not lose it. The app also checks that this file exists to
# know the shortcuts were set up, so it adds them only on its first run.
STATE_DIR = os.path.join(xdg_dir("XDG_STATE_HOME", "~/.local/state"), "clipboard-linux")
TRAY_MARKER = os.path.join(STATE_DIR, "notification-shortcut-changes")
# The same record while an install is at work. If it doesn't finish, the app
# tries again at its next start, and nothing about the changes is lost.
PENDING = TRAY_MARKER + ".pending"

DBUS_CALL = ("gdbus call --session --dest io.github.afsartanvir.ClipboardLinux "
             "--object-path /ClipboardLinux "
             "--method io.github.afsartanvir.ClipboardLinux.")

SHORTCUTS = [("toggle", "Clipboard history", "<Super>v", DBUS_CALL + "Toggle")] + [
    (f"paste-{n}", f"Paste clipboard item {n}", f"<Control><Alt>{n}", DBUS_CALL + f"PasteIndex {n}")
    for n in range(1, 10)
]


def gsettings(*args):
    return subprocess.run(["gsettings", *args], check=True, text=True, capture_output=True,
                          timeout=10, env={**os.environ, "LC_ALL": "C"}).stdout.strip()


def get_list(schema, key):
    value = gsettings("get", schema, key)
    if value.startswith("@as "):
        value = value[len("@as "):]
    return list(ast.literal_eval(value))


UNREADABLE = "unreadable"
RELEASE_SECONDS = (1, 3)


def read_marker():
    """The recorded changes, None if there is no record, or UNREADABLE."""
    for path in (PENDING, TRAY_MARKER):
        try:
            with open(path) as f:
                return {line.strip() for line in f if line.strip()}
        except FileNotFoundError:
            pass
        except OSError as e:
            print(f"Warning: cannot read {path}: {e}", file=sys.stderr)
            return UNREADABLE
    return None


def write_pending(changes):
    os.makedirs(STATE_DIR, exist_ok=True)
    with open(PENDING + ".new", "w") as f:
        f.write("".join(f"{c}\n" for c in sorted(changes)))
    os.replace(PENDING + ".new", PENDING)
    # No longer finished, until this install is.
    if os.path.exists(TRAY_MARKER):
        os.remove(TRAY_MARKER)


def set_list(schema, key, items):
    gsettings("set", schema, key, "[" + ", ".join(f"'{i}'" for i in items) + "]" if items else "@as []")


def assign_key(path, binding):
    schema = f"{CUSTOM}:{path}"
    value = f"'{binding}'"
    try:
        # GNOME asks for a key only when the setting changes. Clearing it first
        # lets a second install get back a key that was refused before.
        if gsettings("get", schema, "binding") == value:
            gsettings("set", schema, "binding", "''")
    finally:
        gsettings("set", schema, "binding", value)
    # gsettings reports success even when the session is gone and nothing was
    # saved. Stopping here leaves the record pending, so the app tries again.
    if gsettings("get", schema, "binding") != value:
        raise RuntimeError(f"the shortcut {binding} was not saved")


def notification_keys():
    """The notification list's shortcuts, or None on a desktop without GNOME Shell."""
    try:
        return get_list(SHELL_KEYS, MESSAGE_TRAY)
    except subprocess.CalledProcessError as e:
        if not e.stderr.startswith("No such"):  # schema or key
            raise
        print(f"Warning: cannot read the notification list's shortcut: {e.stderr}", file=sys.stderr)
        return None


def install():
    existing = get_list(MEDIA_KEYS, "custom-keybindings")
    was_installed = any(p.startswith(OUR_PREFIX) for p in existing)
    before = notification_keys() or []
    removed_super_v = any(b.lower() == "<super>v" for b in before)
    tray = [b for b in before if b.lower() != "<super>v"]
    added_super_m = removed_super_v and not tray
    if added_super_m:
        tray = ["<Super>m"]

    # Before anything is changed, and merged with an earlier install's.
    # Written even when empty: it tells uninstall this install kept a record.
    recorded = read_marker()
    pending = False
    if recorded == UNREADABLE:
        print("Warning: leaving that record as it is.", file=sys.stderr)
    else:
        changes = set(recorded or ())
        if recorded is None and was_installed:
            # Upgrading from a version that kept no record (or the record was
            # deleted). That version's uninstall always gave Super+V back, so
            # keep doing that. Whether it added Super+M is unknown, so leave
            # Super+M alone.
            changes.add("removed <Super>v")
            print("Note: no record of the previous install's shortcut changes was found; "
                  "uninstall will give Super+V back to the notification list.")
        if removed_super_v:
            changes.add("removed <Super>v")
        if added_super_m:
            changes.add("added <Super>m")
        try:
            write_pending(changes)
            pending = True
        except OSError as e:
            print(f"Warning: cannot write {PENDING}: {e}; uninstall may not undo this "
                  "install's changes to the notification-list shortcut.", file=sys.stderr)

    # Listed before they are filled in, as uninstall clears only listed ones.
    paths = [p for p in existing if not p.startswith(OUR_PREFIX)]
    paths += [f"{OUR_PREFIX}{slug}/" for slug, *_ in SHORTCUTS]
    set_list(MEDIA_KEYS, "custom-keybindings", paths)
    for slug, name, _, command in SHORTCUTS:
        schema = f"{CUSTOM}:{OUR_PREFIX}{slug}/"
        gsettings("set", schema, "name", f"'{name}'")
        gsettings("set", schema, "command", f"'{command}'")

    # Super+V comes last: the others don't depend on the notification list.
    for slug, _, binding, _ in SHORTCUTS[1:]:
        assign_key(f"{OUR_PREFIX}{slug}/", binding)
    waits = (0,)
    if tray != before:
        set_list(SHELL_KEYS, MESSAGE_TRAY, tray)
        # GNOME refuses a key that is in use, doesn't say so, and doesn't ask
        # again until the next login. So give it time to let go of Super+V, and
        # assign it once more in case it was slow.
        waits = RELEASE_SECONDS
    slug, _, binding, _ = SHORTCUTS[0]
    for seconds in waits:
        time.sleep(seconds)
        assign_key(f"{OUR_PREFIX}{slug}/", binding)

    if pending:
        os.replace(PENDING, TRAY_MARKER)
    print("Shortcuts installed: Super+V opens the history, Ctrl+Alt+1..9 paste item 1..9.")
    print("The notification list is now on: " + (", ".join(tray) or "no shortcut"))


def uninstall():
    paths = get_list(MEDIA_KEYS, "custom-keybindings")
    was_installed = any(p.startswith(OUR_PREFIX) for p in paths)
    for path in paths:
        if path.startswith(OUR_PREFIX):
            gsettings("reset-recursively", f"{CUSTOM}:{path}")
    set_list(MEDIA_KEYS, "custom-keybindings", [p for p in paths if not p.startswith(OUR_PREFIX)])

    before = notification_keys()
    tray = before or []
    recorded = read_marker()
    if isinstance(recorded, set):
        if "added <Super>m" in recorded:
            tray = [b for b in tray if b.lower() != "<super>m"]
        restore_super_v = "removed <Super>v" in recorded
    else:
        # No usable record: installed by a version that kept none, which took
        # Super+V. If our shortcuts are gone too, there is nothing to undo.
        restore_super_v = was_installed
    if restore_super_v and not any(b.lower() == "<super>v" for b in tray):
        tray = ["<Super>v"] + tray
    if before is not None and tray != before:
        set_list(SHELL_KEYS, MESSAGE_TRAY, tray)
    try:
        kept = [path for path in (PENDING, TRAY_MARKER) if os.path.exists(path)]
        for path in kept:
            os.remove(path)
        if kept:
            os.rmdir(STATE_DIR)
    except OSError:
        pass  # folder not empty, or nothing we can do

    print("Shortcuts removed. The notification list is on: " + (", ".join(tray) or "no shortcut"))


if __name__ == "__main__":
    action = sys.argv[1] if len(sys.argv) > 1 else ""
    if action in ("install", "uninstall"):
        # One at a time: the app may still be installing in the background.
        # Locks the home folder, as that needs no file of its own.
        try:
            home = os.open(os.path.expanduser("~"), os.O_RDONLY)
            fcntl.flock(home, fcntl.LOCK_EX)
        except OSError:
            pass  # a file system without locks
        # A logout or a closed terminal must not stop this halfway, with a key
        # cleared or a change not recorded. It takes a few seconds.
        for ignored in (signal.SIGHUP, signal.SIGINT, signal.SIGTERM):
            signal.signal(ignored, signal.SIG_IGN)
        try:
            install() if action == "install" else uninstall()
        except (subprocess.SubprocessError, OSError, RuntimeError) as e:
            sys.exit(f"Error: could not {action} the shortcuts: {getattr(e, 'stderr', None) or e}")
    else:
        print(__doc__.strip())
        sys.exit(2)
