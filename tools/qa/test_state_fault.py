"""The monkey's `statefault` source: it quits with nothing unsaved, records the
fault before it makes it, and a replay makes the same one. The oracle itself
(StateLoadFault) is tested in test_monkey_oracles.py."""
import unittest

import monkey_oracles as mo


class _Faults:
    def __init__(self) -> None:
        self.ran: list[tuple[str, str]] = []
        self.outcomes: dict = {}

    def run(self, kind, role):
        self.ran.append((kind, role))
        return [("data", "it said nothing")] if role == "recents" else []


class _Documents:
    def __init__(self, dirty_until_saved: bool, saves: list) -> None:
        self.dirty = dirty_until_saved
        self.saves = saves

    def documents(self, all_projects=False):
        assert all_projects, "a second project's unsaved buffer makes the quit ask too"
        return [{"path": "a", "dirty": self.dirty and not self.saves}, {"path": "b", "dirty": False}]


class StateFaultActionTest(unittest.TestCase):
    def monkey(self, seed: int, dirty: bool = False, saves_take: bool = True, relaunches: int = 0):
        import random
        import monkey as mk
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.rng = random.Random(seed)
        monkey.step_index = 9
        monkey.state = "s"
        monkey.relaunches = relaunches
        monkey.max_relaunches = 3
        monkey.state_faults = _Faults()
        monkey.sent = []
        saves: list = []
        monkey.data = _Documents(dirty, saves if saves_take else [])
        monkey.reported = []
        monkey._report = lambda label, found: monkey.reported.append((label, found))
        monkey.type_action = lambda: "type:instead"

        class App:
            def send_line(self, line, **_):
                monkey.sent.append(line)
                saves.append(line)

            def record_external(self, row):
                monkey.sent.append(row)
        monkey.app = App()
        return monkey

    def test_it_records_the_fault_before_it_runs_it_and_reports_the_verdict(self) -> None:
        seen = set()
        for seed in range(60):
            monkey = self.monkey(seed)
            key = monkey.statefault_action()
            kind, role = monkey.state_faults.ran[0]
            seen.add((kind, role))
            self.assertEqual(monkey.sent, [{"external": "state-fault", "target": f"{kind}:{role}"}])
            self.assertEqual(key, f"statefault:{kind}-{role}")
            self.assertEqual(monkey.reported[0][1], [("data", "it said nothing")] if role == "recents" else [])
            self.assertEqual((monkey.relaunches, monkey.state), (1, "relaunched"))
        self.assertEqual(len(seen), len(mo.STATE_FAULT_KINDS) * len(mo.STATE_FAULT_RECORDS))

    def test_unsaved_text_is_saved_first_and_a_buffer_that_stays_unsaved_stops_it(self) -> None:
        monkey = self.monkey(1, dirty=True)
        monkey.statefault_action()
        self.assertEqual(monkey.sent[0], "save-all")
        self.assertEqual(len(monkey.state_faults.ran), 1)
        monkey = self.monkey(1, dirty=True, saves_take=False)
        self.assertEqual(monkey.statefault_action(), "statefault:unsaved")
        self.assertEqual((monkey.state_faults.ran, monkey.relaunches), ([], 0))

    def test_a_run_out_of_relaunches_does_something_else(self) -> None:
        monkey = self.monkey(1, relaunches=3)
        self.assertEqual(monkey.statefault_action(), "type:instead")
        self.assertEqual(monkey.state_faults.ran, [])

    def test_a_replay_runs_the_recorded_fault_and_ignores_one_it_does_not_know(self) -> None:
        monkey = self.monkey(1)
        monkey.replay_external({"external": "state-fault", "target": "short:project-session"})
        monkey.replay_external({"external": "state-fault", "target": "melted:recents"})
        self.assertEqual(monkey.state_faults.ran, [("short", "project-session")])
        self.assertEqual(monkey.sent, [{"external": "state-fault", "target": "short:project-session"},
                                       {"external": "state-fault", "target": "melted:recents"}])


if __name__ == "__main__":
    unittest.main()
