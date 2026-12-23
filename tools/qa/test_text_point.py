#!/usr/bin/env python3
"""Where the driver points for a line and column: inline hints move the text."""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import microide_qa as q  # noqa: E402


class TextPointTests(unittest.TestCase):
    def test_a_hint_moves_only_what_follows_it(self) -> None:
        app = q.App(binary=Path("/bin/true"), work=Path("/tmp"), display=":0", size=(800, 600), env={})
        app.pane = lambda group=None: {
            "textX": 100, "charWidth": 10, "lineHeight": 20, "scrollColumn": 2,
            "rows": [{"line": 1, "y": 0, "hints": [{"column": 11, "cells": 5}]}, {"line": 2, "y": 20}]}
        self.assertEqual(app.text_point(1, 10), (172, 10))
        self.assertEqual(app.text_point(1, 11), (232, 10))
        self.assertEqual(app.text_point(2, 11), (182, 30))


if __name__ == "__main__":
    unittest.main()
