"""A candidate replays its actions with the passive rows that followed each in
the run (minimize.with_passive_rows). The minimizer dropped every
`type-via-control`, `check` and `note` row, on the belief that replay skipped
them: it does not, as they carry the run's state stamps. Without the row that
stamped the buffer dirty, the next "same as before" stamp was compared with an
older state, and every replay of soak 366b10a6ddab read as having left the
run's path at the following ctrl+shift+Next, where `run.py replay` followed
all 359 states."""
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import minimize  # noqa: E402

TYPE = {"type": "é", "n": 1}
VIA = {"type-via-control": "́", "s": "b=editor:d:caret"}
KEY = {"key": "ctrl+shift+Next", "s": "="}
CLICK = {"click": [1, 2], "s": "b=editor::caret"}
NOTE = {"note": "after the click"}
RECORD = {"actions": [{"check": "start", "s": "b=-"}, CLICK, NOTE, TYPE, VIA, KEY]}


class PassiveRowsTests(unittest.TestCase):
    def replayed(self, actions):
        seen = []

        def replay_record(record, binary, out, actions=None, **kwargs):
            seen.append(actions)
            return SimpleNamespace(replay_completed=True, divergence=None), []

        tester = minimize.Tester(RECORD, "sig", Path("unused"), Path(tempfile.gettempdir()), 1)
        with mock.patch.object(minimize.qa_run, "replay_record", replay_record):
            tester.run_detailed(actions)
        return seen[0]

    def test_a_kept_action_brings_the_rows_that_followed_it(self):
        self.assertEqual(self.replayed(minimize.actions_of(RECORD)), RECORD["actions"])

    def test_a_dropped_action_takes_its_rows_with_it(self):
        self.assertEqual(self.replayed([TYPE, KEY]), [RECORD["actions"][0], TYPE, VIA, KEY])
        self.assertEqual(self.replayed([CLICK, KEY]), [RECORD["actions"][0], CLICK, NOTE, KEY])


if __name__ == "__main__":
    unittest.main()
