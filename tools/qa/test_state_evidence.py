#!/usr/bin/env python3
"""The state oracles' evidence: a status bar that disagrees with the caret is
reported with what tells its causes apart (soak 5a2cb8ba7f6b)."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import microide_qa as q  # noqa: E402


class StateEvidenceTests(unittest.TestCase):
    def test_a_stale_line_column_label_keeps_the_line_and_the_frames_read(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            log = Path(work) / "microide.log"
            log.write_text("microide redraw frame: frame=1\nmicroide redraw frame: frame=2\n")
            app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
            app.log_path = log
            ui = {"elements": [{"name": "status:line-column", "label": "Ln 1, Col 4", "rect": [0, 0, 1, 1]}]}
            buffer = {"available": True, "kind": "editor", "text": "col\tx\n", "tabSize": 4, "revision": 7,
                      "cursors": [{"line": 1, "column": 6}]}
            app.query = lambda verb, args=None: buffer if verb == "buffer" else {}
            app.ui = lambda: ui
            with mock.patch.object(q.time, "sleep", lambda _s: None):
                found = app._state_oracles(ui)
        self.assertEqual(found, [("state", "the status bar says Ln 1, Col 4; the caret is at Ln 1, Col 6")])
        evidence = "\n".join(app.state_evidence)
        self.assertIn("'col\\tx'", evidence)
        self.assertIn("tabSize 4", evidence)
        self.assertIn("read 0: 2 frame(s) logged", evidence)

    def test_a_label_behind_a_buffer_that_keeps_moving_is_no_finding(self) -> None:
        # Soak 5a2cb8ba7f6b: another program put a line on top of the file four
        # times a second, so every read found the label one reload behind.
        reads = iter(range(1, 100))
        def app_with(revision_of) -> q.App:
            app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
            app.log_path = Path(work) / "microide.log"
            def query(verb, args=None):
                if verb != "buffer":
                    return {}
                line = next(reads)
                return {"available": True, "kind": "editor", "text": "x\n" * 200, "tabSize": 4,
                        "revision": revision_of(line), "cursors": [{"line": line + 1, "column": 1}]}
            app.query = query
            app.ui = lambda: {"elements": [{"name": "status:line-column", "label": "Ln 1, Col 1",
                                            "rect": [0, 0, 1, 1]}]}
            return app
        with tempfile.TemporaryDirectory() as work, mock.patch.object(q.time, "sleep", lambda _s: None):
            (Path(work) / "microide.log").write_text("")
            moving = app_with(lambda line: line)
            self.assertEqual(moving._state_oracles(moving.ui()), [])
            settles = app_with(lambda line: 7)
            self.assertEqual(len(settles._state_oracles(settles.ui())), 1)


class UndecodableRecordEvidenceTests(unittest.TestCase):
    def test_a_record_that_did_not_decode_is_kept_with_its_backup(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            state = Path(work) / "state"
            state.mkdir()
            (state / "config").write_bytes(b"MIDE\x00body")
            (state / "config.bak").write_bytes(b"MIDE\x00older")
            app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
            app.shots = Path(work) / "shots"
            app.log_path = Path(work) / "microide.log"
            app.log_path.write_text("")
            app.alive = lambda: False  # type: ignore[method-assign]
            detail = f"persistence: {state / 'config'} read but did not decode"
            app._write_finding("log", [q.Finding("log", detail)])
            folder = next(app.shots.glob("finding-*"))
            self.assertEqual((folder / "undecodable-config").read_bytes(), b"MIDE\x00body")
            self.assertEqual((folder / "undecodable-config.bak").read_bytes(), b"MIDE\x00older")



class StallEvidenceTests(unittest.TestCase):
    def test_a_finding_keeps_the_newest_stalls_symbolized(self) -> None:
        # Soak 7ff52075dc30: the log tail held four 38-82 s stalls, each with the
        # main thread's stack as bare offsets; the binary was pruned before anyone
        # read them, and with it the only way to say where the time went.
        def stall(ms: int) -> str:
            return (f"microide stall: the main loop has not turned for {ms} ms (threshold 400 ms); "
                    "the main thread is at:\n"
                    f"/soak/bin/microide(+0x{ms:x}) [0x607c{ms:x}]\n"
                    "microide stall: end of backtrace\n")
        with tempfile.TemporaryDirectory() as work:
            app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
            app.shots = Path(work) / "shots"
            app.log_path = Path(work) / "microide.log"
            app.log_path.write_text("".join(stall(ms) for ms in (1001, 1002, 1003, 1004)))
            app.alive = lambda: False  # type: ignore[method-assign]
            with mock.patch.object(q, "symbolize_backtrace", lambda block, binary: "resolved: " + block + "\n"):
                app._write_finding("expect", [q.Finding("expect", "'banner-action' got no reply: timed out")])
            folder = next(app.shots.glob("finding-*"))
            stalls = (folder / "stalls.txt").read_text()
        self.assertEqual(stalls.count("resolved: microide stall:"), 3)
        self.assertNotIn("turned for 1001 ms", stalls)
        self.assertIn("turned for 1004 ms", stalls)

    def test_a_finding_with_no_stall_writes_no_stall_file(self) -> None:
        with tempfile.TemporaryDirectory() as work:
            app = q.App(binary=Path("/bin/true"), work=Path(work), display=":0", size=(800, 600), env={})
            app.shots = Path(work) / "shots"
            app.log_path = Path(work) / "microide.log"
            app.log_path.write_text("microide redraw frame: frame=1\n")
            app.alive = lambda: False  # type: ignore[method-assign]
            app._write_finding("log", [q.Finding("log", "something")])
            folder = next(app.shots.glob("finding-*"))
            self.assertFalse((folder / "stalls.txt").exists())


class CompositorLogEvidenceTests(unittest.TestCase):
    def test_a_wayland_finding_keeps_what_the_compositor_said(self) -> None:
        # qa-wayland at 73bf206d4: two flows ended with "the window manager closed
        # the window", and weston.log went with the run's work tree.
        for wayland in (True, False):
            with tempfile.TemporaryDirectory() as work:
                (Path(work) / "weston.log").write_text("[12:00] kiosk-shell: closing unresponsive client\n")
                app = q.App(binary=Path("/bin/true"), work=Path(work), display="wayland:mqa-wl" if wayland else ":0",
                            size=(800, 600), env={})
                app.shots = Path(work) / "shots"
                app.log_path = Path(work) / "microide.log"
                app.log_path.write_text("")
                app.alive = lambda: False  # type: ignore[method-assign]
                with mock.patch.object(type(app), "wayland", new_callable=mock.PropertyMock, return_value=wayland):
                    app._write_finding("crash", [q.Finding("crash", "microide exited (0)")])
                folder = next(app.shots.glob("finding-*"))
                kept = folder / "weston-log.txt"
                self.assertEqual(kept.is_file(), wayland)
                if wayland:
                    self.assertIn("closing unresponsive client", kept.read_text())


if __name__ == "__main__":
    unittest.main()
