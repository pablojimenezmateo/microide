"""The ime source: the keys it sends between composition updates are the
composition's, so none goes out before the composition has started."""
import random
import unittest
from unittest import mock

import monkey as mk


class _Recorder:
    def __init__(self) -> None:
        self.sent: list[tuple[str, str]] = []

    def query(self, verb, args=None):
        return {"kind": "editor", "path": "/p/a.txt", "revision": 1}

    def send_line(self, line, timeout=15.0, record=True):
        self.sent.append(("line", line))
        return {}

    def key(self, name):
        self.sent.append(("key", name))


class ImeSourceTests(unittest.TestCase):
    def test_no_key_goes_out_before_the_first_composition_update(self) -> None:
        # Soak 097954059955 and 16 more: a space sent before the first `compose
        # edit` typed into the buffer and was booked against the composition.
        for seed in range(300):
            monkey = mk.Monkey.__new__(mk.Monkey)
            monkey.app = _Recorder()
            monkey.rng = random.Random(seed)
            monkey.step_index = 0
            monkey._report = mock.Mock()
            monkey.ime_action()
            sent = monkey.app.sent
            first_edit = next(i for i, (kind, line) in enumerate(sent)
                              if kind == "line" and line.startswith("compose edit"))
            self.assertFalse(any(kind == "key" for kind, _ in sent[:first_edit]),
                             f"seed {seed}: a key before the composition started: {sent}")
            monkey._report.assert_not_called()


if __name__ == "__main__":
    unittest.main()
