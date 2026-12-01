"""The ime source: the keys it sends between composition updates are the
composition's, so none goes out before the composition has started."""
import random
import unittest
from unittest import mock

import monkey as mk


class _Recorder:
    def __init__(self) -> None:
        self.sent: list[tuple[str, str]] = []
        self.recorded: list[dict] = []
        self.revision = 1
        self.dirty = True
        self.composes = True

    def query(self, verb, args=None):
        if verb == "ui":
            return {"composing": self.composes}
        return {"kind": "editor", "path": "/p/a.txt", "revision": self.revision, "dirty": self.dirty}

    def record_external(self, row) -> None:
        self.recorded.append(row)

    def send_line(self, line, timeout=15.0, record=True):
        self.sent.append(("line", line))
        return {"ok": self.composes}

    def key(self, name):
        self.sent.append(("key", name))


def _monkey(seed: int) -> mk.Monkey:
    monkey = mk.Monkey.__new__(mk.Monkey)
    monkey.app = _Recorder()
    monkey.rng = random.Random(seed)
    monkey.step_index = 0
    monkey._ime_buffer = None
    monkey._report = mock.Mock()
    return monkey


class ImeSourceTests(unittest.TestCase):
    def test_no_key_goes_out_before_the_first_composition_update(self) -> None:
        # Soak 097954059955 and 16 more: a space sent before the first `compose
        # edit` typed into the buffer and was booked against the composition.
        for seed in range(300):
            monkey = _monkey(seed)
            monkey.ime_action()
            sent = monkey.app.sent
            first_edit = next(i for i, (kind, line) in enumerate(sent)
                              if kind == "line" and line.startswith("compose edit"))
            self.assertFalse(any(kind == "key" for kind, _ in sent[:first_edit]),
                             f"seed {seed}: a key before the composition started: {sent}")
            monkey._report.assert_not_called()

    def test_no_key_goes_out_where_the_app_refuses_the_composition(self) -> None:
        # Soak 50f38fe4e1e3: a code-actions list was up, so no text input was
        # active and `compose edit` composed nothing; the BackSpace sent next was
        # the editor's and the check booked its edit against the composition.
        for seed in range(300):
            monkey = _monkey(seed)
            monkey.app.composes = False
            monkey.ime_action()
            self.assertFalse(any(kind == "key" for kind, _ in monkey.app.sent),
                             f"seed {seed}: a key with no composition held: {monkey.app.sent}")

    def test_an_edit_with_no_composition_held_is_not_the_compositions(self) -> None:
        # The replay of 50f38fe4e1e3 re-sent the recorded BackSpace though the
        # app now refuses the `compose edit` before it; the edit it made is the
        # editor's.
        replayed = _monkey(7)
        replayed.app.composes = False
        replayed.replay_oracle({"oracle": "ime-begin"})
        replayed.app.revision = 2
        replayed.replay_oracle({"oracle": "ime-end"})
        replayed._report.assert_not_called()

    def test_the_check_is_recorded_so_a_replay_runs_it_where_the_run_did(self) -> None:
        # Every IME signature read "0 of N replays": the comparison lived inside
        # ime_action, which a replay does not run.
        monkey = _monkey(7)
        monkey.ime_action()
        self.assertEqual(monkey.app.recorded[0], {"oracle": "ime-begin"})
        self.assertEqual(monkey.app.recorded[-1], {"oracle": "ime-end"})

        replayed = _monkey(7)
        replayed.replay_oracle({"oracle": "ime-begin"})
        replayed.app.revision = 2
        replayed.replay_oracle({"oracle": "ime-end"})
        replayed._report.assert_called_once()
        self.assertIn("an IME composition changed a.txt before it was committed",
                      replayed._report.call_args.args[1][0][1])

    def test_a_file_that_arrives_from_disk_during_a_composition_is_not_its_edit(self) -> None:
        # Soak ea7db6f5327a, every sighting a huge<n>.txt: the 50 MB file was
        # opened just before the composition and its load landed inside it.
        monkey = _monkey(7)
        monkey.app.dirty = False
        monkey.replay_oracle({"oracle": "ime-begin"})
        monkey.app.revision = 2
        monkey.replay_oracle({"oracle": "ime-end"})
        monkey._report.assert_not_called()

        monkey.replay_oracle({"oracle": "ime-begin"})
        monkey.app.revision = 3
        monkey.app.dirty = True
        monkey.replay_oracle({"oracle": "ime-end"})
        monkey._report.assert_called_once()


if __name__ == "__main__":
    unittest.main()
