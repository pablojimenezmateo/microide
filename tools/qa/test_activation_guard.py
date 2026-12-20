#!/usr/bin/env python3
"""A key the monkey sends never chooses Quit from an open menu
(App.activation_guard, Monkey._activation_chooses_forbidden): arrow keys walked
a menu's selection onto Exit, a typed newline chose it, and the app's clean
exit was filed as a crash (soak 7ab9a5476905)."""
from __future__ import annotations

import sys
import unittest
from pathlib import Path
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import microide_qa as q  # noqa: E402
import monkey as mk  # noqa: E402


class _StubApp(q.App):
    wayland = False  # the X path; its input is stubbed below


def _app(guard_answers: list[bool]) -> q.App:
    """An App with its X input stubbed: what it sends is what it records."""
    app = _StubApp.__new__(_StubApp)
    app.recorded = []
    app._record = app.recorded.append
    app._focus = Mock()
    app._expect_typed_input = Mock()
    app._x_keys = Mock()
    app._x_type_ascii = Mock()
    answers = iter(guard_answers)
    app.asked = []
    app.activation_guard = lambda: (app.asked.append(True), next(answers, False))[1]
    return app


class ActivationGuardTests(unittest.TestCase):
    def test_return_on_a_forbidden_row_closes_the_menu_first(self) -> None:
        app = _app([True])
        app.key("Return")
        self.assertEqual(app.recorded, [{"key": "Escape"}, {"key": "Return"}])

    def test_a_typed_newline_is_guarded_too(self) -> None:
        app = _app([True])
        app.type("\n\n\n")
        self.assertEqual(app.recorded[0], {"key": "Escape"})

    def test_every_typed_newline_is_guarded_on_its_own(self) -> None:
        # Each Return can move the selection: the row the third one chooses is
        # not the row that was selected before the first.
        app = _app([False, False, True])
        app.type("\n\n\n")
        self.assertEqual(len(app.asked), 3)
        self.assertEqual(app.recorded, [{"type": "\n"}, {"type": "\n"}, {"key": "Escape"}, {"type": "\n"}])

    def test_each_activating_key_of_a_typed_line_is_asked_about(self) -> None:
        app = _app([])
        app.type("ls -l\n")
        self.assertEqual(len(app.asked), 2)
        self.assertEqual(app.recorded, [{"type": "ls "}, {"type": "-l\n"}])

    def test_unguarded_typing_stays_one_action(self) -> None:
        app = _app([])
        app.activation_guard = None
        app.type("a b\n")
        self.assertEqual(app.recorded, [{"type": "a b\n"}])

    def test_keys_that_only_move_are_not_asked_about(self) -> None:
        app = _app([True])
        app.key("alt+Up")
        self.assertEqual(app.recorded, [{"key": "alt+Up"}])

    def test_typed_letters_are_not_asked_about(self) -> None:
        app = _app([True])
        app.type("abc")
        self.assertEqual(app.asked, [])

    def test_keys_that_step_a_setting_are_not_asked_about(self) -> None:
        # No setting is barred since the driver's channel is forced
        # (`--control=socket`): `control.enabled` stepped off used to cut it
        # (soak e02c374fd3ee).
        for chord in ("Right", "ctrl+Right", "shift+Left", "equal", "minus", "Delete"):
            app = _app([True])
            app.key(chord)
            self.assertEqual((app.asked, app.recorded), ([], [{"key": chord}]), chord)
        app = _app([True])
        app.type("a=b")
        self.assertEqual((app.asked, app.recorded), ([], [{"type": "a=b"}]))

    def test_a_harmless_selection_is_left_alone(self) -> None:
        app = _app([False])
        app.key("Return")
        self.assertEqual(app.recorded, [{"key": "Return"}])


class MonkeyGuardTests(unittest.TestCase):
    def _monkey(self, ui: dict) -> mk.Monkey:
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.app = Mock()
        monkey.app.ui.return_value = ui
        return monkey

    def test_no_selected_setting_is_forbidden(self) -> None:
        ui = {"menu": {"open": False}, "settings": {"selected": "control.enabled"}, "elements": [
            {"kind": "setting", "name": "setting:control.enabled", "selected": True, "rect": [0, 0, 10, 10]}]}
        monkey = self._monkey(ui)
        self.assertFalse(monkey._activation_chooses_forbidden())
        self.assertEqual(mk.Monkey._forbidden_rects(ui), [])
        monkey.app.key.assert_not_called()

    def test_quit_selected_in_an_open_menu_is_forbidden(self) -> None:
        ui = {"menu": {"open": True}, "elements": [
            {"kind": "menu-item", "name": "menu/File/Save", "label": "Save", "active": False},
            {"kind": "menu-item", "name": "menu/File/Quit", "label": "Quit", "active": True}]}
        self.assertTrue(self._monkey(ui)._activation_chooses_forbidden())

    def test_another_row_selected_is_not(self) -> None:
        ui = {"menu": {"open": True}, "elements": [
            {"kind": "menu-item", "name": "menu/File/Save", "label": "Save", "active": True},
            {"kind": "menu-item", "name": "menu/File/Quit", "label": "Quit", "active": False}]}
        self.assertFalse(self._monkey(ui)._activation_chooses_forbidden())

    def test_quit_selected_in_the_command_palette_is_forbidden(self) -> None:
        # Soak 7ab9a5476905 (2026-11-19): `q` typed into the command palette left
        # Quit its selected row, and the typed newlines that followed chose it.
        ui = {"menu": {"open": False}, "elements": [
            {"kind": "overlay-row", "label": "Quit", "selected": True},
            {"kind": "overlay-row", "label": "Cancel Saving Before Quit/Close", "selected": False}]}
        self.assertTrue(self._monkey(ui)._activation_chooses_forbidden())

    def test_another_palette_row_selected_is_not(self) -> None:
        ui = {"menu": {"open": False}, "elements": [
            {"kind": "overlay-row", "label": "Quit", "selected": False},
            {"kind": "overlay-row", "label": "Cancel Saving Before Quit/Close", "selected": True}]}
        self.assertFalse(self._monkey(ui)._activation_chooses_forbidden())

    def test_no_menu_open_is_not(self) -> None:
        ui = {"menu": {"open": False}, "elements": [
            {"kind": "menu-item", "name": "menu/File/Quit", "label": "Quit", "active": True}]}
        self.assertFalse(self._monkey(ui)._activation_chooses_forbidden())


class PressGuardTests(unittest.TestCase):
    def test_a_press_on_the_edge_of_quit_is_refused(self) -> None:
        # Soak 7ab9a5476905 (again, at ui.scale 1.25): the File menu's Quit row was
        # [14, 315, 312, 22], the press (326, 336) -- its right edge, outside by the
        # rect, but the point is rounded to device pixels on the way in and the app
        # took it at 325: Quit, and the app's clean exit filed as a crash.
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.app = Mock()
        monkey.app.ui.return_value = {"elements": [
            {"kind": "menu-item", "name": "menu-item:File/Quit", "label": "Quit", "rect": [14, 315, 312, 22]}]}
        self.assertTrue(monkey._press_lands_on_forbidden(326, 336))
        self.assertTrue(monkey._press_lands_on_forbidden(14 - 1, 320))
        self.assertFalse(monkey._press_lands_on_forbidden(400, 336), "well away from it is fine")


if __name__ == "__main__":
    unittest.main()


class ForbiddenLabelTests(unittest.TestCase):
    """The rows a native dialog answers are forbidden by their own labels, not by
    every label that begins like them: "Open File" on a Source Control entry
    opens that entry's file, and a prefix meant for File/Open File… kept it from
    ever being chosen (soak health: git-entry/Open File not reached)."""

    def test_the_native_open_dialog_row_is_forbidden(self) -> None:
        self.assertTrue(mk.Monkey._forbidden({"name": "menu/File/Open File…", "label": "Open File…"}))

    def test_a_git_entrys_open_file_row_is_not(self) -> None:
        self.assertFalse(mk.Monkey._forbidden({"name": "context-menu/git-entry/Open File", "label": "Open File"}))
