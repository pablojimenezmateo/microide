"""Jobs run the driver from a snapshot of the worktree (snapshot_driver), so
everything the driver reads from the repository has to be in it. The TSan
suppressions were not: every TSan job died at startup, silently, for four days."""
import importlib
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parents[0] / "qa"))
import microide_qa as q  # noqa: E402
import soak  # noqa: E402


def covered(path: Path) -> bool:
    relative = path.relative_to(q.REPO).as_posix()
    return any(relative == entry or relative.startswith(entry + "/") for entry in soak.DRIVER_PATHS)


class SnapshotTests(unittest.TestCase):
    def test_every_file_the_sanitizer_options_name_is_in_the_snapshot(self):
        named = [Path(option.split("=", 1)[1]) for value in q.SANITIZER_ENV.values()
                 for option in value.split(":") if option.startswith("suppressions=")]
        self.assertTrue(named, "the driver no longer names a suppressions file: update this test")
        for path in named:
            self.assertTrue(path.is_file(), f"{path} does not exist")
            self.assertTrue(covered(path), f"{path} is not under soak.DRIVER_PATHS")

    def test_every_repository_path_the_driver_names_is_in_the_snapshot(self):
        """Read from the driver's sources, not listed here: a listed path is one
        somebody remembered, and assets/themes was not (soak a9c535284267)."""
        named = {}
        for source in [*sorted((q.REPO / "tools/qa").glob("*.py")), HERE / "minimize.py"]:
            if source.name.startswith("test_"):
                continue
            for line in source.read_text().splitlines():
                if ".parents[" in line and "sys.path" not in line:
                    self.assertRegex(line, r"^(REPO|REPOSITORY|QA) = ", f"{source.name} reaches the repository without REPO")
            for chain in re.findall(r"\bREPO((?: / (?:\"[^\"]+\"|'[^']+'))+)", source.read_text()):
                relative = "/".join(re.findall(r"[\"']([^\"']+)[\"']", chain))
                if not relative.startswith("build"):
                    named[relative] = source.name
        self.assertIn("plugins", named, "the driver's paths are written another way: update this test")
        missing = {path: source for path, source in named.items() if not covered(q.REPO / path)}
        self.assertEqual(missing, {}, "the driver reads these and soak.DRIVER_PATHS does not copy them")

    def test_the_repository_a_flow_clones_is_the_worktree_not_the_snapshot(self):
        named = soak.driver_env(1.0, "default")["MQA_REPOSITORY"]
        self.assertEqual(named, str(soak.WORKTREE))
        with mock.patch.dict(os.environ, {"MQA_REPOSITORY": named}):
            flows = importlib.reload(importlib.import_module("flows_resilience"))
        self.addCleanup(importlib.reload, flows)
        with mock.patch.object(flows.subprocess, "run", side_effect=StopIteration) as run, \
                self.assertRaises(StopIteration):
            flows.flow_big_repo(mock.Mock(work=Path("/nowhere")))
        self.assertIn(named, run.call_args.args[0])

    def test_a_finding_is_verified_in_the_environment_its_job_had(self):
        entry = SimpleNamespace(sig="44f33f3643b1", rate=1.0, status="reopened", replay_reproduces=True, sightings=[])
        good = {"sha": "a" * 40, "binary": "/nowhere/microide"}
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as scratch:
            bundle = Path(scratch) / entry.sig
            bundle.mkdir()
            (bundle / "replay.json").write_text("{}")
            (bundle / "meta.json").write_text('{"slow": 3, "build": "coverage"}')
            ledger = mock.Mock(entries=lambda: {entry.sig: entry})
            for fixed in ([(entry, good)], []):
                with mock.patch.multiple(soak, FINDINGS=Path(scratch), ledger=lambda: ledger, driver_root=lambda _: HERE,
                                         fixes_to_verify=lambda _, found=fixed: found), \
                        mock.patch.object(soak, "run_replays", return_value=None) as run:
                    soak.verify_one(entry.sig, {"good": {"default": good}}, lambda _: None)
                env = run.call_args.kwargs["env"]
                self.assertEqual((env["MQA_REPOSITORY"], env["MQA_SLOW_FACTOR"]), (str(soak.WORKTREE), "3"))

    def test_the_driver_itself_is_in_the_snapshot(self):
        for path in (q.CAPTURE, Path(q.__file__), HERE / "minimize.py"):
            self.assertTrue(covered(path), f"{path} is not under soak.DRIVER_PATHS")

    def test_a_snapshot_holds_files_and_an_older_one_is_filled_in(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as scratch:
            worktree, drivers = Path(scratch) / "wt", Path(scratch) / "drivers"
            (worktree / "tools/qa").mkdir(parents=True)
            (worktree / "tools/qa/run.py").write_text("# driver\n")
            (worktree / "tests").mkdir()
            (worktree / "tests/tsan.supp").write_text("race:x\n")
            with mock.patch.object(soak, "WORKTREE", worktree), mock.patch.object(soak, "DRIVERS", drivers):
                target = soak.snapshot_driver("a" * 40)
                self.assertEqual((target / "tests/tsan.supp").read_text(), "race:x\n")
                self.assertTrue((target / "tools/qa/run.py").is_file())
                # What a runner with the shorter list left behind for this commit.
                (target / "tests/tsan.supp").unlink()
                self.assertEqual(soak.snapshot_driver("a" * 40), target)
                self.assertTrue((target / "tests/tsan.supp").is_file())


if __name__ == "__main__":
    unittest.main()
