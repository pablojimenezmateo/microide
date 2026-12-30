#!/usr/bin/env python3
"""What the input flows read off the terminal before they click on it."""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import flows_inputs  # noqa: E402

COMMAND = 'you@pc:~/taskflow$ clear; printf "%$(( $(tput cols) - 10 ))s" ""; echo file://$PWD/README.md'
EARLIER = ["see src/main.cpp:3:5 here", "file:///home/you/taskflow/README.md"]
WRAPPED = [" " * 40 + "file:///ho", "me/you/taskflow/README.md"]


def row(*lines: str) -> int | None:
    return flows_inputs.wrapped_link_row("\n".join(lines), "README.md")


class WrappedLinkRowTests(unittest.TestCase):
    def test_the_link_an_earlier_command_printed_is_not_it(self) -> None:
        self.assertIsNone(row(*EARLIER, COMMAND))
        self.assertIsNone(row(*EARLIER, "$ README.md"))

    def test_the_wrapped_link_is_found_once_all_of_it_is_printed(self) -> None:
        self.assertIsNone(row(WRAPPED[0]))
        self.assertIsNone(row(WRAPPED[0], "me/you/task"))
        self.assertEqual(row(*WRAPPED, "$ "), 0)
        self.assertEqual(row(*EARLIER, COMMAND, *WRAPPED), 3)


if __name__ == "__main__":
    unittest.main()
