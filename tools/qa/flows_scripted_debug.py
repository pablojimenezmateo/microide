"""What the host makes of a debug adapter's answers gdb never gives: a start it
refuses at each step, values without counts that come a page at a time, a value
it will not set, stops that name no thread, changes of its own. The adapter is
`scripted_dap`'s: it debugs nothing, the flow says when a program stops."""

from __future__ import annotations

from typing import Any, Callable

import microide_qa as q
import scripted_dap
from flows_coverage import palette
from flows_common import messages, open_file, recent_notifications, step, write

CAPABLE = {
    "supportsConfigurationDoneRequest": True, "supportsSetVariable": True, "supportsStepBack": True,
    "supportsConditionalBreakpoints": True, "supportsHitConditionalBreakpoints": True, "supportsLogPoints": True,
    "supportsFunctionBreakpoints": True, "supportsTerminateRequest": True, "supportsEvaluateForHovers": True,
    "exceptionBreakpointFilters": [{"filter": "all", "label": "", "default": True}, {"label": "nameless"}],
}


def _run(app: q.App) -> None:
    assert app.project is not None
    app.send("debug-run", "--type", "qascript", str(app.project / "script.txt"))


def _session(app: q.App) -> str:
    return app.query("debug-state").get("session", "")


def _rows(app: q.App, section: str = "variables") -> dict[str, dict[str, Any]]:
    return {e.get("label", ""): e for e in app.elements("debug-row") if e["name"].startswith(f"debug-row:{section}/")}


def _row(app: q.App, start: str, section: str = "variables") -> dict[str, Any] | None:
    return next((e for label, e in _rows(app, section).items() if label.strip().startswith(start)), None)


def flow_dap_refused_starts(app: q.App) -> None:
    """A session the adapter does not let start ends, with the adapter's reason
    in a toast: refused at `initialize`, at `launch`, at `configurationDone`, or
    the adapter ending on the way. The next start is not in its way."""
    write(app, "script.txt", "one\ntwo\nthree\n")
    adapter = scripted_dap.install(app, CAPABLE)
    for command, answer, why in (
            ("initialize", {"error": "no licence for this"}, "no licence for this"),
            ("launch", {"error": "no such program"}, "no such program"),
            ("configurationDone", {"error": "not configured"}, "not configured"),
            ("launch", {"exit": 3}, "ebug adapter")):
        adapter.forget()
        adapter.answer(command, answer)
        said = max((note["seq"] for note in recent_notifications(app)), default=0)
        _run(app)
        if command == "configurationDone":
            adapter.handshake()
        app.wait_until(lambda why=why, said=said: any(why in note["message"] for note in recent_notifications(app)
                                                      if note["seq"] > said), 10.0,
                       f"{command} answered with {answer} to be told")
        app.wait_until(lambda: _session(app) not in ("initializing", "configuring", "running", "stopped"), 5.0,
                       f"and the session to be over ({_session(app)})")
        step(app, f"{command} refused", 0.2)
        adapter.answer(command, CAPABLE if command == "initialize" else {})
    adapter.forget()
    _run(app)
    adapter.handshake()
    app.wait_until(lambda: _session(app) == "running", 10.0, f"the next start to run ({_session(app)})")
    adapter.say("exited", {"exitCode": 0})
    app.wait_until(lambda: _session(app) != "running", 5.0, "and to end with its program")


def flow_dap_values(app: q.App) -> None:
    """Values as an adapter that counts nothing gives them: a page at a time with
    a row that asks for more, until a page is short; a page that repeats the first
    is the end; children that cannot be read say so; a value the adapter takes
    is shown, one it refuses is told and leaves the old one; stepping back works
    where the adapter can."""
    def page(start: int, count: int) -> dict[str, Any]:
        return {"variables": [{"name": f"[{n}]", "value": str(n), "variablesReference": 0}
                              for n in range(start, start + count)]}
    top = {"variables": [{"name": "text", "value": '"words"', "type": "str", "variablesReference": 0},
                         {"name": "flag", "value": "true", "variablesReference": 0},
                         {"name": "many", "value": "[...]", "variablesReference": 20},
                         {"name": "same", "value": "[...]", "variablesReference": 30},
                         {"name": "none", "value": "[]", "variablesReference": 40, "indexedVariables": 0},
                         {"name": "bad", "value": "[...]", "variablesReference": 50}]}
    adapter = scripted_dap.install(app, CAPABLE, {
        "stackTrace": {"stackFrames": [{"id": 7, "name": "scripted", "line": 2, "column": 1, "source": {
            "path": str((app.project or app.work) / "script.txt")}}]},
        "scopes": {"scopes": [{"name": "Locals", "variablesReference": 10}]},
        "variables": {"by": ["variablesReference", "start"], "cases": {
            "10,": top, "20,": page(0, 200), "20,200": page(200, 200), "20,400": page(400, 5),
            "30,": page(0, 200), "30,200": page(0, 200), "50,": {"error": "cannot read memory"}}},
    })
    open_file(app, "script.txt", "one\ntwo\nthree\n")
    app.send("debug-pane-variables")
    _run(app)
    adapter.handshake()
    adapter.say("stopped", {"reason": "breakpoint", "allThreadsStopped": True})
    if not app.wait_until(lambda: _row(app, "many") is not None, 10.0, f"the frame's variables ({list(_rows(app))})"):
        return
    app.expect(app.query("debug-state").get("line") == 2, "the stop is at its line")
    step(app, "stopped", 0.3)

    def click(name: str, clicks: int = 1) -> None:
        row = _row(app, name)
        if app.expect(row is not None, f"{name} is in the variables", f"{list(_rows(app))}") and row is not None:
            app.click(*app.center(row), clicks=clicks)

    def asked(reference: int) -> list[int]:
        return [m["arguments"].get("start", 0) for m in adapter.received("variables")
                if m["arguments"]["variablesReference"] == reference]
    click("bad")
    app.wait_until(lambda: _row(app, "<unavailable>") is not None, 5.0,
                   f"children that cannot be read to say so ({list(_rows(app))})")
    click("bad")
    click("none")
    app.expect(not asked(40), "an empty value's children are not asked for", f"{asked(40)}")

    for name, value, shown in (("text", "changed", "changed"), ("flag", "maybe", "true")):
        adapter.answer("setVariable", {"value": value} if shown == value else {"error": "not a boolean"})
        click(name, 2)
        app.key("ctrl+a")
        app.type(value)
        app.key("Return")
        app.wait_until(lambda name=name: any(m["arguments"]["name"] == name for m in adapter.received("setVariable")),
                       5.0, f"the adapter to be asked to set {name}")
        app.wait_until(lambda name=name, shown=shown: shown in ((_row(app, name) or {}).get("label") or ""), 5.0,
                       f"{name} to read {shown} ({list(_rows(app))})")
        step(app, f"{name} set", 0.2)
    app.expect(any("Cannot set flag: not a boolean" in m for m in messages(app)), "the refusal is told", f"{messages(app)}")

    for name, reference, pages in (("same", 30, [0, 200]), ("many", 20, [0, 200, 400])):
        click(name)
        app.wait_until(lambda reference=reference: asked(reference) == [0], 5.0, f"{name}'s first page to be asked for")
        for count in range(2, len(pages) + 1):
            _more(app)
            app.wait_until(lambda reference=reference, count=count: asked(reference) == pages[:count], 5.0,
                           f"{name}'s next page ({asked(reference)})")
        for _ in range(60):
            rows = list(_rows(app).values())
            app.wheel(*app.center(rows[len(rows) // 2]), 10)
        app.expect(_row(app, "show more") is None, f"{name} has no more to show", f"{list(_rows(app))}")
        for _ in range(60):
            rows = list(_rows(app).values())
            app.wheel(*app.center(rows[len(rows) // 2]), -10)
        click(name)
        step(app, f"{name}'s pages", 0.2)

    for command, request in (("debug-step-back", "stepBack"), ("debug-reverse-continue", "reverseContinue"),
                             ("debug-continue", "continue")):
        adapter.answer(request, {"error": "cannot resume"})
        app.send(command)
        app.wait_until(lambda request=request: bool(adapter.received(request)), 5.0, f"{request} to be asked for")
        app.wait_until(lambda: _session(app) == "stopped", 5.0, f"a {request} the adapter refuses to leave it stopped")
        adapter.answer(request, {})
    app.send("debug-continue")
    app.wait_until(lambda: _session(app) == "running", 5.0, "the program to run on")
    adapter.answer("terminate", {"error": "will not"})
    app.send("debug-stop")
    app.wait_until(lambda: _session(app) not in ("running", "stopped"), 8.0,
                   f"an adapter that will not end the program to be ended itself ({_session(app)})")
    step(app, "over", 0.2)


def _more(app: q.App) -> None:
    """Scrolls the variables to `show more` and asks for more, once the scrolling
    has come to rest: a click aimed at a row on the move lands on another."""
    seen = None
    for _ in range(80):
        row = _row(app, "show more")
        if row is not None and row["rect"] == seen:
            app.click(*app.center(row))
            return
        seen = row["rect"] if row is not None else None
        if row is None:
            rows = list(_rows(app).values())
            app.wheel(*app.center(rows[len(rows) // 2]), 10)
        app.settle(0.15)
    app.expect(False, "a row that asks for more is in the variables")


def flow_breakpoint_prompts(app: q.App) -> None:
    """The breakpoint commands of the palette ask for what they need with the
    caret's file and line filled in: a condition, a hit count and a log message
    land on that breakpoint, Escape changes nothing, Remove takes it away."""
    app.send("set-setting", "debug.enabled", "true")
    open_file(app, "script.txt", "one\ntwo\nthree\n")
    app.click_text(2, 1)

    def shown() -> list[dict[str, Any]]:
        return [b for entry in app.query("breakpoints") for b in entry["breakpoints"]]

    def ask(command: str, typed: str) -> None:
        app.send("focus", "editor")
        if palette(app, command) and app.wait_until(lambda: app.ui().get("prompt"), 3.0, f"{command} to ask"):
            prefilled = app.ui()["prompt"].get("input", "")
            app.expect("script.txt" in prefilled and prefilled.rstrip().endswith(" 2"), f"{command} names the caret's line", prefilled)
            app.type(typed)
            app.key("Return")
            app.wait_until(lambda: not app.ui().get("prompt"), 3.0, f"{command} to be answered")
    ask("Set Breakpoint", "")
    app.wait_until(lambda: [b["line"] for b in shown()] == [2], 3.0, "the breakpoint")
    for command, typed, field in (("Set Breakpoint Condition", "n > 1", "condition"), ("Set Breakpoint Hit Count", "3", "hitCondition"),
                                  ("Set Breakpoint Log Message", "'n is {n}'", "logMessage")):
        ask(command, typed)
        app.wait_until(lambda field=field, typed=typed: shown()[0].get(field) == typed.strip("'"), 3.0, f"{field} to be {typed}")
    before = shown()
    app.send("focus", "editor")
    if palette(app, "Set Breakpoint Condition"):
        app.type("dropped")
        app.key("Escape")
        app.wait_until(lambda: not app.ui().get("prompt"), 3.0, "Escape to close it")
        app.expect(shown() == before, "and to change nothing", f"{shown()}")
    ask("Disable Breakpoint", "")
    app.wait_until(lambda: shown()[0].get("enabled") is False, 3.0, "it to be off")
    ask("Enable Breakpoint", "")
    app.wait_until(lambda: shown()[0].get("enabled") is True, 3.0, "it to be on")
    ask("Remove Breakpoint", "")
    app.wait_until(lambda: not shown(), 3.0, "it to be gone")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "breakpoint-prompts": flow_breakpoint_prompts,
    "dap-refused-starts": flow_dap_refused_starts,
    "dap-values": flow_dap_values,
}
