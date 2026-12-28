"""A pause ends the runner's checks and verifications between two actions: no
verdict, the finding back in its queue, and lanes that wait minutes, not an hour."""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[0] / "qa"))
import minimize  # noqa: E402
import soak  # noqa: E402


class CheckOnlyStopTests(unittest.TestCase):
    def check_only(self, pause_after: int | None) -> tuple[int, dict, int]:
        """minimize.py --check-only --runs 6 with replays that show the finding;
        PAUSE appears during replay `pause_after`."""
        replays = []
        with tempfile.TemporaryDirectory() as scratch:
            stop, replay, binary = Path(scratch) / "PAUSE", Path(scratch) / "replay.json", Path(scratch) / "microide"
            replay.write_text(json.dumps({"actions": [{"key": "a"}]}))
            binary.write_text("app")

            def replay_record(_record, _binary, _out, actions, check, stop: object):
                replays.append(actions)
                if len(replays) == pause_after:
                    (Path(scratch) / "PAUSE").write_text("lanes")
                if stop():
                    raise minimize.q.ReplayStopped
                return SimpleNamespace(), [{"signature": "sig", "kind": "log"}]

            argv = ["minimize.py", str(replay), "--signature", "sig", "--binary", str(binary), "--check-only",
                    "--runs", "6", "--jobs", "1", "--stop-file", str(stop)]
            said = io.StringIO()
            with mock.patch.object(sys, "argv", argv), mock.patch.object(minimize, "exit_on_sigterm"), \
                 mock.patch.object(minimize.qa_run, "replay_record", replay_record), contextlib.redirect_stdout(said):
                code = minimize.main()
        return code, json.loads(said.getvalue().splitlines()[-1]), len(replays)

    def test_an_undisturbed_check_measures_its_rate(self) -> None:
        code, report, replays = self.check_only(pause_after=None)
        self.assertEqual((code, report["rate"], report["ran"], replays), (0, 1.0, 6, 6))

    def test_a_pause_ends_it_without_a_rate(self) -> None:
        code, report, replays = self.check_only(pause_after=2)
        self.assertEqual((code, report, replays), (minimize.STOPPED_EXIT, {"stopped": "stopped: PAUSE exists"}, 2))


class RunnerTests(unittest.TestCase):
    def test_the_two_programs_agree_on_the_exit(self) -> None:
        self.assertEqual(soak.PAUSED_EXIT, minimize.STOPPED_EXIT)

    def test_only_the_runners_replays_watch_the_pause(self) -> None:
        for yields in (True, False):
            with mock.patch.object(soak, "run_replays", return_value=None) as run:
                soak.run_check_replays(["minimize.py"], 3, {}, yields=yields)
            self.assertEqual("--stop-file" in run.call_args.args[0], yields)

    def test_a_stopped_check_is_no_result(self) -> None:
        stopped = SimpleNamespace(returncode=soak.PAUSED_EXIT, stdout='{"stopped": "x"}\n', stderr="")
        with mock.patch.object(soak, "run_replays", return_value=stopped):
            with self.assertRaises(soak.ReplaysPaused):
                soak.run_check_replays(["minimize.py"], 3, {}, yields=True)

    def reap(self, job_type: soak.JobType, cell: str, code: int) -> dict:
        state: dict = {"pending_checks": ["c9"], "pending_verifies": ["v9"]}
        with tempfile.TemporaryDirectory() as out:
            job = SimpleNamespace(type=job_type, cell=cell, out=Path(out) / "job", proc=SimpleNamespace(returncode=code))
            soak.reap_job(job, state, lambda _line: None)
        return state

    def test_a_job_a_pause_ended_is_first_in_its_queue_again(self) -> None:
        self.assertEqual(self.reap(soak.VERIFY_JOB, "verify/a1", soak.PAUSED_EXIT)["pending_verifies"], ["a1", "v9"])
        self.assertEqual(self.reap(soak.CHECK_JOB, "check/a1", soak.PAUSED_EXIT)["pending_checks"], ["a1", "c9"])

    def test_a_finished_job_or_a_hunt_is_not_queued_again(self) -> None:
        untouched = {"pending_checks": ["c9"], "pending_verifies": ["v9"]}
        self.assertEqual(self.reap(soak.VERIFY_JOB, "verify/a1", 0), untouched)
        self.assertEqual(self.reap(soak.HUNT_JOB, "hunt/a1", soak.PAUSED_EXIT), untouched)

    def test_a_paused_verification_books_nothing(self) -> None:
        def paused(*_args, **_kwargs):
            raise soak.ReplaysPaused
        with mock.patch.object(soak, "verify_one", paused), mock.patch.object(soak, "load_state", return_value={}), \
             contextlib.redirect_stdout(io.StringIO()):
            code = soak.cmd_verify(SimpleNamespace(sig="a1", yield_to_pause=True))
        self.assertEqual(code, soak.PAUSED_EXIT)


if __name__ == "__main__":
    unittest.main()
