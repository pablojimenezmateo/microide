"""A replay check past its timeout is stopped so it cleans up after itself, and
a verify that timed out is not started again on the same build
(soak.run_replays, minimize.exit_on_sigterm, soak.fixes_to_verify)."""
import importlib
import os
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[0] / "qa"))


class RunReplaysTests(unittest.TestCase):
    def test_a_check_past_its_timeout_runs_its_cleanup(self) -> None:
        import soak
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as directory:
            marker = Path(directory) / "cleaned"
            script = Path(directory) / "check.py"
            script.write_text(textwrap.dedent(f"""
                import sys, time
                sys.path.insert(0, {str(HERE)!r})
                sys.path.insert(0, {str(HERE.parents[0] / "qa")!r})
                import minimize
                minimize.exit_on_sigterm()
                try:
                    print("started", flush=True)
                    time.sleep(60)
                finally:
                    open({str(marker)!r}, "w").close()
                """))
            result = soak.run_replays([sys.executable, str(script)], timeout=3, grace=20)
            self.assertIsNone(result, "a check past its timeout reports no result")
            self.assertTrue(marker.exists(), "the stopped check ran its finally: its scratch would be gone")

    def test_a_check_that_finishes_reports_its_output(self) -> None:
        import soak
        result = soak.run_replays([sys.executable, "-c", "print('{\"rate\": 0}')"], timeout=30)
        self.assertIsNotNone(result)
        self.assertEqual((result.returncode, result.stdout.strip()), (0, '{"rate": 0}'))


class TimedOutVerifyTests(unittest.TestCase):
    def setUp(self) -> None:
        self.dir = tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR"))
        self.addCleanup(self.dir.cleanup)
        import soak
        self.addCleanup(importlib.reload, soak)
        patcher = mock.patch.dict(os.environ, {"MICROIDE_SOAK_DIR": self.dir.name})
        patcher.start()
        self.addCleanup(patcher.stop)
        self.soak = importlib.reload(soak)
        contains = mock.patch.object(self.soak, "has_commit", lambda fix, commit: True)
        contains.start()
        self.addCleanup(contains.stop)
        ledger = self.soak.ledger()
        ledger.append("a1", "new", kind="log", label="log: x", cell="c/d/1x1@1", commit="old", count=1)
        ledger.append("a1", "checked", rate=1.0, runs=3, deterministic=True, ran=3)
        ledger.append("a1", "fixed", commit="fix")
        bundle = self.soak.FINDINGS / "a1"
        bundle.mkdir(parents=True)
        (bundle / "replay.json").write_text('{"actions": []}')

    def state(self, sha: str) -> dict:
        return {"good": {"default": {"sha": sha, "binary": "/bin/true"}}}

    def test_a_verify_that_timed_out_waits_for_the_next_build(self) -> None:
        self.assertEqual([e.sig for e, _ in self.soak.fixes_to_verify(self.state("build1"))], ["a1"])
        with mock.patch.object(self.soak, "run_replays", return_value=None):
            self.soak.verify_one("a1", self.state("build1"), lambda _line: None)
        entry = self.soak.ledger().entries()["a1"]
        self.assertEqual(entry.status, "fixed", "a timeout is no verdict")
        self.assertEqual(list(self.soak.fixes_to_verify(self.state("build1"))), [],
                         "it was verified every hour, 54 times, each attempt timing out")
        self.assertEqual([e.sig for e, _ in self.soak.fixes_to_verify(self.state("build2"))], ["a1"],
                         "a later build is verified again")


if __name__ == "__main__":
    unittest.main()
