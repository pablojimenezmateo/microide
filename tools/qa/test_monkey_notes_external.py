#!/usr/bin/env python3
"""The external source's changes to the notes folder under the app's data
home: General on even counters, the open project's folder on odd ones once the
app has made it, a project that is not open for the filter's Other projects.
Each is deterministic in its counter and the folder, so a replay redoes it."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import monkey as mk  # noqa: E402


class NotesExternalTests(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name) / "notes"
        self.general = self.root / "general"
        self.project = self.root / "projects" / "taskflow-0123abcd"

    def apply(self, op: str, counter: int) -> None:
        mk.apply_note_external(self.root, "taskflow", op, counter)

    def names(self, folder: Path) -> list[str]:
        return sorted(p.name for p in folder.glob("*.md")) if folder.is_dir() else []

    def test_every_note_op_is_an_external_op(self) -> None:
        self.assertEqual(mk.NOTE_EXTERNAL_OPS, {"note-write", "note-append", "note-rename", "note-delete",
                                                "note-other-project"})
        self.assertTrue(mk.NOTE_EXTERNAL_OPS <= set(mk.EXTERNAL_OPS))

    def test_a_write_goes_to_general_until_the_app_makes_the_projects_folder(self) -> None:
        self.apply("note-write", 1)
        self.assertEqual(self.names(self.general), ["outside1.md"])
        self.project.mkdir(parents=True)
        self.apply("note-write", 3)
        self.assertEqual(self.names(self.project), ["outside3.md"])
        self.apply("note-write", 4)
        self.assertEqual(self.names(self.general), ["outside0.md", "outside1.md"])
        self.assertIn("qa-needle-1", (self.general / "outside0.md").read_text())

    def test_another_projects_folder_is_never_the_open_ones(self) -> None:
        (self.root / "projects" / "taskflowx-99").mkdir(parents=True)
        (self.root / "projects" / "elsewhere-1").mkdir(parents=True)
        self.assertEqual(mk.notes_scope_folder(self.root, "taskflow", 1), self.general)
        self.project.mkdir(parents=True)
        self.assertEqual(mk.notes_scope_folder(self.root, "taskflow", 1), self.project)
        self.assertEqual(mk.notes_scope_folder(self.root, None, 1), self.general)

    def test_append_rename_and_delete_act_on_the_notes_already_there(self) -> None:
        for op in ("note-append", "note-rename", "note-delete"):
            self.apply(op, 2)
        self.assertFalse(self.general.exists(), "nothing to change, nothing made")
        self.general.mkdir(parents=True)
        (self.general / "ideas.md").write_text("mine\n")
        self.apply("note-append", 2)
        self.assertEqual((self.general / "ideas.md").read_text(), "mine\nappended outside 2 qa-needle-2\n")
        self.apply("note-rename", 6)
        self.assertEqual(self.names(self.general), ["renamed2.md"])
        self.apply("note-delete", 8)
        self.assertEqual(self.names(self.general), [])

    def test_a_rename_never_overwrites_a_note(self) -> None:
        self.general.mkdir(parents=True)
        (self.general / "a.md").write_text("a\n")
        (self.general / "renamed0.md").write_text("kept\n")
        self.apply("note-rename", 0)
        self.assertEqual((self.general / "renamed0.md").read_text(), "kept\n")
        self.assertEqual((self.general / "a.md").read_text(), "a\n")

    def test_a_project_that_is_not_open_gets_notes_the_filter_can_find(self) -> None:
        self.apply("note-other-project", 5)
        far = self.root / "projects" / f"elsewhere-{1:016x}" / "far1.md"
        self.assertEqual(far.read_text(), "qa-needle-2 far away 5\n")

    def test_the_monkey_sends_note_ops_to_the_data_home_not_the_world(self) -> None:
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.app = mock.Mock(work=Path("/work"))
        monkey.project = Path("/runs/taskflow")
        monkey.world = Path("/host/taskflow")
        monkey.host_journal = mock.Mock()
        with mock.patch.object(mk, "apply_note_external") as notes, mock.patch.object(mk, "apply_external") as world:
            monkey._apply_to_world("note-write", "README.md", 7)
        notes.assert_called_once_with(Path("/work/data/microide/notes"), "taskflow", "note-write", 7)
        world.assert_not_called()
        monkey.host_journal.step.assert_not_called()


if __name__ == "__main__":
    unittest.main()
