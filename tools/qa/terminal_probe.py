#!/usr/bin/env python3
"""A program for the app's own terminal: it sends control sequences and reads back
what the terminal answers, as a full-screen program does to learn where it stands.

`terminal_probe.py OUT`: every case that went wrong is written to OUT as JSON,
[what was sent, what was expected, what came]. The expectations are ECMA-48's and
xterm's (ctlseqs), not this terminal's."""

from __future__ import annotations

import json
import os
import re
import select
import sys
import termios
import tty
from pathlib import Path

ANSWER_SECONDS = 10.0
RESET = "\x1bc\x1b[?1049h\x1b[H"
CURSOR = "\x1b[6n"
FOCUS_REPORTS_ON = "\x1b[?1004h"


def cursor_cases(rows: int, columns: int) -> list[tuple[str, tuple[int, int]]]:
    """(sequence, the 1-based row and column the cursor then has)."""
    region = "\x1b[3;6r"
    return [
        ("", (1, 1)),
        ("\x1b[5;10H\x1b[2A", (3, 10)), ("\x1b[5;10H\x1b[99A", (1, 10)), ("\x1b[5;10H\x1b[B", (6, 10)),
        ("\x1b[5;10H\x1b[3C", (5, 13)), ("\x1b[5;10H\x1b[999C", (5, columns)), ("\x1b[5;10H\x1b[99D", (5, 1)),
        ("\x1b[5;10H\x1b[2E", (7, 1)), ("\x1b[5;10H\x1b[2F", (3, 1)), ("\x1b[5;10H\x1b[4G", (5, 4)),
        ("\x1b[5;10H\x1b[2d", (2, 10)), ("\x1b[999;999H", (rows, columns)), ("\x1b[0;0H", (1, 1)), ("\x1b[4;5f", (4, 5)),
        ("\x1b[3;1H\x1b[2I", (3, 17)), ("\x1b[3;20H\x1b[2Z", (3, 9)), ("\x1b[3;3H\x1b[9Z", (3, 1)),
        ("\x1b[1;5H\x1bH\x1b[1;1H\t", (1, 5)), ("\x1b[1;9H\x1b[g\x1b[1;1H\t", (1, 17)), ("\x1b[3g\t", (1, columns)),
        ("\x1b[4;6H\x1bD", (5, 6)), ("\x1b[4;6H\x1bE", (5, 1)), ("\x1b[4;6H\x1bM", (3, 6)),
        ("\x1b[4;6H\x1b[s\x1b[H\x1b[u", (4, 6)), ("\x1b[4;6H\x1b7\x1b[H\x1b8", (4, 6)),
        ("\x1b[4;6H\x1b[?1048h\x1b[H\x1b[?1048l", (4, 6)),
        (region, (1, 1)), (region + "\x1b[?6h", (1, 1)), (region + "\x1b[?6h\x1b[99;2H", (4, 2)),
        (region + "\x1b[?6h\x1b[2d", (2, 1)), (region + "\x1b[?6h\x1b[?6l", (1, 1)),
        (region + "\x1b[5;1H\x1b[9B", (6, 1)), (region + "\x1b[4;1H\x1b[9A", (3, 1)), (region + "\x1b[6;1H\n\n", (6, 1)),
        ("\x1b[6;3r", (1, 1)), (region + "\x1b[r\x1b[99;1H", (rows, 1)),
        (region + "\x1b[?6h\x1b[!p\x1b[99;1H", (rows, 1)),
        (f"\x1b[1;{columns - 1}Habcd", (2, 3)), (f"\x1b[?7l\x1b[1;{columns - 1}Habcd", (1, columns)),
        (f"\x1b[1;{columns}H\u6f22", (2, 3)), ("e\u0301x", (1, 3)), ("x\x1b[4b", (1, 6)), ("ab\b\b\bc", (1, 2)),
        ("\x1b[" + "1;" * 4000 + "mz", (1, 2)), ("\x1b]0;" + "t" * 9000 + "\x07z", (1, 2)), ("\x1bPpayload\x1b\\z", (1, 2)),
        ("\x1b[1\x18z", (1, 2)), ("\x1b]0;cut\x18z", (1, 2)), ("\x1b[3\x1b[4G", (1, 4)), ("\x1b(0\x1b(Bq", (1, 2)),
    ]


def reply_cases() -> list[tuple[str, str]]:
    """(query, a pattern its answer matches)."""
    asked = [("\x1b[c", r"\x1b\[\?[\d;]+c"), ("\x1bZ", r"\x1b\[\?[\d;]+c"), ("\x1b[>c", r"\x1b\[>\d+;\d+;\d+c"),
             ("\x1b[>q", r"\x1bP>\|microide [\d.]+\x1b\\"), ("\x1b[5n", r"\x1b\[0n"), ("\x1b[?6n", r"\x1b\[\?1;1(;1)?R"),
             ("\x1b[?996n", r"\x1b\[\?997;[12]n"), ("\x1b[?u", r"\x1b\[\?0u"),
             ("\x1b]4;1;?\x1b\\", r"\x1b\]4;1;rgb:[0-9a-f/]+\x1b\\"), ("\x1b]10;?\x07", r"\x1b\]10;rgb:[0-9a-f/]+(\x1b\\|\x07)"),
             ("\x1b]11;?\x1b\\", r"\x1b\]11;rgb:[0-9a-f/]+\x1b\\"), ("\x1b[?12345$p", r"\x1b\[\?12345;0\$y")]
    for mode in (1, 5, 6, 7, 25, 1000, 1002, 1003, 1004, 1006, 2004, 2026, 2031):
        for final, state in (("h", 1), ("l", 2)):
            asked.append((f"\x1b[?{mode}{final}\x1b[?{mode}$p", rf"\x1b\[\?{mode};{state}\$y"))
    return [*asked, ("\x1b[?1049$p", r"\x1b\[\?1049;1\$y"), ("\x1b[?1049l\x1b[?1049$p", r"\x1b\[\?1049;2\$y")]


class Terminal:
    def __init__(self) -> None:
        self.input, self.output = 0, 1
        self.asked_for_focus_reports = False

    def ask(self, sent: str, pattern: str) -> str:
        """What answers `sent`: as far as `pattern`, or all there was. A program that
        asked for focus reports is told at once whether it has the focus, before the
        answer or after it (soak 1cd9de84ec88): such a report is not part of one."""
        self.asked_for_focus_reports |= FOCUS_REPORTS_ON in sent
        os.write(self.output, sent.encode())
        got = ""
        while not re.fullmatch(pattern, got):
            if not select.select([self.input], [], [], ANSWER_SECONDS)[0]:
                break
            came = os.read(self.input, 1024).decode(errors="replace")
            if not came:
                break
            got += came
            if self.asked_for_focus_reports:
                got = re.sub(r"\x1b\[[IO]", "", got)
        return got


def probe(terminal: Terminal) -> list[tuple[str, str, str]]:
    size = os.get_terminal_size(terminal.output)
    wrong = []
    for sent, (row, column) in cursor_cases(size.lines, size.columns):
        got = terminal.ask(RESET + sent + CURSOR, r"\x1b\[\d+;\d+R")
        if got != f"\x1b[{row};{column}R":
            wrong.append((sent[:60], f"{row};{column}", got))
    for sent, pattern in reply_cases():
        got = terminal.ask(RESET + sent, pattern)
        if not re.fullmatch(pattern, got):
            wrong.append((sent, pattern, got))
    return wrong


def main() -> None:
    terminal = Terminal()
    before = termios.tcgetattr(terminal.input)
    tty.setraw(terminal.input)
    try:
        wrong = probe(terminal)
    finally:
        os.write(terminal.output, b"\x1bc")
        termios.tcsetattr(terminal.input, termios.TCSADRAIN, before)
    out = Path(sys.argv[1])
    out.with_suffix(".part").write_text(json.dumps(wrong))
    out.with_suffix(".part").rename(out)


if __name__ == "__main__":
    main()
