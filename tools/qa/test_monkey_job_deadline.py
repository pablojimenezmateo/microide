"""A monkey run whose job has a hard timeout ends its steps and its last oracles inside it."""
import unittest
from unittest import mock

import microide_qa as q
import monkey as mk
import monkey_oracles as mo


class BudgetInsideTheJobTests(unittest.TestCase):
    def _monkey(self, remote: bool) -> mk.Monkey:
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.converge = mo.RemoteConvergence(mock.Mock(), mock.Mock(), mock.Mock(), "remote-open h:/r") \
            if remote else None
        return monkey

    def _budget(self, monkey: mk.Monkey, time_budget: float | None, deadline: float | None) -> float | None:
        with mock.patch.object(q, "JOB_DEADLINE", deadline), mock.patch.object(q, "SLOW_FACTOR", 5.0):
            return monkey._budget_inside_the_job(time_budget, 10.0)

    def test_a_remote_run_keeps_its_last_convergence_window_and_its_finish(self) -> None:
        # Soak a4d46bd5fdb4: 1440 s of steps and a 450 s wait in an 1800 s job.
        monkey = self._monkey(remote=True)
        self.assertEqual(self._budget(monkey, 1440.0, 1800.0), 1800.0 - 10.0 - 100.0 - 525.0)
        self.assertEqual(monkey.converge.end_by, 1700.0, "every wait of the oracle ends before the finish")

    def test_a_run_with_no_convergence_oracle_keeps_only_its_finish(self) -> None:
        monkey = self._monkey(remote=False)
        self.assertEqual(self._budget(monkey, 1440.0, 1800.0), 1440.0, "the caller's budget already fits")
        self.assertEqual(self._budget(monkey, None, 1800.0), 1690.0)
        self.assertEqual(self._budget(monkey, 1750.0, 1800.0), 1690.0)

    def test_a_run_nobody_kills_keeps_its_budget_and_its_whole_waits(self) -> None:
        monkey = self._monkey(remote=True)
        self.assertEqual(self._budget(monkey, 1440.0, None), 1440.0)
        self.assertIsNone(self._budget(monkey, None, None))
        self.assertIsNone(monkey.converge.end_by)

    def test_the_run_takes_its_step_budget_from_the_job(self) -> None:
        monkey = self._monkey(remote=False)
        monkey.app = mock.Mock(findings=[])
        monkey.app.alive.return_value = True
        monkey.resources = mock.Mock()
        monkey.keep_going, monkey.signatures, monkey.max_findings = True, set(), 5
        monkey._start_from_corpus = mock.Mock()
        monkey._keep_window_usable = mock.Mock()
        monkey._final_oracles = mock.Mock()
        monkey._periodic_oracles = mock.Mock()
        monkey._dedupe = mock.Mock()
        monkey._observe = mock.Mock()
        clock = [0.0]

        def step(*_args, **_kwargs):
            clock[0] += 100.0
            return "chord", "other"
        monkey.step = mock.Mock(side_effect=step)
        with mock.patch.object(q, "JOB_DEADLINE", 450.0), mock.patch.object(q, "SLOW_FACTOR", 1.0), \
                mock.patch.object(mk.time, "monotonic", lambda: clock[0]), \
                mock.patch.object(mk.time, "sleep", lambda _s: None):
            monkey.run(50, time_budget=4000.0)
        self.assertEqual(monkey.step.call_count, 5, "430 s of steps fit the job, not the 4000 s asked for")
        monkey._final_oracles.assert_called_once()


if __name__ == "__main__":
    unittest.main()
