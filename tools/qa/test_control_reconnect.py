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
    """A connected control socket whose app answers `delay` seconds after a
    request, on a clock of its own: the timeouts are judged, not the machine."""

    def __init__(self, delay: float) -> None:
        self.delay = delay
        self.now = 0.0
        self.timeout = 0.0
        self.answer_at = 0.0
        self.request: dict = {}

    def monotonic(self) -> float:
        return self.now

    def settimeout(self, seconds: float) -> None:
        self.timeout = seconds

    def sendall(self, data: bytes) -> None:
        self.request = json.loads(data)
        self.answer_at = self.now + self.delay

    def recv(self, _most: int) -> bytes:
        if self.now + self.timeout < self.answer_at:
            self.now += self.timeout
            raise socket.timeout("timed out")
        self.now = self.answer_at
        return json.dumps({"id": self.request["id"], "ok": True}).encode() + b"\n"

    def close(self) -> None:
        pass


class SlowBuildTests(unittest.TestCase):
    def app(self, delay: float) -> "q.App":
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = SlowChannel(delay), b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        patched = mock.patch.object(q.time, "monotonic", app._socket.monotonic)
        patched.start()
        self.addCleanup(patched.stop)
        app.note_latency = lambda *a: None
        app.dying = lambda: False
        return app

    def test_the_slow_factor_stretches_a_requests_timeout(self):
        with mock.patch.object(q, "SLOW_FACTOR", 5.0):
            self.assertTrue(self.app(0.6)._socket_request({"query": "ui"}, 0.3, "ui")["ok"])

    def test_at_full_speed_the_same_answer_is_late(self):
        with mock.patch.object(q, "SLOW_FACTOR", 1.0), self.assertRaises(q.QaFailure):
            self.app(0.6)._socket_request({"query": "ui"}, 0.3, "ui")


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

    def test_a_wait_for_idle_that_gives_up_is_withdrawn(self):
        """Left open, the app looked for its idle point every 4 ms for as long as
        a search ran, and the idle oracle counted that (soak a64655101a5a)."""
        ours, theirs = socket.socketpair()
        self.addCleanup(ours.close)
        self.addCleanup(theirs.close)
        app = self.app(Path("/nonexistent"))
        app._socket = ours
        for deadline in (0.0, q.time.monotonic() + 0.01):
            self.assertIs(app._wait_idle(deadline), False)
            asked = [json.loads(line) for line in theirs.recv(65536).splitlines()]
            self.assertEqual([row["args"] for row in asked], [{"wait": True, "verify": True}, {}])
            self.assertEqual({row["query"] for row in asked}, {"idle"})


class ComputingAppTests(unittest.TestCase):
    """An answer that is late because the build computes slowly is waited for
    (and then measured); one that is late with the main thread asleep is not.
    At slow factor 1: the factor stretches the timeout itself (SlowBuildTests), and
    a lane that sets one for its build runs these tests too."""

    def setUp(self):
        patched = mock.patch.object(q, "SLOW_FACTOR", 1.0)
        patched.start()
        self.addCleanup(patched.stop)

    def app(self, delay: float, computing: bool) -> "q.App":
        app = q.App.__new__(q.App)
        app._socket, app._socket_buffer, app._next_id = SlowChannel(delay), b"", 1
        app._stall_captured, app.shots, app.proc = True, None, None
        app._await_typed_input = lambda *a, **k: None
        clock = app._socket.monotonic
        patched = mock.patch.object(q.time, "monotonic", clock)
        patched.start()
        self.addCleanup(patched.stop)
        app.noted = []
        app.note_latency = lambda what, seconds, *rest: app.noted.append(seconds)
        app.dying = lambda: False
        app.capture_stall = lambda *a, **k: None
        app._log_size = lambda: 0
        app._main_thread_wait = lambda: "-"
        app._helper_threads_queued = lambda: 0.0
        app._main_thread_sched = lambda: (clock() if computing else 0.0, 0.0)
        return app

    def test_an_answer_late_for_computing_on_a_slow_build_is_waited_for(self):
        app = self.app(0.9, computing=True)
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            self.assertTrue(app._socket_request({"query": "ui"}, 0.3, "ui")["ok"],
                            "0.9 s of computing at a fifth of the speed is 0.18 s: within 0.3")
        self.assertEqual(len(app.noted), 1)
        self.assertGreaterEqual(app.noted[0], 0.9, "and the oracle is given the whole 0.9 s to judge")

    def test_on_a_release_build_the_timeout_stands(self):
        app = self.app(0.9, computing=True)
        with mock.patch.object(q, "COMPUTE_FACTOR", 1.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")

    def test_a_main_thread_that_is_not_computing_is_not_waited_for(self):
        app = self.app(0.9, computing=False)
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")

    def test_computing_past_what_the_build_explains_times_out(self):
        app = self.app(5.0, computing=True)
        channel = app._socket
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0), mock.patch.object(q.MainThreadProfiler, "start",
                                                                            return_value=None):
            with self.assertRaises(q.QaFailure):
                app._socket_request({"query": "ui"}, 0.3, "ui")
        self.assertAlmostEqual(channel.now, 1.5, delta=q.MAIN_THREAD_SAMPLE_S,
                               msg="0.3 s at release speed is 1.5 s here, not for ever")

    def test_the_time_an_answer_took_at_release_speed(self):
        with mock.patch.object(q, "COMPUTE_FACTOR", 5.0):
            self.assertAlmostEqual(q.at_release_speed(6.0, 5.0), 2.0)
            self.assertAlmostEqual(q.at_release_speed(2.5, 9.0), 0.5, msg="no more computing than it took")
            self.assertAlmostEqual(q.at_release_speed(6.0, 0.0), 6.0)
        self.assertAlmostEqual(q.at_release_speed(6.0, 5.0), 6.0)


if __name__ == "__main__":
    unittest.main()
