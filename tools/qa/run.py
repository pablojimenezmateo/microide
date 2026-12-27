#!/usr/bin/env python3
"""tools/qa — drive the real microide window and check it. One CLI for every mode.

    tools/qa/run.py suite [NAME ...]                 the local scenario suite (default: all)
    tools/qa/run.py monkey --seed N --steps K        the seeded monkey (default profile)
    tools/qa/run.py monkey --profile commands --seeds 1-8 [--rounds 400] [--project PATH]
                                                     the former control-command fuzzer
    tools/qa/run.py replay FINDING/replay.json       re-run a saved action list
    tools/qa/run.py invariants [--only VERB] [--soft-wrap]
                                                     algebraic invariants of every editing command
    tools/qa/run.py remote [SCENARIO ...]            the remote suite (MQA_REMOTE_HOST)

Common options: --binary PATH (default build/microide/microide, or $MICROIDE_BIN),
--out DIR (default /tmp/mqa-out-<time>). Every run is on a private Xvfb display with
its own XDG tree and a fresh fixture copy, with the redraw verifier and the frame
trace on; any finding is written as a directory under --out (the actions up to it,
the frame lines since the previous action, the last screenshots, the window now, and
replay.json) and makes the exit status non-zero. See tools/qa/README.md.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import contextlib
import faulthandler
import fnmatch
import json
import os
import random
import shutil
import sys
import tempfile
import threading
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import app_bundle  # noqa: E402
import findings as fnd  # noqa: E402
import microide_qa as q  # noqa: E402
import monkey as m  # noqa: E402
import scenarios as s  # noqa: E402
import invariants as inv  # noqa: E402
import monkey_model as mm  # noqa: E402
import remote as rs  # noqa: E402
import remote_host as rh  # noqa: E402

# A fatal signal in the driver itself prints every thread's Python stack: CI's qa
# job once ended in glibc's "malloc_consolidate(): invalid chunk size" abort of
# `run.py suite --jobs 4` with nothing to say which thread or call hit it.
faulthandler.enable(all_threads=True)

REQUIRED_TOOLS = ("Xvfb", "xdotool", "xwd", "xdpyinfo", "xmodmap")


def require_tools() -> None:
    if q.BACKEND == "wayland":
        # Input and state go through the control channel; weston is the only tool.
        if not (q.WESTON_ROOT / "usr" / "bin" / "weston").exists() and shutil.which("weston") is None:
            raise SystemExit("MQA_BACKEND=wayland needs weston (apt install weston, or "
                             "tools/qa/weston.sh to unpack one); not running is not a pass")
        return
    missing = [tool for tool in REQUIRED_TOOLS if shutil.which(tool) is None]
    if missing:
        raise SystemExit(f"tools/qa needs {', '.join(missing)} on PATH (apt install xvfb "
                         f"xdotool x11-apps x11-utils); not running is not a pass")


def fixture(kind: str, scratch: Path) -> Path:
    """A fresh copy per run, so a seed means the same thing twice."""
    scratch.mkdir(parents=True, exist_ok=True)
    if kind == "taskflow":
        return q.make_fixture(Path(tempfile.mkdtemp(prefix=q.FIXTURE_DIR_PREFIX, dir=scratch)) / "taskflow")
    destination = Path(tempfile.mkdtemp(prefix=q.FIXTURE_DIR_PREFIX, dir=scratch)) / "project"
    m.copy_project(Path(kind), destination)
    return destination


def report(name: str, app: q.App) -> int:
    if not app.findings:
        print(f"  ok    {name}")
        return 0
    print(f"  FAIL  {name}: {len(app.findings)} finding(s)")
    for finding in app.findings[:5]:
        print(f"        {finding.kind}: {finding.detail[:240]}")
        if finding.screenshot:
            print(f"        evidence: {Path(finding.screenshot).parent}")
    return 1


def select_scenarios(patterns: list[str]) -> list[str]:
    """Scenario names matching `patterns` (exact names or fnmatch globs like
    `edit-*`), in registry order; every scenario when none are given."""
    if not patterns:
        return list(s.SCENARIOS)
    chosen: list[str] = []
    for pattern in patterns:
        matches = [name for name in s.SCENARIOS if fnmatch.fnmatchcase(name, pattern)]
        if not matches:
            raise SystemExit(f"unknown scenario {pattern!r}; known: {', '.join(s.SCENARIOS)}")
        chosen += [name for name in matches if name not in chosen]
    return chosen


# Seconds in the qa lane of 2026-12-23. The suite ends with its last flow, so the
# long ones start first; any other flow is short and keeps the registry's order.
LONG_FLOWS = {
    "commands-run-*": 88, "menu-clicks-compact-*": 63, "sweeps-matrix-*-keys": 59, "keys": 48,
    "menu-clicks-*": 45, "sweeps-matrix-*": 39, "menus": 37, "editor-toggles": 36, "context-menus": 34,
    "scrollbars": 32, "settings-filter-*": 30, "settings-sweep-*": 25,
}


def longest_first(names: list[str]) -> list[str]:
    """The names with the known long flows ahead, the longest one first."""
    def seconds(name: str) -> int:
        return max((cost for pattern, cost in LONG_FLOWS.items() if fnmatch.fnmatchcase(name, pattern)), default=0)
    return sorted(names, key=seconds, reverse=True)


def run_scenario(name: str, args: argparse.Namespace,
                 out: Path | None = None) -> tuple[str, list[str], int, set[str], dict]:
    """One scenario on its own Xvfb, fixture and XDG tree. Returns its report
    lines, finding count, finding kinds (threads print nothing themselves) and
    its command-coverage record (what the catalogue holds, what the scenario ran)."""
    out = out or args.out
    started = time.monotonic()
    try:
        app, coverage = play_scenario(name, args.binary, out / name, out / "fixtures", {}, 0)
        lines = report_lines(f"{name} ({time.monotonic() - started:.0f}s)", app)
        return name, lines, len(app.findings), {finding.kind for finding in app.findings}, coverage
    except Exception as error:
        # Startup/fixture/final-oracle errors are not expectation failures and
        # must not kill the pool or become eligible for a flaky-test retry.
        evidence = out / name / "driver-error.txt"
        evidence.parent.mkdir(parents=True, exist_ok=True)
        evidence.write_text(traceback.format_exc())
        return name, [f"  FAIL  {name} ({time.monotonic() - started:.0f}s): driver error",
                      f"        {type(error).__name__}: {error}",
                      f"        evidence: {evidence}"], 1, {"driver"}, {}


# The monkey profile whose steps are whole scenarios of the suite, each on a
# fresh app: what the soak runs as its `flows` job. The suite's expectations are
# its oracle, beside the standing ones every launch has (the redraw verifier,
# the log, a crash); on a sanitizer, recorded or coverage build they judge code
# no random walk reaches (a cold start from a spec, a debug session's steps).
FLOWS_PROFILE = "flows"
# The profile that plays the scenarios of the binary's command-line modes, all
# of them every time: what the soak runs as its `cli` job. Minutes of a
# coverage build reach what no window-driving walk starts a process for.
CLI_PROFILE = "cli"
CLI_SCENARIOS = tuple(name for name in s.SCENARIOS if name.startswith("cli-"))
# The profile that plays the groups of the remote suite (remote.py), each on a
# loopback host and an app of its own: what the soak runs as its `remote-flows`
# job. A clangd on the host, a session handed over, a commit there: what the
# `remote` profile's walk has no steps for.
REMOTE_FLOWS_PROFILE = "remote-flows"
REMOTE_GROUP = "remote:"
SCENARIO_PROFILES = (FLOWS_PROFILE, CLI_PROFILE, REMOTE_FLOWS_PROFILE)


def flow_names(seed: int, count: int, backend: str | None = None, profile: str = FLOWS_PROFILE) -> list[str]:
    """The scenarios a run of `seed` plays, in order: for the flows profile
    `count` of those the backend supports, drawn without repeats; for the
    remote-flows profile `count` groups of the remote suite; for the cli profile
    its own, whatever the seed.

    >>> flow_names(3, 1, profile=CLI_PROFILE) == list(CLI_SCENARIOS) == flow_names(4, 9, profile=CLI_PROFILE) != []
    True
    >>> sorted(flow_names(3, 99, profile=REMOTE_FLOWS_PROFILE)) == sorted(REMOTE_GROUP + g for g in rs.FLOW_GROUPS)
    True
    >>> flow_names(7, 3) == flow_names(7, 3), len(flow_names(7, 3)), len(set(flow_names(7, 5)))
    (True, 3, 5)
    >>> flow_names(1, 10**6) == flow_names(1, 10**6 + 1) and set(flow_names(1, 10**6)) <= set(s.SCENARIOS)
    True
    >>> sorted(set(s.SCENARIOS) - set(flow_names(1, 10**6, "wayland"))) == sorted(s.UNSUPPORTED["wayland"])
    True
    """
    if profile == CLI_PROFILE:
        return list(CLI_SCENARIOS)
    if profile == REMOTE_FLOWS_PROFILE:
        names = [REMOTE_GROUP + group for group in rs.FLOW_GROUPS]
    else:
        unsupported = s.UNSUPPORTED.get(q.BACKEND if backend is None else backend, {})
        names = [name for name in s.SCENARIOS if name not in unsupported]
    return random.Random(seed).sample(names, min(count, len(names)))


def play_scenario(name: str, binary: Path, shots: Path, fixtures: Path, signatures: dict[str, dict],
                  step: int, profile: str = FLOWS_PROFILE, repository: Path = q.REPO) -> tuple[q.App, dict]:
    """One scenario on its own display, fixture and XDG tree, its findings booked
    into `signatures` as a monkey run books its own (fnd.book). A scenario that
    cannot finish is a finding of it, with the evidence of any other. A group of
    the remote suite plays on a host that holds a clone of `repository`."""
    if name.startswith(REMOTE_GROUP):
        return play_remote_group(name, binary, shots, fixtures, signatures, step, repository)
    project = fixture("taskflow", fixtures)
    env = s.SCENARIO_ENV.get(name, {})
    plugins = s.SCENARIO_PLUGINS.get(name, ())
    with q.App.launch(project=project, binary=binary, shots=shots, extra_env=env, plugins=plugins) as app:
        app.replay_header = {"fixture": "taskflow", "scenario": name, "env": env, "plugins": list(plugins),
                             "profile": profile}
        app.check("start")
        try:
            s.SCENARIOS[name](app)
        except q.QaFailure as failure:
            app.expect(False, f"{name}: {failure}")
        except Exception as error:  # noqa: BLE001 - a scenario bug is a finding, not a dead job
            app.expect(False, f"{name}: the scenario raised {type(error).__name__}: "
                              f"{traceback.format_exc(limit=4)}")
        app.check(f"end of {name}")
        fnd.book(app, 0, signatures, step=step, state=name)
        if app.findings:
            app.save_run_logs(shots / "run-logs")
        return app, command_coverage(app)


def play_remote_group(name: str, binary: Path, shots: Path, fixtures: Path, signatures: dict[str, dict],
                      step: int, repository: Path) -> tuple[q.App, dict]:
    """A group of the remote suite against a loopback host of its own."""
    project = fixture(str(repository), fixtures)
    header = {"fixture": str(repository), "scenario": name, "profile": REMOTE_FLOWS_PROFILE}
    with remote_project(project, binary, shots) as (host, _, env):
        played = rs.play(rs.Host(host.name, str(host.root), None, str(host.ssh_config)),
                             rs.Selection({name.removeprefix(REMOTE_GROUP)}, set()), shots,
                             env["MICROIDE_SERVER_BINARY"], binary, keep_home=False, header=header)
    for app in played.apps:
        fnd.book(app, 0, signatures, step=step, state=name)
    return played.apps[-1], {}


def cmd_flows(args: argparse.Namespace) -> int:
    """`monkey --profile flows`: each seed plays `--steps` scenarios and leaves
    the summary a monkey seed leaves (seed-N/findings.json), so the soak books
    its findings, keeps their evidence and replays them as any other job's."""
    start, _, end = args.seeds.partition("-") if args.seeds else (str(args.seed), "", "")
    seeds = range(int(start), int(end or start) + 1)
    failures = 0
    print(f"monkey: profile {args.profile}, seeds {seeds.start}-{seeds.stop - 1}, {args.steps} scenario(s) "
          f"-> {args.out}")
    for seed in seeds:
        seed_dir = args.out / f"seed-{seed}"
        seed_dir.mkdir(parents=True, exist_ok=True)
        deadline = time.monotonic() + args.time_budget if args.time_budget else None
        signatures: dict[str, dict] = {}
        played: list[str] = []
        commands: dict[str, int] = {}
        for name in flow_names(seed, args.steps, profile=args.profile):
            if deadline is not None and time.monotonic() > deadline:
                break
            before = len(signatures)
            _, coverage = play_scenario(name, args.binary, seed_dir / name, args.out / "fixtures", signatures,
                                        len(played), profile=args.profile, repository=args.project or q.REPO)
            played.append(name)
            for command, count in (coverage.get("commands") or {}).items():
                commands[command] = commands.get(command, 0) + count
            print(f"  {'FAIL' if len(signatures) > before else 'ok  '}  {name}", flush=True)
            for entry in list(signatures.values())[before:]:
                print(f"        {entry['signature']}  {entry['label']}")
            q.finish_recordings(seed_dir / name / "rr", keep=len(signatures) > before)
        summary = {"seed": seed, "profile": args.profile, "steps": len(played), "states": 0, "new_states": 0,
                   "new_transitions": 0, "relaunches": 0, "commands": commands,
                   "header": {"fixture": "taskflow", "profile": args.profile, "seed": seed, "scenarios": played},
                   "findings": list(signatures.values()), "resources": {}}
        (seed_dir / "findings.json").write_text(json.dumps(summary, indent=1))
        failures += 1 if signatures else 0
        print(f"        {len(played)} scenario(s), {len(signatures)} distinct finding(s)")
    print(f"monkey: {len(seeds) - failures}/{len(seeds)} seeds clean")
    return 1 if failures else 0


def replay_scenario(record: dict, binary: Path, out: Path) -> tuple[q.App, list[dict]]:
    """A flows finding's replay: its scenario again, from the start. The record's
    actions are the scenario's own inputs, which only the scenario can pace."""
    signatures: dict[str, dict] = {}
    app, _ = play_scenario(record["scenario"], binary, out / "replay", out / "fixtures", signatures, 0,
                           repository=Path(record["fixture"]))
    app.replay_completed = True
    app.divergence = mm.Divergence()
    return app, list(signatures.values())


def command_coverage(app: q.App) -> dict:
    """The scenario's command-coverage record: the registry's command names
    (`commands`, built-ins only) and the counts of what ran (`action-counts`,
    every dispatch whatever drove it, summed over the scenario's restarts). A
    dead app answers nothing: the record is then empty rather than wrong."""
    if not app.alive():
        return {}
    try:
        catalogue = [c["command"] for c in app.query("commands") if c.get("command") and not c.get("plugin")]
        counts = app.action_counts()  # this process's and every earlier one's (restarts)
    except Exception:  # noqa: BLE001 - a flaky answer here is not a finding of the scenario
        return {}
    return {"catalogue": catalogue, "commands": dict(counts.get("commands", {})),
            "plugins": dict(counts.get("plugins", {}))}


# Scenarios that run every command once to see it does not crash or misreport,
# and check nothing a command DOES: a command only they drive is a gap all the
# same, and the ledger lists those apart.
SMOKE_SCENARIOS = frozenset(name for name in s.SCENARIOS if name.startswith("commands-run-"))
# Input, not actions: `key` and `pointer` press what they name and leave the
# receipt to what ran (ActionCoordinator), so they are never counted.
UNCOUNTED_COMMANDS = frozenset({"key", "pointer"})


def write_command_coverage(out: Path, names: list[str], records: dict[str, dict]) -> str:
    """Unions every scenario's record into `<out>/command-coverage.txt`: the
    catalogue's commands no scenario dispatched, those only the smoke pass ran
    (both the measured gap), then each command with the scenarios that drove
    it. Returns the one-line summary."""
    catalogue: list[str] = []
    drove: dict[str, set[str]] = {}
    plugin_drove: dict[str, set[str]] = {}
    for name in names:
        record = records.get(name) or {}
        for command in record.get("catalogue", []):
            if command not in catalogue and command not in UNCOUNTED_COMMANDS:
                catalogue.append(command)
        for command in record.get("commands", {}):
            drove.setdefault(command, set()).add(name)
        for command in record.get("plugins", {}):
            plugin_drove.setdefault(command, set()).add(name)
    if not catalogue:
        return "coverage: no command catalogue was read (every scenario died before its end?)"
    missing = [command for command in catalogue if command not in drove]
    smoke_only = [command for command in catalogue
                  if command in drove and drove[command] <= SMOKE_SCENARIOS]
    flowed = len(catalogue) - len(missing) - len(smoke_only)
    lines = [f"# command coverage of this run ({len(names)} scenario(s)): "
             f"{len(catalogue) - len(missing)} of {len(catalogue)} registered commands dispatched, "
             f"{flowed} by a flow that checks what they do",
             "#", "# Commands no scenario dispatched (a key, menu row, palette entry, click or",
             "# control command naming the command counts; a dry-run sweep does not):", ""]
    lines += missing or ["(none)"]
    lines += ["", f"# Commands only the smoke pass ran ({', '.join(sorted(SMOKE_SCENARIOS))}: it runs",
              "# each once and checks no effect):", ""]
    lines += smoke_only or ["(none)"]
    lines += ["", "# Each command and the scenarios that drove it:", ""]
    for command in catalogue:
        if command in drove:
            lines.append(f"{command}: {', '.join(sorted(drove[command]))}")
    if plugin_drove:
        lines += ["", "# Plugin commands driven:", ""]
        lines += [f"{command}: {', '.join(sorted(scenarios))}" for command, scenarios in sorted(plugin_drove.items())]
    (out / "command-coverage.txt").write_text("\n".join(lines) + "\n")
    partial = "" if len(names) >= len(s.SCENARIOS) else " (a partial run: the gap list counts only the scenarios chosen)"
    return (f"coverage: {flowed} of {len(catalogue)} registered commands driven by a checking flow, "
            f"{len(smoke_only)} by the smoke pass only, {len(missing)} by nothing; "
            f"listed in {out / 'command-coverage.txt'}{partial}")


def report_lines(name: str, app: q.App) -> list[str]:
    if not app.findings:
        return [f"  ok    {name}"]
    lines = [f"  FAIL  {name}: {len(app.findings)} finding(s)"]
    for finding in app.findings[:8]:
        lines.append(f"        {finding.kind}: {finding.detail[:300]}")
        if finding.screenshot:
            lines.append(f"        evidence: {Path(finding.screenshot).parent}")
    return lines


def cmd_suite(args: argparse.Namespace) -> int:
    names = select_scenarios(args.names)
    if args.list:
        for name in names:
            doc = (s.SCENARIOS[name].__doc__ or "").strip().splitlines()
            print(f"{name:28} {doc[0] if doc else ''}")
        return 0
    unsupported = s.UNSUPPORTED.get(q.BACKEND, {})
    for name in [n for n in names if n in unsupported]:
        print(f"  skip  {name}: not on {q.BACKEND} -- {unsupported[name]}", flush=True)
    names = [n for n in names if n not in unsupported]
    jobs = max(1, min(args.jobs, len(names)))
    print(f"suite: {len(names)} scenario(s), {jobs} at a time -> {args.out}", flush=True)
    failures = 0
    retryable: list[str] = []
    records: dict[str, dict] = {}
    lock = threading.Lock()
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futures = [pool.submit(run_scenario, name, args) for name in longest_first(names)]
        for future in concurrent.futures.as_completed(futures):
            name, lines, found, kinds, coverage = future.result()
            records[name] = coverage
            with lock:
                print("\n".join(lines), flush=True)
            failures += 1 if found else 0
            # Only expectations: a step that timed out or a key that did not land on
            # a loaded box. A crash, stale paint or sanitizer report is never retried.
            if found and kinds == {"expect"}:
                retryable.append(name)
    flaky: list[str] = []
    for attempt in range(args.retries):
        still: list[str] = []
        for name in retryable:
            _, lines, found, kinds, coverage = run_scenario(name, args, args.out / f"retry-{attempt + 1}")
            records[name] = coverage or records.get(name, {})
            if found:
                print("\n".join(line.replace("  FAIL  ", "  FAIL  (retry) ", 1) for line in lines), flush=True)
                if kinds == {"expect"}:
                    still.append(name)
            else:
                print(f"  flaky {name}: passed on retry {attempt + 1}, alone; the first run's findings are above",
                      flush=True)
                flaky.append(name)
                failures -= 1
        retryable = still
    note = f" ({len(flaky)} flaky: {', '.join(flaky)})" if flaky else ""
    print(write_command_coverage(args.out, names, records))
    print(f"suite: {len(names) - failures}/{len(names)} clean{note}")
    return 1 if failures else 0


def parse_size(text: str) -> tuple[int, int]:
    width, _, height = text.lower().partition("x")
    return int(width), int(height)


def launch_args(sets: list[str] | None) -> list[str]:
    """`--set id=value` pairs as the app's own `--set id value` arguments."""
    out: list[str] = []
    for item in sets or []:
        key, _, value = item.partition("=")
        out += ["--set", key, value]
    return out


REMOTE_PROFILES = ("remote",)


def server_binary(binary: Path) -> Path:
    """The microide-server a remote run installs on its host: $MICROIDE_SERVER_BINARY,
    else the one built beside the app (the soak keeps them together)."""
    named = os.environ.get("MICROIDE_SERVER_BINARY")
    return Path(named).resolve() if named else (binary.parent / "microide-server").resolve()


@contextlib.contextmanager
def remote_project(project: Path, binary: Path, out: Path):
    """For a remote run: a loopback host of its own holding a copy of `project`,
    and what the app needs to reach it. Yields (host, extra args, extra env); open
    it with `open_remote` once the app is up. Stops the host on the way out."""
    server = server_binary(binary)
    if not server.exists():
        raise FileNotFoundError(f"no microide-server at {server} (set MICROIDE_SERVER_BINARY)")
    host = rh.LoopbackHost(project, out / "host")
    host.start()
    try:
        yield host, host.launch_args(), {"MICROIDE_SERVER_BINARY": str(server)}
    finally:
        host.stop()


def open_remote(app: q.App, host: rh.LoopbackHost, timeout: float = 120.0) -> Path:
    """Opens the host's project in the app and waits for its first sync; the
    mirror's path, which is the project the editor then has."""
    app.send_line(host.open_line(), record=False)

    found: list[Path] = []

    def synced() -> bool:
        status = app.query("status")
        remote = status.get("remote") or {}
        if remote.get("state") == "ready" and not remote.get("filesPending") and status.get("projectRoot"):
            found.append(Path(status["projectRoot"]))
        return bool(found)
    if not app.wait_until(synced, timeout, "the remote project's first sync"):
        raise q.QaFailure(f"the remote project on {host.name} never synced")
    return found[-1]


def cmd_monkey(args: argparse.Namespace) -> int:
    if args.profile in SCENARIO_PROFILES:
        return cmd_flows(args)
    start, _, end = args.seeds.partition("-") if args.seeds else (str(args.seed), "", "")
    seeds = range(int(start), int(end or start) + 1)
    command_profile = args.profile in m.COMMAND_PROFILES
    kind = str(args.project) if args.project else ("taskflow" if not command_profile else str(q.REPO))
    steps = args.rounds if command_profile and args.rounds else args.steps
    size = parse_size(args.size)
    extra = launch_args(args.set)
    failures = 0
    print(f"monkey: profile {args.profile}, seeds {seeds.start}-{seeds.stop - 1}, "
          f"{steps} steps, {size[0]}x{size[1]} {' '.join(extra)} -> {args.out}")
    summaries = []
    remote = args.profile in REMOTE_PROFILES
    for seed in seeds:
        project = fixture(kind, args.out / "fixtures")
        coverage = mm.Coverage.load(args.coverage)
        plugins = m.PROFILE_PLUGINS.get(args.profile, ())
        with contextlib.ExitStack() as stack:
            host, remote_args, remote_env = stack.enter_context(
                remote_project(project, args.binary, args.out / f"seed-{seed}")) if remote else (None, [], {})
            app = stack.enter_context(q.App.launch(
                project=project, binary=args.binary, size=size, extra_args=extra + remote_args,
                extra_env=remote_env, shots=args.out / f"seed-{seed}", plugins=plugins))
            app.replay_header = {"fixture": kind, "profile": args.profile, "seed": seed,
                                 "size": list(size), "args": extra, "weird": not args.no_weird,
                                 "plugins": list(plugins), "remote": remote,
                                 "window_manager": app.window_manager_name,
                                 "assets": app_bundle.bundled_assets(args.binary) is not None}
            edited = open_remote(app, host) if host is not None else project
            app.replay_root = edited
            # The project the command lines name files of: a replay has its own,
            # somewhere else (q.rebase_action).
            app.replay_header["root"] = str(edited)
            app.check("start")
            monkey = m.Monkey(app, seed, args.profile, edited, coverage=coverage,
                              corpus=mm.Corpus(args.corpus), weird=not args.no_weird,
                              max_findings=args.max_findings, keep_going=not args.stop_at_first,
                              min_logical=parse_size(args.min_logical) if args.min_logical else None,
                              host=host)
            settle = args.delay if command_profile else 0.12
            if command_profile and not args.no_churn:
                with m.ExternalChurn(project, m.random.Random(seed ^ 0x5F5F), app.record_external):
                    monkey.run(steps, settle=settle, time_budget=args.time_budget)
            else:
                monkey.run(steps, settle=settle, corpus_probability=args.corpus_probability,
                           time_budget=args.time_budget)
            if app.alive() and command_profile:
                # The fuzzer's last word: the shell still answers.
                app.wait_until(lambda: bool(app.query("status")), 45.0, "a status answer")
            failures += report(f"seed {seed}", app)
            summary = monkey.summary()
            summaries.append(summary)
            seed_dir = args.out / f"seed-{seed}"
            seed_dir.mkdir(parents=True, exist_ok=True)
            app.save_actions(seed_dir / "replay.json", **app.replay_header)
            (seed_dir / "findings.json").write_text(json.dumps(summary, indent=1))
            if summary["findings"]:
                # The whole log of every launch, while the work tree still has it.
                app.save_run_logs(seed_dir / "run-logs")
            print(f"        {summary['steps']} steps, {summary['new_states']} new states, "
                  f"{summary['new_transitions']} new transitions, {len(summary['findings'])} distinct finding(s)")
        # The app is down and rr has closed its traces: keep them with the findings.
        kept = q.finish_recordings(args.out / f"seed-{seed}" / "rr", keep=bool(summary["findings"]))
        if kept:
            print(f"        recorded: {len(kept)} rr trace(s) under {kept[0].parent} (rr replay <trace>)")
        if args.coverage is not None:
            coverage.merge_into(args.coverage)
    print(f"monkey: {len(seeds) - failures}/{len(seeds)} seeds clean")
    return 1 if failures else 0


@contextlib.contextmanager
def binary_as_run(record: dict, binary: Path, out: Path):
    """`binary`, or a copy of it beside its server with the bundled assets as
    the recorded run had them, removed afterwards. The assets set the font and
    so every line's height: a replay drawing another font clicks other text
    (soak 366b10a6ddab). A record that does not say is replayed as given."""
    wanted = record.get("assets")
    if wanted is None or (app_bundle.bundled_assets(binary) is not None) == wanted:
        yield binary
        return
    out.mkdir(parents=True, exist_ok=True)
    place = Path(tempfile.mkdtemp(prefix="binary-as-run-", dir=out))
    # Two levels down: every candidate the app looks at above its directory
    # (../../microide/assets the deepest) then lies inside `place`, not in a
    # build tree the output directory sits beside.
    home = place / "app" / "bin"
    home.mkdir(parents=True)
    try:
        for source in (binary, binary.parent / "microide-server"):
            if source.exists():
                shutil.copy2(source, home / source.name)
        if wanted:
            shutil.copytree(q.REPO / "assets", home / "assets")
        copy = home / binary.name
        if (app_bundle.bundled_assets(copy) is not None) != wanted:
            raise RuntimeError(f"{copy} does not have the bundled assets as the run had them ({wanted})")
        yield copy
    finally:
        shutil.rmtree(place, ignore_errors=True)


def replay_record(record: dict, binary: Path, out: Path, actions: list | None = None,
                  check: bool = True, paced: bool | None = None, stop=None):
    """Re-runs a replay record (the monkey's replay.json) on a fresh fixture and
    returns the App's findings, its findings' signatures and whether it ran to the
    end. The minimiser (tools/soak/minimize.py) calls this per candidate."""
    if record.get("scenario"):
        return replay_scenario(record, binary, out)
    actions = record.get("actions", []) if actions is None else actions
    kind = record.get("fixture", "taskflow")
    project = fixture(kind, out / "fixtures")
    size = tuple(record.get("size", (1440, 900)))
    with contextlib.ExitStack() as stack:
        binary = stack.enter_context(binary_as_run(record, binary, out))
        host, remote_args, remote_env = stack.enter_context(
            remote_project(project, binary, out)) if record.get("remote") else (None, [], {})
        app = stack.enter_context(q.App.launch(
            project=project, binary=binary, shots=out / "replay", size=size,
            extra_env={**record.get("env", {}), **remote_env},
            extra_args=list(record.get("args", [])) + remote_args, plugins=tuple(record.get("plugins", ())),
            window_manager=record.get("window_manager", q.WINDOW_MANAGER)))
        app.replay_header = {**{k: v for k, v in record.items() if k != "actions"}}
        edited = open_remote(app, host) if host is not None else project
        app.replay_root = edited
        # What this replay records is against its own project, not the run's.
        app.replay_header["root"] = str(edited)
        app.check("start")
        monkey = m.Monkey(app, int(record.get("seed", 0) or 0), record.get("profile", "default"), edited,
                          weird=bool(record.get("weird", False)), host=host)
        divergence = mm.Divergence()

        def follow(index: int, action: dict) -> None:
            divergence.see(index, action["s"],
                           mm.state_signature(app.last_ui, app.last_buffer, app.last_editor), action,
                           mm.path_detail(app.last_buffer, app.last_ui))
        # Told apart from "ran to the end and showed nothing": a replay the
        # driver could not finish says nothing about the finding.
        app.replay_completed = False
        app.divergence = divergence
        q.replay(app, actions, churn=monkey.replay_churn,
                 external=monkey.replay_external, check=check, oracle=monkey.replay_oracle,
                 paced=bool(record.get("paced", False)) if paced is None else paced,
                 root=q.recorded_root({**record, "actions": actions}), follow=follow, stop=stop)
        app.replay_completed = True
        if not check:
            app.check("end of replay")
        monkey._dedupe(0)
        monkey._final_oracles()
        if monkey.signatures:
            # As a monkey run keeps them: every launch's whole log, while the
            # work tree still has it.
            app.save_run_logs(out / "replay" / "run-logs")
        return app, list(monkey.signatures.values())


def describe_divergence(summary: dict) -> str:
    """One line on whether a replay followed the run it replays (mm.Divergence).

    >>> describe_divergence({"verdict": "followed", "compared": 40, "differed": 0})
    'followed the run through all 40 recorded states'
    >>> describe_divergence({"verdict": "unknown", "compared": 0, "differed": 0})
    'unknown: the record carries no states to compare (made before the run stamped them)'
    """
    verdict, compared, differed = summary.get("verdict"), summary.get("compared", 0), summary.get("differed", 0)
    if verdict == "unknown":
        return "unknown: the record carries no states to compare (made before the run stamped them)"
    if verdict == "followed":
        return f"followed the run through all {compared} recorded states"
    first = summary.get("first") or {}
    text = (f"{verdict}: {differed} of {compared} recorded states differ, first after action "
            f"{first.get('action')} ({first.get('after')}): the run was in `{first.get('run')}`, "
            f"the replay in `{first.get('replay')}`")
    if detail := summary.get("first_detail"):
        text += (f"; the focused buffer first differed after action {detail.get('action')} "
                 f"({detail.get('after')}): the run's `{detail.get('run')}`, the replay's `{detail.get('replay')}`")
    return text


def cmd_replay(args: argparse.Namespace) -> int:
    record = json.loads(Path(args.file).read_text())
    if not isinstance(record, dict):
        record = {"actions": record}
    app, signatures = replay_record(record, args.binary, args.out, paced=True if args.paced else None)
    for entry in signatures:
        print(f"        {entry['signature']}  {entry['label']}")
    print(f"        path: {describe_divergence(app.divergence.summary())}")
    # What the replay showed, for a caller that keeps its evidence (the soak's
    # hunt): each finding with its evidence directory, and the path verdict.
    (args.out / "replay").mkdir(parents=True, exist_ok=True)
    (args.out / "replay" / "findings.json").write_text(json.dumps(
        {"findings": signatures, "path": app.divergence.summary(), "completed": app.replay_completed}, indent=1))
    if signatures:
        # As a monkey run keeps them: the whole log of every launch.
        app_logs = args.out / "replay" / "run-logs"
        if list(app_logs.glob("*.gz")):
            print(f"        logs: {app_logs}")
    kept = q.finish_recordings(args.out / "replay" / "rr", keep=bool(signatures))
    if kept:
        print(f"        recorded: {len(kept)} rr trace(s) under {kept[0].parent} (rr replay <trace>)")
    line, code = replay_verdict(f"replay of {args.file}", signatures)
    print(line)
    return code


def replay_verdict(name: str, signatures: list[dict]) -> tuple[str, int]:
    """A replay's last line and exit status: FAIL and 1 when it showed a finding.

    It was report()'s, which reads the app's own finding list -- and the
    replay's last pass over that list drops every finding whose signature an
    oracle had already booked. A replay that reproduced an oracle's finding (a
    data, undo or invariant one: the severe kinds) printed its signature and
    then `ok`, with status 0: a fix was called verified on that line once, and
    the soak reopened it.

    >>> replay_verdict("replay of r.json", [])
    ('  ok    replay of r.json: no finding', 0)
    >>> replay_verdict("replay of r.json", [{"signature": "abc"}, {"signature": "def"}])
    ('  FAIL  replay of r.json: 2 finding(s), listed above', 1)
    """
    if not signatures:
        return f"  ok    {name}: no finding", 0
    return f"  FAIL  {name}: {len(signatures)} finding(s), listed above", 1


def cmd_remote(args: argparse.Namespace) -> int:
    sys.argv = [str(Path(rs.__file__)), *args.names]
    return rs.main()


def cmd_invariants(args: argparse.Namespace) -> int:
    failing = inv.run(args.binary, only=args.only, soft_wrap=args.soft_wrap,
                      verbose=args.verbose, keep=args.keep)
    return 1 if failing else 0


def main() -> int:
    # --binary and --out are accepted before or after the mode: the subparsers
    # take them with SUPPRESS defaults, so a value given after the mode wins and
    # an absent one leaves the top-level default alone.
    def common(defaults: bool) -> argparse.ArgumentParser:
        p = argparse.ArgumentParser(add_help=False)
        p.add_argument("--binary", type=Path, default=(
            Path(os.environ.get("MICROIDE_BIN", q.REPO / "build/microide/microide"))
            if defaults else argparse.SUPPRESS))
        p.add_argument("--out", type=Path, default=(
            Path(f"/tmp/mqa-out-{time.strftime('%Y%m%d-%H%M%S')}-{os.getpid()}")
            if defaults else argparse.SUPPRESS))
        return p

    parser = argparse.ArgumentParser(description=__doc__, parents=[common(True)],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="mode", required=True)
    suite = sub.add_parser("suite", parents=[common(False)])
    suite.add_argument("names", nargs="*", help="scenario names or globs (edit-*)")
    suite.add_argument("--jobs", "-j", type=int, default=int(os.environ.get("MQA_JOBS", "1")),
                       help="scenarios run at once, each on its own display (default 1, $MQA_JOBS)")
    suite.add_argument("--list", action="store_true", help="list the scenarios and exit")
    suite.add_argument("--retries", type=int, default=int(os.environ.get("MQA_RETRIES", "1")),
                       help="re-runs, one at a time, of a scenario whose only findings are failed "
                            "expectations (default 1, $MQA_RETRIES); a pass is reported as flaky")
    monkey = sub.add_parser("monkey", parents=[common(False)])
    monkey.add_argument("--seed", type=int, default=1)
    monkey.add_argument("--seeds", help="a range like 1-8 (overrides --seed)")
    monkey.add_argument("--steps", type=int, default=300)
    monkey.add_argument("--rounds", type=int, help="commands per seed (commands/editor profiles)")
    monkey.add_argument("--profile", choices=(*m.ALL_PROFILES, *SCENARIO_PROFILES), default="default")
    monkey.add_argument("--size", default="1440x900", help="window (and screen) size, WxH")
    monkey.add_argument("--min-logical", metavar="WxH",
                        help="keep the window at least this many layout units (pixels / ui.scale): a "
                             "resize or scale change that goes under it is undone after the step")
    monkey.add_argument("--set", action="append", metavar="ID=VALUE",
                        help="a setting at launch (--set ui.scale=1.75); repeatable")
    monkey.add_argument("--coverage", type=Path,
                        help="coverage file to steer by and merge into (the soak runner's)")
    monkey.add_argument("--corpus", type=Path, help="prefix corpus directory to start from and add to")
    monkey.add_argument("--corpus-probability", type=float, default=0.5,
                        help="chance a run starts from a corpus prefix (default 0.5)")
    monkey.add_argument("--max-findings", type=int, default=25,
                        help="stop after this many distinct findings (default 25)")
    monkey.add_argument("--stop-at-first", action="store_true",
                        help="stop at the first finding instead of exploring on")
    monkey.add_argument("--time-budget", type=float, help="stop after this many seconds")
    monkey.add_argument("--no-weird", action="store_true",
                        help="do not seed the qa-weird/ files into the fixture")
    monkey.add_argument("--project", type=Path,
                        help="project to copy and drive (default: the taskflow fixture; "
                             "this repository for the commands/editor profiles)")
    monkey.add_argument("--delay", type=float, default=0.05,
                        help="seconds between commands in the command profiles, so a frame "
                             "is painted between them")
    monkey.add_argument("--no-churn", action="store_true",
                        help="commands/editor profiles: do not rewrite files under the editor")
    replay = sub.add_parser("replay", parents=[common(False)])
    for recorded in (monkey, replay):
        recorded.add_argument("--rr", nargs="?", const="1", choices=q.RR_MODES,
                              help="record the app under rr (`--rr chaos`: rr's chaos mode); the traces "
                                   "of a run with findings are kept under its output ($MQA_RR)")
    replay.add_argument("file")
    replay.add_argument("--paced", action="store_true",
                        help="keep the recorded gaps between actions (a race the default pace loses)")
    invariants = sub.add_parser("invariants", parents=[common(False)])
    invariants.add_argument("--only", help="restrict to commands containing this substring")
    invariants.add_argument("--soft-wrap", action="store_true",
                            help="run the whole matrix with word wrap ON")
    invariants.add_argument("--verbose", action="store_true",
                            help="list every probe in which the command changed nothing")
    invariants.add_argument("--keep", action="store_true", help="keep the scratch project")
    remote = sub.add_parser("remote", parents=[common(False)])
    remote.add_argument("names", nargs="*")
    args = parser.parse_args()
    if getattr(args, "rr", None):
        os.environ["MQA_RR"] = args.rr

    listing = args.mode == "suite" and args.list
    if args.mode != "remote" and not listing:
        require_tools()
        if not args.binary.exists():
            raise SystemExit(f"no microide binary at {args.binary} (build it or set MICROIDE_BIN)")
        args.out.mkdir(parents=True, exist_ok=True)
    handler = {"suite": cmd_suite, "monkey": cmd_monkey, "replay": cmd_replay,
               "invariants": cmd_invariants, "remote": cmd_remote}[args.mode]
    code = handler(args)
    if args.mode != "remote" and not listing:
        shutil.rmtree(args.out / "fixtures", ignore_errors=True)
        print(f"output: {args.out}")
    return code


if __name__ == "__main__":
    sys.exit(main())
