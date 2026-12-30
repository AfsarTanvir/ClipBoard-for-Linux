#!/usr/bin/env python3
"""Tests packaging/gnome-shortcuts.py against a stand-in for gsettings.

Never touches the real GNOME settings: every gsettings call goes to a dict.
"""
import importlib.util
import os
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "packaging", "gnome-shortcuts.py")


class Killed(BaseException):
    """The script was stopped, e.g. by a logout."""


class Shortcuts(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        old = os.environ.get("XDG_STATE_HOME")
        self.addCleanup(lambda: os.environ.pop("XDG_STATE_HOME") if old is None
                        else os.environ.__setitem__("XDG_STATE_HOME", old))
        os.environ["XDG_STATE_HOME"] = folder.name

        spec = importlib.util.spec_from_file_location("gnome_shortcuts", SCRIPT)
        self.script = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.script)
        self.script.gsettings = self.gsettings
        self.script.RELEASE_SECONDS = (0, 0)
        self.script.print = lambda *args, **kwargs: None

        self.tray = (self.script.SHELL_KEYS, self.script.MESSAGE_TRAY)
        self.paths = (self.script.MEDIA_KEYS, "custom-keybindings")
        self.toggle = (f"{self.script.CUSTOM}:{self.script.OUR_PREFIX}toggle/", "binding")
        self.settings = {self.tray: "['<Super>v', '<Super>m']", self.paths: "['/mine/']"}
        self.no_shell = False   # no GNOME Shell, so no notification list
        self.session_gone = False  # gsettings reports success but saves nothing
        self.calls_left = None  # set to stop the script after that many changes
        self.refused = False   # GNOME's answer the last time it was asked for Super+V

    def gsettings(self, action, schema, key="", value=""):
        if self.no_shell and schema == self.tray[0]:
            raise subprocess.CalledProcessError(1, "gsettings", stderr="No such schema")
        if action == "get":
            return self.settings.get((schema, key), "''")
        if action == "reset-recursively":
            self.settings = {k: v for k, v in self.settings.items() if k[0] != schema}
            return ""
        if self.session_gone:
            return ""
        if self.calls_left is not None:
            if self.calls_left == 0:
                raise Killed
            self.calls_left -= 1
        changed = self.settings.get((schema, key)) != value
        self.settings[schema, key] = value
        # Like GNOME: asks for the key only when the setting changes, and
        # refuses it while the notification list has it.
        if (schema, key) == self.toggle and changed and value == "'<Super>v'":
            self.refused = "<Super>v" in self.settings[self.tray]
        return ""

    def test_frees_super_v_before_assigning_it(self):
        self.script.install()
        self.assertEqual(self.settings[self.toggle], "'<Super>v'")
        self.assertFalse(self.refused)
        self.assertEqual(self.settings[self.tray], "['<Super>m']")

    def test_second_install_gets_a_refused_key_back(self):
        self.script.install()
        self.refused = True
        self.script.install()
        self.assertFalse(self.refused)

    def test_works_without_gnome_shell(self):
        before = dict(self.settings)
        self.no_shell = True
        self.script.install()
        for slug, _, binding, _ in self.script.SHORTCUTS:
            schema = f"{self.script.CUSTOM}:{self.script.OUR_PREFIX}{slug}/"
            self.assertEqual(self.settings[schema, "binding"], f"'{binding}'")
        self.script.uninstall()
        self.assertEqual(self.settings, before)
        self.assertFalse(os.path.exists(self.script.TRAY_MARKER))

    def test_other_errors_are_not_taken_for_a_missing_shell(self):
        def fails(*args):
            raise subprocess.CalledProcessError(1, "gsettings", stderr="Something else")
        self.script.gsettings = fails
        with self.assertRaises(subprocess.CalledProcessError):
            self.script.notification_keys()

    def test_no_record_when_nothing_was_saved(self):
        self.session_gone = True
        with self.assertRaises(RuntimeError):
            self.script.install()
        self.assertFalse(os.path.exists(self.script.TRAY_MARKER))

    def test_uninstall_restores_super_v_to_an_empty_list(self):
        self.script.install()
        self.settings[self.tray] = "@as []"  # the user cleared it meanwhile
        self.script.uninstall()
        self.assertEqual(self.settings[self.tray], "['<Super>v']")

    def test_interrupted_install_can_be_undone(self):
        for keys in ("['<Super>v', '<Super>m']", "['<Super>v']", "['<Super>n']", "@as []"):
            for again in (False, True):  # uninstall at once, or after the retry
                self.settings = {self.tray: keys, self.paths: "['/mine/']"}
                before = dict(self.settings)
                changes = 0
                while self.interrupted(changes):
                    with self.subTest(keys=keys, again=again, changes=changes):
                        # Not finished, so the app tries again at its next start.
                        self.assertFalse(os.path.exists(self.script.TRAY_MARKER))
                        if again:
                            self.script.install()
                            self.assertEqual(self.settings[self.toggle], "'<Super>v'")
                            self.assertFalse(self.refused)
                        self.script.uninstall()
                        self.assertEqual(self.settings, before)
                    changes += 1
                self.assertGreater(changes, 20)
                self.script.uninstall()

    def test_interrupted_repeat_is_tried_again(self):
        before = dict(self.settings)
        self.script.install()
        changes = 0
        while self.interrupted(changes):
            self.assertFalse(os.path.exists(self.script.TRAY_MARKER))
            self.script.install()
            self.assertEqual(self.settings[self.toggle], "'<Super>v'")
            self.assertTrue(os.path.exists(self.script.TRAY_MARKER))
            changes += 1
        self.script.uninstall()
        self.assertEqual(self.settings, before)

    def interrupted(self, changes):
        """Installs, but is stopped after that many changes. False if it finished."""
        self.calls_left = changes
        try:
            self.script.install()
            return False
        except Killed:
            return True
        finally:
            self.calls_left = None

    def test_uninstall_restores_everything(self):
        before = dict(self.settings)
        self.script.install()
        self.script.install()
        self.script.uninstall()
        self.assertEqual(self.settings, before)

    def test_adds_super_m_only_when_the_list_is_empty(self):
        self.settings[self.tray] = "['<Super>v']"
        self.script.install()
        self.assertEqual(self.settings[self.tray], "['<Super>m']")
        self.script.uninstall()
        self.assertEqual(self.settings[self.tray], "['<Super>v']")


if __name__ == "__main__":
    unittest.main()
