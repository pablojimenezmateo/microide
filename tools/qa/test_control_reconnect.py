"""A control connection the app sheds costs one request, not the rest of the run."""
import json
import os
import socket
import tempfile
import threading
import unittest
from pathlib import Path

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


if __name__ == "__main__":
    unittest.main()
