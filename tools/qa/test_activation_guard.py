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
    app.activation_guard = lambda stepping=False: (app.asked.append(stepping), next(answers, False))[1]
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
        # The first Return toggled a harmless setting back to its default; with
        # Modified only on its category left the list and the selection fell on
        # Control's `control.enabled`, which the third Return switched off. The
        # guard had asked once, before all three (soak e02c374fd3ee).
        app = _app([False, False, True])
        app.type("\n\n\n")
        self.assertEqual(app.asked, [False, False, False])
        self.assertEqual(app.recorded, [{"type": "\n"}, {"type": "\n"}, {"key": "Escape"}, {"type": "\n"}])

    def test_each_guarded_key_of_a_typed_line_is_asked_about_as_its_kind(self) -> None:
        app = _app([])
        app.type("ls -l\n")
        self.assertEqual(app.asked, [False, True, False])
        self.assertEqual(app.recorded, [{"type": "ls "}, {"type": "-"}, {"type": "l\n"}])

    def test_unguarded_typing_stays_one_action(self) -> None:
        app = _app([])
        app.activation_guard = None
        app.type("a b\n")
        self.assertEqual(app.recorded, [{"type": "a b\n"}])

    def test_keys_that_only_move_are_not_asked_about(self) -> None:
        app = _app([True])
        app.key("alt+Up")
        self.assertEqual(app.recorded, [{"key": "alt+Up"}])

    def test_left_and_right_ask_as_a_step(self) -> None:
        # Left/Right step a selected setting: `control.enabled` stepped off cut the
        # driver's own channel (soak e02c374fd3ee).
        app = _app([True])
        app.key("Right")
        self.assertEqual(app.recorded, [{"key": "Escape"}, {"key": "Right"}])
        self.assertEqual(app.asked, [True])

    def test_a_modified_arrow_asks_as_a_step(self) -> None:
        # The Settings value pane reads the key alone: ctrl+Right and shift+Right
        # stepped `control.enabled` off (soak e02c374fd3ee).
        for chord in ("ctrl+Right", "shift+Right", "ctrl+Left"):
            app = _app([True])
            app.key(chord)
            self.assertEqual(app.recorded, [{"key": "Escape"}, {"key": chord}])
            self.assertEqual(app.asked, [True])

    def test_every_key_that_steps_or_resets_a_setting_asks(self) -> None:
        for chord in ("equal", "plus", "minus", "KP_Add", "KP_Subtract", "Delete", "ctrl+plus"):
            app = _app([True])
            app.key(chord)
            self.assertEqual(app.asked, [True], chord)

    def test_typed_text_that_steps_a_setting_asks_as_a_step(self) -> None:
        app = _app([True])
        app.type("a=b")
        self.assertEqual(app.recorded[0], {"key": "Escape"})
        self.assertEqual(app.asked, [True])

    def test_typed_letters_are_not_asked_about(self) -> None:
        app = _app([True])
        app.type("abc")
        self.assertEqual(app.asked, [])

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

    def test_control_enabled_selected_in_settings_is_forbidden_to_step_and_toggle(self) -> None:
        ui = {"menu": {"open": False}, "elements": [
            {"kind": "setting", "name": "setting:editor.wrap", "selected": False},
            {"kind": "setting", "name": "setting:control.enabled", "selected": True}]}
        monkey = self._monkey(ui)
        self.assertTrue(monkey._activation_chooses_forbidden(stepping=True))
        self.assertTrue(monkey._activation_chooses_forbidden())

    def test_control_enabled_selected_out_of_view_is_forbidden(self) -> None:
        # Scrolled below the pane's last row, the selected row has no element;
        # `settings.selected` still names it (soak e02c374fd3ee).
        ui = {"menu": {"open": False}, "settings": {"selected": "control.enabled"}, "elements": [
            {"kind": "setting", "name": "setting:editor.wrap", "selected": False}]}
        self.assertTrue(self._monkey(ui)._activation_chooses_forbidden(stepping=True))

    def test_another_setting_selected_may_be_stepped(self) -> None:
        ui = {"menu": {"open": False}, "elements": [
            {"kind": "setting", "name": "setting:editor.wrap", "selected": True},
            {"kind": "setting", "name": "setting:control.enabled", "selected": False}]}
        self.assertFalse(self._monkey(ui)._activation_chooses_forbidden(stepping=True))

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


class _SettingsView:
    """The Settings tab as its keys drive it (KeyInputCoordinator::
    HandleSettingsOverlayKeyDown): a filter, the categories, the selected
    category's rows. Escape clears only a filter, and Up/Down stay inside the
    category, so `control.enabled`, the only row of Control, is left only by
    choosing another category."""

    FILTER, CATEGORIES, VALUES = 0, 1, 2

    def __init__(self, categories: list[list[str]], category: int, pane: int) -> None:
        self.categories = categories
        self.category = category
        self.row = 0
        self.pane = pane
        self.pressed: list[str] = []

    def key(self, chord: str) -> None:
        self.pressed.append(chord)
        if chord == "Tab" or chord == "shift+Tab":
            self.pane = (self.pane + (-1 if chord == "shift+Tab" else 1)) % 3
            return
        if chord not in ("Down", "Up"):
            return
        delta = 1 if chord == "Down" else -1
        if self.pane == self.FILTER:
            self.pane = self.VALUES
        if self.pane == self.CATEGORIES:
            self.category = max(0, min(len(self.categories) - 1, self.category + delta))
            self.row = 0
        else:
            self.row = max(0, min(len(self.categories[self.category]) - 1, self.row + delta))

    def selected(self) -> str:
        return self.categories[self.category][self.row]

    def ui(self) -> dict:
        return {"menu": {"open": False}, "elements": [
            {"kind": "setting", "name": f"setting:{setting}",
             "selected": index == self.row}
            for index, setting in enumerate(self.categories[self.category])]}


class ForbiddenSettingStepOffTests(unittest.TestCase):
    """Soak e02c374fd3ee (coverage cell, 2026-12-13): with `control.enabled`
    selected the guard pressed Down -- nowhere to go in a one-row category --
    then Escape, which clears only a filter; the space of the "foo bar" typed
    next switched the setting off and cut the driver's own channel."""

    CATEGORIES = [["editor.wrap", "editor.font_size"], ["control.enabled"], ["terminal.shell"]]

    def _monkey(self, view: _SettingsView) -> mk.Monkey:
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.app = Mock()
        monkey.app.ui.side_effect = view.ui
        monkey.app.key.side_effect = view.key
        monkey.app.last_ui = None
        monkey.app.actions = []
        return monkey

    def test_the_guard_leaves_a_one_row_category_from_every_pane(self) -> None:
        for pane in (_SettingsView.FILTER, _SettingsView.CATEGORIES, _SettingsView.VALUES):
            with self.subTest(pane=pane):
                view = _SettingsView(self.CATEGORIES, 1, pane)
                self.assertFalse(self._monkey(view)._activation_chooses_forbidden(stepping=False))
                self.assertNotEqual(view.selected(), "control.enabled", view.pressed)

    def test_the_last_category_is_left_upwards(self) -> None:
        view = _SettingsView([["editor.wrap"], ["control.enabled"]], 1, _SettingsView.VALUES)
        self.assertFalse(self._monkey(view)._activation_chooses_forbidden(stepping=True))
        self.assertEqual(view.selected(), "editor.wrap")

    def test_typed_text_steps_off_first(self) -> None:
        view = _SettingsView(self.CATEGORIES, 1, _SettingsView.VALUES)
        self._monkey(view)._step_off_a_forbidden_setting()
        self.assertNotEqual(view.selected(), "control.enabled", view.pressed)

    def test_a_harmless_selection_presses_nothing(self) -> None:
        view = _SettingsView(self.CATEGORIES, 0, _SettingsView.VALUES)
        monkey = self._monkey(view)
        monkey._step_off_a_forbidden_setting()
        self.assertFalse(monkey._activation_chooses_forbidden(stepping=True))
        self.assertEqual(view.pressed, [])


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
