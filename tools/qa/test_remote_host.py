#!/usr/bin/env python3
"""The remote profile's view of a project's two sides (remote_host.content_set)
and its convergence oracle's verdicts (monkey_oracles.RemoteConvergence)."""
from __future__ import annotations

import os
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import monkey_oracles as mo  # noqa: E402
import remote_host as rh  # noqa: E402


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


class ContentSetTests(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.host = Path(scratch.name) / "host"
        self.mirror = Path(scratch.name) / "mirror"
        _write(self.host / ".gitignore", "/build/\n")
        _write(self.host / "src" / "a.cpp", "int a;\n")
        _write(self.host / "build" / "out.o", "binary\n")  # ignored: never synced
        os.symlink(self.host / "src" / "a.cpp", self.host / "abs-link")  # absolute: a copy in the mirror
        os.symlink("does/not/exist", self.host / "dangling")
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        subprocess.run(["git", "init", "-q", str(self.host)], check=True, env=env)
        _write(self.mirror / ".gitignore", "/build/\n")
        _write(self.mirror / "src" / "a.cpp", "int a;\n")
        _write(self.mirror / "abs-link", "int a;\n")

    def diff(self) -> list[str]:
        host, mirror = rh.content_set(self.host, self.mirror)
        return mo.RemoteConvergence.differing(host, mirror)

    def test_a_synced_project_agrees(self) -> None:
        # The ignored build output, the dangling link and the link the mirror holds
        # as a copy are all as the sync defines them.
        self.assertEqual(self.diff(), [])

    def _submodule(self) -> None:
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        source = self.host.parent / "sub-source"
        _write(source / "sub.txt", "in the submodule\n")
        _write(source / ".gitignore", "*.log\n")
        for args in (("init", "-q", "-b", "main"), ("add", "-A"),
                     ("-c", "user.name=qa", "-c", "user.email=qa@example.com", "commit", "-q", "-m", "sub")):
            subprocess.run(["git", "-C", str(source), *args], check=True, env=env)
        subprocess.run(["git", "-C", str(self.host), "-c", "protocol.file.allow=always", "submodule", "add", "-q",
                        str(source), "qa-sub"], check=True, env=env)
        _write(self.mirror / "qa-sub" / "sub.txt", "in the submodule\n")
        _write(self.mirror / "qa-sub" / ".gitignore", "*.log\n")
        _write(self.mirror / ".gitmodules", (self.host / ".gitmodules").read_text())

    def test_a_checked_out_submodules_files_are_the_hosts(self) -> None:
        # Soak cf7d5083ef32: the server lists a checked-out submodule with its own
        # ls-files (WorkspaceTree::ListGitRepository) and the mirror holds
        # qa-sub/sub.txt; the oracle's one ls-files saw only the gitlink.
        self._submodule()
        self.assertEqual(self.diff(), [])
        _write(self.host / "qa-sub" / "new.txt", "made on the host\n")
        self.assertEqual(self.diff(), ["qa-sub/new.txt"])

    def test_a_file_a_submodule_ignores_is_not_owed_to_the_host(self) -> None:
        self._submodule()
        _write(self.mirror / "qa-sub" / "run.log", "local\n")
        self.assertEqual(self.diff(), [])

    def test_an_ignored_file_in_the_mirror_is_not_owed_to_the_host(self) -> None:
        _write(self.mirror / "build" / "local.o", "x\n")
        self.assertEqual(self.diff(), [])

    def test_a_host_file_it_cannot_read_is_not_compared(self) -> None:
        if os.geteuid() == 0:
            return  # permissions do not refuse root
        _write(self.host / "locked.txt", "secret\n")
        _write(self.mirror / "locked.txt", "the last copy\n")
        os.chmod(self.host / "locked.txt", 0)
        try:
            self.assertEqual(self.diff(), [])
        finally:
            os.chmod(self.host / "locked.txt", 0o644)

    def test_a_changed_file_differs(self) -> None:
        _write(self.mirror / "src" / "a.cpp", "int b;\n")
        self.assertEqual(self.diff(), ["src/a.cpp"])

    def test_a_file_created_in_the_mirror_is_owed_to_the_host(self) -> None:
        _write(self.mirror / "src" / "new.cpp", "x\n")
        self.assertEqual(self.diff(), ["src/new.cpp"])


class ConvergenceTests(unittest.TestCase):
    def _oracle(self, statuses: list[dict]) -> mo.RemoteConvergence:
        app = mock.Mock()
        app.alive.return_value = True
        app.query.side_effect = statuses + [statuses[-1]] * 400
        oracle = mo.RemoteConvergence(app, Path("/m"), Path("/h"), "remote-open qa-local:/h")
        return oracle

    def test_a_conflict_open_is_not_a_verdict(self) -> None:
        ready = {"projectRoot": "/m", "remote": {"state": "ready", "conflicts": 1}}
        oracle = self._oracle([ready])
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.outcomes["conflicted"], 1)

    def test_another_project_in_front_is_brought_back(self) -> None:
        elsewhere = {"projectRoot": "/local", "remote": {}}
        ready = {"projectRoot": "/m", "remote": {"state": "ready", "conflicts": 1}}
        oracle = self._oracle([elsewhere, ready])
        oracle.check()
        oracle.app.send_line.assert_called_once_with("remote-open qa-local:/h", record=False)

    def test_saves_the_host_refused_are_blocked_not_a_stall(self) -> None:
        # Soak 464a40fee2bd: refused saves are `blocked`, not unsent; the project
        # settles, and their files differ on purpose until the user chooses.
        blocked = {"projectRoot": "/m", "remote": {"state": "ready", "filesPending": 0, "unsentPushes": 0,
                                                    "blocked": 2}}
        oracle = self._oracle([blocked])
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.outcomes["blocked"], 1)

    def test_a_project_that_never_settles_is_reported(self) -> None:
        stuck = {"projectRoot": "/m", "remote": {"state": "connecting", "filesPending": 3}}
        oracle = self._oracle([stuck])
        with mock.patch.object(mo.time, "sleep"), mock.patch.object(mo.RemoteConvergence, "SETTLE_SECONDS", 0.0):
            found = oracle.check()
        self.assertEqual(len(found), 1)
        self.assertIn("did not settle", found[0][1])

    def test_a_slow_run_is_given_its_factor_of_the_wait(self) -> None:
        # Recorded under rr the app runs at a third of its speed: a project that
        # settles 200 s in is settling, and was reported at 90.
        import findings as fnd
        stuck = {"projectRoot": "/m", "remote": {"state": "ready", "filesPending": 5, "unsentPushes": 0}}
        settled = {"projectRoot": "/m", "remote": {"state": "ready", "filesPending": 0, "unsentPushes": 0}}
        clock = [0.0]

        def sleep(seconds: float) -> None:
            clock[0] += seconds
        answers = lambda: stuck if clock[0] < 200.0 else settled  # noqa: E731
        with mock.patch.object(mo.time, "sleep", sleep), mock.patch.object(mo.time, "monotonic", lambda: clock[0]), \
             mock.patch.object(mo.q, "SLOW_FACTOR", 3.0), \
             mock.patch("remote_host.content_set", return_value=({}, {})):
            oracle = self._oracle([stuck])
            oracle.app.query = lambda verb, args=None: answers() if verb == "status" else []
            self.assertEqual(oracle.check(), [])
            # ... and one that never does is still reported, with the same signature at any factor.
            clock[0] = 0.0
            oracle.app.query = lambda verb, args=None: stuck if verb == "status" else []
            slow = oracle.check()
        self.assertIn("did not settle within 270 s", slow[0][1])
        self.assertEqual(fnd.signature(*slow[0]),
                         fnd.signature("remote", "the remote project did not settle within 90 s "
                                                 "(state ready, 5 pending, 0 unsent)"))


class HostJournalTests(unittest.TestCase):
    """What each outside-world step did to the host's files (rh.HostJournal)."""

    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.host = Path(scratch.name) / "host"
        _write(self.host / ".gitignore", "/build/\n")
        _write(self.host / "kept.txt", "kept\n")
        _write(self.host / "gone.txt", "gone\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        subprocess.run(["git", "init", "-q", str(self.host)], check=True, env=env)

    def test_a_listing_is_the_content_set_with_sizes_and_no_ignored_file(self) -> None:
        _write(self.host / "build" / "out.o", "binary\n")
        listing = rh.host_listing(self.host)
        self.assertEqual(sorted(listing), [".gitignore", "gone.txt", "kept.txt"])
        self.assertEqual(listing["kept.txt"][0], 5)

    def test_each_step_says_what_came_went_and_changed(self) -> None:
        journal = rh.HostJournal(self.host)

        def step() -> None:
            (self.host / "gone.txt").unlink()
            _write(self.host / "new.txt", "new\n")
            _write(self.host / "kept.txt", "kept, and longer\n")
        journal.step("#7 git-switch gone.txt", step)
        journal.step("#8 chmod-ro kept.txt", lambda: None)
        self.assertEqual(journal.lines, ["#7 git-switch gone.txt: +new.txt -gone.txt ~kept.txt",
                                         "#8 chmod-ro kept.txt: no file came, went or changed"])

    def test_a_change_no_step_made_is_journalled_between_steps(self) -> None:
        journal = rh.HostJournal(self.host)
        _write(self.host / "pushed.txt", "from the mirror\n")  # the host's server applying a push
        journal.step("#1 append kept.txt", lambda: _write(self.host / "kept.txt", "kept\nmore\n"))
        (self.host / "pushed.txt").unlink()
        self.assertEqual(journal.text(), "between steps: +pushed.txt\n#1 append kept.txt: ~kept.txt\n"
                                         "between steps: -pushed.txt\n")

    def test_a_step_that_raises_is_still_journalled(self) -> None:
        journal = rh.HostJournal(self.host)

        def step() -> None:
            (self.host / "gone.txt").unlink()
            raise RuntimeError("git failed")
        with self.assertRaises(RuntimeError):
            journal.step("#2 git-merge-conflict", step)
        self.assertEqual(journal.lines, ["#2 git-merge-conflict: -gone.txt"])


class HostTerminalCallerTests(unittest.TestCase):
    """local-sshd.sh started from a shell inside a microide host terminal."""

    def test_stopping_the_host_does_not_reach_the_callers_own_server(self) -> None:
        # 2026-11-16: a soak run started from an agent's shell ended its remote job,
        # the job stopped its loopback host, and `microide-server stop` obeyed the
        # caller's MICROIDE_SERVER_SOCKET_DIR before the sandbox HOME -- it shut down
        # the server every terminal of the developer's lived in.
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        state = Path(scratch.name) / "s"
        home = state / "hosthome"
        seen = state / "stop-call"
        server = home / ".local/share/microide/server/microide-server"
        _write(server, "#!/bin/sh\n"
                       'printf "%s|%s|%s|%s|%s\\n" "$*" "$HOME" "${MICROIDE_SERVER_SOCKET_DIR-}" '
                       f'"${{MICROIDE_TERMINAL_HANDLE-}}" "${{BROWSER-}}" > "{seen}"\n')
        server.chmod(0o755)
        sshd = subprocess.Popen(["sleep", "60"])  # stands for the host's sshd: `stop` ends it
        self.addCleanup(sshd.wait)
        self.addCleanup(sshd.kill)
        (state / "sshd.pid").write_text(f"{sshd.pid}\n")
        callers = Path(scratch.name) / "callers-server"
        env = {**os.environ, "MQA_SSHD_DIR": str(state), "MICROIDE_SERVER_SOCKET_DIR": str(callers),
               "MICROIDE_TERMINAL_HANDLE": "3", "BROWSER": str(callers / "microide-browser")}
        result = subprocess.run(["bash", str(rh.SCRIPT), "stop"], env=env, capture_output=True, text=True,
                                timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(seen.read_text(), f"stop|{home}|||\n")
        self.assertEqual(sshd.wait(timeout=10), -15)



class WaitGoneTests(unittest.TestCase):
    def _sleeper(self, seconds: float) -> subprocess.Popen:
        needle = f"qa-wait-gone-{os.getpid()}-{seconds}"
        proc = subprocess.Popen([sys.executable, "-c", f"import time; time.sleep({seconds})", needle])
        self.addCleanup(proc.kill)
        return proc, needle

    def test_it_returns_once_the_process_has_exited(self):
        looks = iter([[7], [7], []])
        slept: list[float] = []
        with mock.patch.object(rh.time, "sleep", slept.append):
            self.assertTrue(rh.LoopbackHost._wait_gone(lambda: next(looks), 5.0))
        self.assertEqual(len(slept), 2, "one wait a look that still finds it, and none after")

    def test_it_gives_up_at_the_deadline_without_killing(self):
        proc, needle = self._sleeper(30)
        self.assertFalse(rh.LoopbackHost._wait_gone(lambda: rh.LoopbackHost._matching(needle), 0.2))
        self.assertIsNone(proc.poll(), "the process still runs: stop() kills what is left")

    def test_matching_skips_this_process_and_filters_by_program(self):
        proc, needle = self._sleeper(30)
        self.assertEqual(rh.LoopbackHost._matching(needle), [proc.pid])
        self.assertEqual(rh.LoopbackHost._matching(needle, program="no-such-program"), [])


class ServerPidsTests(unittest.TestCase):
    """The host's server runs as /proc/self/exe with a socket directory beside
    the install, so its command line names no part of the install: `stop` then
    waited for nothing and killed it before it wrote its coverage profile, and
    the faults that kill or stall the server reached only its `attach`es."""

    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.host = rh.LoopbackHost.__new__(rh.LoopbackHost)
        self.host.home = Path(scratch.name).resolve() / "hosthome"
        install = self.host.home / ".local" / "share" / "microide" / "server"
        install.mkdir(parents=True)
        self.program = install / "microide-server"
        shutil.copy2(shutil.which("bash"), self.program)

    def _start(self, program: str, argv: list[str]) -> subprocess.Popen:
        proc = subprocess.Popen(argv, executable=program, stdin=subprocess.PIPE)  # reads its input until it is killed
        self.addCleanup(proc.stdin.close)
        self.addCleanup(proc.wait)
        self.addCleanup(proc.kill)
        return proc

    def test_the_server_is_found_by_the_program_it_runs(self) -> None:
        server = self._start(str(self.program), ["/proc/self/exe"])
        self._start(shutil.which("bash"), [str(self.program)])
        self.assertEqual(self.host.server_pids(), [server.pid])

    def test_a_server_fault_kills_it(self) -> None:
        server = self._start(str(self.program), ["/proc/self/exe"])
        self.assertEqual(self.host.fault("server"), 1)
        self.assertEqual(server.wait(), -signal.SIGKILL)

if __name__ == "__main__":
    unittest.main()
