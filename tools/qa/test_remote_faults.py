"""The monkey's remote faults: each is recorded before it is made, the judged
ones (a host that stops answering, a save the host refuses) go to their
oracles, and a replay makes the same fault. The oracles themselves (HostStall,
PushRefused) are tested in test_monkey_oracles.py."""
import signal
import unittest
from pathlib import Path
from unittest import mock

import remote_host as rh


class _Judge:
    def __init__(self, name=None) -> None:
        self.name = name
        self.ran: list = []
        self.outcomes: dict = {}

    def candidate(self, files):
        return self.name

    def run(self, *args):
        self.ran.append(args)
        return [("remote", "a verdict")]


class RemoteFaultActionTest(unittest.TestCase):
    def monkey(self, seed: int, candidate="src/main.cpp"):
        import random
        import monkey as mk
        monkey = mk.Monkey.__new__(mk.Monkey)
        monkey.rng = random.Random(seed)
        monkey.step_index = 3
        monkey.counter = 40
        monkey.files = ["src/main.cpp"]
        monkey.host_stall = _Judge()
        monkey.push_refused = _Judge(candidate)
        monkey.log = []
        monkey._report = lambda label, found: monkey.log.append(("report", label, found))
        monkey._report_converged = lambda label: monkey.log.append(("converged", label))

        class Host:
            def fault(self, kind):
                monkey.log.append(("fault", kind))

        class App:
            wayland = False

            def record_external(self, row):
                monkey.log.append(("row", row))

            def send_line(self, line, **_):
                monkey.log.append(("line", line))
        monkey.host = Host()
        monkey.app = App()
        return monkey

    def faults(self, candidate="src/main.cpp"):
        """{action key: the monkey's log} for the first seed that drew each fault."""
        seen: dict[str, list] = {}
        for seed in range(400):
            monkey = self.monkey(seed, candidate)
            with mock.patch.object(type(monkey), "command_action", lambda self: "command", create=True):
                try:
                    key = monkey.remote_action()
                except AttributeError:
                    continue
            if key.startswith("remote:fault-"):
                seen.setdefault(key, monkey.log)
        return seen

    def test_every_fault_is_drawn_recorded_first_and_judged_or_made(self) -> None:
        seen = self.faults()
        self.assertEqual(sorted(seen), ["remote:fault-link", "remote:fault-refuse", "remote:fault-server",
                                        "remote:fault-stall"])
        for kind in ("link", "server"):
            self.assertEqual(seen[f"remote:fault-{kind}"],
                             [("row", {"external": "remote-fault", "target": kind, "counter": 41}), ("fault", kind)])
        stall = seen["remote:fault-stall"]
        self.assertEqual(stall[0], ("row", {"external": "remote-fault", "target": "stall", "counter": 41}))
        self.assertEqual([entry[0] for entry in stall[1:]], ["report", "converged"])
        self.assertEqual(stall[1][2], [("remote", "a verdict")])
        refuse = seen["remote:fault-refuse"]
        self.assertEqual(refuse[0], ("row", {"external": "remote-fault", "target": "refuse:src/main.cpp",
                                             "counter": 41}))
        self.assertEqual(refuse[1][2], [("remote", "a verdict")])

    def test_a_refusal_with_no_file_to_refuse_records_and_makes_nothing(self) -> None:
        seen = self.faults(candidate=None)
        self.assertEqual(seen["remote:fault-refuse-nothing"], [])

    def test_a_replay_judges_the_same_file_with_the_same_marker(self) -> None:
        monkey = self.monkey(1)
        monkey.replay_external({"external": "remote-fault", "target": "refuse:docs/a b.md", "counter": 9})
        self.assertEqual(monkey.push_refused.ran, [("docs/a b.md", "// refused by the host 9")])
        monkey.replay_external({"external": "remote-fault", "target": "stall", "counter": 10})
        self.assertEqual(monkey.host_stall.ran, [()])
        monkey.replay_external({"external": "remote-fault", "target": "refuse", "counter": 11})
        self.assertEqual(len(monkey.push_refused.ran), 1, "a row that names no file refuses nothing")
        monkey.replay_external({"external": "remote-fault", "target": "link", "counter": 12})
        self.assertEqual(monkey.log[-1], ("fault", "link"))


class LoopbackStallTest(unittest.TestCase):
    def test_a_stall_stops_the_hosts_server_processes_and_a_resume_sets_them_going(self) -> None:
        host = rh.LoopbackHost.__new__(rh.LoopbackHost)
        host.home = Path("/hosthome")
        signalled: list[tuple[int, int]] = []
        with mock.patch.object(rh.LoopbackHost, "_matching", staticmethod(lambda needle, program=None: [5, 6])), \
                mock.patch.object(rh.os, "kill", lambda pid, number: signalled.append((pid, number))):
            self.assertEqual(host.server_pids(), [5, 6])
            self.assertEqual(host.fault("stall"), 2)
            self.assertEqual(host.fault("resume"), 2)
            self.assertEqual(host.fault("unknown"), 0)
        self.assertEqual(signalled, [(5, signal.SIGSTOP), (6, signal.SIGSTOP), (5, signal.SIGCONT), (6, signal.SIGCONT)])


if __name__ == "__main__":
    unittest.main()
