"""The control channel at its edges: what the one-shot client refuses and which
instance it talks to, requests that are no request, a reply too large to send,
the queries about debugging, and what a spec file may hold."""

from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path
from typing import Any, Callable

import microide_qa as q
from flows_cli import CliMode, _binary, _run
from flows_common import open_file, step, write

REFUSED: tuple[tuple[tuple[str, ...], str], ...] = (
    (("--pid", "x", "save"), "--pid must be an integer"),
    (("--pid",), "--pid requires a value"),
    (("--socket",), "--socket requires a value"),
    (("--timeout", "0", "save"), "--timeout must be a positive integer"),
    (("--timeout",), "--timeout requires a value"),
    (("--wait",), "--wait requires a value"),
    (("--id", "x", "save"), "--id must be an integer"),
    (("--id",), "--id requires a value"),
    (("--query",), "--query requires a value"),
    (("--args",), "--args requires a value"),
    (("--json",), "--json requires a value"),
    (("--json", "{}", "--query", "tabs"), "choose exactly one of a command, --query, or --json"),
    (("--args", "{}", "save"), "--args is only valid with --query"),
    (("--pid", "1", "--socket", "/x", "save"), "choose at most one of --pid or --socket"),
    (("--json", "[1]"), "--json must be a single JSON object"),
    (("--query", "tabs", "--args", "{"), "--args must be valid JSON"),
    (("--pid", "1", "--query", "tabs"), "no running instance with pid 1"),
    (("--socket", "/nonexistent/socket", "save"), "could not connect to /nonexistent/socket"),
)


def _client(app: q.App, *args: str) -> tuple[int, list[dict[str, Any]], str]:
    """`control-send` run with `args`: its exit code, the lines it printed, stderr."""
    ran = subprocess.run([_binary(app), "control-send", *args], env=app.tool_env, capture_output=True, text=True,
                         timeout=30 * q.SLOW_FACTOR)
    return ran.returncode, [json.loads(line) for line in ran.stdout.splitlines()], ran.stderr


def flow_control_client(app: q.App) -> None:
    """`control-send` says what is wrong with its arguments and exits 2; it finds
    an instance by pid or socket, sends a request as JSON, waits for an event, and
    with two instances running asks which."""
    for args, why in REFUSED:
        def says(text: str, why: str = why) -> str | None:
            return None if why in text else f"does not say {why!r}"
        for said in _run(app, CliMode(f"control-send {' '.join(args)}", ("control-send", *args), 2, "err", says)):
            app.expect(False, said)
    pid, socket = str(app.pid), str(app.control_socket_path())
    code, lines, said = _client(app, "--pid", pid, "--id", "77", "--query", "status")
    app.expect(code == 0 and lines[-1].get("id") == 77 and lines[-1]["result"].get("tabCount") is not None,
               "a query by pid, under the id asked for", f"{code} {lines} {said}")
    code, lines, said = _client(app, "--socket", socket, "--json", '{"query": "tabs"}')
    app.expect(code == 0 and lines[-1].get("ok") is True, "a raw request by socket", f"{code} {lines} {said}")
    code, lines, said = _client(app, "--socket", socket, "--query", "output", "--args", '{"channel": "nothing"}')
    app.expect(code in (0, 1) and len(lines) == 1, "a query with arguments", f"{code} {lines} {said}")
    code, lines, said = _client(app, "--timeout", "1", "--wait", "never-happens", "sidebar-show", "tree")
    app.expect(code == 3 and "did not arrive in time" in said, "an event that does not come is exit 3", f"{code} {said}")

    listed = json.loads(subprocess.run([_binary(app), "control-list"], env=app.tool_env, capture_output=True,
                                       text=True).stdout.splitlines()[-1])
    held = list(Path(socket).parent.glob(f"instances/{pid}.json"))
    if not app.expect(len(held) == 1, "the instance's descriptor is beside its socket", f"{listed} {held}"):
        return
    sleeper = subprocess.Popen(["sleep", "600"])
    other = held[0].with_name(held[0].name.replace(str(app.pid), str(sleeper.pid)))
    try:
        other.write_text(json.dumps({**json.loads(held[0].read_text()), "pid": sleeper.pid}))
        code, _, said = _client(app, "--query", "tabs")
        app.expect(code == 2 and "multiple instances are running" in said and pid in said and str(sleeper.pid) in said,
                   "two instances: which one?", f"{code} {said}")
        for damage in ("", "{", "[]", json.dumps({"pid": 1, "socket": "/x"}), "x" * 100_000):
            other.write_text(damage)
            code, _, said = _client(app, "--query", "tabs")
            app.expect(code == 0, f"a descriptor of {damage[:20]!r} is no instance", f"{code} {said}")
    finally:
        sleeper.kill()
        sleeper.wait()
        other.unlink(missing_ok=True)
    step(app, "the client", 0.2)


def flow_control_requests(app: q.App) -> None:
    """A line that is no request is answered with what is wrong with it; a reply
    over the channel's limit says so and names its largest part; the debugger's
    configurations and adapters are listed before anything is started."""
    connection = app._connect(app.control_socket_path(), 10.0)
    try:
        stream = connection.makefile("rw")
        for line, why in (("{", "invalid JSON"), ("[]", "request must be a JSON object"),
                          ('{"id": "x", "query": "tabs"}', '"id" must be an integer'),
                          ('{"id": 1}', 'exactly one of "command" or "query"'),
                          ('{"command": "save", "query": "tabs"}', 'exactly one of "command" or "query"'),
                          ('{"command": ""}', '"command" must be non-empty'),
                          ('{"query": ""}', '"query" must be non-empty'),
                          ('{"query": "no-such"}', 'unknown query "no-such"'),
                          ('{"query": "hit-test"}', "hit-test needs"),
                          ('{"query": "crash-points", "args": {"arm": "nonsense"}}', "crash-points: ")):
            stream.write(line + "\n")
            stream.flush()
            reply = json.loads(stream.readline())
            while "event" in reply:
                reply = json.loads(stream.readline())
            app.expect(reply.get("ok") is False and why in reply.get("error", ""), f"{line} is refused: {why}", f"{reply}")
    finally:
        connection.close()

    big = "".join(f"{number:07d} {'x' * 90}\n" for number in range(45_000))
    write(app, "big.txt", big)
    open_file(app, "big.txt")
    assert app.project is not None
    app.key("ctrl+Home")
    app.type("y")
    reply = app._socket_request({"query": "documents", "args": {"content": str(app.project / "big.txt")}}, 20.0, "documents")
    said = reply.get("error", "")
    app.expect(reply.get("ok") is False and re.search(
        r"^reply of \d+ bytes is over the control channel's \d+-byte cap; most of it is result\[\d+\]\.contentHex \(\d+ bytes\)$",
        said) is not None, "a reply that is too large names its largest part", said)
    app.expect(app.query("status").get("tabCount", 0) >= 1, "and the channel goes on")
    app.key("ctrl+z")

    configs = app.query("launch-configs")
    app.expect([(c["name"], c["type"], c["request"], c["selected"]) for c in configs]
               == [("taskflow (QA)", "gdb", "launch", True)], "the plugin's configuration is listed", f"{configs}")
    app.expect(str(app.project) in configs[0]["arguments"]["program"] or "${workspaceFolder}" in
               configs[0]["arguments"]["program"], "with its arguments", f"{configs}")
    adapters = app.query("adapters")
    app.expect(any(a["type"] == "gdb" and a["command"] for a in adapters), "and its adapter, with its command",
               f"{adapters}")
    step(app, "the channel", 0.2)


BAD_SPECS: tuple[tuple[str, str], ...] = (
    ("{", "invalid JSON"),
    ("[]", "spec must be a JSON object"),
    ('{"project": 5}', '"project" must be a non-empty string'),
    ('{"settings": 5}', '"settings" must be an object or an array'),
    ('{"settings": {"": "x"}}', '"settings" ids must be non-empty'),
    ('{"settings": {"a": 1}}', '"settings" values must be strings'),
    ('{"settings": [["a"]]}', '"settings" array entries must be'),
    ('{"breakpoints": 5}', '"breakpoints" must be an array'),
    ('{"breakpoints": [5]}', "each breakpoint must be an object"),
    ('{"breakpoints": [{"line": 1}]}', 'breakpoint "file" must be'),
    ('{"breakpoints": [{"file": "a", "line": 0}]}', 'breakpoint "line" must be an integer >= 1'),
    ('{"breakpoints": [{"file": "a", "line": 1, "enabled": 1}]}', 'breakpoint "enabled" must be'),
    ('{"functionBreakpoints": 5}', '"functionBreakpoints" must be an array'),
    ('{"functionBreakpoints": [5]}', "each function breakpoint must be"),
    ('{"functionBreakpoints": [{}]}', 'function breakpoint "name" must be'),
    ('{"functionBreakpoints": [{"name": "f", "enabled": 1}]}', 'function breakpoint "enabled"'),
    ('{"open": 5}', '"open" must be an array of strings'),
    ('{"open": [5]}', '"open" entries must be non-empty strings'),
    ('{"launch": 5}', '"launch" must be a non-empty string'),
    ('{"commands": 5}', '"commands" must be an array of strings'),
    ('{"commands": [""]}', '"commands" entries must be non-empty strings'),
    (json.dumps({"open": ["a"] * 10_001}), '"open" exceeds the per-section entry cap'),
    (json.dumps({"open": ["a" * 1_100_000]}), "control spec too large"),
)


def _start_with(app: q.App, spec: str) -> str:
    """The app started again with the spec file `spec`; what it logged."""
    path = app.work / "spec.json"
    path.write_text(spec)
    extra = list(app._extra_args)
    app._extra_args = extra + ["--control", "--control-spec", str(path)]
    try:
        app.restart()
    finally:
        app._extra_args = extra
    return app.log_path.read_text(errors="replace") if app.log_path else ""


def flow_control_spec_forms(app: q.App) -> None:
    """The rest of what a spec holds: a project of its own, settings as pairs in
    order, breakpoints with everything a breakpoint has (their files open, the
    first at its line), one of them off, a launch of a configuration that is not
    there, which says so."""
    assert app.project is not None
    other = app.work / "spec-project"
    (other / "src").mkdir(parents=True)
    (other / "src" / "a.txt").write_text("".join(f"line {n}\n" for n in range(1, 40)))
    (other / "b.txt").write_text("one\ntwo\n")
    log = _start_with(app, json.dumps({
        "project": str(other),
        "settings": [["editor.font_size", "20"], ["editor.font_size", "15"]],
        "breakpoints": [
            {"file": "src/a.txt", "line": 30, "condition": 'x == "y z"', "hitCondition": ">2"},
            {"file": "src/a.txt", "line": 5, "logMessage": "at {x}"},
            {"file": str(other / "b.txt"), "line": 2, "enabled": False}],
        "functionBreakpoints": [{"name": "main", "condition": "argc > 1", "enabled": False}],
        "launch": "no such configuration",
    }))
    app.wait_until(lambda: app.query("status").get("projectRoot") == str(other), 8.0, "the spec's project to be open")
    held = {f["file"].rsplit("/", 1)[-1]: {b["line"]: b for b in f["breakpoints"]} for f in app.query("breakpoints")}
    app.expect(held.get("a.txt", {}).get(30, {}).get("condition") == 'x == "y z"'
               and held["a.txt"][30].get("hitCondition") == ">2" and held["a.txt"][5].get("logMessage") == "at {x}"
               and held.get("b.txt", {}).get(2, {}).get("enabled") is False, "the breakpoints are set as written", f"{held}")
    functions = app.query("function-breakpoints")
    app.expect(len(functions) == 1 and functions[0].get("condition") == "argc > 1"
               and functions[0].get("enabled") is False, "and the function's", f"{functions}")
    titles = [t.get("title") for t in app.query("tabs")]
    app.expect({"a.txt", "b.txt"} <= set(titles), "the breakpoints' files are open", f"{titles}")
    app.expect('"applied":"debug-launch' in log.replace(" ", "") or "no such configuration" in log,
               "the launch is reported", log[-600:])
    step(app, "the spec", 0.3)


def flow_control_spec_refused(app: q.App) -> None:
    """A spec file that cannot be used is named in the log with why, and the app
    starts without it."""
    for spec, why in BAD_SPECS:
        log = _start_with(app, spec)
        app.expect(why in log, f"{spec[:60]} is refused: {why}", log[-400:])
        app.expect(app.query("status").get("projectRoot") == str(app.project), "and the project opens as ever")
    step(app, "refused", 0.2)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "control-client": flow_control_client,
    "control-requests": flow_control_requests,
    "control-spec-forms": flow_control_spec_forms,
    "control-spec-refused": flow_control_spec_refused,
}

PLUGINS: dict[str, tuple[str, ...]] = {
    "control-requests": ("gdb-dap", "qa-launch"),
}
