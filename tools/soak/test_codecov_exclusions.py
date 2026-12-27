#!/usr/bin/env python3
"""The written exclusions of the source coverage (code-exclusions.toml): each
says why and what covers it instead, names a file the tree has, and can never
hide a file a job executes."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import codecov  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def _summary(files):
    totals = {kind: [sum(f[kind][0] for f in files.values()), sum(f[kind][1] for f in files.values())]
              for kind in codecov.KINDS}
    return {"totals": totals, "files": files, "areas": {"a": totals}}


WHY = {"reason": "exits before the window", "covered_by": "tests/CliTests.cpp"}
DARK = {"lines": [0, 30], "functions": [0, 3], "branches": [0, 6]}
RUN = {"lines": [5, 10], "functions": [1, 2], "branches": [1, 4]}


class ExclusionFileTests(unittest.TestCase):
    def test_every_exclusion_names_a_source_and_a_test_the_tree_has(self):
        exclusions = codecov.load_exclusions()
        self.assertTrue(exclusions, "the file was not read")
        for name, entry in exclusions.items():
            self.assertTrue((REPO / "src" / name).is_file(), f"{name} is not a file of src/")
            named = [word.strip("(),") for word in entry["covered_by"].split() if word.startswith(("tests/", "tools/"))]
            self.assertTrue(named, f"{name}: `covered_by` names no test file")
            for path in named:
                self.assertTrue((REPO / path).is_file(), f"{name}: {path} does not exist")

    def test_an_exclusion_without_a_reason_or_a_cover_is_refused(self):
        for body in ('[exclude."a/B.cpp"]\nreason = "r"\n', '[exclude."a/B.cpp"]\ncovered_by = "c"\n',
                     '[exclude."a/B.cpp"]\nreason = "  "\ncovered_by = "c"\n'):
            with tempfile.TemporaryDirectory() as scratch:
                path = Path(scratch) / "code-exclusions.toml"
                path.write_text(body)
                with self.assertRaises(ValueError):
                    codecov.load_exclusions(path)

    def test_no_file_means_no_exclusions(self):
        self.assertEqual(codecov.load_exclusions(Path("/nonexistent/code-exclusions.toml")), {})


class ApplyExclusionsTests(unittest.TestCase):
    def test_an_excluded_file_leaves_the_reachable_figure_and_not_the_whole_one(self):
        out = codecov.apply_exclusions(_summary({"a/Run.cpp": RUN, "a/Cli.cpp": DARK}), {"a/Cli.cpp": WHY})
        self.assertEqual(out["totals"]["lines"], [5, 40])
        self.assertEqual(out["reachable"]["lines"], [5, 10])
        self.assertEqual(out["excluded"]["a/Cli.cpp"]["lines"], 30)
        self.assertEqual(out["stale_exclusions"], [])

    def test_a_file_a_job_executes_cannot_be_excluded(self):
        out = codecov.apply_exclusions(_summary({"a/Run.cpp": RUN}), {"a/Run.cpp": WHY, "a/Gone.cpp": WHY})
        self.assertEqual(out["excluded"], {})
        self.assertEqual(out["reachable"], out["totals"])
        self.assertEqual(out["stale_exclusions"], ["a/Gone.cpp", "a/Run.cpp"])

    def test_the_report_sets_them_apart_and_names_the_stale_ones(self):
        summary = codecov.apply_exclusions(_summary({"a/Run.cpp": RUN, "a/Cli.cpp": DARK, "a/Dark.cpp": DARK}),
                                           {"a/Cli.cpp": WHY, "a/Run.cpp": WHY})
        text = codecov.report_markdown(summary, "abc", 3)
        entered, _, rest = text.partition("## Files no job ever entered (1)")
        self.assertTrue(rest, text)
        dark_list, _, after = rest.partition("## The most unexecuted")
        self.assertIn("a/Dark.cpp", dark_list)
        self.assertNotIn("a/Cli.cpp", dark_list)
        self.assertIn("## Excluded by design (1 file(s), 30 lines)", after)
        self.assertIn("| `a/Cli.cpp` | 30 | exits before the window | tests/CliTests.cpp |", after)
        self.assertIn("## Exclusions to delete (1)", after)
        self.assertIn("of what a job can reach (1 file(s) excluded by design, below): lines **12.5%**", entered)

    def test_a_report_without_exclusions_reads_as_before(self):
        text = codecov.report_markdown(codecov.apply_exclusions(_summary({"a/Run.cpp": RUN}), {}), "abc", 1)
        self.assertNotIn("Excluded by design", text)
        self.assertNotIn("can reach", text)


if __name__ == "__main__":
    unittest.main()
