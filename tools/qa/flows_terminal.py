"""The terminal against what programs rely on: where the cursor goes, what is on the
screen and what is answered, for sequences no shell sends by itself."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import step

PROBE = Path(__file__).resolve().parent / "terminal_probe.py"

SCREENS: list[tuple[str, list[str]]] = [
    # What is written to a cleared screen, and the rows it leaves.
    (r"aaaa\r\nbbbb\r\ncccc\e[2;2H\e[1J", ["", "  bb", "cccc"]),
    (r"aaaa\r\nbbbb\r\ncccc\e[2;2H\e[0J", ["aaaa", "b"]),
    (r"aaaa\r\nbbbb\e[1;2H\e[1K", ["  aa", "bbbb"]),
    (r"abcd\e[1;2H\e[2@", ["a  bcd"]),
    (r"abcd\e[1;2H\e[2P", ["ad"]),
    (r"abcd\e[1;2H\e[2X", ["a  d"]),
    (r"a\r\nb\r\nc\e[S", ["b", "c"]),
    (r"a\r\nb\r\nc\e[T", ["", "a", "b", "c"]),
    (r"a\r\nb\r\nc\e[2;1H\e[L", ["a", "", "b", "c"]),
    (r"a\r\nb\r\nc\e[2;1H\e[M", ["a", "c"]),
    (r"a\r\nb\r\nc\r\nd\e[2;3r\e[3;1H\n", ["a", "c", "", "d"]),
    (r"a\r\nb\r\nc\r\nd\e[2;3r\e[2;1H\eM", ["a", "", "b", "d"]),
    (r"abc\e[1;1H\e[4hX\e[4lY", ["XYbc"]),
    (r"a\e[1;1H\eMb", ["b", "a"]),
    (r"\u6f22\u5b57\e[1;2Hx", [" x\u5b57"]),
    (r"\u6f22\u5b57\e[1;1Hx", ["x \u5b57"]),
    (r"\e(0lqk\e(Bq", ["\u250c\u2500\u2510q"]),
    (r"\e)0a\x0eq\x0fq", ["a\u2500q"]),
    (r"\xe2\x82A\xffB", ["\ufffdA\ufffdB"]),
    (r"z\e[3b", ["zzzz"]),
    (r"kept\e[?47h\e[2Jgone\e[?47l", ["kept"]),
    (r"kept\e[?1049hgone\e[?1049l", ["kept"]),
]


def _maximized_terminal(app: q.App) -> None:
    app.send("term-toggle") if not app.ui()["panel"]["visible"] else None
    app.click_named("button:panel/maximize")
    app.send("focus", "panel")
    app.settle(0.3)


def flow_terminal_answers(app: q.App) -> None:
    """A program asks the terminal where the cursor is after each of the sequences that
    move it, and for each of its modes, colours and names: the answers are xterm's."""
    _maximized_terminal(app)
    out = app.work / "probe.json"
    app.type(f"python3 -I {PROBE} {out}\n")
    app.wait_until(out.exists, 60.0, "the program to finish")
    wrong = json.loads(out.read_text())
    app.expect(not wrong, "every answer is the one expected", "\n".join(map(repr, wrong)))
    step(app, "answers", 0.3)


def flow_terminal_screens(app: q.App) -> None:
    """What each sequence that erases, inserts, deletes or scrolls leaves on the screen."""
    assert app.project is not None
    _maximized_terminal(app)
    script = app.work / "screens.sh"
    script.write_text("#!/bin/bash\nexport LC_ALL=C.UTF-8\nstty -echo\n" + "".join(
        f"printf '\\ec'; printf $'{sent}'; printf '\\e[10;1Hscreen-{number}.'; read -r -n1\n" for number, (sent, _) in enumerate(SCREENS))
        + "stty echo\nprintf '\\ecall-shown\\n'\n")
    app.type(f"bash {script}\n")

    def rows() -> list[str]:
        return [row.rstrip() for row in app.query("terminal-output").get("text", "").split("\n")]

    for number, (sent, left) in enumerate(SCREENS):
        app.wait_until(lambda: f"screen-{number}." in rows(), 10.0, f"the screen of {sent!r}")
        shown = rows()
        above = shown[:shown.index(f"screen-{number}.")][-9:]
        while above and not above[-1]:
            above.pop()
        app.expect(above == left, f"{sent!r} leaves {left}", f"{above}")
        app.type("n")
    app.wait_until(lambda: "all-shown" in rows(), 5.0, "the script to end")
    step(app, "screens", 0.3)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "terminal-answers": flow_terminal_answers,
    "terminal-screens": flow_terminal_screens,
}
