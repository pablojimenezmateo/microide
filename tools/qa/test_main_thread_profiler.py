"""The latency oracle's profile of a late reply: perf of the app's main thread."""
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

import microide_qa as q


def _perf_usable() -> bool:
    if shutil.which("perf") is None:
        return False
    try:
        return int(Path("/proc/sys/kernel/perf_event_paranoid").read_text()) <= 1
    except (OSError, ValueError):
        return False


class _FakeApp:
    """What MainThreadProfiler reads of an App: its process, pid, work tree, binary."""

    def __init__(self, proc: subprocess.Popen, work: Path, recording: bool = False) -> None:
        self.proc, self.pid, self.work, self.recording = proc, proc.pid, work, recording
        self.binary = Path(sys.executable)


# One sample carries 16 KB of stack, so a file this long holds several; its header
# alone, written before perf reads the thread, does not reach it.
_SEVERAL_SAMPLES = 128 * 1024


def _samples_recorded(data: Path, seconds: float = 60.0) -> bool:
    """Whether perf has written samples of the thread, however long a loaded
    machine takes to give perf and the thread their turns."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if data.exists() and data.stat().st_size > _SEVERAL_SAMPLES:
            return True
        time.sleep(0.05)
    return False


class MainThreadProfilerTests(unittest.TestCase):
    @unittest.skipUnless(_perf_usable(), "perf cannot profile our own processes here")
    def test_a_busy_main_thread_reports_where_its_cpu_went(self) -> None:
        busy = subprocess.Popen([sys.executable, "-c", "while True: sum(range(1000))"])
        try:
            with tempfile.TemporaryDirectory() as work:
                profiler = q.MainThreadProfiler.start(_FakeApp(busy, Path(work)))
                self.assertIsNotNone(profiler)
                self.assertTrue(_samples_recorded(Path(work) / "latency.perf.data"), "perf sampled the thread")
                report = profiler.finish()
                self.assertIn("Samples", report)
                self.assertFalse((Path(work) / "latency.perf.data").exists(), "the data file is removed")
        finally:
            busy.kill()
            busy.wait()

    def test_the_report_asks_no_server_for_debug_info(self) -> None:
        # A slow debuginfod answer took the report's whole time and left it empty.
        with tempfile.TemporaryDirectory() as work:
            data = Path(work) / "latency.perf.data"
            data.write_bytes(b"")
            recorded = mock.Mock()
            profiler = q.MainThreadProfiler(recorded, data, Path(sys.executable))
            with mock.patch.dict(os.environ, {"DEBUGINFOD_URLS": "https://debuginfod.example"}), \
                    mock.patch.object(q.subprocess, "run", return_value=mock.Mock(stdout=b"Samples")) as run:
                self.assertEqual(profiler.finish(), "Samples")
            self.assertNotIn("DEBUGINFOD_URLS", run.call_args.kwargs["env"])
            self.assertIn("PATH", run.call_args.kwargs["env"])

    def test_no_profile_under_rr(self) -> None:
        # The recorder owns the tracee's counters; the recording replays the turn.
        sleeper = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(5)"])
        try:
            with tempfile.TemporaryDirectory() as work:
                self.assertIsNone(q.MainThreadProfiler.start(_FakeApp(sleeper, Path(work), recording=True)))
        finally:
            sleeper.kill()
            sleeper.wait()


if __name__ == "__main__":
    unittest.main()
