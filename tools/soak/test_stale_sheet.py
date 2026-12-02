"""The stale-paint contact sheet groups what the ledger files apart (stale_sheet.py)."""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import stale_sheet  # noqa: E402

LINE = "log: QA-STALE frame=484 reason=prepared pixels=20 bbox=577,212,118,2 first=577,212 clips=1,2,3,4 scale=1\n"


class StaleSheetTests(unittest.TestCase):
    def test_a_findings_line_gives_the_frame_and_the_box(self):
        stale = stale_sheet.parse("/soak/findings/abc/sightings/run-1", LINE + "log: QA-STALE frame=485 ...\n")
        self.assertEqual((stale.frame, stale.pixels, stale.box), (484, 20, (577, 212, 118, 2)))
        self.assertEqual((stale.signature, stale.run), ("abc", "run-1"))
        self.assertEqual(stale_sheet.parse("/soak/findings/abc/evidence", LINE).signature, "abc")
        self.assertIsNone(stale_sheet.parse("/x", "latency: a frame took 900 ms\n"))

    def test_one_stale_frame_filed_under_three_signatures_is_one_event(self):
        job, later = "bd4e46103965-release_release_1440x900@1", "bd4e46103965-diff_default_1440x900@1"
        same = [stale_sheet.parse(f"/soak/findings/{sig}/sightings/20261202-21373{second}-{job}", LINE)
                for sig, second in (("a", 7), ("b", 6), ("a", 6), ("c", 6))]
        other_job = stale_sheet.parse(f"/soak/findings/a/sightings/20261202-213737-{later}", LINE)
        other_box = stale_sheet.parse(f"/soak/findings/a/sightings/20261202-213737-{job}",
                                      LINE.replace("577,212,118,2", "5,6,7,8"))
        events = stale_sheet.distinct(same + [other_job, other_box])
        self.assertEqual([(event.job, event.box, signatures) for event, signatures in events],
                         [(job, (577, 212, 118, 2), ["a", "b", "c"]), (later, (577, 212, 118, 2), ["a"]),
                          (job, (5, 6, 7, 8), ["a"])])

    def test_only_the_last_hours_newest_first(self):
        with tempfile.TemporaryDirectory() as scratch:
            findings = Path(scratch)
            for name, age_h, text in (("old", 40, LINE), ("new", 1, LINE), ("mid", 20, LINE), ("other", 2, "x\n")):
                directory = findings / "sig" / "sightings" / name
                directory.mkdir(parents=True)
                (directory / "findings.txt").write_text(text)
                os.utime(directory, (1000.0 - age_h * 3600, 1000.0 - age_h * 3600))
            (findings / "sig" / "sightings" / "empty").mkdir()
            self.assertEqual([stale.run for stale in stale_sheet.recent(30, findings, now=1000.0)], ["new", "mid"])


if __name__ == "__main__":
    unittest.main()
