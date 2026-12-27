"""The monkey's `refusal` source: what the outside world refuses or takes away is
drawn, recorded first and replayed alike (the oracles: test_monkey_oracles.py)."""

from __future__ import annotations

import random
import unittest
from pathlib import Path
from unittest import mock

import monkey as mk


class RefusalActionTest(unittest.TestCase):
    def monkey(self, seed: int = 1):
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.rng = random.Random(seed)
        monkey.step_index, monkey.counter, monkey.project = 3, 40, Path("/p")
        monkey.log = []
        monkey._report = lambda label, found: monkey.log.append((label, found))
        monkey.app = mock.Mock()
        monkey.app.record_external = lambda row: monkey.log.append(row)
        monkey.app.ui.return_value = {}
        monkey.control_socket_gone = mock.Mock(run=mock.Mock(return_value=["socket"]))
        monkey.refused_commit = mock.Mock(run=mock.Mock(return_value=["commit"]))
        return monkey

    def test_each_refusal_is_drawn_recorded_first_and_replayed_alike(self) -> None:
        logs = {}
        for seed in range(30):
            monkey = self.monkey(seed)
            logs[monkey.refusal_action()] = monkey.log
        self.assertEqual(sorted(logs), ["refusal:commit-hook", "refusal:control-socket"])
        for key, log in logs.items():
            row = {"external": "refusal", "target": key.partition(":")[2], "counter": 41}
            self.assertEqual(log[0], row)
            monkey = self.monkey()
            monkey.replay_external(row)
            self.assertEqual(monkey.log, log, "the replay makes and judges the same")

    def test_a_commit_is_left_while_something_is_in_front(self) -> None:
        monkey = self.monkey()
        monkey.app.ui.return_value = {"modal": "confirm"}
        monkey.refused_commit.outcomes = {"something was in front": 0}
        monkey.replay_external({"external": "refusal", "target": "commit-hook", "counter": 1})
        monkey.refused_commit.run.assert_not_called()

    def test_a_run_without_a_project_types_instead(self) -> None:
        monkey = self.monkey()
        monkey.project = None
        monkey.type_action = lambda: "type:instead"
        self.assertEqual(monkey.refusal_action(), "type:instead")


if __name__ == "__main__":
    unittest.main()
