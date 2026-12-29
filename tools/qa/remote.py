#!/usr/bin/env python3
"""The remote-project scenarios against a real ssh host, on the tools/qa driver.

    MQA_REMOTE_HOST=worky MQA_REMOTE_ROOT=/home/me/repo tools/qa/remote.py [scenario ...] [--except scenario ...]

The host directory must be a git repository; it is reset to MQA_REMOTE_BASE (default:
its HEAD at the start of the run) before and after, so every scenario starts from
known content and the run leaves nothing behind. Needs ssh key auth to the host in
BatchMode, the built editor (MICROIDE_BIN) and the static server for the host's
architecture (MICROIDE_SERVER_BINARY, default build/server-x86_64/...; the host
installs it on the first connect).

What it checks, each as the user would see it, with the measured latencies:

  A  open + first sync         the mirror equals the host's content set, state == ready
  B  save                       a typed edit reaches the host; the tab is clean
  C  host edit, clean tab       the buffer reloads silently; a later save keeps both
  D  host edit, dirty tab       save refused -> banner; Compare opens a compare tab;
                                Overwrite pushes the buffer
  D2 ...                        Reload takes the host's; the next save pushes
  E  offline save               journaled (status.remote.unsentPushes == 1), replayed
                                on reconnect
  Q  many conflicts             two offline saves meet two host edits on reconnect: ONE
                                counted row (Keep All Local / Take All Remote / Manage…),
                                no row per file; Manage… opens the Conflicts view, Enter
                                ticks a file, Keep Local settles the ticked one, and
                                remote-resolve-all remote settles the rest
  U  blocked save               a save into a folder the host made read-only is blocked,
                                not unsent: a row with Retry / Replace on Host; once the
                                host allows it, Retry lands it and the row goes
  Y  tree conflicts             a folder the host archived while a file in it was
                                edited here: ONE row saying deleted on the host, Keep
                                Local / Take Remote only; Take Remote settles it. A file
                                deleted here that the host edited: "deleted locally,
                                changed on host", Take Remote restores it. A folder
                                deleted here goes from the host. A rename here of a file
                                the host edited parks, its row saying renamed from where;
                                Keep Local puts the renamed copy on the host beside the
                                host's edit
  F  link death                 the ssh master is killed; a save still lands after the
                                automatic reconnect, with no banner; a link held down
                                shows the host banner, a save queues, and the banner's
                                Reconnect lands it
  Z  data safety under faults   a push, a pull and a conflict resolution, each with the
                                app SIGKILLed (and relaunched), the host's server SIGKILLed,
                                or the ssh master killed, 0 and 150 ms after the action;
                                then: ready again, nothing unsent or in conflict (an
                                interrupted resolution is chosen again), the action's bytes
                                on both sides, and the two trees equal -- no stray
                                temporary either side (tests/MirrorFaultMatrixTests.cpp is
                                the same at every wire frame, in-process)
  ZN notes sync under faults   with notes.sync_host on the host: a push, a pull, a merge,
                                a move to another folder and a first link of a machine with
                                its own notes, each with the app SIGKILLed (and relaunched),
                                the host's server SIGKILLed, or the ssh master killed, 0 and
                                150 ms after it; then: synced with nothing waiting, the
                                action's lines on both sides, no conflict copy, and the two
                                notes folders equal (the sync state aside)
  NC notes on two clients       a second app and this one linked to the host's notes:
                                a machine links with notes of its own, an edit on one
                                reaches the other, both append to a note while unlinked
                                and get both lines, the same line changed on both while
                                unlinked leaves one conflict copy, a delete lands in the
                                other's desktop trash, a move carries an edit made on the
                                other while unlinked, a note a program writes on the
                                host reaches both, a reminder set on either reaches the
                                other, rings on both and, opened on one, closes on the
                                other, and one set on the other still rings here after
                                the other quit
  WN notes sync cost           with a remote project open and settled: the idle cost of
                                notes.sync_host on with nothing changing, over the same
                                window with it off (client and host server, against W's
                                budgets); the host server's socket bytes and read/write
                                calls for one note write
  WL notes first link           a notes folder of 2000 files meets an empty hub: all of
                                them land; CPU, wall time and peak RSS (INFO)
  G  terminals                  Terminal > New prints the host's `hostname`; a program
                                status report (OSC 7501) there lists a remote agent;
                                Remote: Open Local Terminal runs a shell on this machine
  H  clangd on the host         go to definition in a self-contained file
  I  host branch switch         no crash; the tree follows
  J  agent churn                saves land while N host agents rewrite the tree; the
                                trees agree once they stop
  K  git on the host           a saved edit is a change in the git view; staging and
                                committing run on the host
  L  relaunch on the mirror     the project reconnects from its record and a save pushes
  M  project search             a file the host just created is found over the mirror
  N  tree operations            a new file, a rename and a delete reach the host
  TF folders in the sidebar     a folder copied, moved, renamed and deleted with the
                                files in it by the tree's own keys: each lands on the
                                host whole, and both trees are equal after every one
  TG output outruns the link   a host terminal prints 18000 lines at once; scrolled up,
                                what the link left out is fetched, no line is shown
                                twice or out of order, and no gap stays in view
  TH tools on the host         a save runs the plugin's formatter on the host's file; a
                                language server started there answers again after the
                                link was cut and came back
  TS the server's own table    `microide-server status` on the host lists the project,
                                each of its terminals once with its pid, folder and
                                clients, and the shells that ended as exited
  R  the Remote menu            the host's segment opens it above itself; the verbs are
                                live; the arrows walk them; Enter runs Show Status
  O  a mouse-owning TUI         a program on the host that owns the mouse (flows_cursor's
                                stand-in for Claude Code's fullscreen mode): the arrow,
                                the hand on the control it lights under the pointer,
                                a click that reaches it, Ctrl+J/F5/Escape as its keys
  P  remote commands            status, the server log, the ssh command copied, a port
                                forwarded and unforwarded, host changes listed and
                                cleared, the server's stop prompt cancelled (the server
                                and its shells stay) and then confirmed (a new server)
  T  host terminals restore     (remote-terminal-restore) checked on the HOST through
                                `microide-server status` and pgrep, not only in the app:
     T1 three shells -- a loop, two with output, one split -- survive a quit; the
        relaunch reattaches the same handles, the loop still printing
     T13 closing a running tab with X ends its process
     T2 the rest closed with X, then quit: nothing left on the host
     T3 shells ended with `exit`, tabs left open, quit: nothing left; they revive
        as fresh shells
     T5 a command that finishes while microide is closed shows its last output
        on reopen, and Enter starts a new shell
     T6 a crash (SIGKILL) leaves orphans the connect's row offers; Attach opens
        one with its screen, Close ends the other; T12 Show Status lists them
     T7 terminal.restore_sessions off: quit ends the shell
     T8 close-project keeps the shell; reopening the project reattaches it
     T4 the host server restarted between quit and relaunch: fresh shells, and
        the row says why; T9 a `+` while connecting is a pending tab at once
     T10 3000 lines survive a quit: the tail is there, nothing duplicated; scrolling
         up pages the rest in from the host down to line 1
     T11 a terminal a second app instance is attached to is not offered as one
         with no tab; this instance's own orphan is
     T14 a terminal another machine closed stays closed: B's session records
         one, A closes it and works in two of its own, B relaunched starts no
         shell and ends with exactly A's two, its row saying why
  W  idle cost                  the editor's idle on the local fixture, then connected and
                                settled: CPU and wakeups per second of the editor (over its
                                local baseline) and of the host's server, per thread, against
                                budgets (TD-2026-10-28-416)
  X  live cost                  CPU seconds on both sides, wall time and peak RSS of the
                                first sync, of four host agents churning for 15 s, and of a
                                host terminal printing a million lines (INFO: the numbers a
                                change to the sync, watch or terminal path moves)
  S  what follows the user      the Host view's Disk row says how much disk the
                                host has used; File History lists the version a host
                                edit replaced, and Enter opens it against the file;
                                the open files are left on the host when the window is
                                left, and the same record under another machine's
                                name is offered on the next connect -- Open It opens
                                the file at that machine's line
  V  the Host view              (remote-host-activity) Remote > Show Status opens it;
                                the host's CPU, Memory and Disk rows carry figures;
                                the project's terminal is listed (with its pid on
                                the host); `yes` in it raises its CPU figure; Delete
                                + confirm ends it (pgrep empty, row gone); hidden,
                                the host keeps no activity subscriber; the project
                                tab's tooltip says the connection's state

Without MQA_REMOTE_HOST the suite prints why it did not run and exits 0: it is
on-demand against a real host. `tools/qa/local-sshd.sh` stands up a loopback-only
sshd as the current user (no install, no system service) and prints the variables
that point this suite at it; `tools/run-checks.sh qa-remote` does that end to end, in
parts side by side, each against a host of its own (tools/qa/remote-parts.sh). Any FAIL or oracle finding exits 1. Findings and
screenshots land in --out (default /tmp/mqa-remote-<time>).
"""

from __future__ import annotations

import argparse
import contextlib
import fcntl
import hashlib
import json
import os
import re
import shutil
import shlex
import subprocess
import sys
import time
from pathlib import Path
from typing import NamedTuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
import microide_qa as q  # noqa: E402
from thread_cost import SAMPLE_SCRIPT, IdleCost, idle_cost_over, local_sample, parse_sample  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
# The groups that hold budgets on an app nothing disturbs, or move thousands of
# files: a run beside others (the soak's `remote-flows` job) leaves them out.
COST_GROUPS = ("W", "X", "WN", "WL")
# Every other group, each playable on its own (run.py REMOTE_FLOWS_PROFILE).
FLOW_GROUPS = ("B", "C", "D", "D2", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "NC", "O", "P", "Q", "R", "S",
               "T", "TF", "TG", "TH", "TS", "U", "V", "Y", "Z", "ZN")
EDIT_FILE = "LICENSE"  # the agents never touch it (not a source extension)


class Host:
    """The host and its repository. `ssh_config`: an ssh client config that names
    it (tools/qa/local-sshd.sh writes one), read by the suite's own ssh and by the
    app's. `check_name`: where the suite's own checks reach it when not the way
    the editor does -- against `qa-slow` (the loopback host behind a delayed link)
    they go over `qa-local`, the same host undelayed, so a measured latency is the
    editor's and not a fresh ssh handshake's six round trips on the slow link."""

    def __init__(self, name: str, root: str, base: str | None, ssh_config: str | None = None,
                 check_name: str = ""):
        self.name, self.root = name, root
        self.ssh_config, self.check_name = ssh_config, check_name or name
        self.base = base or self.ssh(f"git -C {root} rev-parse HEAD").strip()
        self.agents = ""

    def ssh_command(self, cmd: str) -> list[str]:
        config = ["-F", self.ssh_config] if self.ssh_config else []
        return ["ssh", "-o", "BatchMode=yes", *config, self.check_name, cmd]

    def ssh(self, cmd: str, timeout: float = 120) -> str:
        return subprocess.run(self.ssh_command(cmd), capture_output=True,
                              text=True, timeout=timeout).stdout

    def file(self, rel: str) -> str:
        return self.ssh(f"cat {shlex.quote(f'{self.root}/{rel}')}")

    def tree_hashes(self) -> dict[str, str]:
        out = self.ssh(f"cd {self.root} && git ls-files -z --cached --others --exclude-standard | "
                       "sort -z | xargs -0 sha256sum")
        return {l.split("  ", 1)[1]: l.split("  ", 1)[0] for l in out.splitlines() if "  " in l}

    def reset(self) -> str:
        return self.ssh(f"cd {self.root} && git checkout -q -- . && git reset -q --hard {self.base} && "
                        "git clean -fdxq && git log --oneline -1").strip()

    def install_agents(self) -> None:
        self.agents = self.ssh("mktemp -d /tmp/mqa-agents.XXXXXX").strip() + "/agents.py"
        # Over the ssh connection itself, not scp: scp speaks SFTP, which a minimal
        # sshd (tools/qa/local-sshd.sh) does not serve.
        subprocess.run(self.ssh_command(f"cat > {self.agents}"), check=True,
                       input=Path(__file__).with_name("agents.py").read_text(), text=True)


HUB_RUN_FOLDER = re.compile(r"qa-(zn|nc|wn|wl)-(\d{6})")


def hub_folders_to_clear(names: list[str], scenario: str, token: str) -> list[str]:
    """The suite's own folders a notes scenario removes from the hub before it starts:
    every one another run left, so a failed or interrupted run does not fail every
    later one, and its own under this run's token. Another scenario's folder from this
    run stays, and nothing the suite did not name is touched.

    >>> hub_folders_to_clear(["qa-wl-010629", "qa-zn-120000", "qa-nc-120000", "Work", "qa-ro-010629"],
    ...                      "nc", "120000")
    ['qa-nc-120000', 'qa-wl-010629']
    >>> hub_folders_to_clear(["qa-wn-120000", "qa-wl-120000", "qa-zn-120000"], "wn", "120000")
    ['qa-wn-120000']
    """
    doomed = []
    for name in names:
        match = HUB_RUN_FOLDER.fullmatch(name)
        if match is None:
            continue
        kind, run = match.groups()
        if run != token or kind == scenario:
            doomed.append(name)
    return sorted(doomed)


def mirror_hashes(mirror: Path) -> dict[str, str]:
    return {p.relative_to(mirror).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in mirror.rglob("*") if p.is_file() and ".git/" not in p.as_posix()}


def choose_again(remote: dict, action: str, chosen_again: bool) -> bool:
    """Whether a fault-matrix resolve cell picks its side again: the fault
    interrupted the first pick (the conflict is still up) and the link is back.
    A pick while the host is unreachable fails by design and leaves the conflict
    (MirrorSyncEngine::ResolveNow), and the cell picks again only once: picked
    mid-outage, it waited out its 120 s on a conflict nothing would settle.

    >>> choose_again({"conflicts": 1, "state": "ready"}, "resolve", False)
    True
    >>> choose_again({"conflicts": 1, "state": "reconnecting"}, "resolve", False)
    False
    >>> choose_again({"conflicts": 1, "state": "ready"}, "resolve", True)
    False
    >>> choose_again({"conflicts": 0, "state": "ready"}, "resolve", False)
    False
    >>> choose_again({"conflicts": 1, "state": "ready"}, "push", False)
    False
    """
    return action == "resolve" and not chosen_again and bool(remote.get("conflicts")) \
        and remote.get("state") == "ready"


def wait_for(pred, timeout: float, every: float = 0.25, reached=lambda: 0):
    """Waits for `pred` to hold: up to `timeout` seconds, counted anew whenever
    `reached` (how far the work has come) passes the most it has been."""
    t0 = moved = time.monotonic()
    furthest = reached()
    while time.monotonic() - moved < timeout:
        v = pred()
        if v:
            return v, time.monotonic() - t0
        if (now_at := reached()) > furthest:
            furthest, moved = now_at, time.monotonic()
        time.sleep(every)
    return None, time.monotonic() - t0


# A process's whole CPU cost so far, in seconds: its own (utime + stime, every
# thread, the exited ones included) and its reaped children's (cutime + cstime: the
# server's git runs, the editor's ssh). For workloads measured in seconds; the
# 10 ms tick is fine there. "<cpu seconds> <peak RSS kB>" from one script, run here
# or through ssh.
COST_SCRIPT = ("set -- $(sed 's/.*) //' /proc/$P/stat); "
               "echo $(( ${12} + ${13} + ${14} + ${15} )) $(getconf CLK_TCK) "
               "$(awk '/VmHWM/ {print $2}' /proc/$P/status)")


def parse_cost(text: str) -> tuple[float, int] | None:
    parts = text.split()
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        return None
    return int(parts[0]) / int(parts[1]), int(parts[2])


class Selection:
    """Which scenario groups a run holds: the named ones (none named: all) less the
    excluded ones. A part of the lane that is "everything but Z" holds every group
    added later; a name no group answers to is reported, not a green run of nothing.

    >>> part = Selection({"Z", "ZZ"}, set())
    >>> part.runs("Z"), part.runs("A"), part.never_asked()
    (True, False, ['ZZ'])
    >>> rest = Selection(set(), {"Z"})
    >>> rest.runs("Z"), rest.runs("A"), rest.never_asked()
    (False, True, [])
    """

    def __init__(self, only: set[str], excluded: set[str]):
        self.only, self.excluded = only, excluded
        self.asked: set[str] = set()

    def runs(self, name: str) -> bool:
        self.asked.add(name)
        return name not in self.excluded and (not self.only or name in self.only)

    def never_asked(self) -> list[str]:
        return sorted((self.only | self.excluded) - self.asked)


class Suite:
    def __init__(self, app: q.App, host: Host, selection: Selection):
        self.app, self.host, self.selection = app, host, selection
        self.started = time.monotonic()
        self.results: list[tuple[str, str, str]] = []
        self.token = time.strftime("%H%M%S")
        self.mirror: Path | None = None
        # How to launch a second instance on the same host (T11); None: not run.
        self.second_app: dict | None = None

    # ---- helpers ---------------------------------------------------------
    def record(self, name: str, ok: bool, detail: str = "") -> None:
        self.results.append((name, "PASS" if ok else "FAIL", detail))
        print(f"[{'PASS' if ok else 'FAIL'}] {self.elapsed()} {name}: {detail}", flush=True)
        if not ok:
            self.app.expect(False, name, detail)

    def run_command(self, app: q.App, *words: str) -> None:
        """Sends a command that must run; a refusal fails here, not as a timeout later."""
        reply = app.send(*words)
        if not reply.get("ok"):
            self.record("command-runs", False, f"{' '.join(words)}: {reply}")

    def info(self, name: str, detail: str) -> None:
        self.results.append((name, "INFO", detail))
        print(f"[INFO] {self.elapsed()} {name}: {detail}", flush=True)

    def elapsed(self) -> str:
        return f"{time.monotonic() - self.started:.0f}s"

    def runs(self, name: str) -> bool:
        return self.selection.runs(name)

    def notifs(self):
        return self.app.query("notifications")

    def recent_notifs(self):
        """Rows posted lately, up or not: a state row over a link that comes back
        between two polls is only ever seen here."""
        return self.app.query("notifications", {"recent": True})

    def remote(self) -> dict:
        # A status query can time out while the shell thread is busy with the
        # connection itself (the server install, the first sync); one timed-out
        # poll is "not ready yet", not a reason for the suite to die.
        try:
            return self.app.query("status").get("remote") or {}
        except q.QaFailure as failure:
            print(f"[INFO] status query failed: {failure}", flush=True)
            return {}

    def wait_ready(self, timeout: float = 180):
        """Waits for the project to be connected and synced; `timeout` is how long
        it may go without one more file here. How long a sync takes is the
        machine's: 20 files a second under rr (soak a5162f9c3ba8)."""
        seen: list[str] = []
        files_here = 0

        def pred():
            nonlocal files_here
            remote = self.remote()
            state = remote.get("state")
            files_here = remote.get("files", 0) - remote.get("filesPending", 0)
            if not seen or seen[-1] != state:
                seen.append(state)
            return state if state == "ready" else None
        got, dt = wait_for(pred, timeout, 0.5, reached=lambda: files_here)
        return (f"ready via {seen}" if got else f"timeout; states {seen}"), dt, bool(got)

    def active_tab(self):
        for group in self.app.query("editor")["groups"]:
            if group["focused"]:
                for tab in group["tabs"]:
                    if tab["active"]:
                        return tab
        return None

    def host_has(self, needle: str, timeout: float = 15):
        return wait_for(lambda: needle in self.host.file(EDIT_FILE), timeout, 0.2)

    def mirror_has(self, rel: str, needle: str, timeout: float = 15):
        path = self.mirror / rel
        return wait_for(lambda: path.exists() and needle in path.read_text(errors="replace"), timeout, 0.2)

    def type_line(self, text: str) -> None:
        self.app.send("goto", "1")
        self.app.send("type", text + "\n")

    def both_sides(self, rel: str) -> dict:
        """One differing file as each side holds it: its size, mtime and last
        lines, which say which side is behind and by which write."""
        local = self.mirror / rel
        mine = {"size": local.stat().st_size, "mtime": round(local.stat().st_mtime, 2),
                "tail": local.read_bytes()[-120:].decode(errors="replace")} if local.exists() else None
        out = self.host.ssh(f"cd {self.host.root} && stat -c '%s %Y.%y' -- {shlex.quote(rel)} 2>/dev/null"
                            f" && tail -c 120 -- {shlex.quote(rel)} 2>/dev/null; true")
        return {"mirror": mine, "host": out[-260:]}

    def trees_equal(self):
        host, mirror = self.host.tree_hashes(), mirror_hashes(self.mirror)
        diff = {k for k in set(host) | set(mirror) if host.get(k) != mirror.get(k)}
        return host, mirror, diff

    # ---- group T: host terminals across quit, crash and close-project ----------
    def git_output(self) -> list[str]:
        """The last lines of every output channel that is git's: what a failed
        git action wrote, which its row only points at."""
        lines: list[str] = []
        for channel in self.app.query("output").get("channels", []):
            if "git" in (channel.get("id", "") + channel.get("label", "")).lower():
                lines += self.app.query("output", {"channel": channel["id"]}).get("text", [])[-12:]
        return lines

    def host_terminals(self) -> list[dict]:
        """The host server's terminals under this project's root, from the host's
        own `microide-server status --json` (the server/status reply; the bare
        command prints a table)."""
        out = self.host.ssh('"$HOME/.local/share/microide/server/microide-server" status --json')
        try:
            rows = json.loads(out).get("terminals")
        except ValueError:
            return []
        return [r for r in rows if r.get("root") == self.host.root] if isinstance(rows, list) else []

    def host_pgrep(self, marker: str) -> str:
        # `[Q]A-...`: the pattern must not match the ssh command line carrying it
        # (the `sh -c` running this pgrep holds the marker in its own argv).
        return self.host.ssh(f"pgrep -f '[{marker[0]}]{marker[1:]}' || true").strip()

    def panes(self) -> list[dict]:
        return [dict(p, tab=t["tab"]) for t in self.app.query("terminals") for p in t["panes"]]

    def term_text(self, tab: int, pane: int = 0) -> str:
        return self.app.query("terminal-output", {"tab": tab, "pane": pane, "lines": 20000}).get("text", "")

    def close_all_terminals(self) -> None:
        for _ in range(24):
            if not self.app.query("terminals"):
                return
            self.app.send("term-close"); self.app.settle(0.2)

    def relaunch(self, crash: bool = False, between=None):
        self.app.screenshot("T-before-relaunch")
        if crash:
            self.app.crash_and_relaunch(self.mirror)
        else:
            self.app.restart(self.mirror, between=between)
        return self.wait_ready(180)

    def all_started(self, timeout: float = 60):
        """Every terminal pane past pending, i.e. started or reattached."""
        return wait_for(lambda: (lambda ps: ps if ps and not any(p["pending"] for p in ps) else None)(
            self.panes()), timeout, 0.3)

    def new_terminal(self, line: str | None = None) -> None:
        self.app.send("term"); self.app.settle(0.5)
        if line is not None:
            self.app.send("type", line); self.app.send("key", "enter")

    def run_mouse_owner_tui(self) -> None:
        """O: the hover hand and the terminal's keys over the wire. Every pointer
        move is a message to the host and the program's repaint a frame back, so
        the hand is the round trip end to end."""
        from flows_cursor import TUI
        app = self.app
        self.host.ssh("cat > \"$HOME/mqa-tui.py\" <<'MQA_TUI_EOF'\n" + TUI + "\nMQA_TUI_EOF")
        self.new_terminal("python3 \"$HOME/mqa-tui.py\"")
        app.send("focus", "panel")
        app.send("panel-maximize")

        def screen() -> list[str]:
            return app.query("terminal-output").get("text", "").split("\n")

        ready, dt = wait_for(lambda: any("TUI READY" in line for line in screen()) or None, 20, 0.25)
        self.record("O.tui-starts", ready is not None, f"{dt:.2f}s")
        if ready is None:
            app.send("panel-maximize")
            return
        rows = screen()
        button_row = next(i for i, line in enumerate(rows) if "[ Click me ]" in line)
        button_col = rows[button_row].index("[ Click me ]")
        text_row = next(i for i, line in enumerate(rows) if "SELECT THIS TEXT" in line)
        app.move(*app.terminal_point(text_row, 6))
        arrow, _ = wait_for(lambda: app.ui().get("cursor") == "default" or None, 5, 0.1)
        self.record("O.arrow", arrow is not None, f"cursor {app.ui().get('cursor')}")
        app.move(*app.terminal_point(button_row, button_col + 3))
        hand, dt = wait_for(lambda: app.ui().get("cursor") == "pointer" or None, 5, 0.05)
        self.record("O.hand-on-lit-control", hand is not None, f"{dt:.2f}s, cursor {app.ui().get('cursor')}")
        app.click(*app.terminal_point(button_row, button_col + 3))
        clicked, dt = wait_for(lambda: any("clicked" in line for line in screen()) or None, 5, 0.1)
        self.record("O.click-reaches-program", clicked is not None, f"{dt:.2f}s")
        keys_ok = True
        for chord, sent in (("ctrl+j", "0a"), ("F5", "1b5b31357e"), ("Escape", "1b")):
            app.key(chord)
            got, _ = wait_for(lambda: any(f"key:{sent}" in line for line in screen()) or None, 5, 0.1)
            keys_ok = keys_ok and got is not None
        self.record("O.keys-reach-program", keys_ok, " ".join(screen()[7:8]))
        app.key("q")
        wait_for(lambda: not any("TUI READY" in line for line in screen()) or None, 10, 0.25)
        app.send("panel-maximize")
        app.screenshot("O-tui"); app.check("O")

    def run_terminal_restore(self) -> None:
        app, tok = self.app, self.token
        loop = f"QA-T1-{tok}"
        self.close_all_terminals()
        # A clean slate on the host: terminals an earlier run left with nobody
        # attached (its app was killed, the crash path) are not this group's.
        leftover = [str(r["handle"]) for r in self.host_terminals() if r.get("clients") == 0]
        if leftover:
            app.send("remote-close-terminals", self.host.name, *leftover)
            wait_for(lambda: not [r for r in self.host_terminals() if r.get("clients") == 0], 10, 0.3)
            self.info("T.leftover-closed", ",".join(leftover))
        # T1: a loop, two tabs with output, the third split in two.
        self.new_terminal(f"while :; do echo {loop}-$(date +%s); sleep 1; done")
        self.new_terminal(f"echo QA-T1-LS-{tok}-$((20+22))")
        self.new_terminal(f"echo QA-T1-LH-{tok}-$((30+3))")
        app.send("term-split"); app.settle(0.5)
        app.send("type", f"echo QA-T1-SPLIT-{tok}"); app.send("key", "enter")
        before, dt = wait_for(lambda: (lambda ps: ps if len(ps) == 4 and all(p["hostHandle"] for p in ps)
                                       else None)(self.panes()), 30, 0.3)
        handles = sorted(p["hostHandle"] for p in before or [])
        listed = sorted(r["handle"] for r in self.host_terminals())
        self.record("T1.four-host-terminals", len(handles) == 4 and listed == handles,
                    f"panes={handles} host={listed} in {dt:.1f}s")
        wait_for(lambda: f"QA-T1-LS-{tok}-42" in self.term_text(1), 15, 0.3)
        quit_at = int(time.time())
        app.screenshot("T1-before-quit")
        msg, dt, ok = self.relaunch()
        self.record("T1.relaunch-ready", ok, f"{msg} {dt:.1f}s")
        after, dt = self.all_started()
        self.record("T1.same-layout",
                    after is not None and len({p["tab"] for p in after}) == 3 and len(after) == 4 and
                    sorted(p["hostHandle"] for p in after) == handles,
                    f"{dt:.1f}s panes={[(p['tab'], p['pane'], p['hostHandle'], p['pending']) for p in after or []]}")

        def loop_after_quit():
            stamps = [int(x) for x in __import__("re").findall(loop + r"-(\d+)", self.term_text(0))]
            return stamps and max(stamps) > quit_at
        ok, dt = wait_for(loop_after_quit, 20, 0.5)
        self.record("T1.loop-still-running", bool(ok), f"a stamp newer than the quit after {dt:.1f}s")
        text = self.term_text(1)
        self.record("T1.output-kept", f"QA-T1-LS-{tok}-42" in text and "reattached" in text,
                    f"tail={text[-300:]!r}")
        self.record("T1.split-kept", f"QA-T1-SPLIT-{tok}" in self.term_text(2, 0) + self.term_text(2, 1),
                    "the split's output is in one of its panes")
        row, _ = wait_for(lambda: next((n for n in self.notifs() if "Reattached to" in n["message"]), None), 15, 0.3)
        self.info("T1.row", row["message"] if row else f"{[n['message'] for n in self.notifs()]}")
        app.screenshot("T1-reattached"); app.check("T1")

        # T13: closing a running tab with X ends its process on the host.
        active = next((t for t in app.query("terminals") if t["active"]), None)
        closing = active["panes"][0]["hostHandle"] if active and len(active["panes"]) == 1 else 0
        if not closing:  # the split tab: step to a single-pane one
            app.send("term-next"); app.settle(0.3)
            active = next((t for t in app.query("terminals") if t["active"]), None)
            closing = active["panes"][0]["hostHandle"] if active else 0
        app.send("term-close")
        gone, dt = wait_for(lambda: closing not in [r["handle"] for r in self.host_terminals()], 10, 0.3)
        self.record("T13.close-ends-process", bool(gone), f"handle {closing} gone after {dt:.1f}s")

        # T2: everything closed with X, then quit: nothing is left.
        self.close_all_terminals()
        gone, dt = wait_for(lambda: not self.host_terminals() and not self.host_pgrep(loop), 10, 0.3)
        self.record("T2.nothing-left", bool(gone),
                    f"{dt:.1f}s host={self.host_terminals()} pgrep={self.host_pgrep(loop)!r}")
        msg, dt, ok = self.relaunch()
        # The relaunch opens the project's default terminal (attached); nothing of
        # the closed ones may be left running with nobody attached.
        self.record("T2.still-nothing-after-quit",
                    ok and not [r for r in self.host_terminals() if r.get("clients") == 0],
                    f"{self.host_terminals()}")

        # T3: shells ended with `exit`, tabs left open, quit: closed, not kept.
        self.close_all_terminals()
        for _ in range(2):
            self.new_terminal("exit")
        ended, _ = wait_for(lambda: (lambda ps: ps if len(ps) == 2 and not any(p["running"] for p in ps)
                                     else None)(self.panes()), 20, 0.3)
        self.record("T3.ended", ended is not None, f"{self.panes()}")
        msg, dt, ok = self.relaunch()
        started, _ = self.all_started()
        self.record("T3.nothing-kept-fresh-shells",
                    ok and not [r for r in self.host_terminals() if r.get("exited")] and started is not None and
                    len(started) == 2 and all(p["running"] for p in started),
                    f"host={self.host_terminals()} panes={started}")

        # T5: a command that finishes while microide is closed.
        self.close_all_terminals()
        self.new_terminal(f"sleep 3; echo QA-T5-DONE-{tok}; exit")
        wait_for(lambda: any(p["hostHandle"] for p in self.panes()), 10, 0.2)
        msg, dt, ok = self.relaunch(between=lambda: time.sleep(5))  # it finishes while closed
        done, dt = wait_for(lambda: f"QA-T5-DONE-{tok}" in self.term_text(0), 30, 0.3)
        panes = self.panes()
        self.record("T5.finished-output-shown", bool(done) and panes and not panes[0]["running"],
                    f"{dt:.1f}s panes={panes}")
        app.send("focus", "panel"); app.send("key", "enter")
        relaunched, dt = wait_for(lambda: (lambda ps: ps if ps and ps[0]["running"] else None)(self.panes()), 20, 0.3)
        self.record("T5.enter-relaunches", relaunched is not None, f"{dt:.1f}s")

        # T6: a crash leaves two orphans; the connect reopens them on its own, in
        # tabs of their own, as a recorded terminal is reattached.
        self.close_all_terminals()
        orphan = f"QA-T6-{tok}"
        self.new_terminal(f"while :; do echo {orphan}-A-$(date +%s); sleep 1; done")
        self.new_terminal(f"while :; do echo {orphan}-B-$(date +%s); sleep 1; done")
        wait_for(lambda: len([p for p in self.panes() if p["hostHandle"]]) == 2, 15, 0.3)
        # The session last written (T5's relaunch) names neither: a crash records nothing.
        msg, dt, ok = self.relaunch(crash=True)
        row, dt = wait_for(lambda: next((n for n in self.notifs() if "left running with no tab, reopened"
                                         in n["message"]), None), 30, 0.3)
        self.record("T6.orphans-reopened", row is not None and "2 terminals left running" in row["message"],
                    f"{dt:.1f}s {row['message'] if row else [n['message'] for n in self.notifs()]}")
        held = [r["handle"] for r in self.host_terminals() if r.get("clients") == 0]
        shows, dt = wait_for(lambda: all(any(f"{orphan}-{side}-" in self.term_text(i)
                                             for i in range(len(self.panes()))) for side in "AB"), 15, 0.3)
        self.record("T6.reopened-tabs-show-them", bool(shows) and not held,
                    f"{dt:.1f}s panes={self.panes()} unattached={held}")
        app.screenshot("T6-reopened"); app.check("T6")

        # T12: opted out of revival, a crash's orphan is offered instead (Attach /
        # Close), and Show Status lists it.
        self.close_all_terminals()
        app.send("set-setting", "terminal.restore_sessions", "false")
        # A clean quit first, so the window the crash takes down was started with
        # the setting already on disk; it leaves nothing (no terminals are open).
        self.relaunch()
        self.close_all_terminals()
        self.new_terminal(f"while :; do echo {orphan}-C-$(date +%s); sleep 1; done")
        self.new_terminal(f"while :; do echo {orphan}-D-$(date +%s); sleep 1; done")
        wait_for(lambda: len([p for p in self.panes() if p["hostHandle"]]) == 2, 15, 0.3)
        msg, dt, ok = self.relaunch(crash=True)
        row, dt = wait_for(lambda: next((n for n in self.notifs() if "running with no tab" in n["message"]), None),
                           30, 0.3)
        self.record("T12.opted-out-orphans-offered", row is not None and "2 running with no tab" in row["message"],
                    f"{dt:.1f}s {row['message'] if row else [n['message'] for n in self.notifs()]}")
        status = app.send("remote-status")
        # Show Status opens the Host view; its text answer is the control reply's.
        shown = status.get("feedback", "")
        self.record("T12.show-status-lists-them", bool(status.get("ok")) and "with no tab" in shown,
                    f"{shown[-300:]!r}")
        app.send("sidebar-show", "tree")
        orphans = sorted(r["handle"] for r in self.host_terminals() if r.get("clients") == 0)
        if len(orphans) == 2:
            tabs = len(app.query("terminals"))
            app.send("remote-attach-terminals", self.host.name, str(orphans[0]))
            attached, dt = wait_for(lambda: (lambda ts: ts if len(ts) == tabs + 1 else None)(
                app.query("terminals")), 10, 0.3)
            shows, _ = wait_for(lambda: f"{orphan}-" in self.term_text(tabs), 15, 0.3)
            self.record("T12.attach-opens-it", attached is not None and bool(shows), f"{dt:.1f}s")
            app.send("remote-close-terminals", self.host.name, str(orphans[1]))
            gone, dt = wait_for(lambda: orphans[1] not in [r["handle"] for r in self.host_terminals()], 10, 0.3)
            self.record("T12.close-ends-it", bool(gone), f"{dt:.1f}s")
        else:
            self.record("T12.attach-opens-it", False, f"host orphans={orphans}")
        app.screenshot("T12-attached"); app.check("T12")
        app.send("set-setting", "terminal.restore_sessions", "true")

        # T7: opted out of revival, quit ends the shell.
        self.close_all_terminals()
        app.send("set-setting", "terminal.restore_sessions", "false")
        marker = f"QA-T7-{tok}"
        self.new_terminal(f"while :; do echo {marker}; sleep 1; done")
        wait_for(lambda: self.host_pgrep(marker), 10, 0.3)
        msg, dt, ok = self.relaunch()
        gone, dt = wait_for(lambda: not self.host_pgrep(marker), 10, 0.3)
        self.record("T7.opted-out-quit-ends-it", bool(gone), f"pgrep={self.host_pgrep(marker)!r}")
        app.send("set-setting", "terminal.restore_sessions", "true")

        # T8: close the project (not the app): the shell stays; reopening reattaches.
        self.close_all_terminals()
        kept = f"QA-T8-{tok}"
        self.new_terminal(f"while :; do echo {kept}-$(date +%s); sleep 1; done")
        wait_for(lambda: any(p["hostHandle"] for p in self.panes()), 10, 0.3)
        handle = next((p["hostHandle"] for p in self.panes() if p["hostHandle"]), 0)
        app.send("project-close"); app.settle(1.0)
        row, dt = wait_for(lambda: next((r for r in self.host_terminals() if r["handle"] == handle
                                         and r["clients"] == 0), None), 10, 0.3)
        self.record("T8.close-project-keeps-it", row is not None, f"{dt:.1f}s host={self.host_terminals()}")
        app.send("remote-open", f"{self.host.name}:{self.host.root}")
        self.wait_ready(120)
        back, dt = wait_for(lambda: (lambda ps: ps if any(p["hostHandle"] == handle and p["running"] for p in ps)
                                     else None)(self.panes()), 30, 0.3)
        self.record("T8.reopen-reattaches", back is not None, f"{dt:.1f}s panes={self.panes()}")

        # T10: deep output survives a quit, nothing duplicated across the prefetch.
        self.close_all_terminals()
        # Room for all of it on the host: 2000 lines by default would trim line 1.
        app.send("set-setting", "terminal.scrollback_lines", "5000")
        self.new_terminal(f"seq 1 3000 | sed 's/^/QA-T10-{tok}-/'")
        wait_for(lambda: f"QA-T10-{tok}-3000" in self.term_text(0), 20, 0.3)
        msg, dt, ok = self.relaunch()
        self.all_started()
        tail, dt = wait_for(lambda: f"QA-T10-{tok}-3000" in self.term_text(0), 30, 0.3)
        import re as _re
        numbers = [int(n) for n in _re.findall(rf"QA-T10-{tok}-(\d+)", self.term_text(0))]
        self.record("T10.tail-and-no-duplicates", bool(tail) and len(numbers) == len(set(numbers)),
                    f"{len(numbers)} rows held, last {numbers[-1] if numbers else None}")
        # T10b: the reattach brought the tail; scrolling up pages the rest in from
        # the host (term/scrollback) until line 1, still nothing duplicated.
        term = app.query("ui").get("terminal")
        first_line = None
        if term:
            x, y, w, h = term["rect"]
            def paged_to_one():
                app.wheel(x + w / 2, y + h / 2, -40)
                rows = [int(n) for n in _re.findall(rf"QA-T10-{tok}-(\d+)", self.term_text(0))]
                return rows if rows and min(rows) == 1 else None
            rows, dt = wait_for(paged_to_one, 60, 0.2)
            first_line = min(rows) if rows else None
            self.record("T10.pages-back-to-line-1", rows is not None and len(rows) == len(set(rows)) == 3000,
                        f"{dt:.1f}s, {len(rows or [])} rows, first {first_line}")
        else:
            self.record("T10.pages-back-to-line-1", False, "no terminal geometry in the ui query")
        app.send("set-setting", "terminal.scrollback_lines", "2000")

        # T11: a terminal another client is attached to is never offered as one
        # with no tab -- a second app instance holds one; this one crashes with an
        # orphan of its own and, on relaunch, is offered exactly that one.
        if self.second_app is not None:
            self.close_all_terminals()
            with q.App.launch(**self.second_app) as other_app:
                other = Suite(other_app, self.host, set())
                other_app.send("remote-open", f"{self.host.name}:{self.host.root}")
                msg, dt, ok = other.wait_ready(180)
                other.close_all_terminals()
                other.new_terminal(f"echo QA-T11-THEIRS-{tok}")
                theirs, _ = wait_for(lambda: next((p["hostHandle"] for p in other.panes() if p["hostHandle"]), 0),
                                     30, 0.3)
                self.new_terminal(f"while :; do echo QA-T11-MINE-{tok}; sleep 1; done")
                mine, _ = wait_for(lambda: next((p["hostHandle"] for p in self.panes() if p["hostHandle"]), 0),
                                   30, 0.3)
                msg, dt, ok = self.relaunch(crash=True)
                row, dt = wait_for(lambda: next((n for n in self.notifs()
                                                 if "left running with no tab, reopened" in n["message"]),
                                                None), 30, 0.3)
                listed = {r["handle"]: r.get("clients") for r in self.host_terminals()}
                handles = [p["hostHandle"] for p in self.panes()]
                self.record("T11.another-clients-terminal-not-taken",
                            bool(theirs) and bool(mine) and row is not None and
                            "1 terminal left running" in row["message"] and listed.get(theirs) == 1 and
                            mine in handles and theirs not in handles,
                            f"theirs={theirs} mine={mine} host={listed} panes={handles} "
                            f"row={row['message'] if row else [n['message'] for n in self.notifs()]}")
                self.close_all_terminals()
                other.close_all_terminals()
                wait_for(lambda: theirs not in [r["handle"] for r in self.host_terminals()], 10, 0.3)
                other_app.check("T11")
            app.check("T11")

        # T14: two machines, one host. B's last session records a terminal; A
        # closes it and works in two of its own; B, relaunched, reopens none of
        # its stale record -- no fresh shell -- and ends with exactly A's two.
        if self.second_app is not None:
            self.run_terminals_closed_elsewhere()

        # T4 / T9: the host server restarted between quit and relaunch. Its own
        # precondition: a host terminal the quit records (T4 used to lean on
        # whatever tab T11 happened to leave open).
        if not any(p["hostHandle"] for p in self.panes()):
            self.new_terminal()
            wait_for(lambda: any(p["hostHandle"] for p in self.panes()), 15, 0.3)
        self.app.restart(self.mirror, between=lambda: self.host.ssh(
            '"$HOME/.local/share/microide/server/microide-server" stop'))
        app.send("term")
        pending = [p for p in self.panes() if p["pending"]]
        self.info("T9.plus-while-connecting", f"pending panes at once: {len(pending)} of {len(self.panes())}")
        msg, dt, ok = self.wait_ready(180)
        self.info("T9.ready-after-restart", f"{dt:.1f}s {msg}")
        row, dt = wait_for(lambda: next((n for n in self.notifs() if "started fresh" in n["message"]), None), 30, 0.3)
        self.record("T4.server-restart-starts-fresh-and-says-so",
                    row is not None and "host server restarted" in row["message"],
                    f"{dt:.1f}s {row['message'] if row else [n['message'] for n in self.notifs()]}")
        started, _ = self.all_started()
        self.record("T9.pending-tabs-start", started is not None and all(p["running"] for p in started),
                    f"{started}")
        self.close_all_terminals()
        app.check("T")

    def run_terminals_closed_elsewhere(self) -> None:
        app, tok, host = self.app, self.token, self.host
        self.close_all_terminals()
        target = f"{host.name}:{host.root}"
        with q.App.launch(**self.second_app) as b_app:
            b = Suite(b_app, host, set())
            b_app.send("remote-open", target)
            msg, dt, ok = b.wait_ready(180)
            b.mirror = next((Path(p["root"]) for p in b_app.query("projects") if p.get("host") == host.name), None)
            b.close_all_terminals()
            b.new_terminal(f"echo QA-T14-B-{tok}")
            stale, _ = wait_for(lambda: next((p["hostHandle"] for p in b.panes() if p["hostHandle"]), 0), 30, 0.3)
            mine: list[int] = []

            def a_closes_it_and_works_in_two() -> None:
                app.send("remote-attach-terminals", host.name, str(stale)); app.settle(0.5)
                self.new_terminal(f"echo QA-T14-A1-{tok}")
                handles = lambda: sorted(p["hostHandle"] for p in self.panes() if p["hostHandle"])
                wait_for(lambda: len(handles()) == 2 or None, 30, 0.3)
                app.send("term-prev"); app.send("term-close")
                wait_for(lambda: stale not in [r["handle"] for r in self.host_terminals()] or None, 10, 0.3)
                self.new_terminal(f"echo QA-T14-A2-{tok}")
                wait_for(lambda: len(handles()) == 2 and stale not in handles() or None, 30, 0.3)
                mine.extend(handles())
                app.send("project-close"); app.settle(1.0)
                wait_for(lambda: all(r["clients"] == 0 for r in self.host_terminals()) or None, 10, 0.3)

            b_app.restart(b.mirror, between=a_closes_it_and_works_in_two)
            msg, dt, ok = b.wait_ready(180)
            row, dt = wait_for(lambda: next((n for n in b.notifs()
                                             if "not reopened (closed since this machine's last session)" in n["message"]),
                                            None), 30, 0.3)
            settled, _ = wait_for(lambda: (lambda ps: ps if ps and not any(p["pending"] for p in ps) and
                                           sorted(p["hostHandle"] for p in ps) == mine else None)(b.panes()),
                                  20, 0.3)
            listed = sorted(r["handle"] for r in self.host_terminals())
            self.record("T14.closed-elsewhere-not-reopened",
                        bool(stale) and len(mine) == 2 and settled is not None and listed == mine and
                        row is not None and "1 terminal not reopened" in row["message"],
                        f"stale={stale} a={mine} b={[p['hostHandle'] for p in b.panes()]} host={listed} "
                        f"row={row['message'] if row else [n['message'] for n in b.notifs()]}")
            panel = b_app.ui().get("panel", {})
            self.record("T14.panel-shows-the-terminals",
                        panel.get("visible") is True and panel.get("content") == "terminal" and
                        len(b_app.query("terminals")) == 2,
                        f"panel={panel} tabs={len(b_app.query('terminals'))}")
            b_app.screenshot("T14-b-reopened")
            b.close_all_terminals()
            wait_for(lambda: not self.host_terminals() or None, 10, 0.3)
            b_app.check("T14")
        app.send("remote-open", target)
        self.wait_ready(120)
        self.all_started(20)
        self.close_all_terminals()
        app.check("T14")

    # ---- group V: the Host view (remote-host-activity) -------------------
    def host_status(self) -> dict:
        out = self.host.ssh('"$HOME/.local/share/microide/server/microide-server" status --json')
        try:
            return json.loads(out)
        except ValueError:
            return {}

    def host_rows(self) -> list[dict]:
        return self.app.elements("row", prefix="row:host/")

    def run_host_view(self) -> None:
        app, tok = self.app, self.token
        marker = f"QA-V-{tok}"
        # Through the menu, as a user gets there: Remote > Show Status.
        app.click_named("menu:Remote"); app.settle(0.3)
        app.key("Down"); app.settle(0.1); app.key("Return"); app.settle(0.5)
        view = app.ui()["sidebar"]
        self.record("V.menu-opens-view", view.get("view") == "host" and view.get("visible"), f"sidebar={view}")

        def meters():
            labels = {r["name"].removeprefix("row:host/").strip(): r.get("label", "") for r in self.host_rows()}
            return labels if ("%" in labels.get("CPU", "") and " GB" in labels.get("Memory", "")
                              and " / " in labels.get("Disk", "")) else None
        labels, dt = wait_for(meters, 10, 0.5)
        self.record("V.host-meters", labels is not None,
                    f"{dt:.1f}s rows={[r.get('label') for r in self.host_rows()]}")
        self.close_all_terminals()
        self.new_terminal(f"echo {marker}-ready")
        panes, dt = wait_for(lambda: (lambda ps: ps if ps and ps[0]["hostHandle"] else None)(self.panes()), 30, 0.3)
        handle = panes[0]["hostHandle"] if panes else None
        app.send("remote-status")  # the view again: the new terminal took the keyboard
        name = f"row:host/#{handle}"
        row, dt = wait_for(lambda: next((r for r in self.host_rows() if r["name"].startswith(name)), None), 10, 0.3)
        listed = next((t for t in self.host_status().get("terminals", []) if t.get("handle") == handle), {})
        self.record("V.terminal-listed", row is not None and int(listed.get("pid", 0)) > 0,
                    f"{dt:.1f}s row={row} host={listed}")
        app.send("focus", "panel"); app.settle(0.2)
        app.send("type", f"yes {marker} > /dev/null"); app.send("key", "enter")
        app.send("remote-status")

        def busy():
            r = next((r for r in self.host_rows() if r["name"].startswith(name)), None)
            label = (r or {}).get("label", "")
            words = [w for w in label.replace("\u00b7", " ").split() if w.endswith("%")]
            try:
                return r if words and float(words[0][:-1]) > 10 else None
            except ValueError:
                return None
        row, dt = wait_for(busy, 15, 0.5)
        self.record("V.cpu-rises", row is not None, f"{dt:.1f}s row={row}")
        app.screenshot("V-busy")
        # Delete on it: walk the selection to the row, Delete, confirm.
        app.send("focus", "sidebar"); app.settle(0.2)
        for _ in range(20):
            if any(r.get("selected") and r["name"].startswith(name) for r in self.host_rows()):
                break
            app.key("Down"); app.settle(0.1)
        app.key("Delete"); app.settle(0.3)
        prompt = app.ui().get("prompt") or {}
        app.check("V.confirm")
        app.key("Return"); app.settle(0.5)
        gone, dt = wait_for(lambda: not self.host_pgrep(marker), 15, 0.5)
        row_gone, _ = wait_for(lambda: not any(r["name"].startswith(name) for r in self.host_rows()), 10, 0.3)
        self.record("V.delete-ends-it", bool(gone) and bool(row_gone),
                    f"{dt:.1f}s prompt={prompt} pgrep={self.host_pgrep(marker)!r}")
        # Hidden: no subscriber on the host, for longer than the push interval.
        app.send("sidebar-show", "tree"); app.settle(0.3)
        quiet, dt = wait_for(lambda: self.host_status().get("server", {}).get("activity_subscribers") == 0, 10, 0.5)
        time.sleep(5)
        still = self.host_status().get("server", {}).get("activity_subscribers")
        self.record("V.hidden-unsubscribes", bool(quiet) and still == 0, f"{dt:.1f}s then {still}")
        # The strip hides with one project open: an earlier group may have closed the other.
        app.send("set-setting", "chrome.project_tabs.hide_when_single", "false")
        name = self.host.root.rsplit("/", 1)[-1]
        tab, _ = wait_for(lambda: next((e for e in app.elements("project-tab") if e.get("label") == name), None), 5, 0.2)
        if tab is not None:
            app.move(*app.center(tab))
        tooltip, _ = wait_for(lambda: app.ui().get("tooltip"), 5, 0.2)
        self.record("V.tab-tooltip-says-connected",
                    (tooltip or "").startswith(f"{self.host.name}:{self.host.root}\nconnected"),
                    f"tab={tab} tooltip={tooltip!r}")
        app.screenshot("V-tab-tooltip")
        app.send("set-setting", "chrome.project_tabs.hide_when_single", "true")
        self.close_all_terminals()
        app.check("V")

    # ---- group TS: the table `microide-server status` prints --------------
    def status_table(self) -> str:
        return self.host.ssh('"$HOME/.local/share/microide/server/microide-server" status')

    def run_status_table(self) -> None:
        app, root = self.app, self.host.root
        self.close_all_terminals()
        for line in (f"cd {root}", f"cd {root}/src 2>/dev/null || cd {root}", "sleep 1000"):
            self.new_terminal(line)
        self.all_started()
        rows, dt = wait_for(lambda: (lambda ts: ts if len(ts) == 3 and all(int(t.get("pid", 0)) > 0 for t in ts)
                                     else None)(self.host_terminals()), 30, 0.3)
        self.record("TS.three-terminals", rows is not None, f"{dt:.1f}s {self.host_terminals()}")
        if rows is None:
            return
        table = self.status_table().splitlines()
        header = next((line for line in table if line.startswith(root)), "")
        self.record("TS.first-line-is-the-server", bool(table) and table[0].startswith("microide-server ")
                    and f"pid {self.host_status().get('pid')} " in table[0] + " ", f"{table[:1]}")
        self.record("TS.project-is-open", bool(header) and "not open" not in header, f"{table}")
        listed = [[line for line in table if line.startswith(f"    terminal #{t['handle']} ")
                   or line.startswith(f"    terminal #{t['handle']}\t")] for t in rows]
        self.record("TS.each-terminal-once-with-its-pid",
                    all(len(lines) == 1 and re.search(rf"\bpid {t['pid']}\b", lines[0]) and "1 client" in lines[0]
                        for t, lines in zip(rows, listed)), f"{rows} {table}")
        app.send("project-close"); app.settle(0.5)
        kept, dt = wait_for(lambda: (lambda text: text if text.count("0 clients") == 3 else None)(self.status_table()),
                            15, 0.5)
        self.record("TS.a-closed-project's-terminals-have-no-client", kept is not None,
                    f"{dt:.1f}s {self.status_table()}")
        app.send("remote-open", f"{self.host.name}:{root}")
        self.wait_ready(120)
        self.all_started()
        self.close_all_terminals()
        ended, dt = wait_for(lambda: "terminal #" not in self.status_table() or None, 15, 0.5)
        self.record("TS.closed-terminals-are-gone", bool(ended), f"{dt:.1f}s {self.status_table()}")
        app.check("TS")

    # ---- group TG: a terminal that prints faster than the link carries ----
    def run_output_outruns_link(self) -> None:
        app, mark, last = self.app, f"QA-TG-{self.token}", 18000
        self.close_all_terminals()
        app.send("set-setting", "terminal.scrollback_lines", str(last + 2000))
        filler = "x" * 100
        self.new_terminal(f"echo {mark}-ready")
        self.record("TG.terminal-open", bool(wait_for(lambda: f"\n{mark}-ready" in self.term_text(0), 20, 0.2)[0]))
        app.type(f"seq 1 {last} | sed 's/^/{mark}-/; s/$/ {filler}/'\n")
        done, dt = wait_for(lambda: f"{mark}-{last} " in self.term_text(0), 60, 0.3)
        self.record("TG.the-end-arrives", bool(done), f"{dt:.1f}s")

        def transcript() -> list[str]:
            return app.query("terminal-output", {"tab": 0, "pane": 0, "lines": 20000}).get("text", "").split("\n")

        def numbers(lines: list[str]) -> list[int]:
            return [int(m[1]) for line in lines if (m := re.match(rf"{mark}-(\d+)( |$)", line))]
        held = numbers(transcript())
        self.info("TG.held-before-scrolling", f"{len(held)} of {last} lines")
        self.record("TG.in-order", held == sorted(set(held)), f"{len(held)} rows, {len(set(held))} different")
        app.send("focus", "panel")
        app.send("panel-maximize")

        def filled() -> list[int] | None:
            """Brings the nearest gap into view -- the first row once no gap is
            left -- by the scrollbar's thumb and then the wheel."""
            lines = transcript()
            gaps = [row for row, line in enumerate(lines) if "not received yet" in line]
            if not gaps and len(numbers(lines)) >= last:
                return numbers(lines)
            term, bar = app.ui().get("terminal") or {}, app.element("scrollbar:terminal/0")
            if not term or bar is None:
                return None
            x, y, w, h = term["rect"]
            away = (gaps[-1] if gaps else 0) - term["firstRow"]
            if abs(away) > 100:
                tx, ty, tw, th = bar["thumb"]
                app.drag(tx + tw / 2, ty + th / 2, tx + tw / 2,
                         ty + th / 2 + away * (bar["rect"][3] - th) / max(1, len(lines)))
            elif not 0 <= away < 5:
                app.wheel(x + w / 2, y + h / 2, int(away / 3) or (1 if away > 0 else -1))
            return None
        rows, dt = wait_for(filled, 60, 0.05)
        self.record("TG.scrolling-up-fetches-the-rest", rows == list(range(1, last + 1)),
                    f"{dt:.1f}s {len(rows or numbers(transcript()))} rows; not numbered: "
                    f"{[(row, line[:90]) for row, line in enumerate(transcript()) if not numbers([line])][:8]}")
        app.screenshot("TG-top")
        app.send("panel-maximize")
        app.send("set-setting", "terminal.scrollback_lines", "2000")
        self.close_all_terminals()
        app.check("TG")

    # ---- group TF: folders in a remote project's sidebar ------------------
    def run_folder_operations(self) -> None:
        app, host, base = self.app, self.host, f"tf-{self.token}"
        files = {"a.txt": "alpha", "deep/b.txt": "beta", "deep/er/c.txt": "gamma"}
        made = " && ".join(f"mkdir -p $(dirname {rel}) && echo {text} > {rel}" for rel, text in files.items())
        host.ssh(f"mkdir -p {host.root}/{base}/box {host.root}/{base}/dest && cd {host.root}/{base} && "
                 f"echo beside > beside.txt && echo keep > dest/keep.txt && cd box && {made}")
        self.mirror_has(f"{base}/box/deep/er/c.txt", "gamma", 30)
        self.mirror_has(f"{base}/dest/keep.txt", "keep", 30)
        app.send("open", f"{base}/dest/keep.txt"); app.settle(0.5)
        app.send("sidebar-show", "tree"); app.send("focus", "sidebar")

        def select(name: str) -> bool:
            row = app.wait_for(f"row:tree/{name}", 5.0)
            if row is None:
                return False
            app.click(*app.center(row)); app.settle(0.2)
            return True

        def landed(what: str, there: dict[str, str], gone: tuple[str, ...] = ()) -> None:
            def equal() -> bool | None:
                on_host = host.tree_hashes()
                names = {rel for rel in on_host if rel.startswith(f"{base}/")}
                wanted = {f"{base}/{rel}" for rel in there}
                if names != wanted or any(rel.startswith(f"{base}/{old}/") for rel in names for old in gone):
                    return None
                return not self.trees_equal()[2] or None
            ok, dt = wait_for(equal, 30, 0.5)
            text = all(host.file(f"{base}/{rel}").strip() == body for rel, body in there.items()) if ok else False
            left = [old for old in gone if host.ssh(f"test -e {host.root}/{base}/{old} && echo there").strip()]
            self.record(f"TF.{what}", bool(ok) and text and not left,
                        f"{dt:.1f}s left={left} differ={sorted(self.trees_equal()[2])[:8]} remote={self.remote()}")

        def under(folder: str) -> dict[str, str]:
            return {f"{folder}/{rel}": text for rel, text in files.items()}
        keep, beside = {"dest/keep.txt": "keep"}, {"beside.txt": "beside"}
        select("box"); app.key("ctrl+c"); select("beside.txt"); app.key("ctrl+v")
        landed("copy-beside-itself", {**keep, **beside, **under("box"), **under("box copy")})
        select("box copy"); app.key("ctrl+x"); select("dest"); app.key("ctrl+v")
        landed("move-into-a-folder", {**keep, **beside, **under("box"), **under("dest/box copy")}, ("box copy",))
        select("box"); app.key("F2"); app.settle(0.4)
        app.key("ctrl+a"); app.type("crate\n")
        landed("rename", {**keep, **beside, **under("crate"), **under("dest/box copy")}, ("box",))
        select("dest"); app.key("Delete"); app.settle(0.4); app.key("Return")
        landed("delete", {**beside, **under("crate")}, ("dest",))
        self.record("TF.nothing-waits", self.remote().get("conflicts") == 0 and self.remote().get("unsentPushes") == 0,
                    f"{self.remote()}")
        app.check("TF")

    # ---- group TH: a formatter and a language server on the host ----------
    def load_plugin(self, source: Path, label: str) -> None:
        """Installs a plugin into the app's own (isolated) config and reloads."""
        app = self.app
        plugins = Path(app.env["XDG_CONFIG_HOME"]) / "microide" / "plugins"
        plugins.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source, plugins / source.name, dirs_exist_ok=True)
        app.settle(0.5)
        before = max((n.get("seq", 0) for n in self.recent_notifs()), default=0)
        reply = app.send("plugins-reload")
        # The reload runs on the plugin worker; its summary arrives as a toast. From
        # `recent`, by posting number, like F's reconnecting row: a toast gone before
        # the next poll answers is only ever seen there (the qa-remote slow-link run
        # at 01b6c3be7 missed it once in 10 s).
        toast, dt = wait_for(lambda: next((n["message"] for n in self.recent_notifs()
                                           if n.get("seq", 0) > before and re.search(r"Loaded \d+ plugin", n["message"])),
                                          None), 10, 0.25)
        self.record(label, toast is not None, f"{reply} toast={toast!r} after {dt:.1f}s")
        app.settle(1.0)

    def run_tools_on_host(self) -> None:
        app, host, tok = self.app, self.host, self.token
        self.load_plugin(REPO / "tools" / "qa" / "plugins" / "qa-save", "TH.save-plugin-loaded")
        self.load_plugin(REPO / "plugins" / "cpp-lsp", "TH.cpp-lsp-plugin-loaded")
        app.send("set-setting", "editor.format_on_save", "true")
        rel = f"qa/th-{tok}.qasave"
        host.ssh(f"mkdir -p {host.root}/qa && echo 'keep qa-todo' > {host.root}/{rel}")
        self.mirror_has(rel, "keep", 30)
        app.send("open", rel); app.settle(0.5)
        self.type_line("typed"); app.send("save")
        ok, dt = wait_for(lambda: host.file(rel) == "TYPED\nKEEP QA-DONE\n" or None, 30, 0.3)
        self.record("TH.formatted-on-save", bool(ok) and app.text() == "TYPED\nKEEP QA-DONE\n",
                    f"{dt:.1f}s host={host.file(rel)!r} buffer={app.text()!r}")

        source = f"qa/th-{tok}.c"
        host.ssh(f"printf 'static int helper(int x) {{\n  return x + 1;\n}}\n\nint main(void) {{\n"
                 f"  return helper(41);\n}}\n' > {host.root}/{source}")
        self.mirror_has(source, "helper(41)", 30)

        def goes_to_definition(name: str) -> None:
            app.send("open", source)
            app.send("goto", "6:12")
            app.send("goto-definition")
            tab, dt = wait_for(lambda: (lambda t: t if t and t["cursorLine"] == 1 else None)(self.active_tab()), 30, 0.3)
            self.record(name, tab is not None, f"{dt:.1f}s tab={tab or self.active_tab()}")
        goes_to_definition("TH.definition-on-the-host")
        self.inject("link")
        wait_for(lambda: self.remote().get("state") != "ready" or None, 10, 0.05)
        msg, _, ready = self.wait_ready(60)
        self.record("TH.link-came-back", ready, msg)
        goes_to_definition("TH.definition-after-the-link-was-cut")
        self.type_line("int added;")
        app.send("save")
        ok, dt = wait_for(lambda: "int added;" in host.file(source) or None, 30, 0.3)
        self.record("TH.edit-after-the-link-was-cut-lands", bool(ok), f"{dt:.1f}s")
        app.check("TH")

    # ---- group S: what follows the user between machines and over time ----
    def left_session(self) -> tuple[str, str]:
        """(path, text) of the open-files record this workspace's server holds
        (`state/put`, key `session`); ("", "") while it holds none."""
        out = self.host.ssh('f=$(find "$HOME/.local/state/microide/server/workspace-state" -name session '
                            '2>/dev/null | head -1); [ -n "$f" ] && echo "$f" && cat "$f"')
        path, _, text = out.partition("\n")
        return path.strip(), text

    def run_handoff(self) -> None:
        app, host, tok = self.app, self.host, self.token
        app.send("remote-status")
        row, dt = wait_for(lambda: next((r for r in self.host_rows()
                                         if r["name"].startswith("row:host/Disk") and " / " in r.get("label", "")),
                                        None), 10, 0.3)
        self.record("S.disk-on-the-host", row is not None,
                    f"{dt:.1f}s rows={[r.get('label') for r in self.host_rows()]}")
        app.send("sidebar-show", "tree"); app.settle(0.3)

        # File History: the version a host edit replaced.
        app.send("open", EDIT_FILE); app.settle(0.5)
        before = host.file(EDIT_FILE)
        host.ssh(f"cd {host.root} && sed -i '1i HOST-HISTORY-{tok}' {EDIT_FILE}")
        self.mirror_has(EDIT_FILE, f"HOST-HISTORY-{tok}")
        app.settle(0.5)
        reply = app.send("remote-file-history")
        rows, dt = wait_for(lambda: app.elements("overlay-row") or None, 10, 0.2)
        self.record("S.history-lists-the-replaced-version", bool(reply.get("ok")) and bool(rows),
                    f"{reply} after {dt:.1f}s rows={[r.get('label') for r in rows or []]}")
        app.screenshot("S-history")
        app.key("Return")
        compare, dt = wait_for(lambda: next((t for t in app.query("tabs") if t.get("kind") == "compare"), None), 10, 0.3)
        self.record("S.history-opens-the-version-against-the-file", compare is not None,
                    f"{dt:.1f}s tabs={[(t.get('kind'), t.get('title')) for t in app.query('tabs')]}")
        copy = next(iter(sorted((self.mirror.parent / "meta" / "host-copies" / ".history").rglob(EDIT_FILE))), None) \
            if self.mirror is not None and (self.mirror.parent / "meta").is_dir() else None
        if copy is not None:
            self.record("S.history-version-is-the-old-content", copy.read_text(errors="replace") == before,
                        f"{copy}")
        if compare is not None:
            app.key("ctrl+w"); app.settle(0.3)

        # Open files: left on the host when the window is left ...
        app.send("open", EDIT_FILE); app.send("goto", "3"); app.settle(0.3)
        app.focus_out()

        # The record the focus-out leaves, not an earlier one: the file was
        # already open, so a record naming it -- at another caret, with another
        # tab in front -- is on the host before this one lands (a slow link took
        # that one, and Open Them then put the other tab in front).
        def left_now(held):
            try:
                files = json.loads(held[1]).get("files", [])
            except ValueError:
                return None
            return held if any(f.get("path") == EDIT_FILE and f.get("active") and f.get("line") == 2
                               for f in files) else None

        left, dt = wait_for(lambda: left_now(self.left_session()), 20, 0.5)
        self.record("S.open-files-left-on-the-host", bool(left), f"{dt:.1f}s {left}")
        if not left:
            app.check("S")
            return
        path, text = left
        # ... and another machine's are offered on the next connect. One machine
        # here: the record itself under another name, its caret two lines further
        # down (the very files this machine left, at the very carets, would be an
        # echo of its own until its session is saved without them), with this
        # one's tab closed.
        app.send("open", EDIT_FILE); app.settle(0.3); app.key("ctrl+w")
        closed, _ = wait_for(lambda: not any(t.get("title") == EDIT_FILE for t in app.query("tabs")), 10, 0.2)
        self.record("S.the-file-is-closed-here", bool(closed), f"tabs={[t.get('title') for t in app.query('tabs')]}")
        other = json.loads(text)
        other["client"] = "qa-other-machine"
        other["files"][0]["line"] += 2
        subprocess.run(host.ssh_command(f"cat > '{path}'"), check=True, input=json.dumps(other),
                       text=True)
        app.send("remote-disconnect")
        app.send("remote-reconnect")
        msg, dt, ready = self.wait_ready(120)
        offer, dt2 = wait_for(lambda: next((n for n in self.notifs() if n["key"].startswith("remote.session.")), None),
                              20, 0.3)
        self.record("S.another-machines-files-are-offered",
                    ready and offer is not None and "qa-other-machine" in offer.get("message", ""),
                    f"{msg} after {dt:.1f}s; offer after {dt2:.1f}s: {offer}; recent={[(n['key'], n.get('message')) for n in self.recent_notifs()]}")
        app.screenshot("S-offer")
        reply = app.send("remote-open-session")
        tab, dt = wait_for(lambda: (lambda t: t if t and t["path"].endswith(EDIT_FILE) else None)(self.active_tab()),
                           15, 0.3)
        self.record("S.open-it-opens-the-file-at-its-line", tab is not None and tab.get("cursorLine") == 5,
                    f"{reply} after {dt:.1f}s tab={tab}")
        app.check("S")

    def git_row_in_section(self, section: str, name: str) -> dict | None:
        """The row `name` under the `section` header of Changes, wheeling the list
        up until it shows or the list stops moving at its top: the same name can be
        a row of another section (a file changed on the host is also an unstaged
        change), and a refresh keeps the list's place, so it can start thousands
        of rows down (Q leaves it at the host sections, past every local change)."""
        header = re.compile(r"^(Staged|Unstaged|Untracked|Outgoing|Conflicts|Host Conflicts|Changed on Host) \d+")
        shown_before = None
        for _ in range(400):
            rows = self.app.elements("row", prefix="row:git/")
            current = None
            for row in rows:
                match = header.match(row.get("label", ""))
                if match:
                    current = match.group(1)
                elif current == section and row["name"] == f"row:git/{name}":
                    return row
            shown = [row["name"] for row in rows]
            if not rows or shown == shown_before:
                return None
            shown_before = shown
            self.app.wheel(*self.app.center(rows[0]), -30); self.app.settle(0.1)
        return None

    def conflict_rows(self) -> list[dict]:
        rows = self.app.elements("row", prefix="row:git/")
        start = next((i for i, r in enumerate(rows) if r["name"].startswith("row:git/Host Conflicts")), None)
        if start is None:
            return []
        section = []
        for r in rows[start + 1:]:
            if r["name"].startswith("row:git/Changed on Host"):
                break
            section.append(r)
        return section

    def run_blocked_save(self) -> None:
        """U: a save the host refuses for the path itself is blocked, not unsent: a
        folder made read-only there. Its row names the file and the reason with
        Retry and Replace on Host; status counts it apart from unsent; once the
        host allows it, Retry lands the save and the row goes (soak 464a40fee2bd)."""
        app, host, tok = self.app, self.host, self.token
        rel = f"qa-ro-{tok}/note.txt"
        host.ssh(f"mkdir -p {host.root}/qa-ro-{tok} && echo base > {host.root}/{rel}")
        ok, dt = self.mirror_has(rel, "base", 30)
        self.record("U.file-pulled", bool(ok), f"{dt:.1f}s")
        host.ssh(f"chmod 555 {host.root}/qa-ro-{tok}")
        app.send("open", rel); app.settle(0.3)
        self.type_line(f"QA-BLOCKED-{tok}"); app.send("save")
        rows, dt = wait_for(lambda: [n for n in self.notifs() if n["key"].startswith("remote.blocked-save.")] or None,
                            30, 0.3)
        labels = [a["label"] for a in (rows[0].get("actions", []) if rows else [])]
        self.record("U.row-with-retry-and-replace",
                    bool(rows) and labels == ["Retry", "Replace on Host"] and "Permission denied" in rows[0]["message"],
                    f"{dt:.1f}s rows={rows}")
        state = self.remote()
        self.record("U.blocked-not-unsent", state.get("blocked") == 1 and state.get("unsentPushes") == 0,
                    f"remote={state}")
        host.ssh(f"chmod 755 {host.root}/qa-ro-{tok}")
        app.send("remote-blocked", str(self.mirror / rel), "retry")
        got, dt = wait_for(lambda: f"QA-BLOCKED-{tok}" in self.host.file(rel) or None, 30, 0.3)
        gone, _ = wait_for(lambda: not [n for n in self.notifs() if n["key"].startswith("remote.blocked-save.")]
                           or None, 15, 0.3)
        self.record("U.retry-lands-and-the-row-goes", bool(got) and bool(gone) and self.remote().get("blocked") == 0,
                    f"{dt:.1f}s remote={self.remote()}")
        host.ssh(f"rm -rf {host.root}/qa-ro-{tok}")
        app.check("U")

    def run_many_conflicts(self) -> None:
        """Q: two offline saves meet two host edits on reconnect. One counted row
        with Keep All Local / Take All Remote / Manage… and no row per file; Manage…
        opens Changes with its Host Conflicts section at the top, where Enter ticks a
        file and Keep Local settles the ticked one; remote-resolve-all remote settles
        what is left."""
        app, host, tok = self.app, self.host, self.token
        second = f"qa/conflict-{tok}.txt"
        host.ssh(f"mkdir -p {host.root}/qa && echo base > {host.root}/{second}")
        ok, dt = self.mirror_has(second, "base", 30)
        self.record("Q.second-file-pulled", bool(ok), f"{dt:.1f}s")
        app.send("remote-disconnect", host.name); app.settle(1.0)
        for rel, mark in ((EDIT_FILE, f"QA-MINE-{tok}"), (second, f"QA-MINE2-{tok}")):
            app.send("open", rel); app.settle(0.3)
            self.type_line(mark); app.send("save"); app.settle(0.3)
        host.ssh(f"cd {host.root} && sed -i '1i HOST-Q-{tok}' {EDIT_FILE} && sed -i '1i HOST-Q2-{tok}' {second}")
        state = self.remote()
        self.record("Q.two-unsent-pushes", state.get("unsentPushes") == 2, f"remote={state}")
        app.send("remote-reconnect", host.name)
        got, dt = wait_for(lambda: self.remote().get("conflicts") == 2 or None, 60, 0.5)
        self.record("Q.two-conflicts-on-reconnect", bool(got), f"{dt:.1f}s remote={self.remote()}")
        counted = [n for n in self.notifs() if n["key"].startswith("remote.conflicts.")]
        per_file = [n for n in self.notifs() if n["key"].startswith("remote.conflict.")]
        labels = [a["label"] for a in (counted[0].get("actions", []) if counted else [])]
        self.record("Q.one-counted-row-no-row-per-file",
                    len(counted) == 1 and not per_file and labels == ["Keep All Local", "Take All Remote", "Manage\u2026"]
                    and counted[0]["message"].startswith("2 files changed locally and on"),
                    f"counted={[(c['message'], labels) for c in counted]} per_file={len(per_file)}")
        app.screenshot("Q-counted-row")
        # Manage…: the view. Its rows are driven as a user would, with the keyboard.
        reply = app.send("remote-conflicts")
        rows, _ = wait_for(lambda: (lambda r: r if len(r) == 6 else None)(self.conflict_rows()), 15, 0.3)
        rows = rows or self.conflict_rows()
        view = app.ui()["sidebar"]
        names = [r["name"] for r in rows]
        self.record("Q.manage-opens-the-view",
                    bool(reply.get("ok")) and view.get("view") == "git" and len(rows) == 6
                    and names[:4] == ["row:git/Select all", "row:git/Keep Local",
                                      "row:git/Take Remote", "row:git/Merge"]
                    and names[4] == f"row:git/[ ] {EDIT_FILE}" and names[5] == f"row:git/[ ] {second}",
                    f"reply={reply} sidebar={view} rows={names}")
        app.screenshot("Q-view")
        app.send("focus", "sidebar"); app.settle(0.2)
        target = f"row:git/[ ] {EDIT_FILE}"
        for _ in range(8):
            if any(r.get("selected") and r["name"] == target for r in self.conflict_rows()):
                break
            app.key("Down"); app.settle(0.1)
        app.key("Return"); app.settle(0.3)
        rows = self.conflict_rows()
        ticked = any(r["name"] == f"row:git/[x] {EDIT_FILE}" for r in rows)
        count = next((r for r in rows if r["name"].startswith("row:git/Select all")), {})
        self.record("Q.enter-ticks-a-file", ticked and "1 of 2 selected" in count.get("label", ""),
                    f"rows={[(r['name'], r.get('label')) for r in rows]}")
        for _ in range(8):
            if any(r.get("selected") and r["name"] == "row:git/Keep Local" for r in self.conflict_rows()):
                break
            app.key("Up"); app.settle(0.1)
        app.key("Return")
        ok, dt = self.host_has(f"QA-MINE-{tok}", 30)
        left, _ = wait_for(lambda: self.remote().get("conflicts") == 1 or None, 30, 0.5)
        content = host.file(EDIT_FILE)
        self.record("Q.keep-local-settles-the-ticked-file",
                    bool(ok) and bool(left) and f"HOST-Q-{tok}" not in content,
                    f"{dt:.1f}s conflicts={self.remote().get('conflicts')} head={content.splitlines()[:2]}")
        app.send("remote-conflicts")
        rows, _ = wait_for(lambda: (lambda r: r if len(r) == 5 else None)(self.conflict_rows()), 15, 0.3)
        rows = rows or self.conflict_rows()
        per_file = [n for n in self.notifs() if n["key"].startswith("remote.conflict.")]
        counted = [n for n in self.notifs() if n["key"].startswith("remote.conflicts.")]
        self.record("Q.one-left-gets-its-own-row",
                    len(rows) == 5 and len(per_file) == 1 and not counted and second in per_file[0]["message"],
                    f"rows={[r['name'] for r in rows]} per_file={[n['message'] for n in per_file]} counted={len(counted)}")
        reply = app.send("remote-resolve-all", "remote")
        taken, dt = wait_for(lambda: f"HOST-Q2-{tok}" in (self.mirror / second).read_text(errors="replace") or None, 30, 0.5)
        settled, _ = wait_for(lambda: self.remote().get("conflicts") == 0 or None, 30, 0.5)
        self.record("Q.resolve-all-host-takes-the-rest",
                    bool(reply.get("ok")) and bool(taken) and bool(settled)
                    and f"QA-MINE2-{tok}" not in (self.mirror / second).read_text(errors="replace"),
                    f"reply={reply} {dt:.1f}s rows={[r['name'] for r in self.conflict_rows()]}")
        app.send("sidebar-show", "tree"); app.settle(0.3)
        app.check("Q")

    # ---- group Z: data safety under fault injection ------------------------------
    def inject(self, fault: str) -> None:
        if fault == "client":
            self.app.crash_and_relaunch(self.mirror)
        elif fault == "server":
            pid = self.server_pid()
            if pid:
                self.host.ssh(f"kill -9 {pid}")
        else:
            # Its own master only: a part or a session beside this one names the same host.
            control_dir = self.app.env["XDG_RUNTIME_DIR"]
            out = subprocess.run(["ps", "-ww", "-eo", "pid,args"], capture_output=True, text=True).stdout
            masters = [int(line.split()[0]) for line in out.splitlines()[1:]
                       if "ssh" in line and control_dir in line and "ControlMaster" in line]
            if not masters:
                self.record("link-fault-found-a-master", False, f"no ssh master under {control_dir}")
            for pid in masters:
                with contextlib.suppress(ProcessLookupError):
                    os.kill(pid, 9)

    def link_down_marker(self) -> Path | None:
        """The file that holds the loopback link down (tools/qa/local-sshd.sh's
        `Match ... exec`), or None against a real host, which has no such switch."""
        return Path(self.host.ssh_config).parent / "link-down" if self.host.ssh_config else None

    def run_link_death(self) -> None:
        """F: the ssh link dies under an open project. A link the editor rebuilds on
        its first attempt only says "reconnecting" on the host segment and queues the
        saves made meanwhile; one that stays down shows the host banner, whose
        Reconnect brings the queued save to the host. (A lost link has posted no
        notification since the host banner replaced it on 2026-12-11; F waited for
        that row and failed on every run since.)"""
        app, tok = self.app, self.token
        # F's own preconditions: the edited file active and the editor focused.
        # Q ends in the Conflicts view with the keyboard in the sidebar and its
        # second file active, so the line below typed into the sidebar, the save
        # pushed nothing, and the check waited out its 90 s (TD-2026-10-29-424).
        app.send("open", EDIT_FILE); app.send("focus", "editor"); app.settle(0.3)
        banner = lambda: next((e for e in app.elements("button", prefix="button:banner/Reconnect")), None)
        self.inject("link")
        self.type_line(f"QA-AFTER-DROP-{tok}"); app.send("save")
        ok, dt = self.host_has(f"QA-AFTER-DROP-{tok}", 90)
        self.record("F.save-after-link-death", bool(ok), f"on the host {dt:.2f}s after the kill")
        msg, _, ready = self.wait_ready(60)
        self.record("F.healed-link-shows-no-banner", ready and banner() is None, f"{msg} banner={banner()}")

        marker = self.link_down_marker()
        if marker is None:
            self.info("F.held-down", "skipped: the link can be held down only on the loopback host")
            app.check("F")
            return
        # The session keeps retrying while the link is held down, at delays that
        # double, and says "retrying in N s" as each wait begins. The press comes
        # right after a wait of 4 s or more has begun, so the session's own next
        # try cannot reconnect before it.
        marker.touch()
        try:
            self.inject("link")
            shown, dt = wait_for(banner, 30, 0.3)
            self.record("F.lost-link-shows-the-host-banner", shown is not None, f"{dt:.1f}s remote={self.remote()}")
            app.screenshot("F-host-banner")
            line = f"QA-WHILE-DOWN-{tok}"
            self.type_line(line); app.send("save"); app.settle(0.5)
            state = self.remote()
            self.record("F.save-while-down-is-queued", state.get("unsentPushes", 0) >= 1, f"remote={state}")
            message = lambda: self.remote().get("message", "")
            long_wait, wait_dt = None, 0.0
            for _ in range(6):
                wait_for(lambda: message().startswith("reconnecting"), 40, 0.05)
                begun, wait_dt = wait_for(lambda: re.search(r"retrying in (\d+) s", message()), 40, 0.05)
                if begun is not None and int(begun.group(1)) >= 4:
                    long_wait = begun
                    break
            self.record("F.held-down-until-a-long-wait", long_wait is not None,
                        f"{wait_dt:.1f}s message={self.remote().get('message')!r}")
        finally:
            marker.unlink(missing_ok=True)
        reply = app.send("banner-action", "Reconnect")
        ok, dt = self.host_has(line, 60)
        msg, _, ready = self.wait_ready(60)
        self.record("F.banner-reconnect-lands-the-save", bool(reply.get("ok")) and bool(ok) and ready
                    and banner() is None, f"reply={reply} {dt:.2f}s {msg} banner={banner()}")
        app.check("F")

    def run_fault_matrix(self) -> None:
        """Z: every cell is an action, a fault a moment later, the recovery the user
        gets, and the checks for loss on both sides."""
        app, host, tok = self.app, self.host, self.token
        n = 0
        for action in ("push", "pull", "resolve"):
            for fault in ("client", "server", "link"):
                for delay in (0.0, 0.15):
                    n += 1
                    cell = f"Z.{action}.{fault}.{int(delay * 1000)}ms"
                    mark = f"QA-Z{n}-{tok}"
                    side = "local" if n % 2 else "remote"
                    msg, _, ready = self.wait_ready(120)
                    if not ready:
                        self.record(cell + ".starts-ready", False, msg)
                        continue
                    if leftover := self.remote().get("conflicts"):
                        # A cell before this one left a conflict: this cell's own
                        # would be indistinguishable from it, and every later cell
                        # failed behind it.
                        self.record(cell + ".starts-clean", False, f"{leftover} conflict(s) left from before")
                        continue
                    app.send("open", EDIT_FILE); app.send("focus", "editor"); app.settle(0.3)
                    if action == "resolve":
                        app.send("remote-disconnect", host.name); app.settle(1.0)
                        self.type_line(mark); app.send("save"); app.settle(0.3)
                        host.ssh(f"cd {host.root} && sed -i '1i HOST-{mark}' {EDIT_FILE}")
                        app.send("remote-reconnect", host.name)
                        got, _ = wait_for(lambda: self.remote().get("conflicts") == 1 or None, 90, 0.5)
                        if not got:
                            self.record(cell + ".conflict-raised", False, f"remote={self.remote()}")
                            continue
                        app.send("remote-resolve-all", side)
                    elif action == "push":
                        self.type_line(mark); app.send("save")
                    else:
                        host.ssh(f"cd {host.root} && sed -i '1i HOST-{mark}' {EDIT_FILE}")
                    time.sleep(delay)
                    self.inject(fault)
                    if action == "push" or (action == "resolve" and side == "local"):
                        want, gone = mark, f"HOST-{mark}"
                    else:
                        want, gone = f"HOST-{mark}", (mark if action == "resolve" else None)
                    seen: dict = {}

                    def outcome():
                        # Whole lines: "HOST-QA-Z1" contains "QA-Z1".
                        host_lines = host.file(EDIT_FILE).splitlines()
                        path = self.mirror / EDIT_FILE
                        mirror_lines = path.read_text(errors="replace").splitlines() if path.exists() else []
                        r = self.remote()
                        seen.update(remote=r, host=host_lines[:2], mirror=mirror_lines[:2])
                        if choose_again(r, action, bool(seen.get("chosen_again"))):
                            seen["chosen_again"] = True
                            app.send("remote-resolve-all", side)
                            return None
                        if r.get("state") != "ready" or r.get("unsentPushes", 1) or r.get("conflicts", 1) \
                                or r.get("filesPending", 1):
                            return None
                        if want not in host_lines or want not in mirror_lines or \
                                (gone is not None and (gone in host_lines or gone in mirror_lines)):
                            return None
                        _, _, diff = self.trees_equal()
                        seen["diff"] = sorted(diff)[:6]
                        return True if not diff else None
                    ok, dt = wait_for(outcome, 120, 0.5)
                    self.record(cell, bool(ok),
                                f"{dt:.1f}s want={want} gone={gone} chosen again={bool(seen.get('chosen_again'))} "
                                f"remote={seen.get('remote')} host head={seen.get('host')} "
                                f"mirror head={seen.get('mirror')} differing={seen.get('diff')}")
                    tab = self.active_tab()
                    if tab and tab.get("dirty"):
                        app.send("revert-file")  # a crash-restored buffer the next cell must not type over
        app.check("Z")

    # ---- group ZN: notes sync under fault injection -----------------------------
    HUB_NOTES = "$HOME/.local/share/microide/notes"
    # A relink is a union over the whole hub, about one round trip per file on a far
    # link: ZN's first-link cells, NC, WN and WL link against what is there, so each
    # first removes the folders earlier runs left (hub_folders_to_clear) and starts only on a
    # hub this small. WL fills it with 2000 notes and takes them away again.
    HUB_FILES_AT_MOST = 200

    def notes_dir(self) -> Path:
        return Path(self.app.env["XDG_DATA_HOME"]) / "microide" / "notes"

    def notes_sync(self) -> dict:
        try:
            return self.app.query("ui").get("notesSync") or {}
        except q.QaFailure as failure:
            print(f"[INFO] ui query failed: {failure}", flush=True)
            return {}

    def hub_files(self) -> list[str]:
        out = self.host.ssh(f"cd {self.HUB_NOTES} 2>/dev/null && find . -path ./.sync -prune -o -type f -print")
        return [line[2:] for line in out.splitlines() if line.startswith("./")]

    def hub_starts_small(self, scenario: str) -> bool:
        names = self.host.ssh(f"ls -1A {self.HUB_NOTES} 2>/dev/null").splitlines()
        doomed = hub_folders_to_clear(names, scenario.lower(), self.token)
        if doomed:
            self.host.ssh(f"cd {self.HUB_NOTES} && rm -rf -- " + " ".join(shlex.quote(name) for name in doomed))
            self.info(f"{scenario}.hub-cleared", f"removed what earlier runs left: {doomed}")
        files = self.hub_files()
        folders: dict[str, int] = {}
        for rel in files:
            top = rel.split("/", 1)[0]
            folders[top] = folders.get(top, 0) + 1
        largest = sorted(folders.items(), key=lambda item: -item[1])[:4]
        small = len(files) <= self.HUB_FILES_AT_MOST
        self.record(f"{scenario}.hub-starts-small", small,
                    f"the hub holds {len(files)} files (at most {self.HUB_FILES_AT_MOST}); largest folders {largest}"
                    + ("" if small else ": an earlier scenario or run left them, and every relink here would walk them"))
        return small

    def hub_lines(self, rel: str) -> list[str]:
        return self.host.ssh(f"cat {self.HUB_NOTES}/{shlex.quote(rel)} 2>/dev/null").splitlines()

    def note_lines(self, rel: str) -> list[str]:
        path = self.notes_dir() / rel
        return path.read_text(errors="replace").splitlines() if path.exists() else []

    def notes_trees(self) -> tuple[dict[str, str], dict[str, str]]:
        out = self.host.ssh(f"cd {self.HUB_NOTES} 2>/dev/null && find . -path ./.sync -prune -o -type f -print0 "
                            "| sort -z | xargs -0 -r sha256sum")
        hub = {l.split("  ", 1)[1][2:]: l.split("  ", 1)[0] for l in out.splitlines() if "  " in l}
        root = self.notes_dir()
        local = {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                 for p in root.rglob("*") if p.is_file() and not p.relative_to(root).as_posix().startswith(".sync/")}
        return hub, local

    def link_notes(self, on: bool) -> None:
        self.run_command(self.app, "set-setting", "notes.sync_host", self.host.name if on else "")
        self.app.settle(0.5)

    def notes_synced(self, timeout: float):
        return wait_for(lambda: (lambda s: s if s.get("state") == "synced" and s.get("waiting", 1) == 0 else None)(
            self.notes_sync()), timeout, 0.5)

    def run_notes_fault_matrix(self) -> None:
        """ZN: the notes root's own matrix -- an action on the notes, a fault a moment
        later, the recovery, and the checks for loss or doubling on both sides."""
        app, host, tok = self.app, self.host, self.token
        if not self.hub_starts_small("ZN"):
            return
        folder = f"qa-zn-{tok}"
        note = f"{folder}/plan.md"
        local_note = self.notes_dir() / note
        for sub in ("A", "B"):
            (local_note.parent / sub).mkdir(parents=True, exist_ok=True)
        local_note.write_text(f"plan {tok}\n")
        self.link_notes(True)
        got, dt = self.notes_synced(120)
        self.record("ZN.links", bool(got) and self.hub_lines(note) == [f"plan {tok}"],
                    f"{dt:.1f}s sync={self.notes_sync()} hub={self.hub_lines(note)}")
        if not got:
            return
        moved_to = "A"
        n = 0
        for action in ("push", "pull", "merge", "move", "first-link"):
            for fault in ("client", "server", "link"):
                for delay in (0.0, 0.15):
                    n += 1
                    cell = f"ZN.{action}.{fault}.{int(delay * 1000)}ms"
                    mark = f"QA-ZN{n}-{tok}"
                    synced, _ = self.notes_synced(120)
                    if not synced:
                        self.record(cell + ".starts-synced", False, f"sync={self.notes_sync()}")
                        continue
                    want: list[tuple[str, str]] = []
                    gone: list[str] = []
                    if action in ("push", "merge"):
                        if action == "merge":
                            self.link_notes(False)
                            host.ssh(f"echo HUB-{mark} >> {self.HUB_NOTES}/{shlex.quote(note)}")
                            want.append((note, f"HUB-{mark}"))
                        app.send("open", str(self.notes_dir() / note)); app.send("focus", "editor"); app.settle(0.3)
                        self.type_line(mark); app.send("save")
                        want.append((note, mark))
                        if action == "merge":
                            app.settle(0.3)
                            self.link_notes(True)
                    elif action == "pull":
                        host.ssh(f"sed -i '1i HUB-{mark}' {self.HUB_NOTES}/{shlex.quote(note)}")
                        want.append((note, f"HUB-{mark}"))
                    elif action == "move":
                        source = note if moved_to == "A" else f"{folder}/B/plan.md"
                        target_folder = f"{folder}/{'B' if moved_to == 'A' else 'A'}"
                        moved_to = "B" if moved_to == "A" else "A"
                        app.send("notes-move", target_folder, source)
                        note_after = f"{target_folder}/plan.md"
                        gone.append(source)
                        note = note_after
                        want.append((note, f"plan {tok}"))
                    else:
                        self.link_notes(False)
                        app.settle(2.0)
                        shutil.rmtree(self.notes_dir() / ".sync", ignore_errors=True)
                        own = f"{folder}/first-{n}.md"
                        (self.notes_dir() / own).write_text(f"{mark}\n")
                        want.append((own, mark))
                        self.link_notes(True)
                    time.sleep(delay)
                    self.inject(fault)
                    seen: dict = {}

                    def outcome():
                        state = self.notes_sync()
                        seen["sync"] = state
                        if state.get("state") != "synced" or state.get("waiting", 1):
                            return None
                        for rel, line in want:
                            if line not in self.hub_lines(rel) or line not in self.note_lines(rel):
                                seen["missing"] = (rel, line)
                                return None
                        hub, local = self.notes_trees()
                        seen["gone"] = [g for g in gone if g in hub or g in local]
                        mine = {k for k in set(hub) | set(local) if k.startswith(folder + "/")}
                        seen["copies"] = sorted(k for k in mine if "(conflict," in k)
                        seen["diff"] = sorted(k for k in mine if hub.get(k) != local.get(k))[:6]
                        return True if not (seen["gone"] or seen["copies"] or seen["diff"]) else None
                    ok, dt = wait_for(outcome, 120, 0.5)
                    self.record(cell, bool(ok),
                                f"{dt:.1f}s want={want} gone={gone} sync={seen.get('sync')} "
                                f"missing={seen.get('missing')} still there={seen.get('gone')} "
                                f"conflict copies={seen.get('copies')} differing={seen.get('diff')}")
                    if seen.get("copies"):
                        for copy in seen["copies"]:
                            host.ssh(f"rm -f {self.HUB_NOTES}/{shlex.quote(copy)}")
                        wait_for(lambda: not any((self.notes_dir() / c).exists() for c in seen["copies"]) or None,
                                 30, 0.3)
        app.check("ZN")

    def run_notes_two_clients(self) -> None:
        import flows_notes
        app, host, tok = self.app, self.host, self.token
        if self.second_app is None:
            self.record("NC.second-app", False, "no second app configured")
            return
        if not self.hub_starts_small("NC"):
            return
        folder = f"qa-nc-{tok}"
        mine = self.notes_dir() / folder
        mine.mkdir(parents=True, exist_ok=True)
        for name, text in (("plan.md", "plan\n"), ("quick.md", "quick\n"), ("overlap.md", "same\n"),
                           ("gone.md", "gone\n"), ("move.md", "move\n")):
            (mine / name).write_text(text)
        (mine / "Later").mkdir(exist_ok=True)
        self.link_notes(True)
        self.run_command(app, "notes-sync")
        got, _ = wait_for(lambda: self.hub_lines(f"{folder}/plan.md") == ["plan"] or None, 120, 0.3)
        got = got and self.notes_synced(120)[0]
        if not got:
            self.record("NC.links", False, f"sync={self.notes_sync()}")
            return
        with q.App.launch(**self.second_app) as other_app:
            other = Suite(other_app, host, set())
            theirs = other.notes_dir() / folder
            theirs.mkdir(parents=True, exist_ok=True)
            (theirs / "own.md").write_text(f"own {tok}\n")
            other.link_notes(True)
            both = (self, other)

            def everywhere(rel: str, line: str, timeout: float = 60.0) -> tuple[object, float]:
                return wait_for(lambda: all(line in side.note_lines(f"{folder}/{rel}") for side in both) and
                                line in self.hub_lines(f"{folder}/{rel}") or None, timeout, 0.3)

            def settled(timeout: float = 60.0) -> bool:
                return all(side.notes_synced(timeout)[0] for side in both)

            ok, dt = everywhere("own.md", f"own {tok}", 120)
            self.record("NC.links-with-its-own-notes", bool(ok) and (theirs / "plan.md").is_file(),
                        f"{dt:.1f}s; the other has plan.md={(theirs / 'plan.md').is_file()} sync={other.notes_sync()}")

            self.run_command(app, "open", str(mine / "plan.md")); self.run_command(app, "focus", "editor"); app.settle(0.3)
            self.type_line(f"QA-NC-EDIT-{tok}"); self.run_command(app, "save"); self.run_command(app, "notes-sync")
            ok, dt = everywhere("plan.md", f"QA-NC-EDIT-{tok}")
            self.record("NC.edit-reaches-the-other", bool(ok), f"{dt:.1f}s other={other.note_lines(f'{folder}/plan.md')}")

            settled()
            shared_base = all(side.note_lines(f"{folder}/quick.md") == ["quick"] for side in both)
            self.record("NC.offline-appends-share-a-base", shared_base,
                        f"this={self.note_lines(f'{folder}/quick.md')} other={other.note_lines(f'{folder}/quick.md')}")
            for side in both:
                side.link_notes(False)
            (mine / "quick.md").write_text("quick\nfrom this one\n")
            (theirs / "quick.md").write_text("quick\nfrom the other\n")
            (mine / "overlap.md").write_text("this one's line\n")
            (theirs / "overlap.md").write_text("the other's line\n")
            self.link_notes(True)
            self.notes_synced(60)
            other.link_notes(True)
            settled()
            def quick_copies(side: "Suite") -> list[Path]:
                return sorted((side.notes_dir() / folder).glob("quick (conflict,*"))

            def appends_kept() -> bool:
                if shared_base:
                    return all(side.note_lines(f"{folder}/quick.md") == self.hub_lines(f"{folder}/quick.md")
                               and {"from this one", "from the other"} <= set(side.note_lines(f"{folder}/quick.md"))
                               for side in both)
                return all(side.note_lines(f"{folder}/quick.md") == ["quick", "from this one"]
                           and [c.read_text() for c in quick_copies(side)] == ["quick\nfrom the other\n"]
                           for side in both)
            ok, dt = wait_for(lambda: appends_kept() or None, 60, 0.3)
            self.record("NC.offline-appends-keep-both", bool(ok),
                        f"{dt:.1f}s {'merged over the shared base' if shared_base else 'no shared base: a conflict copy'} "
                        f"this={self.note_lines(f'{folder}/quick.md')} other={other.note_lines(f'{folder}/quick.md')} "
                        f"copies this={[c.name for c in quick_copies(self)]} other={[c.name for c in quick_copies(other)]}")

            def copies(side: "Suite") -> list[Path]:
                return sorted((side.notes_dir() / folder).glob("overlap (conflict,*"))
            ok, dt = wait_for(lambda: all(len(copies(side)) == 1 for side in both) or None, 60, 0.3)
            texts = [(side.note_lines(f"{folder}/overlap.md"), [c.read_text() for c in copies(side)]) for side in both]
            self.record("NC.overlap-leaves-one-copy",
                        bool(ok) and all(t[0] == ["this one's line"] and t[1] == ["the other's line\n"] for t in texts),
                        f"{dt:.1f}s {texts}")

            flows_notes._show_place(app)
            row = None
            for _ in range(20):
                row = flows_notes._note_row(app, "gone")
                if row is not None:
                    break
                app.settle(0.25)
            if row is None:
                self.record("NC.delete-reaches-the-others-trash", False, "no row for gone in the Notes place")
            else:
                app.click(*app.center(app.element(row)), button=3); app.settle(0.2)
                app.click_named("menu-item:context/Delete")
                trashed = other_app.work / "data" / "Trash" / "files" / "gone.md"
                ok, dt = wait_for(lambda: not (theirs / "gone.md").exists() and trashed.is_file() or None, 60, 0.3)
                self.record("NC.delete-reaches-the-others-trash",
                            bool(ok) and not self.hub_lines(f"{folder}/gone.md"),
                            f"{dt:.1f}s other has it={(theirs / 'gone.md').exists()} in its trash={trashed.is_file()}")

            settled()
            other.link_notes(False)
            (theirs / "move.md").write_text(f"move\nQA-NC-MOVED-EDIT-{tok}\n")
            self.run_command(app, "notes-move", f"{folder}/Later", f"{folder}/move.md"); self.run_command(app, "notes-sync")
            wait_for(lambda: f"{folder}/Later/move.md" in self.notes_trees()[0] or None, 30, 0.3)
            other.link_notes(True)
            ok, dt = everywhere("Later/move.md", f"QA-NC-MOVED-EDIT-{tok}")
            stale = [side.notes_dir() / folder / "move.md" for side in both if (side.notes_dir() / folder / "move.md").exists()]
            self.record("NC.move-carries-an-edit", bool(ok) and not stale and not self.hub_lines(f"{folder}/move.md"),
                        f"{dt:.1f}s left at the old path={stale} this={self.note_lines(f'{folder}/Later/move.md')}")

            host.ssh(f"printf 'from the host {tok}\\n' > {self.HUB_NOTES}/{folder}/host.md.tmp && "
                     f"mv {self.HUB_NOTES}/{folder}/host.md.tmp {self.HUB_NOTES}/{folder}/host.md")
            ok, dt = everywhere("host.md", f"from the host {tok}")
            self.record("NC.host-program-reaches-both", bool(ok), f"{dt:.1f}s")

            settled()
            hub, local = self.notes_trees()
            _, theirs_tree = other.notes_trees()
            differing = sorted(k for k in set(hub) | set(local) | set(theirs_tree)
                               if k.startswith(folder) and not (hub.get(k) == local.get(k) == theirs_tree.get(k)))
            self.record("NC.trees-agree", not differing, f"differing={differing[:6]}")

            def reminder_file(side: "Suite", rel: str) -> Path:
                return side.notes_dir() / ".reminders" / folder / rel

            def ringing(side_app: q.App, rel: str) -> bool:
                key = f"note.reminder:{folder}/{rel}"
                return any(n.get("key") == key for n in side_app.query("notifications"))

            self.run_command(app, "open", str(mine / "plan.md")); self.run_command(app, "notes-remind", "in 60 sec")
            ok, dt = wait_for(lambda: reminder_file(self, "plan.md").is_file() or None, 30, 0.3)
            self.record("NC.reminder-lands-on-the-open-note", bool(ok), f"{dt:.1f}s")
            self.run_command(app, "open", str(mine / "quick.md"))
            self.run_command(other_app, "open", str(theirs / "quick.md")); self.run_command(other_app, "notes-remind", "in 150 sec")
            ok, dt = wait_for(lambda: reminder_file(other, "plan.md").is_file() and
                              reminder_file(self, "quick.md").is_file() or None, 60, 0.3)
            self.record("NC.reminder-set-reaches-the-other", bool(ok),
                        f"{dt:.1f}s other has plan's={reminder_file(other, 'plan.md').is_file()} "
                        f"this has quick's={reminder_file(self, 'quick.md').is_file()}")
            ok, dt = wait_for(lambda: ringing(app, "plan.md") and ringing(other_app, "plan.md") or None, 120, 0.5)
            rang = bool(ok)
            self.record("NC.reminder-rings-on-both", rang,
                        f"{dt:.1f}s this={ringing(app, 'plan.md')} other={ringing(other_app, 'plan.md')}")
            self.run_command(app, "open", str(mine / "plan.md")); self.run_command(app, "notes-sync")
            ok, dt = wait_for(lambda: not ringing(other_app, "plan.md") and not reminder_file(other, "plan.md").exists()
                              and not ringing(app, "plan.md") or None, 60, 0.5)
            self.record("NC.reminder-seen-clears-the-other", rang and bool(ok),
                        f"{dt:.1f}s it had rung={rang} other still rings={ringing(other_app, 'plan.md')} "
                        f"other's file={reminder_file(other, 'plan.md').exists()}")

            other.link_notes(False)
            other_app.check("NC")
            other_app.send("quit")
            wait_for(lambda: not other_app.alive() or None, 15, 0.2)
            ok, dt = wait_for(lambda: ringing(app, "quick.md") or None, 180, 0.5)
            self.record("NC.reminder-rings-with-the-setter-stopped", bool(ok) and not other_app.alive(),
                        f"{dt:.1f}s the other is running={other_app.alive()}")

            host.ssh(f"rm -rf {self.HUB_NOTES}/{folder} {self.HUB_NOTES}/.reminders/{folder}")
            wait_for(lambda: not (self.notes_dir() / folder).exists() and
                     not (self.notes_dir() / ".reminders" / folder).exists() or None, 30, 0.3)
        app.check("NC")

    # ---- group WN: what notes sync costs -----------------------------------------
    def server_io(self, pid: int | None) -> dict[str, int]:
        out = self.host.ssh(f"cat /proc/{pid}/io") if pid else ""
        return {k: int(v) for k, v in (l.split(": ", 1) for l in out.splitlines() if ": " in l) if v.strip().isdigit()}

    def idle_both(self, server_pid: int) -> tuple[IdleCost, IdleCost | None]:
        window = int(self.IDLE_WINDOW_S)
        client_before, t0 = local_sample(self.app.proc.pid), time.monotonic()
        out = self.host.ssh(f"P={server_pid}; {SAMPLE_SCRIPT}; echo ====; sleep {window}; {SAMPLE_SCRIPT}",
                            timeout=window + 60)
        client = IdleCost(client_before, local_sample(self.app.proc.pid), time.monotonic() - t0)
        if "====" not in out:
            return client, None
        before, after = out.split("====", 1)
        return client, IdleCost(before, after, self.IDLE_WINDOW_S)

    def run_notes_cost(self) -> None:
        app, host, tok = self.app, self.host, self.token
        if not self.hub_starts_small("WN"):
            return
        folder = f"qa-wn-{tok}"
        note = self.notes_dir() / folder / "plan.md"
        note.parent.mkdir(parents=True, exist_ok=True)
        note.write_text("plan\n")
        pid = self.server_pid()
        if pid is None:
            self.record("WN.server-pid", False, "no pid from the host's status")
            return
        self.link_notes(False)
        self.settle_quiet()
        base_client, base_server = self.idle_both(pid)
        self.link_notes(True)
        got, dt = self.notes_synced(120)
        self.record("WN.links", bool(got), f"{dt:.1f}s sync={self.notes_sync()}")
        if not got:
            return
        self.settle_quiet()
        client, server = self.idle_both(pid)
        self.info("WN.client-idle-sync-off", str(base_client))
        self.info("WN.client-idle-sync-on", str(client))
        self.record("WN.client-idle-cpu", client.cpu - base_client.cpu <= self.IDLE_CLIENT_CPU_PCT,
                    f"{client.cpu - base_client.cpu:+.3f}% with sync on (budget {self.IDLE_CLIENT_CPU_PCT}%)")
        self.record("WN.client-idle-wakeups", client.wakeups - base_client.wakeups <= self.IDLE_CLIENT_WAKEUPS,
                    f"{client.wakeups - base_client.wakeups:+.1f}/s with sync on (budget {self.IDLE_CLIENT_WAKEUPS}/s)")
        if server is None or base_server is None:
            self.record("WN.server-sample", False, "a host sample was unreadable")
        else:
            self.info("WN.server-idle-sync-off", str(base_server))
            self.info("WN.server-idle-sync-on", str(server))
            self.record("WN.server-idle-cpu", server.cpu <= self.IDLE_SERVER_CPU_PCT,
                        f"{server.cpu:.3f}% serving a project and the notes (budget {self.IDLE_SERVER_CPU_PCT}%)")
            self.record("WN.server-idle-wakeups", server.wakeups <= self.IDLE_SERVER_WAKEUPS,
                        f"{server.wakeups:.1f}/s serving a project and the notes, "
                        f"{server.wakeups - base_server.wakeups:+.1f}/s for the notes (budget {self.IDLE_SERVER_WAKEUPS}/s)")
            self.record("WN.server-idle-rss", server.rss / 1024 <= self.IDLE_SERVER_RSS_MB,
                        f"{server.rss / 1024:.1f} MB ({(server.rss - base_server.rss) / 1024:+.1f} MB for the notes; "
                        f"budget {self.IDLE_SERVER_RSS_MB} MB)")

        mark = f"QA-WN-{tok}"
        app.send("open", str(note)); app.send("focus", "editor"); app.settle(0.5)
        self.settle_quiet()
        io0, t0 = self.server_io(pid), time.monotonic()
        self.type_line(mark); app.send("save"); app.send("notes-sync")
        landed, _ = wait_for(lambda: mark in self.hub_lines(f"{folder}/plan.md") or None, 30, 0.1)
        synced, _ = self.notes_synced(30)
        io1, wall = self.server_io(pid), time.monotonic() - t0
        self.record("WN.one-write-lands", bool(landed) and bool(synced), f"{wall:.2f}s")
        self.info("WN.one-write-wire",
                  f"host server over {wall:.2f}s (heartbeats included): read {io1.get('rchar', 0) - io0.get('rchar', 0)} B "
                  f"in {io1.get('syscr', 0) - io0.get('syscr', 0)} calls, wrote {io1.get('wchar', 0) - io0.get('wchar', 0)} B "
                  f"in {io1.get('syscw', 0) - io0.get('syscw', 0)} calls (the note's own file write included)")
        app.check("WN")

    def run_notes_first_link(self) -> None:
        """WL: a notes folder of 2,000 files meets an empty hub. Apart from WN: it
        holds no idle budget, so it may run beside other work, and over a far link
        nearly all of it is waiting."""
        app, host, tok = self.app, self.host, self.token
        if not self.hub_starts_small("WL"):
            return
        pid = self.server_pid()
        if pid is None:
            self.record("WL.server-pid", False, "no pid from the host's status")
            return
        self.link_notes(False)
        app.settle(2.0)
        shutil.rmtree(self.notes_dir() / ".sync", ignore_errors=True)
        hub_before = len(self.hub_files())
        bulk = self.notes_dir() / f"qa-wl-{tok}"
        for index in range(2000):
            sub = bulk / f"f{index // 100}"
            sub.mkdir(parents=True, exist_ok=True)
            (sub / f"note-{index}.md").write_text(f"# Note {index}\n\nA line of text about week {index % 52}.\n")
        io0 = self.server_io(pid)

        def first_link():
            self.link_notes(True)
            got, _ = self.notes_synced(600)
            listed = self.host.ssh(f"find {self.HUB_NOTES}/qa-wl-{tok} -name '*.md' | wc -l").strip()
            return f"(synced={bool(got)} on the hub={listed})"
        self.measure_live("notes-first-link-2000", first_link, quiet_first=True)
        io1 = self.server_io(pid)
        self.info("WL.first-link-wire", f"host server read {io1.get('rchar', 0) - io0.get('rchar', 0)} B, "
                                        f"wrote {io1.get('wchar', 0) - io0.get('wchar', 0)} B")
        listed = self.host.ssh(f"find {self.HUB_NOTES}/qa-wl-{tok} -name '*.md' | wc -l").strip()
        self.record("WL.first-link-lands", listed == "2000", f"{listed} of 2000 on the hub")
        self.link_notes(False)
        app.settle(2.0)
        shutil.rmtree(bulk, ignore_errors=True)
        host.ssh(f"rm -rf {self.HUB_NOTES}/qa-wl-{tok}")
        shutil.rmtree(self.notes_dir() / ".sync", ignore_errors=True)
        self.link_notes(True)
        synced, dt = self.notes_synced(120)
        hub_after = len(self.hub_files())
        self.record("WL.bulk-taken-away", bool(synced) and hub_after == hub_before and not bulk.exists(),
                    f"{dt:.1f}s the hub holds {hub_after} files, {hub_before} before the bulk; sync={self.notes_sync()}")
        app.check("WL")

    def conflict_notices(self, key: str, timeout: float) -> tuple[list[dict], float]:
        """The conflict row posted under `key`, waited for: the row is what the
        user acts on. The count in `status` comes from the engine a refresh before
        the shell posts the row, so a check that waited for the count and read the
        rows once found none on a slow link, pressed nothing, and every later Y
        step met the conflict it had left (2026-12-14)."""
        rows, dt = wait_for(lambda: [n for n in self.notifs() if n["key"] == key] or None, timeout, 0.5)
        return rows or [], dt

    def run_tree_conflicts(self) -> None:
        """Y: the one-sided and tree-operation conflicts, each as the user meets it
        on a real host (TD-2026-10-29-421). The local operations are made offline
        and meet the host's change on reconnect, which is the ordering that hid a
        push never replayed; a folder delete is made live."""
        app, host, tok = self.app, self.host, self.token
        errors = lambda: [n["message"] for n in self.notifs() if n["message"].lower().startswith("cannot")]
        settled = lambda: (self.remote().get("conflicts") == 0 and self.remote().get("unsentPushes") == 0) or None

        # Y1: the host archives a folder (renames its directory away) while a file
        # in it holds an edit the host never received.
        folder, rel = f"qa/y-{tok}", f"qa/y-{tok}/design.md"
        host.ssh(f"mkdir -p {host.root}/{folder} && echo base > {host.root}/{rel}")
        ok, dt = self.mirror_has(rel, "base", 30)
        self.record("Y.folder-pulled", bool(ok), f"{dt:.1f}s")
        app.send("remote-disconnect", host.name); app.settle(1.0)
        app.send("open", rel); app.settle(0.3)
        self.type_line(f"LOCAL-Y-{tok}"); app.send("save"); app.settle(0.3)
        host.ssh(f"cd {host.root}/qa && mkdir -p archive && mv y-{tok} archive/y-{tok}")
        app.send("remote-reconnect", host.name)
        key = f"remote.conflict.{self.mirror / rel}"
        rows, dt = self.conflict_notices(key, 60)
        got = self.remote().get("conflicts") == 1
        labels = [a["label"] for a in rows[0].get("actions", [])] if rows else []
        self.record("Y.archived-folder-is-a-one-sided-row",
                    bool(got) and len(rows) == 1 and labels == ["Keep Local", "Take Remote"]
                    and f"deleted on {host.name}" in rows[0]["message"] and "changed locally" in rows[0]["message"],
                    f"{dt:.1f}s remote={self.remote()} rows={[(n['message'], labels) for n in rows]}")
        app.screenshot("Y-archived-folder-row")
        reply = app.send("notification-action", key, "Take Remote") if rows else {}
        gone, dt = wait_for(lambda: (not (self.mirror / rel).exists() and settled()) or None, 30, 0.5)
        self.record("Y.take-remote-settles-the-archived-file", bool(reply.get("ok")) and bool(gone) and not errors(),
                    f"{dt:.1f}s reply={reply} remote={self.remote()} errors={errors()}")

        # Y2: a file deleted here (offline) that the host edited meanwhile.
        rel2 = f"qa/y2-{tok}.txt"
        host.ssh(f"echo base > {host.root}/{rel2}")
        self.mirror_has(rel2, "base", 30)
        app.send("remote-disconnect", host.name); app.settle(1.0)
        app.send("open", rel2); app.settle(0.5)
        app.send("sidebar-show", "tree"); app.send("focus", "sidebar"); app.settle(0.5)
        app.send("key", "Delete"); app.settle(0.4); app.send("key", "enter"); app.settle(0.5)
        deleted = not (self.mirror / rel2).exists()
        host.ssh(f"cd {host.root} && sed -i '1i HOST-Y2-{tok}' {rel2}")
        app.send("remote-reconnect", host.name)
        key2 = f"remote.conflict.{self.mirror / rel2}"
        rows, dt = self.conflict_notices(key2, 60)
        got = self.remote().get("conflicts") == 1
        labels = [a["label"] for a in rows[0].get("actions", [])] if rows else []
        self.record("Y.delete-of-a-host-edited-file-is-a-row",
                    deleted and bool(got) and len(rows) == 1 and labels == ["Keep Local", "Take Remote"]
                    and "deleted locally" in rows[0]["message"] and f"changed on {host.name}" in rows[0]["message"],
                    f"deleted={deleted} {dt:.1f}s remote={self.remote()} rows={[(n['message'], labels) for n in rows]}")
        app.screenshot("Y-deleted-locally-row")
        reply = app.send("notification-action", key2, "Take Remote") if rows else {}
        back, dt = self.mirror_has(rel2, f"HOST-Y2-{tok}", 30)
        done, _ = wait_for(settled, 30, 0.5)
        self.record("Y.take-remote-restores-it", bool(reply.get("ok")) and bool(back) and bool(done) and not errors(),
                    f"{dt:.1f}s reply={reply} remote={self.remote()} errors={errors()}")

        # Y3: a folder deleted here, live, goes from the host.
        folder3 = f"qa/y3-{tok}"
        host.ssh(f"mkdir -p {host.root}/{folder3} && echo a > {host.root}/{folder3}/a.txt && echo b > {host.root}/{folder3}/b.txt")
        self.mirror_has(f"{folder3}/b.txt", "b", 30)
        app.send("open", f"{folder3}/a.txt"); app.settle(0.5)  # reveals its folder, expanded
        app.send("sidebar-show", "tree"); app.send("focus", "sidebar"); app.settle(0.5)
        app.click_named(f"row:tree/y3-{tok}"); app.settle(0.3)
        selected = [e["name"] for e in app.elements("row", prefix="row:tree/") if e.get("selected")]
        app.send("key", "Delete"); app.settle(0.4); app.send("key", "enter")
        gone, dt = wait_for(lambda: f"y3-{tok}" not in host.ssh(f"ls {host.root}/qa") or None, 30, 0.5)
        done, _ = wait_for(settled, 30, 0.5)
        self.record("Y.folder-delete-reaches-host",
                    selected == [f"row:tree/y3-{tok}"] and bool(gone) and bool(done) and not errors(),
                    f"selected={selected} {dt:.1f}s ls={host.ssh(f'ls {host.root}/qa')!r} remote={self.remote()} errors={errors()}")

        # Y4: a file renamed here (offline) that the host edited meanwhile: parked;
        # Keep Local puts the renamed copy on the host, beside the host's edit.
        rel4, new4 = f"qa/y4-{tok}.txt", f"qa/y4-renamed-{tok}.txt"
        host.ssh(f"echo base > {host.root}/{rel4}")
        self.mirror_has(rel4, "base", 30)
        app.send("remote-disconnect", host.name); app.settle(1.0)
        app.send("open", rel4); app.settle(0.5)
        app.send("sidebar-show", "tree"); app.send("focus", "sidebar"); app.settle(0.5)
        app.send("key", "F2"); app.settle(0.4)
        app.send("key", "ctrl+a"); app.send("type", f"y4-renamed-{tok}.txt"); app.send("key", "enter"); app.settle(0.5)
        renamed = (self.mirror / new4).exists() and not (self.mirror / rel4).exists()
        host.ssh(f"cd {host.root} && sed -i '1i HOST-Y4-{tok}' {rel4}")
        app.send("remote-reconnect", host.name)
        key4 = f"remote.conflict.{self.mirror / new4}"
        rows, dt = self.conflict_notices(key4, 60)
        got = self.remote().get("conflicts") == 1
        self.record("Y.rename-of-a-host-edited-file-parks",
                    renamed and bool(got) and len(rows) == 1
                    and f"renamed locally from {rel4}, which changed on {host.name}" in rows[0]["message"],
                    f"renamed={renamed} {dt:.1f}s remote={self.remote()} rows={[n['message'] for n in rows]} "
                    f"all={[n['key'] for n in self.notifs() if n['key'].startswith('remote.conflict')]}")
        reply = app.send("notification-action", key4, "Keep Local") if rows else {}
        both, dt = wait_for(lambda: ("base" in host.file(new4) and f"HOST-Y4-{tok}" in host.file(rel4)) or None, 30, 0.5)
        back, _ = self.mirror_has(rel4, f"HOST-Y4-{tok}", 30)
        done, _ = wait_for(settled, 30, 0.5)
        self.record("Y.keep-local-puts-the-renamed-copy-on-host",
                    bool(reply.get("ok")) and bool(both) and bool(back) and bool(done) and not errors(),
                    f"{dt:.1f}s reply={reply} ls={host.ssh(f'ls {host.root}/qa')!r} remote={self.remote()} errors={errors()}")
        app.send("sidebar-show", "tree"); app.settle(0.3)
        app.check("Y")

    # ---- scenarios -------------------------------------------------------
    def run_remote_menu(self) -> None:
        """R: the host's status segment opens the Remote menu above itself, the
        same menu the bar opens; with the host connected its verbs are live, the
        arrows walk them and Enter on Show Status runs remote-status."""
        app = self.app
        segment = next((e for e in app.elements("status") if e["name"] == "status:remote"), None)
        self.record("R.segment-opens-menu", bool(segment and segment.get("enabled") and segment.get("menu") == "Remote"),
                    f"segment={segment}")
        if segment is None:
            return
        app.click_named("status:remote"); app.settle(0.3); app.check("R.click-segment")
        ui = app.ui()
        rows = app.elements("menu-item", prefix="menu-item:Remote/")
        first = rows[0]["rect"] if rows else None
        self.record("R.popup-above-segment",
                    ui["menu"]["open"] and ui["menu"]["menu"] == "Remote" and first is not None
                    and first[1] + first[3] <= segment["rect"][1],
                    f"menu={ui['menu']} first-row={first} segment={segment['rect']}")
        live = {r["label"] for r in rows if r.get("enabled")}
        want = {"Open Folder on Host…", "Show Status", "Show Changed on Host", "Show Host Server Log",
                "Forward a Port…", "Disconnect", "Stop Host Server"}
        self.record("R.verbs-live", want <= live, f"live={sorted(live)}")
        self.record("R.no-reconnect-while-connected", not any(r["label"] == "Reconnect" for r in rows),
                    f"rows={[r['label'] for r in rows]}")
        app.key("Escape"); app.settle(0.2)
        self.record("R.escape-closes", not app.ui()["menu"]["open"], f"menu={app.ui()['menu']}")
        # The bar's Remote menu is the same one: walk to Show Status and run it.
        app.click_named("menu:Remote"); app.settle(0.3)
        before = app.ui().get("actions", {}).get("dispatched", 0)
        app.key("Down"); app.settle(0.1)
        active = next((r["label"] for r in app.elements("menu-item", prefix="menu-item:Remote/") if r.get("active")), None)
        self.record("R.arrow-walks", active == "Show Status", f"active={active}")
        app.key("Return"); app.settle(0.4); app.check("R.run-show-status")
        actions = app.ui().get("actions", {})
        self.record("R.enter-runs-row", actions.get("last") == "remote-status" and actions.get("dispatched", 0) > before,
                    f"actions={actions}")
        app.key("Escape"); app.settle(0.2)
        app.check("R")

    # ---- group W: what an idle remote project costs -------------------------
    IDLE_WINDOW_S = 15.0
    # Budgets for a connected, idle remote project. The client's is ABOVE the
    # editor's own idle on the local fixture (the caret blink, ~2.3 wakeups/s),
    # measured first. What should be there: the heartbeat -- one tick per 2 s on the
    # client's remote-io thread, its pong on the server's -- and the server's git
    # sampler (a few stats a second); the watch is event-driven and the activity
    # sampler runs only while the Host view shows. Measured 2026-10-28 on the
    # loopback host (TD-2026-10-28-416..418): client +1 wakeup/s and ~0 CPU, server
    # 2.6 wakeups/s, 0.03% CPU and 9.5 MB RSS. Before those, the server read
    # /proc/net/tcp every 2 s (0.34% CPU), kept the first sync in memory (48 MB) and
    # polled its process table and listener; the client ticked four times per ping.
    # Headroom for a loaded CI box, but each budget fails what was there before.
    IDLE_CLIENT_CPU_PCT = 0.25
    IDLE_CLIENT_WAKEUPS = 6.0
    IDLE_CLIENT_RSS_MB = 60  # over the local idle: the mirror's per-file state, bounded allocator slack
    IDLE_SERVER_CPU_PCT = 0.2
    IDLE_SERVER_WAKEUPS = 10.0
    IDLE_SERVER_RSS_MB = 32
    # "Settled": a 2 s window under this many wakeups/s AND with no frame drawn in it.
    # The editor's startup tail (the first frames, the index, plugin loads) runs ~10 s
    # at hundreds, and after a first sync the tree and git state repaint for a few
    # seconds more: a frame wakes every render thread (16 llvmpipe threads on the
    # reference machine), so one frame per window passed a wakeup threshold alone and
    # its tail landed in the measurement. A UI that never stops drawing never
    # settles: that is a failure, said with what kept it awake. (Silent until
    # 2026-12-21, it hid that the stall watchdog's ten ticks a second had kept every
    # window over the threshold since 2026-11-16: each wait ran out its 60 s.)
    QUIET_WAKEUPS = 10.0

    def settle_quiet(self, timeout: float = 60.0) -> None:
        # A transient toast ("connected to ...") repaints when it expires, seconds
        # after everything else went quiet: a one-off frame, not idle cost.
        wait_for(lambda: not any(not n.get("sticky", True) for n in self.notifs()), timeout, 0.5)

        seen: list[IdleCost] = []

        def quiet() -> bool:
            seen.append(idle_cost_over(self.app.proc.pid, 2.0))
            return seen[-1].app_wakeups < self.QUIET_WAKEUPS and seen[-1].render_wakeups == 0
        settled, took = wait_for(quiet, timeout, 0)
        if not settled:
            self.record("W.settles", False, f"still awake after {took:.0f}s: {seen[-1]}")

    def measure_local_idle(self) -> IdleCost:
        """The editor's own idle cost on the local fixture, before any remote
        project: the baseline the client's remote figures are measured against."""
        self.settle_quiet()
        self.info("W.heap-local", self.heap_line())
        return idle_cost_over(self.app.proc.pid, self.IDLE_WINDOW_S)

    def heap_line(self) -> str:
        """The client's allocator split (status `heap`): live bytes, and bytes freed
        but kept -- what TD-2026-10-28-418 is about -- plus the mirror's file count."""
        heap = self.app.query("status").get("heap") or {}
        files = self.remote().get("files", 0) if self.mirror is not None else 0
        # mallinfo's "free" counts chunks whose pages malloc_trim already gave back:
        # the resident anonymous memory is what the free list actually costs.
        anon = 0
        with open(f"/proc/{self.app.proc.pid}/status") as status:
            for line in status:
                if line.startswith("RssAnon:"):
                    anon = int(line.split()[1]) // 1024
        return (f"in use {heap.get('inUse', 0) / 1048576:.1f} MB, free {heap.get('free', 0) / 1048576:.1f} MB, "
                f"resident anon {anon} MB" + (f", {files} mirrored files" if files else ""))

    def run_idle_cost(self, local: IdleCost) -> None:
        app = self.app
        # Settled: the first sync done and its follow-ups (git status, the index)
        # finished, so the window sees the steady state and not the tail of a sync.
        wait_for(lambda: self.remote().get("filesPending", 1) == 0, 120, 0.5)
        self.settle_quiet()
        try:
            status = json.loads(self.host.ssh(
                '"$HOME/.local/share/microide/server/microide-server" status --json'))
            server_pid = int(status["pid"])
        except (ValueError, KeyError, TypeError) as error:
            self.record("W.server-pid", False, f"no pid from the host's status: {error}")
            return
        window = int(self.IDLE_WINDOW_S)
        client_before, t0 = local_sample(app.proc.pid), time.monotonic()
        # One ssh call for both host samples, so its own handshake is outside the
        # window it measures.
        out = self.host.ssh(f"P={server_pid}; {SAMPLE_SCRIPT}; echo ====; sleep {window}; {SAMPLE_SCRIPT}",
                            timeout=window + 60)
        client = IdleCost(client_before, local_sample(app.proc.pid), time.monotonic() - t0)
        self.info("W.client-local-idle", str(local))
        self.info("W.client-remote-idle", str(client))
        self.record("W.client-idle-cpu", client.cpu - local.cpu <= self.IDLE_CLIENT_CPU_PCT,
                    f"+{client.cpu - local.cpu:.3f}% over the local idle (budget {self.IDLE_CLIENT_CPU_PCT}%)")
        self.record("W.client-idle-wakeups", client.wakeups - local.wakeups <= self.IDLE_CLIENT_WAKEUPS,
                    f"+{client.wakeups - local.wakeups:.1f}/s over the local idle "
                    f"(budget {self.IDLE_CLIENT_WAKEUPS}/s)")
        self.record("W.client-idle-rss", (client.rss - local.rss) / 1024 <= self.IDLE_CLIENT_RSS_MB,
                    f"+{(client.rss - local.rss) / 1024:.0f} MB over the local idle "
                    f"(budget {self.IDLE_CLIENT_RSS_MB} MB)")
        if "====" not in out:
            self.record("W.server-sample", False, f"host sample unreadable: {out[-300:]!r}")
            return
        before, after = out.split("====", 1)
        server = IdleCost(before, after, self.IDLE_WINDOW_S)
        self.info("W.server-idle", f"pid={server_pid} {server}")
        self.record("W.server-idle-cpu", server.cpu <= self.IDLE_SERVER_CPU_PCT,
                    f"{server.cpu:.3f}% (budget {self.IDLE_SERVER_CPU_PCT}%)")
        self.record("W.server-idle-wakeups", server.wakeups <= self.IDLE_SERVER_WAKEUPS,
                    f"{server.wakeups:.1f}/s (budget {self.IDLE_SERVER_WAKEUPS}/s)")
        self.record("W.server-idle-rss", server.rss / 1024 <= self.IDLE_SERVER_RSS_MB,
                    f"{server.rss / 1024:.1f} MB (budget {self.IDLE_SERVER_RSS_MB} MB)")

    # ---- group X: what live remote work costs ------------------------------
    def client_cost(self) -> tuple[float, int] | None:
        return parse_cost(subprocess.run(["sh", "-c", f"P={self.app.proc.pid}; {COST_SCRIPT}"],
                                         capture_output=True, text=True).stdout)

    def server_pid(self) -> int | None:
        try:
            return int(json.loads(self.host.ssh(
                '"$HOME/.local/share/microide/server/microide-server" status --json'))["pid"])
        except (ValueError, KeyError, TypeError):
            return None

    def server_cost(self, pid: int | None) -> tuple[float, int] | None:
        return parse_cost(self.host.ssh(f"P={pid}; {COST_SCRIPT}")) if pid else None

    def client_thread_ns(self) -> dict[str, int]:
        return {tid: ns for tid, (ns, _, _) in parse_sample(local_sample(self.app.proc.pid))[0].items()}

    def shell_thread_ns(self) -> int:
        return self.client_thread_ns().get(str(self.app.proc.pid), 0)

    def wait_background_quiet(self, timeout: float = 30.0, window: float = 0.5, busy_ms: float = 10.0) -> float | None:
        """Waits until the client's threads other than the shell's (mirror-sync,
        index-watch, ...) spend at most `busy_ms` of CPU in a `window`: work left over
        from an earlier scenario then cannot land in the next one's numbers."""
        shell = str(self.app.proc.pid)

        def background_ns() -> int:
            return sum(ns for tid, ns in self.client_thread_ns().items() if tid != shell)
        t0 = time.monotonic()
        while time.monotonic() - t0 < timeout:
            before = background_ns()
            time.sleep(window)
            if (background_ns() - before) / 1e6 <= busy_ms:
                return time.monotonic() - t0
        return None

    def measure_live(self, name: str, work, quiet_first: bool = False) -> None:
        """CPU seconds both sides spend on `work()`, its wall time, and both sides'
        peak RSS after it, as INFO lines: the numbers a change to the sync, the
        watch or the terminal path moves. `shell` is the client's shell thread
        alone: the figure a budget on the terminal path is checked against, since
        the process total also counts whatever background sync overlaps the window."""
        if quiet_first:
            quiet = self.wait_background_quiet()
            if quiet is None:
                self.record(f"X.{name}-quiet", False, "the client's background threads stayed busy for 30 s")
                return
        pid = self.server_pid()
        client0, server0 = self.client_cost(), self.server_cost(pid)
        shell0 = self.shell_thread_ns()
        t0 = time.monotonic()
        detail = work() or ""
        wall = time.monotonic() - t0
        shell_cpu = (self.shell_thread_ns() - shell0) / 1e9
        client1, server1 = self.client_cost(), self.server_cost(self.server_pid())
        if not (client0 and client1 and server1):
            self.record(f"X.{name}-measured", False, f"a cost sample failed: {client0} {client1} {server1}")
            return
        # A server that started inside the window (the first sync) cost all it has.
        server_cpu = server1[0] - (server0[0] if server0 and self.server_pid() == pid else 0.0)
        self.info(f"X.{name}", f"{wall:.1f}s wall; cpu client={client1[0] - client0[0]:.2f}s "
                               f"shell={shell_cpu:.2f}s server={server_cpu:.2f}s; peak rss client={client1[1] // 1024} MB "
                               f"server={server1[1] // 1024} MB {detail}")

    def run_live_cost_after_open(self) -> None:
        app, host = self.app, self.host
        if not host.agents:
            host.install_agents()

        def churn():
            out = subprocess.run(host.ssh_command(f"python3 {host.agents} churn {host.root} 4 15"),
                                 capture_output=True, text=True, timeout=120).stdout
            # The client's share includes catching up after the agents stop.
            wait_for(lambda: not self.trees_equal()[2], 60, 1.0)
            return out.strip().splitlines()[-1] if out.strip() else ""
        self.measure_live("agent-churn", churn)
        host.reset()
        wait_for(lambda: not self.trees_equal()[2], 60, 1.0)

        marker = f"QA-FLOOD-{self.token}"

        def flood():
            app.send("term"); app.settle(1.0)
            app.send("type", f"seq 1 1000000; echo {marker}-$((40+2))"); app.send("key", "enter")
            got, dt = wait_for(lambda: f"{marker}-42" in self.app.query(
                "terminal-output", {"tab": len(self.app.query("terminals")) - 1, "pane": 0, "lines": 50}).get("text", ""),
                120, 0.5)
            return f"(6.9 MB of output; done={bool(got)})"
        self.measure_live("terminal-flood", flood, quiet_first=True)
        self.close_all_terminals()

    # ---- group L: the project opened again by the next launch ---------------------
    def run_relaunch(self) -> None:
        self.app.settle(1.0)
        msg, dt, ok = self.wait_ready(120)
        self.record("L.relaunch-reconnects", ok, f"{msg} after {dt:.1f}s")
        self.app.send("open", EDIT_FILE); self.app.settle(0.5)
        self.type_line(f"QA-RELAUNCH-{self.token}"); self.app.send("save")
        ok, dt = self.host_has(f"QA-RELAUNCH-{self.token}", 30)
        self.record("L.save-after-relaunch", bool(ok), f"{dt:.2f}s")
        self.app.check("L")

    def run_all(self) -> None:
        app, host, tok = self.app, self.host, self.token
        local_idle = self.measure_local_idle() if self.runs("W") else None
        if self.runs("X"):
            def first_sync():
                app.send("remote-open", f"{host.name}:{host.root}")
                result = self.wait_ready()
                wait_for(lambda: self.remote().get("filesPending", 1) == 0, 120, 0.5)
                return result
            first: list = []
            self.measure_live("first-sync", lambda: (first.append(first_sync()), "")[1])
            msg, dt, ok = first[0]
        else:
            app.send("remote-open", f"{host.name}:{host.root}")
            msg, dt, ok = self.wait_ready()
        for project in app.query("projects"):
            if project.get("host") == host.name:
                self.mirror = Path(project["root"])
        if self.runs("X") and self.mirror is not None:
            self.settle_quiet()
            self.info("X.heap-after-first-sync", self.heap_line())
        self.record("A.open-sync", ok and self.mirror is not None and self.mirror.exists(),
                    f"{msg} in {dt:.1f}s; mirror={self.mirror}")
        if self.mirror is None:
            return
        _, _, diff = self.trees_equal()
        self.record("A.tree-equal", not diff, f"differing: {sorted(diff)[:10]}")
        app.screenshot("A-ready"); app.check("A")

        if local_idle is not None:
            self.run_idle_cost(local_idle)

        if self.runs("X"):
            self.run_live_cost_after_open()

        if self.runs("R"):
            self.run_remote_menu()

        if any([self.runs(group) for group in ("B", "C", "D", "D2", "E")]):
            app.send("open", EDIT_FILE); app.settle(0.5)
        if self.runs("B"):
            tab = self.active_tab()
            self.record("B.open-tab", bool(tab and tab["path"].endswith(EDIT_FILE)), f"tab={tab}")
            self.type_line(f"QA-SAVE-{tok}"); reply = app.send("save")
            ok, dt = self.host_has(f"QA-SAVE-{tok}")
            self.record("B.save-reaches-host", bool(ok), f"save={reply}; on the host after {dt:.2f}s")
            tab = self.active_tab()
            self.record("B.tab-clean-after-save", bool(tab and not tab["dirty"]), f"tab={tab}")
            app.check("B")

        if self.runs("C"):
            host.ssh(f"cd {host.root} && sed -i '1i HOST-EDIT-{tok}' {EDIT_FILE}")
            ok, dt = self.mirror_has(EDIT_FILE, f"HOST-EDIT-{tok}")
            self.record("C.host-edit-reaches-mirror", bool(ok), f"{dt:.2f}s")
            app.settle(1.0)
            self.type_line(f"QA-AFTER-HOST-{tok}"); app.send("save")
            ok, dt = self.host_has(f"QA-AFTER-HOST-{tok}")
            content = host.file(EDIT_FILE)
            kept = [f"HOST-EDIT-{tok}"] + ([f"QA-SAVE-{tok}"] if self.runs("B") else [])
            self.record("C.buffer-reloaded-then-saved",
                        bool(ok) and all(line in content for line in kept),
                        f"host head {content.splitlines()[:3]} after {dt:.2f}s; "
                        f"notifs={[n['message'] for n in self.notifs()]}")
            app.check("C")

        if self.runs("D"):
            self.type_line(f"QA-DIRTY-{tok}")
            host.ssh(f"cd {host.root} && sed -i '1i HOST-CONFLICT-{tok}' {EDIT_FILE}")
            ok, dt = self.mirror_has(EDIT_FILE, f"HOST-CONFLICT-{tok}")
            self.record("D.host-edit-pulled-under-dirty-tab", bool(ok), f"{dt:.2f}s")
            app.settle(0.5)
            reply = app.send("save")
            self.record("D.save-refused-with-banner", not reply.get("ok") and "banner" in reply.get("error", ""),
                        f"save={reply}")
            app.screenshot("D-banner")
            reply = app.send("banner-action", "Compare"); app.settle(0.8)
            tabs = app.query("tabs")
            self.record("D.compare-opens-a-compare-tab",
                        reply.get("ok") and any(t.get("kind") == "compare" for t in tabs),
                        f"{reply} tabs={[(t.get('kind'), t.get('title')) for t in tabs]}")
            app.screenshot("D-compare")
            app.send("open", EDIT_FILE); app.settle(0.3)
            reply = app.send("banner-action", "Keep my edits")
            if reply.get("ok"):
                reply = app.send("save")
            ok, dt = self.host_has(f"QA-DIRTY-{tok}")
            content = host.file(EDIT_FILE)
            self.record("D.overwrite-pushes-mine",
                        reply.get("ok") and bool(ok) and f"HOST-CONFLICT-{tok}" not in content,
                        f"{reply} after {dt:.2f}s; head={content.splitlines()[:2]}")
            tab = self.active_tab()
            self.record("D.tab-clean-after-overwrite", bool(tab and not tab["dirty"]), f"tab={tab}")
            app.check("D")

        if self.runs("D2"):
            self.type_line(f"QA-DIRTY2-{tok}")
            host.ssh(f"cd {host.root} && sed -i '1i HOST-CONFLICT2-{tok}' {EDIT_FILE}")
            self.mirror_has(EDIT_FILE, f"HOST-CONFLICT2-{tok}"); app.settle(0.5)
            app.send("save")
            reply = app.send("banner-action", "Reload"); app.settle(0.8)
            text = (self.mirror / EDIT_FILE).read_text(errors="replace"); tab = self.active_tab()
            self.record("D2.reload-takes-host",
                        reply.get("ok") and f"HOST-CONFLICT2-{tok}" in text and f"QA-DIRTY2-{tok}" not in text
                        and bool(tab and not tab["dirty"]),
                        f"reload={reply} mirror head={text.splitlines()[:2]} tab={tab}")
            self.type_line(f"QA-POSTRELOAD-{tok}"); app.send("save")
            ok, dt = self.host_has(f"QA-POSTRELOAD-{tok}")
            self.record("D2.save-after-reload", bool(ok), f"{dt:.2f}s")
            app.check("D2")

        if self.runs("E"):
            app.send("remote-disconnect", host.name); app.settle(1.0)
            self.type_line(f"QA-OFFLINE-{tok}"); reply = app.send("save"); app.settle(1.0)
            tab = self.active_tab(); state = self.remote()
            self.record("E.offline-save-local",
                        bool(tab and not tab["dirty"]) and
                        f"QA-OFFLINE-{tok}" in (self.mirror / EDIT_FILE).read_text(errors="replace"),
                        f"save={reply} tab={tab}")
            self.record("E.unsent-push-reported",
                        state.get("unsentPushes") == 1 and state.get("state") in ("disconnected", "offline"),
                        f"remote={state}")
            reply = app.send("remote-reconnect", host.name)
            ok, dt = self.host_has(f"QA-OFFLINE-{tok}", 60)
            self.record("E.journal-flushed-on-reconnect", bool(ok), f"{reply} after {dt:.2f}s")
            msg, dt, ok = self.wait_ready(60)
            self.record("E.ready-again", ok, f"{msg} {dt:.1f}s")
            app.check("E")

        if self.runs("Q"):
            self.run_many_conflicts()

        if self.runs("U"):
            self.run_blocked_save()

        if self.runs("F"):
            self.run_link_death()

        if self.runs("Z"):
            self.run_fault_matrix()

        if self.runs("ZN"):
            self.run_notes_fault_matrix()

        if self.runs("NC"):
            self.run_notes_two_clients()

        if self.runs("WN"):
            self.run_notes_cost()
        if self.runs("WL"):
            self.run_notes_first_link()

        if self.runs("G"):
            # Terminal > New in the remote project runs on its host. The host's own
            # name, not the ssh alias (they differ for a config alias).
            hostname = host.ssh("hostname").strip()
            reply = app.send("term"); app.settle(2.5)
            app.send("type", "echo QA-TERM-$(hostname)"); app.send("key", "enter")
            out, dt = wait_for(lambda: (lambda o: o if f"QA-TERM-{hostname}" in o.get("text", "") else None)(
                app.query("terminal-output")), 20, 0.5)
            self.record("G.host-terminal", out is not None, f"{reply} {dt:.2f}s")
            # A program in the host's terminal reports through OSC 7501: the record
            # crosses the wire and is listed as a remote agent that needs the user.
            app.send("type", "printf '\\033]7501;state=blocked:kind=question:app=qa-host-agent\\007'")
            app.send("key", "enter")
            agent, dt = wait_for(lambda: next((p for p in app.query("ui").get("agents", [])
                                               if p.get("remote") and p.get("needsYou")), None), 20, 0.5)
            self.record("G.host-agent", agent is not None, f"{dt:.2f}s {json.dumps(app.query('ui').get('agents'))[:200]}")
            app.send("type", "printf '\\033]7501;state=clear\\007'"); app.send("key", "enter")
            app.screenshot("G-terminal")
            # Remote: Open Local Terminal runs HERE. The loopback host is this machine,
            # so the hostname cannot tell them apart: the app's isolated config
            # directory can -- only a shell started by the app inherits it.
            marker = app.env["XDG_CONFIG_HOME"]
            reply = app.send("remote-local-terminal"); app.settle(1.5)
            app.send("type", "echo QA-LOCAL-$XDG_CONFIG_HOME"); app.send("key", "enter")
            out, dt = wait_for(lambda: (lambda o: o if f"QA-LOCAL-{marker}" in o.get("text", "") else None)(
                app.query("terminal-output")), 20, 0.5)
            self.record("G.local-terminal", bool(reply.get("ok")) and out is not None, f"{reply} {dt:.2f}s")
            app.screenshot("G-local-terminal"); app.check("G")

        if self.runs("O"):
            self.run_mouse_owner_tui()

        if self.runs("H"):
            # The bundled cpp-lsp plugin registers clangd; the isolated config starts empty.
            self.load_plugin(REPO / "plugins" / "cpp-lsp", "H.cpp-lsp-plugin-loaded")
            host.ssh(f"mkdir -p {host.root}/qa && printf 'static int helper(int x) {{\\n  return x + 1;\\n}}\\n"
                     f"\\nint main(void) {{\\n  return helper(41);\\n}}\\n' > {host.root}/qa/qa_gd.c")
            ok, dt = self.mirror_has("qa/qa_gd.c", "helper(41)", 20)
            self.record("H.host-created-file-reaches-mirror", bool(ok), f"{dt:.2f}s")
            app.send("open", "qa/qa_gd.c"); app.settle(4.0)
            app.send("goto", "6:12"); reply = app.send("goto-definition")
            tab, dt = wait_for(lambda: (lambda t: t if t and t["cursorLine"] == 1 else None)(self.active_tab()), 30, 0.5)
            self.record("H.goto-definition-on-host", tab is not None,
                        f"gd={reply} {dt:.1f}s tab={tab or self.active_tab()}; "
                        f"host clangd processes={host.ssh('pgrep -c clangd').strip()}")
            app.screenshot("H-gotodef"); app.check("H")

        if self.runs("I"):
            app.send("sidebar-show", "git"); app.settle(1.0)
            host.ssh(f"cd {host.root} && git checkout -q -b qa-branch-{tok}"); app.settle(3.0)
            app.screenshot("I-git-branch"); app.send("git-refresh"); app.settle(2.0)
            host.ssh(f"cd {host.root} && git checkout -q - && git branch -q -D qa-branch-{tok}"); app.settle(2.0)
            self.record("I.branch-switch-survived", app.alive(), f"notifs={[n['message'] for n in self.notifs()]}")
            app.check("I")

        if self.runs("J"):
            if not host.agents:
                host.install_agents()
            app.send("open", EDIT_FILE); app.settle(0.5)
            app.send("split-right", "README.md"); app.settle(0.5)  # a second pane repaints too
            app.send("focus-group-left"); app.settle(0.2)
            churn = subprocess.Popen(host.ssh_command(f"python3 {host.agents} churn {host.root} 4 25"),
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            saves, latencies = 0, []
            for i in range(8):
                self.type_line(f"QA-CHURN-{tok}-{i}"); app.send("save")
                ok, dt = self.host_has(f"QA-CHURN-{tok}-{i}", 20)
                latencies.append(round(dt, 2)); saves += bool(ok)
                app.send("sidebar-show", "files"); app.settle(0.3); app.send("sidebar-show", "search"); app.settle(0.3)
            out, _ = churn.communicate(timeout=120)
            self.info("J.churn", out.strip().splitlines()[-1] if out.strip() else "")
            self.record("J.saves-under-churn", saves == 8, f"{saves}/8 reached the host; latencies {latencies}")
            res, dt = wait_for(lambda: (lambda r: r if not r[2] else None)(self.trees_equal()), 30, 2.0)
            if res is None:
                _, _, diff = self.trees_equal()
                sides = {rel: self.both_sides(rel) for rel in sorted(diff)[:3]}
                status = self.remote()
                late, late_dt = wait_for(lambda: (lambda r: r if not r[2] else None)(self.trees_equal()), 180, 3.0)
                after = "converged %.0fs later" % late_dt if late is not None else "still differs 180s later"
                self.record("J.tree-equal-after-churn", False,
                            f"{len(diff)} differ: {sorted(diff)[:15]}; {after}; remote={status}; sides={sides}")
            else:
                self.record("J.tree-equal-after-churn", True, f"consistent {dt:.1f}s after the agents stopped")
            # A file git tracks though .gitignore matches it (a force-added fixture, a
            # committed config): the host's watch drops its events, so only the poll
            # sees an edit. Unpolled, the mirror kept its first copy for good and J's
            # tree check failed whenever an agent edited a fuzz corpus file (2026-12-14).
            kept = f"qa/kept-{tok}.log"
            host.ssh(f"mkdir -p {host.root}/qa && printf 'kept-*.log\\n' > {host.root}/qa/.gitignore && "
                     f"echo base > {host.root}/{kept} && cd {host.root} && git add -f {kept}")
            first, _ = self.mirror_has(kept, "base", 30)
            host.ssh(f"echo HOST-KEPT-{tok} >> {host.root}/{kept}")
            ok, dt = self.mirror_has(kept, f"HOST-KEPT-{tok}", 30)
            self.record("J.ignored-tracked-file-follows-the-host", bool(first) and bool(ok),
                        f"first copy={bool(first)}; the host's edit {dt:.1f}s")
            tab = self.active_tab()
            self.record("J.tab-clean", bool(tab and not tab["dirty"]), f"tab={tab}")
            app.screenshot("J-after-churn"); app.send("focus-group-right"); app.send("close-group"); app.check("J")

        if self.runs("K"):
            # The git view against the host's repository: the saved edit is a
            # change there, `s` stages it on the host, the commit workflow commits it.
            app.send("open", EDIT_FILE); app.settle(0.3)
            self.type_line(f"QA-GIT-{tok}"); app.send("save")
            self.host_has(f"QA-GIT-{tok}")
            app.send("sidebar-show", "git"); app.send("git-refresh"); app.settle(1.5)
            row, dt = wait_for(lambda: self.git_row_in_section("Unstaged", EDIT_FILE), 20, 0.5)
            self.record("K.change-listed", row is not None, f"{dt:.1f}s rows={[e['name'] for e in app.elements('row', prefix='row:git/')][:6]}")
            if row is not None:
                # Stage from the row's menu: bare letters in the list navigate by
                # name now (TD-2026-10-16-350), so `s` no longer stages.
                app.click(*app.center(row), button=3); app.settle(0.3)
                stage = app.wait_for("menu-item:context/Stage", 5.0)
                app.click(*app.center(stage))
                status, dt = wait_for(lambda: (lambda o: o if o.startswith("M ") else None)(
                    host.ssh(f"cd {host.root} && git --no-optional-locks status --porcelain -- {EDIT_FILE}")),
                    20, 0.5)
                # The probe takes no optional lock: a plain `git status` refreshes
                # the index under index.lock, and the app's `git add`, still
                # crossing the slow link, failed on it (one pass in three, from
                # 2026-11-19). The app's toast now says git's own words.
                why = "" if status is not None else (
                    f"; said={[n['message'] for n in self.recent_notifs()][-3:]}"
                    f"; git output={self.git_output()}; host locks="
                    + host.ssh(f"cd {host.root} && ls .git/*.lock 2>/dev/null; true").split().__repr__())
                self.record("K.stage-on-host", status is not None, f"{dt:.1f}s porcelain={status!r}{why}")
                # Commit is enabled once the git view has the staged state back,
                # a round trip later over a slow link.
                wait_for(lambda: app.element("button:git/commit").get("enabled", True) or None, 20, 0.3)
                app.click_named("button:git/commit")
                confirm = app.wait_for("field:git/body", 5.0) and app.wait_for("button:git/commit", 1.0)
                app.send("type", f"qa remote commit {tok}")
                if confirm is not None:
                    app.click(*app.center(confirm))

                def committed() -> str | None:
                    """The host's new commit. An untracked file an earlier group left
                    there (Q's second conflict file) asks before committing without it."""
                    for anyway in app.elements("button", prefix="button:prompt/Commit Anyway"):
                        app.click(*app.center(anyway))
                    line = host.ssh(f"cd {host.root} && git log --oneline -1")
                    return line if f"qa remote commit {tok}" in line else None
                head, dt = wait_for(committed, 30, 0.5)
                self.record("K.commit-on-host", head is not None, f"{dt:.1f}s head={head!r}")
            app.check("K")
        if self.runs("M"):
            # Project search over the mirror finds a file the host just created.
            host.ssh(f"mkdir -p {host.root}/qa && printf 'needle-{tok} here\\n' > {host.root}/qa/needle.txt")
            self.mirror_has("qa/needle.txt", f"needle-{tok}", 20)
            app.send("project-search", f"needle-{tok}")
            rows, dt = wait_for(lambda: [e["name"] for e in app.elements("row", prefix="row:search/")] or None, 20, 0.5)
            self.record("M.search-finds-host-file", bool(rows) and any("needle.txt" in r for r in rows), f"{dt:.1f}s rows={rows}")
            app.send("key", "escape"); app.check("M")
        if self.runs("N"):
            # Tree operations on the mirror reach the host: a new file, a rename, a delete.
            app.send("tab", f"qa/made-{tok}.txt"); app.send("type", "made here\n"); app.send("save")
            made, dt = wait_for(lambda: "made here" in host.file(f"qa/made-{tok}.txt"), 20, 0.5)
            self.record("N.new-file-reaches-host", bool(made), f"{dt:.1f}s")
            # Opening the file makes it the tree's selection (the tree follows the
            # active file); a buffer saved for the first time is not revealed by itself.
            app.send("open", f"qa/made-{tok}.txt"); app.settle(0.5)
            app.send("sidebar-show", "tree"); app.send("focus", "sidebar"); app.settle(0.5)
            selected = [e["name"] for e in app.elements("row", prefix="row:tree/") if e.get("selected")]
            self.record("N.tree-selects-the-file", selected == [f"row:tree/made-{tok}.txt"], f"selected={selected}")
            app.send("key", "F2"); app.settle(0.4)
            app.send("key", "ctrl+a"); app.send("type", f"renamed-{tok}.txt"); app.send("key", "enter")
            renamed, dt = wait_for(lambda: "made here" in host.file(f"qa/renamed-{tok}.txt"), 20, 0.5)
            self.record("N.rename-reaches-host", bool(renamed), f"{dt:.1f}s ls={host.ssh(f'ls {host.root}/qa')!r}")
            app.send("focus", "sidebar"); app.settle(0.3)
            app.send("key", "Delete"); app.settle(0.4); app.send("key", "enter")
            gone, dt = wait_for(lambda: f"renamed-{tok}" not in host.ssh(f"ls {host.root}/qa"), 20, 0.5)
            state = self.remote()
            self.record("N.delete-reaches-host", bool(gone) or state.get("heldDeletes", 0) > 0,
                        f"{dt:.1f}s held={state.get('heldDeletes')} ls={host.ssh(f'ls {host.root}/qa')!r}")
            app.check("N")
        if self.runs("Y"):
            self.run_tree_conflicts()
        if self.runs("TF"):
            self.run_folder_operations()
        if self.runs("TH"):
            self.run_tools_on_host()
        if self.runs("TS"):
            self.run_status_table()
        if self.runs("TG"):
            self.run_output_outruns_link()
        if self.runs("T"):
            self.run_terminal_restore()
        if self.runs("V"):
            self.run_host_view()
        if self.runs("S"):
            self.run_handoff()
        if self.runs("P"):
            # The remote commands no other scenario runs, each with what it answers
            # and, where one is cheap, a receipt: Remove Mirror stays out (L relaunches
            # on the mirror) and Resolve needs a conflict (D/D2 make theirs by banner).
            reply = app.send("remote-status")
            self.record("P.status", bool(reply.get("ok")), f"reply={reply}")
            reply = app.send("remote-show-log", host.name)
            # The log is fetched from the host first: a round trip before it shows.
            shown, _ = wait_for(lambda: (lambda s: s if "remote" in s.lower() else None)(
                app.query("output").get("shown", "")), 10, 0.2)
            shown = shown or app.query("output").get("shown", "")
            self.record("P.show-log", bool(reply.get("ok")) and "remote" in shown.lower(),
                        f"reply={reply} shown={shown!r}")
            reply = app.send("remote-copy-command", host.name, "ssh")
            app.send("tab"); app.settle(0.3); app.send("paste"); app.settle(0.3)
            pasted = app.text()
            app.send("undo")
            self.record("P.copy-command", bool(reply.get("ok")) and "ssh" in pasted and host.name in pasted,
                        f"reply={reply} pasted={pasted[:120]!r}")
            port = "48231"
            reply = app.send("remote-forward-port", port, host.name)
            self.record("P.forward-port", bool(reply.get("ok")), f"reply={reply}")
            reply = app.send("remote-unforward-port", port, host.name)
            self.record("P.unforward-port", bool(reply.get("ok")), f"reply={reply}")
            host.ssh(f"cd {host.root} && echo HOST-CHANGE-{tok} >> {EDIT_FILE}")
            self.mirror_has(EDIT_FILE, f"HOST-CHANGE-{tok}")
            reply = app.send("remote-changes")
            self.record("P.changes", bool(reply.get("ok")), f"reply={reply}")
            reply = app.send("remote-clear-changes")
            self.record("P.clear-changes", bool(reply.get("ok")), f"reply={reply}")
            reply = app.send("remote-apply-deletes")
            self.info("P.apply-deletes", f"reply={reply}")
            self.new_terminal(f"echo QA-P-{tok}")

            def live_shells() -> list[dict]:
                return [t for t in self.host_status().get("terminals", [])
                        if not t.get("exited") and int(t.get("pid", 0)) > 0]

            running, _ = wait_for(lambda: live_shells() or None, 30, 0.3)
            epoch = self.host_status().get("daemon_epoch")

            def ask_to_stop(step: str) -> tuple[dict, dict | None]:
                reply = app.send("remote-stop-server", host.name)
                prompt, _ = wait_for(lambda: app.ui().get("prompt"), 5, 0.2)
                self.record(f"P.{step}-asks-what-it-ends",
                            bool(running) and bool(reply.get("ok")) and prompt is not None
                            and prompt.get("title") == f"Stop the microide server on {host.name}?"
                            and str(prompt.get("message", "")).startswith("This ends "),
                            f"running={running} reply={reply} prompt={prompt}")
                return reply, prompt

            reply, prompt = ask_to_stop("cancel")
            if prompt is not None:
                app.key("Escape"); app.settle(0.5)
            pids = sorted(int(t["pid"]) for t in running or [])
            alive = self.host.ssh(" && ".join(f"kill -0 {pid}" for pid in pids) + " && echo alive") if pids else ""
            self.record("P.cancel-keeps-the-server-and-its-shells",
                        app.ui().get("prompt") is None and self.host_status().get("daemon_epoch") == epoch
                        and sorted(int(t["pid"]) for t in live_shells()) == pids and "alive" in alive,
                        f"prompt={app.ui().get('prompt')} epoch {epoch} -> {self.host_status().get('daemon_epoch')} "
                        f"shells {pids} -> {[t['pid'] for t in live_shells()]} ({alive.strip()!r})")
            reply, prompt = ask_to_stop("stop")
            if prompt is not None:
                app.click_named("button:prompt/Stop Server"); app.settle(0.5)
            stopped, _ = wait_for(lambda: (self.remote().get("state") == "disconnected"
                                           and not self.host_status().get("daemon_epoch")) or None, 30, 0.5)
            seen_states: set[str] = set()
            if stopped:
                deadline = time.time() + 6
                while time.time() < deadline:
                    seen_states.add(str(self.remote().get("state")))
                    time.sleep(0.5)
            self.record("P.stop-server-stays-disconnected-until-reconnect",
                        bool(stopped) and seen_states == {"disconnected"}
                        and not self.host_status().get("daemon_epoch"),
                        f"stopped={bool(stopped)} states over 6 s {sorted(seen_states)} "
                        f"server={self.host_status().get('daemon_epoch')}")
            reply2 = app.send("remote-reconnect", host.name)
            msg, dt, ready = self.wait_ready(120)
            restarted = self.host_status().get("daemon_epoch")
            self.record("P.stop-server-then-reconnect",
                        ready and app.ui().get("prompt") is None and bool(restarted) and restarted != epoch,
                        f"epoch {epoch} -> {restarted} reconnect={reply2} {msg} after {dt:.1f}s")
            app.check("P")
        self.info("notifications-at-end", str([(n["key"], n["message"]) for n in self.notifs()]))


class Played(NamedTuple):
    results: list[tuple[str, str, str]]
    apps: list[q.App]

    def findings(self) -> list[q.Finding]:
        return [finding for app in self.apps for finding in app.findings]


def play(host: Host, selection: Selection, out: Path, server: str, binary: Path | None = None,
         keep_home: bool = True, header: dict | None = None) -> Played:
    """The selected groups against `host`, whose repository is reset before and
    after. `keep_home`: the app keeps the caller's HOME, which a real host's ssh
    keys need. `header`: what a finding's replay record says of the run."""
    print("host reset:", host.reset())
    fixture = q.make_fixture(out / "fixture")
    env = {"MICROIDE_SERVER_BINARY": server}
    # The redraw verifier renders every partial frame twice and allocates a full
    # frame's pixels each time: on by default (stale paint is a finding here too),
    # but it inflates every memory figure W and X report -- ~9 MB of the heap's free
    # list after a first sync. MQA_REMOTE_MEASURE=1 turns it off for a memory read.
    if os.environ.get("MQA_REMOTE_MEASURE") == "1":
        env["MICROIDE_QA_VERIFY_REDRAW"] = "0"
    ssh_args = ["--set", "remote.ssh_command", f"ssh -F {host.ssh_config}"] if host.ssh_config else []
    launch = dict(binary=binary, keep_home=keep_home, extra_args=ssh_args)
    played = Played([], [])
    # The mirror must survive the first app's exit for L: its data is kept outside
    # the work tree the app's exit removes.
    homes = out / "homes"
    lasting = {}
    if selection.runs("L"):
        for name in ("data", "config", "state"):
            (homes / name).mkdir(parents=True, exist_ok=True)
            lasting[f"XDG_{name.upper()}_HOME"] = str(homes / name)
    try:
        with q.App.launch(project=fixture, shots=out / "shots", extra_env={**env, **lasting}, **launch) as app:
            app.replay_header = dict(header or {})
            played.apps.append(app)
            suite = Suite(app, host, selection)
            # Its own homes (App.launch makes a work dir per instance): its own
            # mirror and connection to the same host server.
            suite.second_app = dict(project=fixture, shots=out / "shots-second", extra_env=env, **launch)
            suite.run_all()
            played.results.extend(suite.results)
        if selection.runs("L") and suite.mirror is not None:
            with q.App.launch(project=suite.mirror, shots=out / "shots", extra_env={**env, **lasting},
                              **launch) as again:
                again.replay_header = dict(header or {})
                played.apps.append(again)
                relaunched = Suite(again, host, selection)
                relaunched.mirror = suite.mirror
                relaunched.run_relaunch()
                played.results.extend(relaunched.results)
    finally:
        shutil.rmtree(homes, ignore_errors=True)
        print("host reset:", host.reset())
        if host.agents:
            host.ssh(f"rm -rf {os.path.dirname(host.agents)}")
    return played


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenarios", nargs="*", help="letters to run (default: all)")
    parser.add_argument("--except", dest="excluded", nargs="+", default=[], help="letters to leave out")
    parser.add_argument("--host", default=os.environ.get("MQA_REMOTE_HOST"))
    parser.add_argument("--root", default=os.environ.get("MQA_REMOTE_ROOT"))
    parser.add_argument("--base", default=os.environ.get("MQA_REMOTE_BASE"))
    parser.add_argument("--out", default=None)
    args = parser.parse_args()
    if not args.host or not args.root:
        print("remote suite not run: set MQA_REMOTE_HOST and MQA_REMOTE_ROOT (an ssh host and a git "
              "repository on it)")
        return 0
    out = Path(args.out or f"/tmp/mqa-remote-{time.strftime('%Y%m%d-%H%M%S')}")
    out.mkdir(parents=True, exist_ok=True)
    server = os.environ.get("MICROIDE_SERVER_BINARY") or str(REPO / "build/server-x86_64/microide/microide-server")
    if not Path(server).exists():
        print(f"no static server at {server} (tools/build-server.sh x86_64, or set MICROIDE_SERVER_BINARY)")
        return 1
    check_name = os.environ.get("MQA_REMOTE_CHECK_HOST") or args.host
    # One suite per host repository at a time: each run resets the host's repo and
    # edits it, so two at once -- a second lane, a bisect beside a lane -- failed
    # each other's checks with files "deleted on the host" mid-scenario. Keyed by
    # the machine the repo is on (qa-slow is qa-local behind a delay) and the root.
    lock_key = hashlib.sha256(f"{check_name}:{args.root}".encode()).hexdigest()[:16]
    lock_dir = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "microide-qa"
    lock_dir.mkdir(parents=True, exist_ok=True)
    host_lock = open(lock_dir / f"remote-suite-{lock_key}.lock", "w")  # held until exit
    try:
        fcntl.flock(host_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        print(f"another remote suite is using {args.host}:{args.root}; waiting for it", flush=True)
        fcntl.flock(host_lock, fcntl.LOCK_EX)
    host = Host(args.host, args.root, args.base, os.environ.get("MQA_SSH_CONFIG"), check_name)
    selection = Selection(set(args.scenarios), set(args.excluded))
    played = play(host, selection, out, server)
    findings = played.findings()
    print("\n==== RESULTS")
    for name, status, detail in played.results:
        print(f"{status:5} {name}: {detail[:240]}")
    for name in selection.never_asked():
        print(f"no scenario group is called {name}")
    failed = [r for r in played.results if r[1] == "FAIL"]
    print(f"==== {len(failed)} failed, {len([f for f in findings if f.kind != 'expect'])} oracle findings; "
          f"output in {out}")
    for finding in findings:
        if finding.kind != "expect":
            print("  finding:", finding.kind, finding.detail[:200], finding.screenshot or "")
    return 1 if failed or selection.never_asked() or any(f.kind != "expect" for f in findings) else 0


if __name__ == "__main__":
    sys.exit(main())
