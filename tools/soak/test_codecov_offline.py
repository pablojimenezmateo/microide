#!/usr/bin/env python3
"""llvm-cov and llvm-profdata never reach for debuginfod: the soak's binaries carry
their own debug info, and Ubuntu's DEBUGINFOD_URLS made `llvm-cov export` sit on a
network fetch for over half an hour while the runner, waiting on the report,
started no jobs (2026-12-05)."""
from __future__ import annotations

import os
import subprocess
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codecov  # noqa: E402


class LlvmToolsRunOfflineTests(unittest.TestCase):
    def run_captured(self, call):
        seen = []

        def fake_run(command, **kwargs):
            seen.append(kwargs.get("env"))
            return subprocess.CompletedProcess(command, 0, stdout="{}", stderr="")
        with mock.patch.dict(os.environ, {"DEBUGINFOD_URLS": "https://debuginfod.example"}), \
                mock.patch.object(codecov, "tool", lambda name: f"/usr/bin/{name}"), \
                mock.patch.object(codecov.subprocess, "run", fake_run):
            call()
        return seen

    def assert_offline(self, seen):
        self.assertTrue(seen)
        for env in seen:
            self.assertIsNotNone(env, "the tool must get an environment without debuginfod")
            self.assertNotIn("DEBUGINFOD_URLS", env)
            self.assertEqual(env.get("PATH"), os.environ.get("PATH"))

    def test_export_runs_without_debuginfod(self):
        self.assert_offline(self.run_captured(lambda: codecov.export(Path("bin"), [], Path("p.profdata"))))

    def test_merge_runs_without_debuginfod(self):
        import tempfile
        with tempfile.TemporaryDirectory() as scratch:
            profdata = Path(scratch) / "x.profdata"
            self.assert_offline(self.run_captured(lambda: codecov.merge(profdata, [Path(__file__)])))


if __name__ == "__main__":
    unittest.main()
