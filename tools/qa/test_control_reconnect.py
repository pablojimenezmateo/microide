"""A control connection the app sheds costs one request, not the rest of the run."""
import contextlib
import json
import os
import socket
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import microide_qa as q


class FakeChannel:
    """Answers each connection's first request, then closes it (a shed)."""

    def __init__(self, path: Path):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(path))
        self.server.listen(4)
        self.connections = 0
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            self.connections += 1
            with conn:
                line = conn.makefile("rb").readline()
                request = json.loads(line)
                conn.sendall(json.dumps({"id": request["id"], "ok": True}).encode() + b"\n")


class ReconnectTests(unittest.TestCase):
    def test_the_request_after_a_shed_connects_afresh(self):
        directory = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR")))
        path = directory / "control.sock"
        channel = FakeChannel(path)
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = None, b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        app._control = lambda args, timeout=10.0: type("R", (), {"stdout": json.dumps({"socket": str(path)})})()
        app.note_latency = lambda *a: None

        self.assertTrue(app._socket_request({"query": "ui"}, 2.0, "first")["ok"])
        with self.assertRaises(q.QaFailure):  # the peer closed after one answer
            for _ in range(3):
                app._socket_request({"query": "ui"}, 2.0, "second")
        self.assertTrue(app._socket_request({"query": "ui"}, 2.0, "third")["ok"])
        self.assertEqual(channel.connections, 2)


class SlowChannel:
    """Answers each request after `delay` seconds: an app under a recorder."""

    def __init__(self, path: Path, delay: float):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(path))
        self.server.listen(4)
        self.delay = delay
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        import time
        conn, _ = self.server.accept()
        with conn:
            for line in conn.makefile("rb"):
                time.sleep(self.delay)
                conn.sendall(json.dumps({"id": json.loads(line)["id"], "ok": True}).encode() + b"\n")


class SlowBuildTests(unittest.TestCase):
    def app(self, path: Path) -> "q.App":
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = None, b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        app._control = lambda args, timeout=10.0: type("R", (), {"stdout": json.dumps({"socket": str(path)})})()
        app.note_latency = lambda *a: None
        app.dying = lambda: False
        return app

    def test_the_slow_factor_stretches_a_requests_timeout(self):
        path = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))) / "control.sock"
        SlowChannel(path, 0.6)
        with mock.patch.object(q, "SLOW_FACTOR", 5.0):
            self.assertTrue(self.app(path)._socket_request({"query": "ui"}, 0.3, "ui")["ok"])

    def test_at_full_speed_the_same_answer_is_late(self):
        path = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))) / "control.sock"
        SlowChannel(path, 0.6)
        with mock.patch.object(q, "SLOW_FACTOR", 1.0), self.assertRaises(q.QaFailure):
            self.app(path)._socket_request({"query": "ui"}, 0.3, "ui")


class DeafChannel:
    """Listens and never accepts, its backlog already full: a hung or stopped app."""

    def __init__(self, path: Path):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(path))
        self.server.listen(0)
        self.queued = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.queued.connect(str(path))


class DeafAppTests(unittest.TestCase):
    def app(self, path: Path) -> "q.App":
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = None, b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        app._control = lambda args, timeout=10.0: type("R", (), {"stdout": json.dumps({"socket": str(path)})})()
        app.note_latency = lambda *a: None
        app.dying = lambda: False
        return app

    def within(self, seconds: float, call) -> list:
        """What `call` returned or raised, or [] when it had not come back."""
        out: list = []

        def run() -> None:
            try:
                out.append(call())
            except Exception as error:  # noqa: BLE001 - the test reads it
                out.append(error)
        thread = threading.Thread(target=run, daemon=True)
        thread.start()
        thread.join(seconds)
        return out

    def test_a_request_to_an_app_that_takes_no_connection_fails_within_its_timeout(self):
        path = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))) / "control.sock"
        deaf = DeafChannel(path)
        app = self.app(path)
        out = self.within(5.0, lambda: app._socket_request({"query": "ui"}, 0.3, "ui"))
        self.assertTrue(out, "the driver sat in connect() for as long as the app took no connection")
        self.assertIsInstance(out[0], q.QaFailure)
        self.assertIsNone(app._socket)
        deaf.server.close()

    def test_the_wait_for_idle_gives_up_at_its_deadline_on_such_an_app(self):
        import time
        path = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))) / "control.sock"
        deaf = DeafChannel(path)
        app = self.app(path)
        out = self.within(5.0, lambda: app._wait_idle(time.monotonic() + 0.3))
        self.assertEqual(out, [None], "no idle point is known: the callers fall back to a fixed settle")
        self.assertIsNone(app._socket, "and the next request connects afresh")
        deaf.server.close()


class SlowChannel:
    """Answers each request after `delay` seconds."""

    def __init__(self, path: Path, delay: float):
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(str(path))
        self.server.listen(4)
        self.delay = delay
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        import time
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            with conn:
                request = json.loads(conn.makefile("rb").readline())
                time.sleep(self.delay)
                with contextlib.suppress(OSError):
                    conn.sendall(json.dumps({"id": request["id"], "ok": True}).encode() + b"\n")


class ComputingAppTests(unittest.TestCase):
    """An answer that is late because the build computes slowly is waited for
    (and then measured); one that is late with the main thread asleep is not.
    At slow factor 1: the factor stretches the timeout itself (SlowBuildTests), and
    a lane that sets one for its build runs these tests too."""

    def setUp(self):
        patched = mock.patch.object(q, "SLOW_FACTOR", 1.0)
        patched.start()
        self.addCleanup(patched.stop)

    def app(self, path: Path, computing: bool) -> "q.App":
        import time
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = None, b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        app._control = lambda args, timeout=10.0: type("R", (), {"stdout": json.dumps({"socket": str(path)})})()
        app.noted = []
        app.note_latency = lambda what, seconds, *rest: app.noted.append(seconds)
        app.dying = lambda: False
        app.capture_stall = lambda *a, **k: None
        app._log_size = lambda: 0
        app._main_thread_wait = lambda: "-"
        app._helper_threads_queued = lambda: 0.0
        start = time.monotonic()
        app._main_thread_sched = lambda: ((time.monotonic() - start) if computing else 0.0, 0.0)
        return app

    def channel(self, delay: float) -> Path:
        path = Path(tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))) / "control.sock"
        SlowChannel(path, delay)
        return path

    def test_an_answer_late_for_computing_on_a_slow_build_is_waited_for(self):
        app = self.app(self.channel(0.9), computing=True)
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            self.assertTrue(app._socket_request({"query": "ui"}, 0.3, "ui")["ok"],
                            "0.9 s of computing at a fifth of the speed is 0.18 s: within 0.3")
        self.assertEqual(len(app.noted), 1)
        self.assertGreaterEqual(app.noted[0], 0.9, "and the oracle is given the whole 0.9 s to judge")

    def test_on_a_release_build_the_timeout_stands(self):
        app = self.app(self.channel(0.9), computing=True)
        with mock.patch.object(q, "COMPUTE_FACTOR", 1.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")

    def test_a_main_thread_that_is_not_computing_is_not_waited_for(self):
        app = self.app(self.channel(0.9), computing=False)
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")

    def test_computing_past_what_the_build_explains_times_out(self):
        app = self.app(self.channel(5.0), computing=True)
        import time
        started = time.monotonic()
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")
        self.assertLess(time.monotonic() - started, 2.5, "0.3 s at release speed is 1.5 s here, not for ever")

    def test_the_time_an_answer_took_at_release_speed(self):
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0):
            self.assertAlmostEqual(q.at_release_speed(6.0, 5.0), 2.0)
            self.assertAlmostEqual(q.at_release_speed(2.5, 9.0), 0.5, msg="no more computing than it took")
            self.assertAlmostEqual(q.at_release_speed(6.0, 0.0), 6.0)
        self.assertAlmostEqual(q.at_release_speed(6.0, 5.0), 6.0)


if __name__ == "__main__":
    unittest.main()
