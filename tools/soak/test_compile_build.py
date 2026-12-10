"""A build whose precompiled headers a package upgrade left stale (soak.compile_build)."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import soak  # noqa: E402

STALE = ("fatal error: file '/usr/include/string.h' has been modified since the precompiled header "
         "'build-coverage/CMakeFiles/microide_core.dir/cmake_pch.hxx.pch' was built: mtime changed")


class CompileBuildTest(unittest.TestCase):
    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.worktree = Path(directory.name)
        patcher = mock.patch.object(soak, "WORKTREE", self.worktree)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.build = soak.Build(name="coverage", directory="build-coverage", configure=[], slow=1.0)
        self.pch = self.worktree / "build-coverage" / "CMakeFiles" / "microide_core.dir" / "cmake_pch.hxx.pch"
        self.pch.parent.mkdir(parents=True)
        self.pch.write_bytes(b"pch")

    def compile(self, outcomes: list[tuple[int, str]]) -> tuple[subprocess.CompletedProcess, list, list[str]]:
        calls: list = []
        lines: list[str] = []

        def run(command, **kwargs):
            calls.append((command, self.pch.exists()))
            code, stderr = outcomes[len(calls) - 1]
            return subprocess.CompletedProcess(command, code, stdout="", stderr=stderr)

        result = soak.compile_build(self.build, 4, {}, lines.append, run=run)
        return result, calls, lines

    def test_a_stale_precompiled_header_is_rebuilt_and_the_build_runs_again(self) -> None:
        result, calls, lines = self.compile([(2, STALE), (0, "")])
        self.assertEqual(result.returncode, 0)
        self.assertEqual([had_pch for _, had_pch in calls], [True, False],
                         "the second build starts without the stale PCH, so the build tool makes it again")
        self.assertEqual(calls[0][0], calls[1][0])
        self.assertTrue(any("precompiled" in line for line in lines))

    def test_any_other_failure_is_the_build_failing(self) -> None:
        result, calls, lines = self.compile([(2, "error: no member named 'x'")])
        self.assertEqual(result.returncode, 2)
        self.assertEqual(len(calls), 1)
        self.assertTrue(self.pch.exists(), "a real compile error leaves the PCH alone")
        self.assertEqual(lines, [])

    def test_a_good_build_runs_once(self) -> None:
        result, calls, _ = self.compile([(0, "")])
        self.assertEqual((result.returncode, len(calls)), (0, 1))


if __name__ == "__main__":
    unittest.main()
