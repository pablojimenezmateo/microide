"""The monkey's remote faults: each is recorded before it is made, the judged
ones (a host that stops answering, a save the host refuses) go to their
oracles, and a replay makes the same fault. The oracles themselves (HostStall,
PushRefused) are tested in test_monkey_oracles.py."""
import signal
import tempfile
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
        self.evidence = {"kept": b"by the judge"}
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
        monkey.pull_cut = _Judge()
        monkey.conflict_rows = _Judge()
        monkey.host_history = _Judge()
        monkey.mirror_removal = _Judge()
        monkey.second_notes_client = _Judge()
        monkey.notes_converge = type("Notes", (), {"hub": Path(tempfile.mkdtemp(prefix="hub-")) / "notes"})()
        monkey.notes_hub_steps = []
        monkey.log = []
        monkey._report = lambda label, found: monkey.log.append(("report", label, found))
        monkey._report_with_evidence = lambda label, found, evidence: monkey.log.append(("report", label, found, evidence))
        monkey._report_converged = lambda label: monkey.log.append(("converged", label))

        class Host:
            def fault(self, kind):
                monkey.log.append(("fault", kind))

        class App:
            wayland = False
            shown: dict = {"modal": None, "overlay": {"visible": False}, "menu": {"open": False}}

            def ui(self):
                return self.shown

            def record_external(self, row):
                monkey.log.append(("row", row))

            def send_line(self, line, **_):
                monkey.log.append(("line", line))

            def type(self, text):
                monkey.log.append(("type", text))
        monkey.host = Host()
        monkey.app = App()
        return monkey

    hubs: dict = {}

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
            if key.startswith(("remote:fault-", "remote:notes-")):
                seen.setdefault(key, monkey.log)
                self.hubs[key] = monkey
        return seen

    def test_every_fault_is_drawn_recorded_first_and_judged_or_made(self) -> None:
        seen = self.faults()
        self.assertEqual(sorted(key for key in seen if "fault" in key),
                         ["remote:fault-conflict", "remote:fault-history", "remote:fault-link", "remote:fault-mirror", "remote:fault-notesclient", "remote:fault-pullcut", "remote:fault-refuse", "remote:fault-server",
                          "remote:fault-stall"])
        conflict = seen["remote:fault-conflict"]
        self.assertEqual(conflict[0][1]["target"].split(":")[0::2], ["conflict", "src/main.cpp"])
        self.assertIn(conflict[0][1]["target"].split(":")[1], ("local", "remote", "merge"))
        self.assertEqual([entry[0] for entry in conflict[1:]], ["report", "converged"])
        history = seen["remote:fault-history"]
        self.assertEqual(history[0], ("row", {"external": "remote-fault", "target": "history", "counter": 41}))
        self.assertEqual([entry[0] for entry in history[1:]], ["report"])
        notes = seen["remote:fault-notesclient"]
        self.assertEqual(notes[0], ("row", {"external": "remote-fault", "target": "notesclient", "counter": 41}))
        self.assertEqual([entry[0] for entry in notes[1:]], ["report", "converged"])
        self.assertEqual(notes[1][3], {"kept": b"by the judge"})
        mirror = seen["remote:fault-mirror"]
        self.assertIn(mirror[0][1]["target"], ("mirror:plain", "mirror:unsent"))
        self.assertEqual([entry[0] for entry in mirror[1:]], ["report", "converged"])
        cut = seen["remote:fault-pullcut"]
        self.assertEqual(cut[0], ("row", {"external": "remote-fault", "target": "pullcut", "counter": 41}))
        self.assertEqual([entry[0] for entry in cut[1:]], ["report", "converged"])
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
        self.assertEqual(refuse[1][2:], ([("remote", "a verdict")], {"kept": b"by the judge"}))

    def test_the_second_client_changes_the_hubs_notes_recorded_first_and_replayed_alike(self) -> None:
        import monkey_oracles as mo
        seen = self.faults()
        self.assertEqual(sorted(key for key in seen if key.startswith("remote:notes-")),
                         sorted(f"remote:notes-{op}" for op in mo.NOTES_HUB_OPS))
        log = seen["remote:notes-create"]
        self.assertEqual(log[0], ("row", {"external": "notes-hub", "target": "create", "counter": 41}))
        monkey = self.hubs["remote:notes-create"]
        hub = monkey.notes_converge.hub
        self.assertEqual([path.name for path in hub.iterdir()], ["hub-41.md"])
        self.assertEqual(monkey.notes_hub_steps, ["step 3: created hub-41.md"])
        for key, entries in seen.items():
            if not key.startswith("remote:notes-"):
                continue
            lines = [entry[1] for entry in entries if entry[0] == "line"]
            self.assertLessEqual(set(lines), {"notes-sync", "quick-note"}, key)
            self.assertEqual("quick-note" in lines, any(entry[0] == "type" for entry in entries),
                             "this machine's own note is typed into, and nothing else is")
        monkey.replay_external({"external": "notes-hub", "target": "append", "counter": 7})
        self.assertIn("added by the other machine 7", (hub / "hub-41.md").read_text())
        self.assertEqual(monkey.notes_hub_steps[-1], "step 3: appended to hub-41.md")

    def test_a_refusal_with_no_file_to_refuse_records_and_makes_nothing(self) -> None:
        seen = self.faults(candidate=None)
        self.assertEqual(seen["remote:fault-refuse-nothing"], [])
        self.assertEqual(seen["remote:fault-conflict-nothing"], [])
        self.assertNotIn("remote:fault-conflict", seen)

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
        monkey.replay_external({"external": "remote-fault", "target": "conflict:remote:docs/a:b.md", "counter": 14})
        self.assertEqual(monkey.conflict_rows.ran, [("docs/a:b.md", "remote", "// changed on both sides 14")])
        for target in ("conflict", "conflict:remote", "conflict:sideways:docs/a.md"):
            monkey.replay_external({"external": "remote-fault", "target": target, "counter": 15})
        self.assertEqual(len(monkey.conflict_rows.ran), 1, "a row naming no file or no way settles nothing")
        monkey.replay_external({"external": "remote-fault", "target": "history", "counter": 16})
        self.assertEqual(monkey.host_history.ran, [(16,)], "the lines carry the fault's number")
        monkey.replay_external({"external": "remote-fault", "target": "mirror:unsent", "counter": 19})
        monkey.replay_external({"external": "remote-fault", "target": "mirror:sideways", "counter": 20})
        self.assertEqual(monkey.mirror_removal.ran, [("unsent", 19)], "a row that names no way removes nothing")
        monkey.replay_external({"external": "remote-fault", "target": "pullcut", "counter": 13})
        self.assertEqual(monkey.pull_cut.ran, [(13,)], "the cut file is the one its counter names")
        self.assertEqual([entry[:2] for entry in monkey.log[-2:]],
                         [("report", "a pull was cut mid-transfer at step 3"),
                          ("converged", "after a pull cut mid-transfer at step 3")])

    def test_the_second_notes_app_reaches_the_runs_host_with_homes_of_its_own(self) -> None:
        import microide_qa as q
        monkey = self.monkey(1)
        monkey.host.launch_args = lambda: ["--set", "remote.ssh_command", "ssh -F here"]
        monkey.app.binary, monkey.app.size = Path("/b/microide"), (800, 600)
        monkey.app.env = {"MICROIDE_SERVER_BINARY": "/b/server", "XDG_DATA_HOME": "/the/runs/own"}
        with mock.patch.object(q.App, "launch") as launch:
            self.assertIs(monkey._second_app(), launch.return_value)
        launch.assert_called_once_with(binary=Path("/b/microide"), size=(800, 600),
                                       extra_args=["--set", "remote.ssh_command", "ssh -F here"],
                                       extra_env={"MICROIDE_SERVER_BINARY": "/b/server"})

    def test_what_is_in_front_holds_the_faults_that_work_by_the_pointer(self) -> None:
        for front in ({"modal": "confirm"}, {"overlay": {"visible": True}}, {"menu": {"open": True}},
                      {"menu": {"contextMenu": True}}, {"menu": {"overflow": True}}):
            monkey = self.monkey(1)
            monkey.app.shown = front
            monkey.host_history.outcomes = {"something was in front": 0}
            monkey.conflict_rows.outcomes = {"something was in front": 0}
            monkey.push_refused.outcomes = {"something was in front": 0}
            for _ in range(2):
                monkey.replay_external({"external": "remote-fault", "target": "history", "counter": 16})
                monkey.replay_external({"external": "remote-fault", "target": "conflict:local:src/main.cpp",
                                        "counter": 17})
                monkey.replay_external({"external": "remote-fault", "target": "refuse:src/main.cpp", "counter": 18})
            self.assertEqual((monkey.host_history.ran, monkey.conflict_rows.ran, monkey.push_refused.ran),
                             ([], [], []), front)
            self.assertEqual(monkey.push_refused.outcomes, {"something was in front": 2}, "typed text goes there too")
            self.assertEqual((monkey.host_history.outcomes, monkey.conflict_rows.outcomes),
                             ({"something was in front": 2}, {"something was in front": 2}))
            self.assertEqual({entry[0] for entry in monkey.log}, {"row"},
                             "neither is reported nor handed to the host as a plain fault")
            monkey.replay_external({"external": "remote-fault", "target": "pullcut", "counter": 18})
            self.assertEqual(monkey.pull_cut.ran, [(18,)], "a fault that needs no pointer runs under it")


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
