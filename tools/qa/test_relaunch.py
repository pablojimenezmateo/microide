#!/usr/bin/env python3
"""App.restart / App.crash_and_relaunch start the next process with the right
command line. Every suite scenario that restarts the app goes through these, and
a NameError in restart() failed eleven of them in CI (15b3a202a) while the
unittests stayed green: nothing called it outside a live app."""
from __future__ import annotations

import sys
import tempfile
import time
import unittest
from unittest import mock
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))

import microide_qa as q  # noqa: E402


def _stopped_app(work: str) -> tuple[q.App, list[Path | None]]:
    app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
    app.project = Path(work) / "proj"
    spawned: list[Path | None] = []
    app._spawn = lambda project, extra_args: spawned.append(project)  # type: ignore[method-assign]
    app.alive = lambda: False  # type: ignore[method-assign]
    app.new_log_lines = lambda: []  # type: ignore[method-assign]
    return app, spawned


class DyingTests(unittest.TestCase):
    """App.dying(): whether a request that just failed failed against a dead app."""

    def app(self, work: str, recorder_pid: int, app_pid: int, recording: bool) -> q.App:
        import subprocess
        app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
        app.proc = subprocess.Popen.__new__(subprocess.Popen)
        app.proc.pid, app.proc.returncode = recorder_pid, None
        app.proc.poll = lambda: None  # type: ignore[method-assign]
        app._rr_mode = "1" if recording else ""
        app._app_pid = app_pid if recording else None
        return app

    def test_an_app_rr_has_reaped_is_gone_while_rr_still_stands(self) -> None:
        # rr gave up at a system call it cannot record: it kills and reaps the
        # app and is still exiting. The request in flight was filed as "the app
        # closed the control connection", an app finding, for the recorder's limit.
        import os
        import subprocess
        gone = subprocess.Popen(["true"])
        gone.wait()
        with tempfile.TemporaryDirectory() as work:
            self.assertTrue(self.app(work, os.getpid(), gone.pid, recording=True).dying())
            # ... and a live app under a live recorder is not (this process, for both).
            self.assertFalse(self.app(work, os.getpid(), os.getpid(), recording=True).dying())

    def test_unrecorded_the_process_itself_is_what_counts(self) -> None:
        import os
        with tempfile.TemporaryDirectory() as work:
            self.assertFalse(self.app(work, os.getpid(), 0, recording=False).dying())


class RelaunchTests(unittest.TestCase):
    def test_restart_relaunches_on_the_run_project(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            app, spawned = _stopped_app(work)
            app.restart()
        self.assertEqual(spawned, [Path(work) / "proj"])

    def test_restart_relaunches_on_a_named_project(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            app, spawned = _stopped_app(work)
            app.restart(project=Path("/other"))
        self.assertEqual(spawned, [Path("/other")])

    def _restart_findings(self, work: str, log: str, recording: bool) -> list[tuple[str, str]]:
        app, _ = _stopped_app(work)
        app.proc = SimpleNamespace(returncode=1)
        app._rr_mode = "chaos" if recording else ""
        app.log_path = Path(work) / "app.log"
        app.log_path.write_text(log)
        app.expect = lambda ok, message, detail="": app.findings.append(q.Finding("expect", message))
        app.restart()
        return [(finding.kind, finding.detail) for finding in app.findings]

    def test_a_recorder_that_gave_up_during_the_quit_is_not_the_apps_exit_status(self) -> None:
        # rr hit its own assertion while the app, its loop ended, was exiting: the
        # status 1 is rr's (soak e6e7a5f99797).
        log = ("microide quit: the main loop ends after event 0x800f\n"
               "[FATAL src/Task.cc:3557:ptrace_if_stopped() errno: ESRCH] \n"
               " (task 3599297 (rec:3599297) at time 18083)\n"
               " -> Assertion `is_stopped_' failed to hold. \n")
        with tempfile.TemporaryDirectory() as work:
            ((kind, detail),) = self._restart_findings(work, log, recording=True)
            self.assertEqual(kind, "recorder")
            self.assertIn("is_stopped_", detail)
            app_failed = [("expect", "quit exited with status 1")]
            self.assertEqual(self._restart_findings(work, log, recording=False), app_failed)
            self.assertEqual(self._restart_findings(work, "microide quit\n", recording=True), app_failed)

    def test_crash_and_relaunch_into_the_workspace_names_no_project(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            app, spawned = _stopped_app(work)
            app.crash_and_relaunch(restore_workspace=True)
            app.crash_and_relaunch()
        self.assertEqual(spawned, [None, Path(work) / "proj"])


class StartupWaitTests(unittest.TestCase):
    def _app(self, alive: bool) -> tuple[q.App, list[tuple]]:
        app = q.App.__new__(q.App)
        captured: list[tuple] = []
        app.alive = lambda: alive  # type: ignore[method-assign]
        app._main_thread_sched = lambda: (1.0, 2.0)  # type: ignore[method-assign]
        app.capture_stall = lambda why, before=None, waited=0.0: captured.append((why, before, waited))  # type: ignore[method-assign]
        return app, captured

    def test_a_startup_step_that_never_arrives_is_filed_with_the_apps_stacks(self):
        app, captured = self._app(alive=True)
        with self.assertRaises(q.QaFailure):
            app._wait_for_startup(lambda: False, 0.15 / q.SLOW_FACTOR, "the window never presented its first frame")
        self.assertEqual(len(captured), 1)
        why, before, waited = captured[0]
        self.assertEqual(why, "the window never presented its first frame")
        self.assertEqual(before, (1.0, 2.0))
        self.assertGreater(waited, 0.1)

    def test_a_main_thread_that_computes_is_waited_for_at_a_release_builds_speed(self):
        app, captured = self._app(alive=True)
        began = time.monotonic()
        app._main_thread_sched = lambda: (time.monotonic() - began, 0.0)  # type: ignore[method-assign]
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0):
            with self.assertRaises(q.QaFailure):
                app._wait_for_startup(lambda: False, 0.15 / q.SLOW_FACTOR, "the window to take the run's size")
        self.assertGreater(captured[0][2], 0.5)

    def test_time_queued_for_a_cpu_is_not_the_apps(self):
        # Soak c2a986fa83cb: 60 s, 40 of them runnable without a CPU.
        def waited_with(queued_share: float) -> float:
            app, captured = self._app(alive=True)
            clock = [0.0]
            app._main_thread_sched = lambda: (0.0, queued_share * clock[0])  # type: ignore[method-assign]
            with mock.patch.object(q.time, "monotonic", lambda: clock[0]), \
                 mock.patch.object(q.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + 1.0)):
                with self.assertRaises(q.QaFailure):
                    app._wait_for_startup(lambda: False, 20.0 / q.SLOW_FACTOR, "the control channel never came up")
            return captured[0][2]
        self.assertEqual(waited_with(0.0), 20.0, "a blocked app gets the limit and no more")
        self.assertEqual(waited_with(0.75), 80.0, "one the machine kept waiting gets its own 20 s")

    def test_an_answer_that_took_the_whole_wait_is_asked_for_again(self):
        app, captured = self._app(alive=True)
        clock = [0.0]
        answers = iter([False, True])

        def slow_answer() -> bool:
            clock[0] += 25.0
            return next(answers)
        with mock.patch.object(q.time, "monotonic", lambda: clock[0]):
            app._wait_for_startup(slow_answer, 5.0, "soak 7eb9e838a8a0: the first answer was from before the resize")
        self.assertEqual(captured, [])

    def test_a_step_that_arrives_and_an_app_that_exits_capture_nothing(self):
        app, captured = self._app(alive=True)
        app._wait_for_startup(lambda: True, 5.0, "never")
        gone, captured_gone = self._app(alive=False)
        gone._wait_for_startup(lambda: False, 5.0, "never")
        self.assertEqual(captured + captured_gone, [])


if __name__ == "__main__":
    unittest.main()
