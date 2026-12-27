"""The binary's command-line modes: the ones that print and exit without a window.

Each is run as a user would run it from a shell, beside the scenario's own app
(`control-list` and `control-send` need a live one, `dump-state` a record it
wrote), and judged by its exit code, the stream it wrote to and the shape of
what it wrote. A coverage build of the whole soak never ran `control-help`,
`control-man` or `dump-state`: no window-driving walk starts a second process.
"""

from __future__ import annotations

import json
import re
import subprocess
from pathlib import Path
from dataclasses import dataclass
from typing import Callable

import microide_qa as q
from flows_common import step

CLI_SECONDS = 20.0
COMMAND_NAME = re.compile(r"[a-z][a-z0-9-]*")


@dataclass(frozen=True)
class CliMode:
    name: str
    args: tuple[str, ...]
    code: int
    stream: str                                 # where the text goes: "out" or "err"
    shape: Callable[[str], str | None]          # what is wrong with the text, or None
    quiet_other: bool = True                    # the other stream stays empty


def _starts(prefix: str) -> Callable[[str], str | None]:
    return lambda text: None if text.startswith(prefix) else f"does not start with {prefix!r}"


def command_list_shape(text: str) -> str | None:
    """What is wrong with `control-commands`: one usage a line, each opening
    with a command name, no name twice.

    >>> command_list_shape("save\\nopen <path>\\n") is None
    True
    >>> command_list_shape("save\\n\\nopen\\n"), command_list_shape("save\\nsave\\n"), command_list_shape("Save\\n")
    ('line 2 is empty', "'save' is listed twice", "line 1 does not open with a command name: 'Save'")
    >>> command_list_shape("save")
    'the last line is not ended'
    """
    if not text.endswith("\n"):
        return "the last line is not ended"
    seen: set[str] = set()
    for number, line in enumerate(text.splitlines(), 1):
        if not line:
            return f"line {number} is empty"
        name = line.split(" ", 1)[0]
        if not COMMAND_NAME.fullmatch(name):
            return f"line {number} does not open with a command name: {line!r}"
        if line in seen:
            return f"{line!r} is listed twice"
        seen.add(line)
    return None


def help_shape(text: str) -> str | None:
    """What is wrong with `control-help`: the reference, then every runnable
    command under its heading, each indented.

    >>> help_shape("Protocol\\n\\nRunnable commands\\n-----------------\\n  save\\n  open <path>\\n") is None
    True
    >>> help_shape("Protocol\\n"), help_shape("\\nRunnable commands\\n-----------------\\n  save\\n")
    ('no list of runnable commands', 'no reference before the list of commands')
    >>> help_shape("Protocol\\n\\nRunnable commands\\n-----------------\\nsave\\n")
    "the commands are not indented: 'save'"
    >>> help_shape("Protocol\\n\\nRunnable commands\\n-----------------\\n")
    'the list of runnable commands is empty'
    """
    head, found, listed = text.partition("\nRunnable commands\n-----------------\n")
    if not found:
        return "no list of runnable commands"
    if not head.strip():
        return "no reference before the list of commands"
    if not listed:
        return "the list of runnable commands is empty"
    for line in listed.splitlines():
        if not line.startswith("  "):
            return f"the commands are not indented: {line!r}"
    return command_list_shape("".join(line[2:] + "\n" for line in listed.splitlines()))


def man_shape(text: str) -> str | None:
    """What is wrong with `control-man` as a manual page: its title line, the
    sections a page has, and no request roff does not know.

    >>> page = '.TH MICROIDE 1 "d" "microide" "User Commands"\\n.SH NAME\\nmicroide\\n.SH SYNOPSIS\\n.B microide\\n.SH DESCRIPTION\\ntext\\n'
    >>> man_shape(page) is None, man_shape(page.replace(".SH SYNOPSIS", ".SH USE"))
    (True, 'no SYNOPSIS section')
    >>> man_shape("NAME\\n"), man_shape(page + ".XX what\\n")
    ('the first line is not the title (.TH MICROIDE 1)', "an unknown request: '.XX what'")
    """
    lines = text.splitlines()
    if not lines or not lines[0].startswith(".TH MICROIDE 1 "):
        return "the first line is not the title (.TH MICROIDE 1)"
    for section in ("NAME", "SYNOPSIS", "DESCRIPTION"):
        if f".SH {section}" not in lines:
            return f"no {section} section"
    known = {"TH", "SH", "SS", "B", "I", "BR", "RB", "IR", "RI", "BI", "IB", "TP", "PP", "P", "IP", "br", "nf", "fi",
             "RS", "RE", "sp", "EX", "EE", "LP", "\\\""}
    for line in lines:
        if line.startswith(".") and line[1:].split(" ", 1)[0] not in known:
            return f"an unknown request: {line!r}"
    return None


def dump_shape(text: str) -> str | None:
    """What is wrong with `dump-state` of a whole record: the header's five
    fields in order, read from the record itself.

    >>> dump_shape("path: /a\\nversion: 3\\ncapability_flags: 1\\ncrc32c: 0x0000abcd\\nsource: primary\\nrecord 0\\n") is None
    True
    >>> dump_shape("path: /a\\nversion: 3\\n"), dump_shape("path: /a\\nversion: x\\ncapability_flags: 1\\ncrc32c: 0x0000abcd\\nsource: primary\\n")
    ('the header is cut short', "line 2 is not 'version: <number>': 'version: x'")
    >>> dump_shape("path: /a\\nversion: 3\\ncapability_flags: 1\\ncrc32c: 0x0000abcd\\nsource: backup\\n")
    "line 5 is not 'source: primary': 'source: backup'"
    """
    fields = (("path: /.+", "path: <file>"), (r"version: \d+", "version: <number>"),
              (r"capability_flags: \d+", "capability_flags: <number>"),
              ("crc32c: 0x[0-9a-f]{8}", "crc32c: 0x<8 hex digits>"), ("source: primary", "source: primary"))
    lines = text.splitlines()
    if len(lines) < len(fields):
        return "the header is cut short"
    for number, ((pattern, says), line) in enumerate(zip(fields, lines), 1):
        if not re.fullmatch(pattern, line):
            return f"line {number} is not {says!r}: {line!r}"
    return None


def judge(mode: CliMode, code: int, out: str, err: str) -> list[str]:
    """What is wrong with one run of `mode`.

    >>> version = CliMode("version", ("--version",), 0, "out", _starts("microide "))
    >>> judge(version, 0, "microide 2.4.0\\n", "")
    []
    >>> judge(version, 1, "", "boom\\n")
    ['version: exit code 1, not 0', 'version: wrote nothing to stdout', "version: wrote to stderr: 'boom\\\\n'"]
    >>> judge(version, 0, "v2\\n", "")
    ["version: stdout does not start with 'microide '"]
    >>> judge(CliMode("usage", ("-h",), 0, "err", _starts("usage:")), 0, "", "usage: microide\\n")
    []
    """
    wrong = []
    text, other = (out, err) if mode.stream == "out" else (err, out)
    names = ("stdout", "stderr") if mode.stream == "out" else ("stderr", "stdout")
    if code != mode.code:
        wrong.append(f"{mode.name}: exit code {code}, not {mode.code}")
    if not text:
        wrong.append(f"{mode.name}: wrote nothing to {names[0]}")
    elif (said := mode.shape(text)) is not None:
        wrong.append(f"{mode.name}: {names[0]} {said}")
    if mode.quiet_other and other:
        wrong.append(f"{mode.name}: wrote to {names[1]}: {other[:200]!r}")
    return wrong


def _version_shape(text: str) -> str | None:
    return None if re.fullmatch(r"microide \S+\n", text) else f"is not 'microide <version>': {text!r}"


# The modes that need nothing but the binary. A refused command line says why on
# stderr and exits 2 before any window: a run that opened one would hang here
# and fail as a timeout.
MODES: tuple[CliMode, ...] = (
    CliMode("control-help", ("control-help",), 0, "out", help_shape),
    CliMode("control-commands", ("control-commands",), 0, "out", command_list_shape),
    CliMode("control-man", ("control-man",), 0, "out", man_shape),
    CliMode("--version", ("--version",), 0, "out", _version_shape),
    CliMode("-V", ("-V",), 0, "out", _version_shape),
    CliMode("--help", ("--help",), 0, "err", _starts("usage: microide ")),
    CliMode("-h", ("-h",), 0, "err", _starts("usage: microide ")),
    CliMode("an unknown option", ("--no-such-option",), 2, "err", _starts("unknown option: --no-such-option")),
    CliMode("--control-spec without a file", ("--control-spec",), 2, "err", _starts("--control-spec requires")),
    CliMode("--set without a value", ("--set", "ui.scale"), 2, "err", _starts("--set requires")),
    CliMode("--dap-log= without a path", ("--dap-log=",), 2, "err", _starts("--dap-log=<path> requires")),
    CliMode("two project paths", ("one", "two"), 2, "err", _starts("unexpected extra project path: two")),
    CliMode("dump-state without a file", ("dump-state",), 2, "err", _starts("usage: microide dump-state ")),
    CliMode("dump-state of no record", ("dump-state", "/nonexistent/record"), 1, "err",
            _starts("dump-state failed: ")),
    CliMode("control-send without a command", ("control-send",), 2, "err", lambda text: None),
)


def _binary(app: q.App) -> str:
    """The binary by its whole path: the modes run in the app's own folder."""
    return str(Path(app.binary).resolve())


def _run(app: q.App, mode: CliMode) -> list[str]:
    try:
        ran = subprocess.run([_binary(app), *mode.args], env=app.tool_env, capture_output=True, text=True,
                             errors="replace", timeout=CLI_SECONDS * q.SLOW_FACTOR, cwd=app.work)
    except subprocess.TimeoutExpired:
        return [f"{mode.name}: still running after {CLI_SECONDS * q.SLOW_FACTOR:.0f} s"]
    return judge(mode, ran.returncode, ran.stdout, ran.stderr)


def flow_cli_modes(app: q.App) -> None:
    """Every command-line mode that prints and exits, beside a running app."""
    for mode in MODES:
        for said in _run(app, mode):
            app.expect(False, said)
    step(app, "the modes that need only the binary")

    commands = subprocess.run([_binary(app), "control-commands"], env=app.tool_env, capture_output=True,
                              text=True, errors="replace").stdout.splitlines()
    helped = subprocess.run([_binary(app), "control-help"], env=app.tool_env, capture_output=True, text=True,
                            errors="replace").stdout.partition("\nRunnable commands\n-----------------\n")[2]
    app.expect([line[2:] for line in helped.splitlines()] == commands,
               "control-help lists the commands control-commands lists")
    catalogue = {c["command"] for c in app.query("commands") if c.get("command") and not c.get("plugin")}
    unknown = sorted({line.split(" ", 1)[0] for line in commands} - catalogue)
    app.expect(not unknown, f"control-commands names only commands the app has ({unknown[:8]})")

    def instance_listed(text: str) -> str | None:
        try:
            rows = [json.loads(line) for line in text.splitlines()]
        except json.JSONDecodeError as error:
            return f"is not one JSON object a line: {error}"
        return None if any(row.get("pid") == app.pid for row in rows) else f"does not list this app ({app.pid})"

    for said in _run(app, CliMode("control-list", ("control-list",), 0, "out", instance_listed)):
        app.expect(False, said)

    app.send("set-setting", "editor.caret_blink.enabled", "false")
    record = app.work / "config" / "microide" / "config"
    app.wait_until(record.is_file, 10.0, "the settings record to be written")
    for said in _run(app, CliMode("dump-state of the settings", ("dump-state", str(record)), 0, "out", dump_shape)):
        app.expect(False, said)
    damaged = app.work / "damaged-record"
    damaged.write_bytes(record.read_bytes()[:-3] + b"\0\0\0")
    for said in _run(app, CliMode("dump-state of a damaged record", ("dump-state", str(damaged)), 1, "err",
                                  _starts("dump-state failed: "))):
        app.expect(False, said)
    step(app, "the modes that read what a running app left")


def summary_rows(log: str, channel: str) -> list[tuple[float, float, float, int, str]]:
    """The rows of `channel`'s summary: self, main-thread, total and longest ms, calls, label.

    >>> summary_rows("[perf]   1.500  1.000  2.000  0.900  0.5000  4  Render\\n[perf] summary: 1 labels\\n", "perf")
    [(1.5, 1.0, 2.0, 4, 'Render')]
    """
    number = r"\s+(\d+\.\d+)"
    return [(float(own), float(main), float(total), int(calls), label) for own, main, total, calls, label in
            re.findall(rf"^\[{channel}\]{number}{number}{number}\s+\d+\.\d+\s+\d+\.\d+\s+(\d+)  (.+)$", log, re.MULTILINE)]


def flow_cli_perf_summary(app: q.App) -> None:
    """The timings a developer asks for by environment: a line for each scope that took
    long enough, and at the end a table ranked by what each cost by itself."""
    def quit_with(**environment: str) -> str:
        app.env.update(environment)
        app.restart()
        app.send("open", "README.md")
        app.key("ctrl+End")
        app.type("timed\n")
        app.key("ctrl+z")
        app.settle(0.5)
        log = Path(app.log_path)
        app.send("quit")
        app.proc.wait(30)
        for name in environment:
            del app.env[name]
        app.restart()
        return log.read_text(errors="replace")

    log = quit_with(MICROIDE_PERF_SUMMARY="1", MICROIDE_STARTUP_SUMMARY="1")
    for channel in ("perf", "startup"):
        rows = summary_rows(log, channel)
        said = re.search(rf"^\[{channel}\] summary: (\d+) labels, (\d+) calls, ([\d.]+) ms self total", log, re.MULTILINE)
        app.expect(said is not None and int(said[1]) == len(rows) > 3 and int(said[2]) == sum(row[3] for row in rows)
                   and abs(float(said[3]) - sum(row[0] for row in rows)) < 1.0, f"the {channel} summary adds up",
                   f"{said and said[0]} {len(rows)} rows")
        app.expect([row[0] for row in rows] == sorted((row[0] for row in rows), reverse=True), f"{channel}: ranked by self time")
        app.expect(all(own <= total + 0.001 and main <= own + 0.001 for own, main, total, _, _ in rows),
                   f"{channel}: no scope costs more by itself than in all")
    app.expect("main-thread scopes (what the user waits on):" in log, "what the user waits on is listed apart")

    streamed = quit_with(MICROIDE_PERF_TRACE="1", MICROIDE_PERF_TRACE_MIN_MS="2")
    lines = [line for line in streamed.splitlines() if line.startswith("[perf]")]
    times = [float(found) for line in lines for found in re.findall(r"ms total \| +([\d.]+) ms \|", line)]
    app.expect(len(lines) > 3 and not summary_rows(streamed, "perf"), "the trace is lines, without a table", f"{lines[:4]}")
    app.expect(len(times) == len(lines) and all(took >= 2.0 for took in times), "and only what took as long as was asked for", f"{lines[:8]}")
    step(app, "timings by environment")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "cli-perf-summary": flow_cli_perf_summary,
    "cli-modes": flow_cli_modes,
}
