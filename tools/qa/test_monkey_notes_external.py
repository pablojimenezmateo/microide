#!/usr/bin/env python3
"""The external source's changes to the notes folder under the app's data
home: notes written, appended to, renamed and deleted at the root, in a folder
and in a nested folder, and whole folders made, renamed and removed. Each is
deterministic in its counter and the folder, so a replay redoes it."""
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
        self.general = self.root / "General"
        self.nested = self.root / "Work" / "Clients"

    def apply(self, op: str, counter: int) -> None:
        mk.apply_note_external(self.root, op, counter)

    def names(self, folder: Path) -> list[str]:
        return sorted(p.name for p in folder.glob("*.md")) if folder.is_dir() else []

    def test_every_note_op_is_an_external_op(self) -> None:
        self.assertEqual(mk.NOTE_EXTERNAL_OPS, {"note-write", "note-append", "note-rename", "note-delete",
                                                "note-folder"})
        self.assertTrue(mk.NOTE_EXTERNAL_OPS <= set(mk.EXTERNAL_OPS))

    def test_writes_reach_the_root_a_folder_and_a_nested_folder(self) -> None:
        self.apply("note-write", 0)
        self.apply("note-write", 1)
        self.apply("note-write", 2)
        self.assertEqual(self.names(self.root), ["outside0.md"])
        self.assertEqual(self.names(self.general), ["outside1.md"])
        self.assertEqual(self.names(self.nested), ["outside2.md"])
        self.assertIn("qa-needle-1", (self.general / "outside1.md").read_text())

    def test_append_rename_and_delete_act_on_the_notes_already_there(self) -> None:
        for op in ("note-append", "note-rename", "note-delete"):
            self.apply(op, 1)
        self.assertFalse(self.general.exists(), "nothing to change, nothing made")
        self.general.mkdir(parents=True)
        (self.general / "ideas.md").write_text("mine\n")
        self.apply("note-append", 4)
        self.assertEqual((self.general / "ideas.md").read_text(), "mine\nappended outside 4 qa-needle-1\n")
        self.apply("note-rename", 7)
        self.assertEqual(self.names(self.general), ["renamed3.md"])
        self.apply("note-delete", 10)
        self.assertEqual(self.names(self.general), [])

    def test_a_rename_never_overwrites_a_note(self) -> None:
        self.general.mkdir(parents=True)
        (self.general / "a.md").write_text("a\n")
        (self.general / "renamed1.md").write_text("kept\n")
        self.apply("note-rename", 1)
        self.assertEqual((self.general / "renamed1.md").read_text(), "kept\n")
        self.assertEqual((self.general / "a.md").read_text(), "a\n")

    def test_a_folder_is_made_renamed_and_removed_in_turn(self) -> None:
        self.apply("note-folder", 0)
        self.assertEqual(self.names(self.root / "Outside0"), ["note0.md"])
        self.assertTrue((self.root / "Outside0" / "inner" / "deep.md").is_file())
        self.apply("note-folder", 1)
        self.assertFalse((self.root / "Outside0").exists())
        self.assertEqual(self.names(self.root / "Moved0"), ["note0.md"])
        self.apply("note-folder", 2)
        self.assertFalse((self.root / "Moved0").exists())
        self.apply("note-folder", 4)
        self.assertFalse((self.root / "Moved1").exists(), "nothing to rename, nothing made")

    def test_the_monkey_sends_note_ops_to_the_data_home_not_the_world(self) -> None:
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.app = mock.Mock(work=Path("/work"))
        monkey.project = Path("/runs/taskflow")
        monkey.world = Path("/host/taskflow")
        monkey.host_journal = mock.Mock()
        with mock.patch.object(mk, "apply_note_external") as notes, mock.patch.object(mk, "apply_external") as world:
            monkey._apply_to_world("note-write", "README.md", 7)
        notes.assert_called_once_with(Path("/work/data/microide/notes"), "note-write", 7)
        world.assert_not_called()
        monkey.host_journal.step.assert_not_called()


if __name__ == "__main__":
    unittest.main()
