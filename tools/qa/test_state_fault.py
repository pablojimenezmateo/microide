"""The state-load fault: a record damaged while the app is closed, and what the
next start owes the user. Each wrong app below is one the oracle must report."""
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import monkey_oracles as mo

ORIGINAL = bytes(range(64)) * 4


class _App:
    """An app that does what PersistenceService does, or one thing wrong."""

    def __init__(self, work: Path, wrong: str = "") -> None:
        self.work = work
        self.project = Path("/somewhere/taskflow")
        self.wrong = wrong
        self.rows: list[dict] = []
        self.starts = 0
        self.running = True
        project = work / "state" / "microide" / "projects" / "taskflow-1"
        other = work / "state" / "microide" / "projects" / "another-0"
        project.mkdir(parents=True)
        other.mkdir()
        for record in (work / "state" / "microide" / "recents", project / "session", project / "config"):
            record.write_bytes(ORIGINAL)
        (other / "session").write_bytes(b"another project's, which this launch never reads")

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        assert what == "notifications"
        return list(self.rows)

    def restart(self, between=None) -> None:
        self.running = False
        if self.wrong == "writes over" and self.starts == 1:
            for record in (self.work / "state" / "microide").rglob("*"):
                if record.is_file() and not os.access(record, os.R_OK):
                    record.chmod(0o600)
                    record.write_bytes(b"a newer session")
                    record.chmod(0)
        if between is not None:
            between()
        self.starts += 1
        self.rows = []
        if self.wrong == "does not start":
            return
        self.running = True
        for role, (pattern, name) in mo.STATE_FAULT_RECORDS.items():
            for record in sorted((self.work / "state" / "microide").glob(pattern.format(project="taskflow"))):
                self._load(record, name)

    def _load(self, record: Path, name: str) -> None:
        if self.wrong == "says nothing":
            return
        if not os.access(record, os.R_OK):
            self.rows.append({"message": f"Could not read {name}. Nothing is saved over what is stored until it "
                                         f"can be read. {record}: permission denied."})
            return
        data = record.read_bytes()
        if data == ORIGINAL:
            if self.wrong == "still reported" and self.starts == 2:
                self.rows.append({"message": f"Could not read {name}. {record}: permission denied."})
            return
        if self.wrong == "format unknown":
            self.rows.append({"message": f"Could not read {name}. {record}: written in a format this version "
                                         "does not know."})
            return
        aside = Path(str(record) + ".damaged-20261227-010203")
        if self.wrong != "names no file":
            record.rename(aside)
            if self.wrong == "keeps other bytes":
                aside.write_bytes(b"tidied")
        self.rows.append({"message": f"Found damage in {name}; starting without what it held. "
                                     f"The damaged file is kept as {aside}."})


class StateLoadFaultTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        for name in ("NOTICE_SECONDS",):
            patch = mock.patch.object(mo.StateLoadFault, name, 0.0)
            patch.start()
            self.addCleanup(patch.stop)
        sleep = mock.patch.object(mo.time, "sleep", lambda seconds: None)
        sleep.start()
        self.addCleanup(sleep.stop)

    def judge(self, kind: str, role: str, wrong: str = ""):
        work = Path(self.tmp.name) / f"{kind}-{role}-{wrong.replace(' ', '-')}"
        app = _App(work, wrong)
        oracle = mo.StateLoadFault(app)
        return oracle.run(kind, role), oracle, app

    def test_an_app_that_keeps_its_word_is_clean_for_every_fault_of_every_record(self) -> None:
        for kind in mo.STATE_FAULT_KINDS:
            for role in mo.STATE_FAULT_RECORDS:
                found, oracle, app = self.judge(kind, role)
                self.assertEqual(found, [], f"{kind} {role}")
                self.assertEqual(dict(oracle.outcomes), {kind: 1})
                self.assertEqual(app.starts, 2 if kind == "unreadable" else 1)
                record = oracle.record(role)
                if kind == "unreadable":
                    self.assertEqual(record.read_bytes(), ORIGINAL, "and the record is readable again after")

    def test_damage_read_as_an_unknown_format_is_clean_when_the_record_is_left_alone(self) -> None:
        self.assertEqual(self.judge("corrupt", "recents", "format unknown")[0], [])

    def test_a_start_that_says_nothing_is_reported(self) -> None:
        for kind in mo.STATE_FAULT_KINDS:
            found, _, _ = self.judge(kind, "project-session", "says nothing")
            self.assertEqual([k for k, _ in found], ["data"], kind)
            self.assertIn("said nothing of it: the project session", found[0][1])

    def test_an_app_that_does_not_start_is_reported(self) -> None:
        found, _, _ = self.judge("short", "recents", "does not start")
        self.assertIn("did not start with a damaged state record", found[0][1])

    def test_a_notice_that_names_no_kept_file_is_reported(self) -> None:
        found, _, _ = self.judge("corrupt", "project-settings", "names no file")
        self.assertIn("names no file that exists", found[0][1])

    def test_a_kept_file_without_the_damaged_bytes_is_reported(self) -> None:
        found, _, _ = self.judge("short", "recents", "keeps other bytes")
        self.assertIn("does not hold the damaged bytes", found[0][1])

    def test_an_unreadable_record_written_over_is_reported(self) -> None:
        found, _, app = self.judge("unreadable", "project-session", "writes over")
        self.assertIn("was written over", found[0][1])

    def test_a_record_still_reported_once_readable_is_reported(self) -> None:
        found, _, _ = self.judge("unreadable", "recents", "still reported")
        self.assertIn("can be read again is still reported", found[0][1])

    def test_a_run_with_no_such_record_judges_nothing_and_says_so(self) -> None:
        work = Path(self.tmp.name) / "none"
        app = _App(work)
        (work / "state" / "microide" / "recents").unlink()
        oracle = mo.StateLoadFault(app)
        self.assertEqual(oracle.run("corrupt", "recents"), [])
        self.assertEqual(dict(oracle.outcomes), {"no record": 1})

    def test_only_the_launched_projects_record_is_damaged(self) -> None:
        _, oracle, app = self.judge("corrupt", "project-session")
        other = app.work / "state" / "microide" / "projects" / "another-0" / "session"
        self.assertEqual(other.read_bytes(), b"another project's, which this launch never reads")
        twin = app.work / "state" / "microide" / "projects" / "taskflow-2"
        twin.mkdir()
        (twin / "config").write_bytes(ORIGINAL)
        self.assertIsNone(oracle.record("project-settings"), "two projects of one folder name: neither is picked")
        self.assertEqual(oracle.run("short", "project-settings"), [])
        self.assertEqual(oracle.outcomes["no record"], 1)

    def test_an_unreadable_record_is_readable_again_whatever_the_verdict(self) -> None:
        for wrong in ("says nothing", "does not start", "writes over"):
            _, _, app = self.judge("unreadable", "recents", wrong)
            records = [path for path in (app.work / "state").rglob("*") if path.is_file()]
            self.assertEqual([path.name for path in records if not os.access(path, os.R_OK)], [], wrong)
            self.assertEqual(len(records), 4, wrong)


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
