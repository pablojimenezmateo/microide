#!/usr/bin/env python3
"""The suite starts its long flows first (run.longest_first): a long one that
starts last is time the whole suite waits for."""
from __future__ import annotations

import fnmatch
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import run  # noqa: E402


class FlowOrderTests(unittest.TestCase):
    def test_every_flow_runs_once_and_the_long_ones_first(self) -> None:
        flows = list(run.s.SCENARIOS)
        ordered = run.longest_first(flows)
        self.assertEqual(sorted(ordered), sorted(flows))
        long_flows = [name for name in flows if any(fnmatch.fnmatchcase(name, pattern) for pattern in run.LONG_FLOWS)]
        self.assertEqual(set(ordered[:len(long_flows)]), set(long_flows))

    def test_every_pattern_names_a_flow(self) -> None:
        for pattern in run.LONG_FLOWS:
            self.assertTrue(fnmatch.filter(run.s.SCENARIOS, pattern), pattern)

    def test_the_smoke_flows_are_known(self) -> None:
        self.assertEqual(len(run.SMOKE_SCENARIOS), 3)


if __name__ == "__main__":
    unittest.main()
