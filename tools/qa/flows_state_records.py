"""Stored state that is damaged where the checksum cannot see it (`state_records`): every
record of every file, cut, emptied or too long. The app never fails to start over it, says
what it lost, and keeps the damaged file."""

from __future__ import annotations

import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Callable

import microide_qa as q
import state_records as records
from flows_common import messages, step

LAUNCH_CONFIG, WATCH_EXPRESSION, EXCEPTION_CHOICE = 3, 5, 10
DEBUG_STATE = 5


def _text(value: str) -> bytes:
    data = value.encode()
    return struct.pack("<I", len(data)) + data


def _fill(app: q.App) -> None:
    """Something in every file: split editors, a comparison, a review, breakpoints, settings."""
    readme = str(Path(app.project) / "README.md")
    for words in (("open", "README.md"), ("split-right",), ("breakpoint-set", "README.md", "1", "count > 1"),
                  ("breakpoint-function-add", "main"), ("term-split",), ("compare-files", readme, readme),
                  ("review-branch",), ("open", "README.md"), ("set-setting", "editor.caret_blink.enabled", "false")):
        reply = app.send(*words)
        app.expect(bool(reply.get("ok")), f"{words[0]} is done", f"{reply}")
    app.settle(1.0)


def _debug_state(app: q.App) -> Path:
    return next(path for path in records.stored(app.work) if records.read(path)[0] == DEBUG_STATE)


def _exception_choice() -> tuple[int, bytes]:
    return (EXCEPTION_CHOICE, records.join([(1, _text("gdb")), (2, _text("throw")), (3, b"\x01"),
                                            (4, records.join([(1, _text("throw")), (2, _text("x == 1"))]))]))


def _launch_config() -> tuple[int, bytes]:
    return (LAUNCH_CONFIG, records.join([(1, _text("Run it")), (2, _text("gdb")), (3, _text("launch")), (4, _text("{}"))]))


def flow_state_damaged_dump(app: q.App) -> None:
    """`microide dump-state` of every damaged form of every stored record it decodes:
    it ends by itself and says what it read or that it could not."""
    _fill(app)
    app.restart(between=lambda: None)
    binary, folder = str(Path(app.binary).resolve()), app.work / "damaged"
    folder.mkdir()
    forms: list[tuple[str, Path, bool]] = []
    for path in records.stored(app.work):
        kind, body = records.read(path)
        if kind == 0 or kind > 4:
            continue
        for name, damaged in [("whole", body), *records.damaged(body)]:
            form = folder / str(len(forms))
            records.write(form, kind, damaged)
            forms.append((f"{path.name}: {name}", form, name == "whole"))

    def dump(form: Path) -> subprocess.CompletedProcess:
        return subprocess.run([binary, "dump-state", str(form)], env=app.tool_env, capture_output=True, text=True,
                              errors="replace", timeout=30 * q.SLOW_FACTOR, cwd=app.work)

    with ThreadPoolExecutor(4) as pool:
        dumps = list(pool.map(dump, [form for _, form, _ in forms]))
    refused = 0
    for (name, _, whole), ran in zip(forms, dumps):
        decodes = "decoded.error" not in ran.stdout
        refused += not decodes
        app.expect(ran.returncode == 0 and "\ndecoded." in ran.stdout, f"{name} is dumped",
                   f"exit {ran.returncode}: {ran.stdout[-300:]} {ran.stderr[-300:]}")
        app.expect(decodes or not whole, f"{name} is read", ran.stdout[-300:])
        app.expect(not decodes or not name.endswith(" cut"), f"{name}: a value cut short is not taken for one",
                   ran.stdout[-300:])
    app.expect(len(forms) > 150, "there was state to damage", f"{len(forms)} forms")
    step(app, "damaged records dumped")


def flow_state_damaged_start(app: q.App) -> None:
    """The app started over damaged breakpoints and recent projects: it says so, keeps the
    damaged file, and the breakpoints are whole again after the next start."""
    _fill(app)

    def add_what_a_debugger_leaves() -> None:
        path = _debug_state(app)
        kind, body = records.read(path)
        records.write(path, kind, body + records.join([_launch_config(), (WATCH_EXPRESSION, _text("total")),
                                                       _exception_choice()]))

    app.restart(between=add_what_a_debugger_leaves)
    app.expect(not any("damage" in text for text in messages(app)), "what a debugger leaves is read", f"{messages(app)}")
    app.send("breakpoint-set", "README.md", "2")
    app.settle(1.0)
    kept: dict[str, bytes] = {}

    def keep() -> None:
        kept["body"] = records.read(_debug_state(app))[1]

    app.restart(between=keep)
    app.expect(records.join([_launch_config()]) in kept["body"],
               "the chosen launch configuration is kept while no plugin offers it", f"{kept['body']!r}")
    app.expect(records.join([_exception_choice()]) in kept["body"] and b"total" in kept["body"],
               "the exceptions to stop at and the watched expressions are saved with the breakpoints", f"{kept['body']!r}")
    forms = [form for form in records.damaged(kept["body"]) if form[0].endswith(" cut")]
    app.expect(len(forms) > 20, "every record of the breakpoints is damaged in turn", f"{[name for name, _ in forms]}")
    path = _debug_state(app)
    for name, body in forms:
        def damage() -> None:
            records.write(path, DEBUG_STATE, body)
            Path(f"{path}.bak").unlink(missing_ok=True)

        app.restart(between=damage)
        app.wait_until(lambda: any("Found damage in" in text for text in messages(app)), 10.0,
                       f"the user to be told that the breakpoints are damaged ({name})")
        aside = [found for found in path.parent.glob("debug.damaged-*") if records.read(found) == (DEBUG_STATE, body)]
        app.expect(bool(aside), f"{name}: the damaged file is kept", f"{sorted(path.parent.iterdir())}")
        app.expect(app.query("status").get("projectRoot") == str(app.project), f"{name}: the project is open")
    app.restart(between=lambda: records.write(path, DEBUG_STATE, kept["body"]))
    app.expect(any(entry["file"].endswith("README.md") for entry in app.query("breakpoints")),
               "put back, the breakpoints are there", f"{app.query('breakpoints')}")
    step(app, "started over damaged state")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "state-damaged-dump": flow_state_damaged_dump,
    "state-damaged-start": flow_state_damaged_start,
}
