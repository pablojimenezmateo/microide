#!/usr/bin/env python3
"""What the remote suite waits for: a sync until it stops, not until it is slow,
and a row until it is posted."""
from __future__ import annotations

import sys
import unittest
from collections.abc import Callable
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import remote  # noqa: E402


class WaitReadyTests(unittest.TestCase):
    def wait(self, remote_at: Callable[[float], dict]) -> tuple[str, float, bool]:
        """wait_ready(180) on a clock only its own sleeps move, `remote_at` the
        app's `status` answer at each second of it."""
        clock = [0.0]

        def sleep(seconds: float) -> None:
            clock[0] += seconds

        suite = remote.Suite.__new__(remote.Suite)
        suite.remote = lambda: remote_at(clock[0])  # type: ignore[method-assign]
        with mock.patch.object(remote.time, "sleep", sleep), \
                mock.patch.object(remote.time, "monotonic", lambda: clock[0]):
            return suite.wait_ready(180)

    @staticmethod
    def syncing(present: float) -> dict:
        return {"state": "ready" if present >= 5995 else "syncing", "files": 5995,
                "filesPending": max(0, 5995 - int(present))}

    def test_a_slow_first_sync_that_keeps_moving_is_waited_for(self) -> None:
        # 20 files a second under rr: 300 s for this repository, and 180 s in, the
        # suite went on over a half-pulled mirror (soak a5162f9c3ba8).
        said, took, ready = self.wait(lambda now: self.syncing(now * 20))
        self.assertTrue(ready, said)
        self.assertGreater(took, 290)

    def test_a_sync_that_stops_is_given_up_on(self) -> None:
        said, took, ready = self.wait(lambda now: self.syncing(min(now * 20, 1000)))
        self.assertFalse(ready)
        self.assertIn("syncing", said)
        self.assertAlmostEqual(took, 50 + 180, delta=2)

    def test_a_link_that_comes_and_goes_without_a_file_more_is_given_up_on(self) -> None:
        def flapping(now: float) -> dict:
            return {"state": "connecting"} if int(now) % 10 < 5 else self.syncing(1000)
        _, took, ready = self.wait(flapping)
        self.assertFalse(ready)
        self.assertLess(took, 200)


class ConflictNoticeTests(unittest.TestCase):
    def test_a_row_posted_after_the_status_counts_the_conflict_is_waited_for(self) -> None:
        # The status answers from the engine; the row comes on the shell's next turn.
        row = {"key": "remote.conflicts./m/repo"}
        answers: list[list[dict]] = [[], [], [row]]
        suite = remote.Suite.__new__(remote.Suite)
        suite.notifs = lambda: answers.pop(0)  # type: ignore[method-assign]
        with mock.patch.object(remote.time, "sleep", lambda seconds: None):
            rows, _ = suite.conflict_notices(row["key"], 15)
        self.assertEqual(rows, [row])


if __name__ == "__main__":
    unittest.main()
