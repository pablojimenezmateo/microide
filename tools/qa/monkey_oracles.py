"""The monkey's oracles beyond the App's always-on ones (safety-plan W1.3, W4).

Each takes the App and returns findings as (kind, message) pairs; the monkey
records them through App.report so they carry the same evidence directory.

* DataOracle -- the bytes on disk. A clean editor document's file holds exactly
  what a save would write (the `documents` query's SHA-256). Around a kill -9 and
  relaunch: every dirty document comes back dirty with the same content, every
  clean file is untouched, and the new process leaves no save temporary behind.
* UndoAlgebra -- sampled: k undos then k redos give back the same text.
* ResourceOracle -- descriptors, threads, child processes and RSS from /proc;
  growth past a budget over a run is a leak.
* Liveness -- every control answer within a budget (the TD-433 class).
"""

from __future__ import annotations

import ast

import collections
import contextlib
import functools
import glob
import hashlib
import json
import os
import random
import re
import shutil
import time
from pathlib import Path
from typing import Any, Callable

import microide_qa as q
import thread_cost

STAGING_MARKER = ".microide-staging."  # util::kTemporaryStagingMarker
FILE_WRITE_WAIT_S = 5.0
FILE_READ_WAIT_S = 10.0
# How long the crash-safety flush may take to stage unsaved buffers once edits
# are quiet: CrashSafetyFlushSchedule::kQuietMs (2.5 s) plus a margin for the write.
CRASH_SAFETY_QUIET_S = 3.5
# The longest a quiet app may take to report its unsaved buffers staged (the
# `persistence` query) before the kill oracle calls the flush missing. Generous:
# under a loaded soak the wake, the encode and the fsync all queue behind others.
CRASH_SAFETY_STAGED_LIMIT_S = 20.0
# How long a trigger is given to reach its boundary: the flush's quiet and then
# some (how much more no test can tell).
POINT_KILL_WAIT_S = CRASH_SAFETY_QUIET_S + 8.0  # pragma: no mutate


def _forget_files_of(disk_before: dict[str, str | None], paths: set[str]) -> None:
    """Drops from `disk_before` every path that reaches the same file as one of
    `paths` (by the file it resolves to): a save through a link changes the file
    behind it, which a clean tab can show under its own name -- the crash point's
    edit, autosaved through link-to-crlf.txt, read as crlf.txt "changed on disk,
    and nothing saved it" (soak be74f3e72707)."""
    files = {os.path.realpath(path) for path in paths}
    for path in [path for path in disk_before if os.path.realpath(path) in files]:
        del disk_before[path]


_WRITE_LOGGED = re.compile(r"^microide buffer-io: write path=(.+?) doc=\S+ rev=\S+ dirty=\d bytes=\d+ "
                           r"sha=([0-9a-f]+)", re.MULTILINE)


_WRITING_LOGGED = re.compile(r"^microide buffer-io: writing path=(.+?) doc=\S+ rev=\S+ dirty=\d bytes=\d+ "
                             r"sha=([0-9a-f]+)", re.MULTILINE)


def _writings_logged(log: str) -> dict[str, set[str]]:
    """The bytes the app logged it was ABOUT to write, per file (sha256 prefixes):
    what a save killed part-way may have left in place of the old content."""
    found: dict[str, set[str]] = {}
    for match in _WRITING_LOGGED.finditer(log):
        found.setdefault(match.group(1), set()).add(match.group(2))
    return found


def _writes_logged(log: str) -> dict[str, str]:
    """The files the app logged saving in `log`, each with the sha256 prefix of
    what it wrote (the last write of a path wins)."""
    return {match.group(1): match.group(2) for match in _WRITE_LOGGED.finditer(log)}


def _trace_field(line: str, key: str) -> str:
    """The value after the first `key` of a trace line, up to the next space."""
    return (line.partition(key)[2].split() or [""])[0]


def _rule_site(rule: str) -> str:
    """The crash site a crash-points rule (`[action:]site[@file][#nth]`) names."""
    after_action = rule.partition(":")[2] if ":" in rule else rule
    return after_action.partition("@")[0].partition("#")[0]


def _past(deadline: float) -> bool:
    """The monotonic clock has reached `deadline` (a wait's end; whether the
    instant itself counts no test can tell)."""
    return time.monotonic() >= deadline  # pragma: no mutate


def _await(app: Any, seconds: float, done: Callable[[], bool]) -> bool:
    """Whether `done` came true within `seconds` (a slow run's are longer)
    while the app lived."""
    end = time.monotonic() + seconds * q.SLOW_FACTOR
    while True:
        if done():
            return True
        if _past(end) or not app.alive():
            return False
        time.sleep(0.2)  # pragma: no mutate


def _sha256_file(path: Path) -> str | None:
    try:
        if not path.is_file():
            return None
        return hashlib.sha256(path.read_bytes()).hexdigest()
    except OSError:
        return None




def _doc_key(doc: dict[str, Any]) -> tuple[str, str]:
    """A document across a relaunch: its path, or an untitled buffer's title --
    within its project, since each project numbers its own Untitled-N."""
    return (str(doc.get("project") or ""), str(doc.get("path") or doc.get("title")))  # pragma: no mutate

def _buffer_key(doc: dict[str, Any]) -> tuple[tuple[str, str], bool]:
    """A buffer across a relaunch: a merge's result and its file's own buffer
    are two texts on one path."""
    return _doc_key(doc), doc.get("surface") == "merge"


def _by_buffer(docs: list[dict[str, Any]]) -> dict[tuple[tuple[tuple[str, str], bool], int], dict[str, Any]]:
    """One listing's buffers, each under its own key: two merges of one file,
    in two panes, are two texts, told apart by their order in the listing."""
    seen: collections.Counter[tuple[tuple[str, str], bool]] = collections.Counter()
    buffers = {}
    for doc in docs:
        key = _buffer_key(doc)
        buffers[key, seen[key]] = doc
        seen[key] += 1
    return buffers


def _back_of(doc: dict[str, Any], docs: list[dict[str, Any]]) -> dict[str, Any] | None:
    """What `doc` came back as among `docs`: itself, or, for a merge's result
    whose merge is not kept, its file's buffer. Of several merges of one file,
    the one that holds its text."""
    key, merge = _buffer_key(doc)
    back = [d for d in docs if _buffer_key(d) == (key, merge)] or [d for d in docs if _buffer_key(d) == (key, False)]
    return next((d for d in back if d.get("sha256") == doc.get("sha256")), back[-1] if back else None)


def _logged_history(app: Any, prefix: str, path: str, keep: int = 200) -> list[str]:
    """The app log's `prefix` lines about `path` (a ` path=<path> ` field), across
    the run's launches, newest last: what a trace flag recorded for one file."""
    return _logged_lines(app, prefix, f" path={path} ", keep)


def _logged_lines(app: Any, prefix: str, marker: str, keep: int) -> list[str]:
    """The app log's lines that hold both `prefix` and `marker`, across the run's
    launches, newest last."""
    work = getattr(app, "work", None)
    logs = sorted(Path(work).glob("microide*.log"), key=lambda p: p.stat().st_mtime) if work else []
    found: list[str] = []
    for log in logs:
        try:
            text = log.read_text(errors="replace")
        except OSError:
            continue
        found += [f"{log.name}: {line}" for line in text.splitlines() if prefix in line and marker in line]
    return found[-keep:]


def terminal_origins(log_text: str, alive: set[int], binary: Path | None = None) -> str:
    """Which code started each terminal shell still alive, from the app log's
    MICROIDE_TRACE_TERMINAL_LIFE lines: the alive pids grouped by the stack of
    their pty backend's start, each saying whether that backend was ever
    stopped. A leak finding counted the shells; this names the path that made
    the backends nobody stopped (soak 2d33d0bc377e)."""
    starts: dict[int, list[str]] = {}  # pid -> stack lines
    stopped: set[int] = set()
    current: list[str] | None = None
    for line in log_text.splitlines():
        if current is not None and line.startswith("  #"):
            current.append(line)
            continue
        current = None
        match = re.match(r"microide terminal-life: (\S+) pid=(-?\d+)", line)
        if match is None:
            continue
        event, pid = match.group(1), int(match.group(2))
        if event == "start":
            current = []
            starts[pid] = current
            stopped.discard(pid)
        elif event == "stop":
            stopped.add(pid)
    groups: dict[tuple[str, ...], list[str]] = collections.defaultdict(list)
    unknown = sorted(pid for pid in alive if pid not in starts)
    for pid in sorted(alive & starts.keys()):
        fate = "stopped, still alive" if pid in stopped else "never stopped"
        groups[tuple(starts[pid])].append(f"{pid} ({fate})")
    out = []
    for stack, pids in sorted(groups.items(), key=lambda item: -len(item[1])):
        out.append(f"{len(pids)} alive shell(s) started here: {' '.join(pids[:20])}"
                   + (" ..." if len(pids) > 20 else ""))
        if binary is not None:
            block = "\n".join(["microide terminal-life: start", *(re.sub(r"^\s*#\d+\s+", "", line) for line in stack)])
            out.append(q.symbolize_backtrace(block, binary).rstrip())
        else:
            out += list(stack)
    if unknown:
        out.append(f"{len(unknown)} alive child(ren) with no traced start: {' '.join(map(str, unknown[:20]))}")
    return "\n".join(out) + "\n" if out else ""


def _result_beside_its_files_buffer(doc: dict[str, Any], docs: list[dict[str, Any]]) -> bool:
    """Whether `doc` is a merge's unsaved result for a file whose own buffer (an
    editor's, a diff's side) also holds unsaved text. The session keeps the
    file's buffer on the file and brings the result back in an Untitled tab
    (soak 02922e8eed90): one path, two texts, and one buffer per path."""
    return doc.get("surface") == "merge" and any(
        other.get("surface") != "merge" and other.get("dirty") and _doc_key(other) == _doc_key(doc)
        for other in docs)


def _result_beside_another_result(doc: dict[str, Any], docs: list[dict[str, Any]]) -> bool:
    """Whether `doc` is a merge's unsaved result for a file another merge (the
    same conflict, opened in a second pane) holds its own unsaved result for.
    The session keeps one of them on the file and brings every other back in an
    Untitled tab: one path, several texts, and one buffer per path."""
    return doc.get("surface") == "merge" and any(
        other is not doc and other.get("surface") == "merge" and other.get("dirty") and
        _doc_key(other) == _doc_key(doc) for other in docs)


class DataOracle:
    """The data-loss oracle. Stateless between checks except for the snapshot a
    kill -9 compares against."""

    def __init__(self, app: q.App):
        self.app = app
        # The sha256 of the file a point kill's save trigger was about to write,
        # before it wrote: one of the two contents the file may hold afterwards.
        self.saved_file_before: str | None = None
        # Files for the evidence directory of the finding the last check made:
        # {file name: bytes}. The monkey writes them next to FINDING.md, so a
        # mismatch that does not replay still says how the two sides differ.
        self.evidence: dict[str, bytes] = {}
        self.untitled_evidence: dict[str, bytes] = {}
        # The `persistence` query's last answer to wait_staged: kept with the
        # kill's documents (kill-documents.json), so a flush that never staged
        # says whether it stayed armed, unsettled or failing.
        self.last_staging: dict[str, Any] = {}
        # How each kill at a named crash point ended, for the run's summary:
        # `hit:<site>` (the app killed itself there) or `missed` (the trigger
        # passed no such boundary). An oracle that only ever missed checked
        # nothing new.
        self.point_outcomes: collections.Counter[str] = collections.Counter()
        self.known_points: set[tuple[str, str]] = set()
        self._opened = 0

    def documents(self, all_projects: bool = False) -> list[dict[str, Any]]:
        """The open documents: the active project's, or with `all_projects` every
        open project's, each then naming its `project` and whether it is `active`."""
        try:
            answer = self.app.query("documents", {"all": True} if all_projects else None)
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return []
        return answer if isinstance(answer, list) else []

    @staticmethod
    def _comparable(doc: dict[str, Any]) -> bool:
        # A file that loaded with mixed endings saves normalized: its clean buffer
        # does not claim to be byte-identical to the disk.
        return bool(doc.get("path")) and not doc.get("mixedLineEndings") and not doc.get("readOnly")

    def clean_mismatches(self, docs: list[dict[str, Any]]) -> dict[str, tuple[str, str]]:
        """{path: (buffer sha, disk sha)} for clean documents whose file differs."""
        out = {}
        for doc in docs:
            if doc.get("dirty") or not self._comparable(doc):
                continue
            disk = _sha256_file(Path(doc["path"]))
            if disk is not None and disk != doc.get("sha256"):
                out[doc["path"]] = (doc.get("sha256", ""), disk)
        return out

    def check_untitled_names(self, docs: list[dict[str, Any]] | None = None) -> list[tuple[str, str]]:
        """Two different unsaved buffers of one project under one Untitled-N name.
        Each untitled buffer has a number of its own (a split shows ONE buffer in
        two panes, same text): a duplicate is the editor's own bookkeeping going
        wrong, and the kill -9 restore then brings both back with one text (soak
        93ba7c8703e3). Caught where it starts, not at the restore that loses one."""
        docs = self.documents() if docs is None else docs
        texts: dict[tuple[str, str], set[str]] = collections.defaultdict(set)
        for doc in docs:
            if not doc.get("path") and doc.get("title"):
                texts[_doc_key(doc)].add(str(doc.get("sha256")))
        found = [("data", f"{len(shas)} different unsaved buffers are all titled {title}")
                 for (_, title), shas in sorted(texts.items()) if len(shas) > 1]
        if found:
            # Which tabs collide: their group, place and the number each holds,
            # beside every tab of the project (the documents query skips a tab
            # whose content has not landed, which still holds its number).
            untitled = [doc for doc in docs if not doc.get("path")]
            try:
                tabs = self.app.query("tabs")
            except Exception:  # noqa: BLE001 - evidence is best effort
                tabs = None
            self.untitled_evidence = {
                "untitled-documents.json": json.dumps(untitled, indent=1).encode(),
                "tabs.json": json.dumps(tabs, indent=1).encode(),
            }
        return found

    def check_clean(self, attempts: int = 4, gap: float = 0.3) -> list[tuple[str, str]]:
        """A clean document whose file differs, and keeps differing while the
        file stays the same for `attempts` reads -- an external rewrite the
        watcher has not reloaded yet is not a finding, a stable disagreement is."""
        docs = self.documents()
        self.untitled_evidence = {}
        names = self.check_untitled_names(docs)
        mismatched = self.clean_mismatches(docs)
        for _ in range(attempts - 1):
            if not mismatched:
                self.evidence = self.untitled_evidence
                return names
            time.sleep(gap * q.SLOW_FACTOR)
            mismatched = self._still_mismatched(mismatched)
        # A reload of an external rewrite is a file read: one queued behind a
        # big file's read lands after the gaps above (soak 88696b6b00ac, 2 s
        # behind a 50 MB read). Judged once the app reads nothing; nothing is
        # judged while a read still runs when the wait ends.
        if mismatched:
            if in_flight_after(self.app, "fileReadsInFlight", FILE_READ_WAIT_S, query="persistence"):
                mismatched = {}
            else:
                mismatched = self._still_mismatched(mismatched)
        self.evidence = self.untitled_evidence
        self.untitled_evidence = {}
        for path, pair in mismatched.items():
            self.evidence.update(self._mismatch_evidence(path, pair))
        return names + [("data", f"the clean buffer of {Path(path).name} differs from its file on disk "
                                 f"(buffer {pair[0][:12]}, disk {pair[1][:12]}) and the file is not changing")
                        for path, pair in mismatched.items()]

    def _still_mismatched(self, mismatched: dict[str, tuple[str, str]]) -> dict[str, tuple[str, str]]:
        """What still differs from the SAME disk bytes as before."""
        again = self.clean_mismatches(self.documents())
        return {path: pair for path, pair in again.items()
                if path in mismatched and mismatched[path][1] == pair[1]}

    def _mismatch_evidence(self, path: str, pair: tuple[str, str]) -> dict[str, bytes]:
        """Both sides' bytes and where they first part, for one mismatched path."""
        name = Path(path).name
        out: dict[str, bytes] = {}
        try:
            disk = Path(path).read_bytes()
        except OSError:
            disk = None
        buffer = None
        try:
            for doc in self.app.query("documents", {"content": path}) or []:
                if doc.get("path") == path and "contentHex" in doc:
                    buffer = bytes.fromhex(doc["contentHex"])
        except Exception:  # noqa: BLE001 - evidence is best effort
            pass
        if disk is not None:
            out[f"mismatch-{name}.disk"] = disk
        if buffer is not None:
            out[f"mismatch-{name}.buffer"] = buffer
        lines = [f"path: {path}", f"buffer sha256: {pair[0]}", f"disk sha256:   {pair[1]}"]
        if disk is not None and buffer is not None:
            first = next((i for i, (a, b) in enumerate(zip(buffer, disk)) if a != b),
                         min(len(buffer), len(disk)))
            lines += [f"buffer {len(buffer)} bytes, disk {len(disk)} bytes; first difference at byte {first}",
                      f"buffer[{first}:+48]: {buffer[first:first + 48]!r}",
                      f"disk[{first}:+48]:   {disk[first:first + 48]!r}"]
            try:
                st = Path(path).stat()
                lines.append(f"disk mtime_ns {st.st_mtime_ns} size {st.st_size} mode {oct(st.st_mode)}")
            except OSError:
                pass
        out[f"mismatch-{name}.txt"] = ("\n".join(lines) + "\n").encode()
        history = self._buffer_io_history(path)
        if history:
            out[f"mismatch-{name}.io.txt"] = ("\n".join(history) + "\n").encode()
        return out

    def _buffer_io_history(self, path: str, keep: int = 200) -> list[str]:
        """Every read, write, adopted baseline, revert and undo-to-clean of `path`
        the app logged (MICROIDE_TRACE_BUFFER_IO), across its launches, newest
        last. The bytes say THAT the buffer and the file disagree; this says which
        moment put them apart, and it is gone from the log tail by the time a
        long run's oracle fires."""
        return _logged_history(self.app, "microide buffer-io:", path, keep)

    def staging_leftovers(self, pid: int | None) -> list[Path]:
        """Save temporaries of process `pid` under the project once none of
        its file writes is in flight (`persistence.fileWritesInFlight`): a
        save's temporary exists for as long as its write runs, so one left
        after the last write is a leak of the save path. Nothing is judged
        while a write is still running when the wait ends."""
        project = self.app.project
        if project is None or pid is None:
            return []
        if in_flight_after(self.app, "fileWritesInFlight", FILE_WRITE_WAIT_S, query="persistence"):
            return []
        found = []
        for root, dirs, files in os.walk(project):
            dirs[:] = [d for d in dirs if d != ".git"]
            for name in files:
                if STAGING_MARKER in name and f"{STAGING_MARKER}{pid}." in name:
                    found.append(Path(root) / name)
        return found

    def crash_points(self) -> list[tuple[str, str]]:
        """(site, file) for every durable-write boundary the app has passed in
        this run (the `crash-points` query; each launch starts its count afresh,
        so they are kept across relaunches); empty from a binary without it."""
        try:
            answer = self.app.query("crash-points")
        except Exception:  # noqa: BLE001 - an older binary, or a dead or busy app
            answer = {}
        if answer.get("installed"):
            for site in answer.get("sites", []):
                boundary = site.get("site")
                if not boundary or boundary.startswith("read."):
                    continue  # unnamed, or a read's start, there for a delay rule: no write to split
                for name in (site.get("files") or {}):
                    if name:
                        self.known_points.add((boundary, name))
        return sorted(self.known_points)

    def choose_point(self, rng: random.Random, tried: Any = None) -> str | None:
        """A crash point to kill at, as a rule with its trigger
        (`kill:<site>@<file>#1|edit`), the boundaries least tried first; None
        when the app has passed none (or cannot say).

        `tried(key)` is how often the pair was killed at before (the soak's
        coverage), so over many runs every boundary of every record is hit."""
        pairs = self.crash_points()
        if not pairs:
            return None
        weights = [1.0 / (1 + (tried(f"{site}@{name}") if tried is not None else 0)) for site, name in pairs]
        site, name = rng.choices(pairs, weights=weights)[0]
        return f"kill:{site}@{name}#1|{self._trigger_for(name)}"

    def _trigger_for(self, name: str) -> str:
        """What makes the app pass a boundary of the file the inventory calls
        `name` (`session`, `session.bak`, `recents (staging)`, `main.cpp`):

        edit     an edit arms the crash-safety flush, which rewrites the project's
                 session record (and syncs its directory)
        save     the file the focused editor is saved to
        open     the recents record: a file not opened before
        project  the workspace's session record: a switch of project"""
        record = name.removesuffix(" (staging)").removesuffix(".bak")
        if record == "recents":
            return "open"
        if record == "workspace-session":
            return "project"
        try:
            active = self.app.query("buffer")
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return "edit"
        if active.get("kind") == "editor" and active.get("path") and not active.get("readOnly") \
                and Path(active["path"]).name == record:
            return "save"
        return "edit"

    def _kill_at(self, point: str) -> tuple[bool, list[dict[str, Any]], str | None]:
        """Arms `point`'s rule, does its trigger and waits for the app to kill
        itself there. Returns (it died, the documents after the trigger and
        before the death, the path the trigger saved)."""
        app = self.app
        rule, _, trigger = point.partition("|")
        try:
            app.query("crash-points", {"arm": rule})
        except q.QaFailure:
            return False, [], None  # a binary without the query (an older build's replay)
        saved: str | None = None
        self.saved_file_before = None
        after_trigger: list[dict[str, Any]] = []
        try:
            # An edit the flush has not staged: the restore owes the buffer as it
            # was staged or as it is now, never neither.
            app.send_line("insert-line-below", record=False)
            after_trigger = self.documents(all_projects=True)
            if trigger == "save":
                active = app.query("buffer")
                if active.get("kind") == "editor" and active.get("path") and active.get("dirty"):
                    saved = str(active["path"])
                    self.saved_file_before = _sha256_file(Path(saved))
                    app.send_line("save", record=False)
            elif trigger == "open" and app.project is not None:
                # A file the recents list has not held: created, then opened.
                self._opened += 1
                fresh = Path(app.project) / f"qa-point-{self._opened}.txt"
                with contextlib.suppress(OSError):
                    fresh.write_text(f"{self._opened}\n")
                app.send_line(f"open {q.quote_arg(str(fresh))}", record=False)
            elif trigger == "project":
                app.send_line("project-next", record=False)
            limit = time.monotonic() + POINT_KILL_WAIT_S * q.SLOW_FACTOR
            while app.alive() and not app.dying() and not _past(limit):
                # Nothing owed to disk and nothing in flight: the trigger passed
                # no such boundary (no editor took the edit, the flush wrote
                # another record), and no later moment will.
                if app.query("persistence").get("staged"):
                    break
                time.sleep(0.05)
        except q.QaFailure:
            pass  # the app died under the request: what was asked for
        if app.dying():
            app.wait_gone(60.0)
        died = not app.alive()
        site = _rule_site(rule)
        self.point_outcomes[f"hit:{site}" if died else "missed"] += 1
        if not died:
            with contextlib.suppress(q.QaFailure):
                app.query("crash-points", {"disarm": True})
        return died, after_trigger, saved

    def kill9_and_check(self, rng: random.Random, waited: bool | None = None, point: str | None = None,
                        choose: Any = None) -> list[tuple[str, str]]:
        """SIGKILL, relaunch on the same profile, and compare. Waits for the
        crash-safety flush first (most kills), so every dirty buffer is owed back;
        a kill with no wait checks integrity only (an unstaged edit may be lost
        by design: CrashSafetyFlushSchedule).

        With `point` (choose_point) the kill is the app's own, at a named
        durable-write boundary (util/CrashPointControl.h) instead of wherever a
        signal from outside happens to land: after the flush has staged
        everything, the oracle arms the rule, makes one more edit (or saves) so
        the app passes the boundary, and the app dies there -- between the
        temporary's write and its rename, between the backup's rename and the
        record's. What it restores must be each buffer as it was staged or as
        the edit left it, never neither; a file a killed save was writing holds
        what it held or what the buffer had. The same rule kills at the same
        boundary in a replay, which a signal's instant never did.

        `choose()` picks the point instead, once the flush has run -- a launch's
        inventory of boundaries is empty until it has written something."""
        app = self.app
        if point is not None or choose is not None:
            waited = True
        if waited is None:
            waited = rng.random() < 0.7
        out: list[tuple[str, str]] = []
        if waited:
            time.sleep(CRASH_SAFETY_QUIET_S * q.SLOW_FACTOR)
            # Then ask, rather than trust the sleep: on a loaded machine the write
            # can land after a fixed wait, and a buffer "lost" to that was a slow
            # flush, not a missing one -- the two had one finding between them.
            staged = self.wait_staged(CRASH_SAFETY_STAGED_LIMIT_S * q.SLOW_FACTOR)
            if staged is False:
                out.append(("data", f"the crash-safety flush did not stage the unsaved buffers within "
                                    f"{CRASH_SAFETY_STAGED_LIMIT_S:.0f}s of quiet (the `persistence` query never "
                                    f"answered staged)"))
        # Every project's: the dirty buffers of a second project the monkey had
        # opened come back in that project, which need not be the active one.
        if point is None and choose is not None:
            point = choose()
        before = self.documents(all_projects=True)
        disk_before = {doc["path"]: _sha256_file(Path(doc["path"])) for doc in before
                       if doc.get("path") and not doc.get("dirty")}
        app.record_external({"kill9": True, "waited": waited, **({"point": point} if point else {})})
        # The saves the killed process made after the snapshot, read from its log
        # before the relaunch starts another: path -> the sha256 prefix it wrote.
        log_mark = app._log_size() if hasattr(app, "_log_size") else None
        written: dict[str, str] = {}
        writing: dict[str, set[str]] = {}
        # The killed process's state tree (its session records, primary and .bak):
        # what the relaunch restored from. Lost buffers whose staging the log shows
        # left no other trace of which record was read or why it lacked them.
        work = getattr(app, "work", None)
        self.last_kill_state = Path(work) / "kill-state" if work else None
        # What the killed save left in its file, read while no process runs: the
        # relaunch may save the restored buffer into it (an autosave on the
        # oracle's own project lap), and the file read after that held the later
        # save, not the killed one's (soak 4aaa9704fa50).
        left_by_the_kill: dict[str, str | None] = {}

        def keep_state() -> None:
            if saved_path is not None:
                left_by_the_kill[saved_path] = _sha256_file(Path(saved_path))
            if log_mark is not None:
                killed_log = app.log_since(log_mark, 16 * 1024 * 1024)
                written.update(_writes_logged(killed_log))
                for path, shas in _writings_logged(killed_log).items():
                    writing.setdefault(path, set()).update(shas)
            if self.last_kill_state is None:
                return
            shutil.rmtree(self.last_kill_state, ignore_errors=True)
            state = Path(work) / "state"
            if state.is_dir():
                shutil.copytree(state, self.last_kill_state, symlinks=True)

        # At a named boundary: the content each buffer may also come back with
        # (as the trigger's edit left it), the file its save was writing, and the
        # files of the buffers the trigger changed -- which a save or an autosave
        # may by then have written, as asked.
        newer: dict[tuple[str, str], set[str]] = collections.defaultdict(set)
        saved_path: str | None = None  # pragma: no mutate
        touched: set[str] = set()
        killed_at = ""
        if point is not None:
            died, after_trigger, saved_path = self._kill_at(point)
            for doc in after_trigger:
                newer[_doc_key(doc)].add(str(doc.get("sha256")))
            was = {key: doc.get("sha256") for key, doc in _by_buffer(before).items()}
            touched = {str(doc["path"]) for key, doc in _by_buffer(after_trigger).items()
                       if doc.get("path") and was.get(key) != doc.get("sha256")}
            if saved_path is not None:
                touched.add(saved_path)
            killed_at = f" (killed at {point.partition('|')[0].split(':', 1)[-1]})" if died else ""
            _forget_files_of(disk_before, touched)
        # With no project on the command line: the app restores its saved
        # workspace, as after a real crash. Naming the run's project opened that
        # project alone, and a second project's buffers, kept in its session
        # record, were reported lost (soak e946ec9333d7).
        app.crash_and_relaunch(between=keep_state, restore_workspace=True)
        dirty = [doc for doc in before if doc.get("dirty")]
        # Read what the relaunch restored BEFORE the lap that loads the other
        # projects: with `editor.autosave = on_focus_change` each project-next of
        # that lap is the user leaving an editor, and it saves the dirty buffers --
        # the oracle's own switch saved a restored buffer and then reported it as
        # coming back different (soak 0afa15c55c0f, once the relaunch itself no
        # longer saved them).
        # Only the ACTIVE project's buffers can be back before the lap: the others
        # load on their first activation. Waiting for all of them here ran to the
        # full deadline whenever a second project held a dirty buffer -- ten
        # seconds of every such kill (profiled 2026-11-13: a kill cost ~5 s on
        # average, a quarter of a 300-step run). The lap below waits for the rest.
        restored = self._wait_restored(self._of_active_project(dirty))
        # The projects the lap left with `editor.autosave = on_focus_change` (the
        # setting is per project: what the active one says after the lap is not
        # what the one it left had).
        saving = self._load_restored_projects(dirty)
        after = self._wait_restored(dirty) if saving is not None else restored  # pragma: no mutate
        lapped = after
        after = list({**_by_buffer(lapped), **_by_buffer(restored)}.values())
        self.last_kill = {"before": before, "after": after, "staging": self.last_staging}
        # The files a dirty buffer was saved to before the kill, by the file they
        # resolve to: back clean, and its file holds what it came back with. An
        # autosave (`after_delay`, or one the trigger's edit set off) may write every
        # dirty buffer between the snapshot and the kill -- the buffer was reported
        # "marked saved; its file does not hold it" without the file being read,
        # and a link to a file it wrote "changed on disk, and nothing saved it"
        # (soak 1bee2822b458, fd10a1441e1d).
        # The app's own record first: every file the killed process logged writing
        # after the snapshot, and that holds what it wrote, was saved -- whatever its
        # buffer's text was, and whether or not its content changed.
        logged_saves = {path: sha for path, sha in written.items()
                        if str(_sha256_file(Path(path))).startswith(sha)}
        if saved_path is not None and saved_path in writing:
            # A save killed part-way leaves the file as it was or as the save was
            # writing it (the bytes it logged before the write), never a third
            # thing: the durable write is a temporary and a rename.
            now = left_by_the_kill.get(saved_path)
            if now != self.saved_file_before and not any(str(now).startswith(sha) for sha in writing[saved_path]):
                out.append(("data", f"a save of {Path(saved_path).name} killed part-way{killed_at} left the file "
                                    f"neither as it was nor as the save was writing it"))
        if not app.alive():
            # The relaunch died before it could be asked what came back (the
            # compositor closed its display: soak 44f627613868 on 9c39ef987); every
            # query answered nothing, and each unsaved buffer read as lost. Its
            # death is the crash oracle's finding.
            return out
        saved_before_kill: set[str] = {os.path.realpath(path) for path in logged_saves}
        # A buffer clean at the kill whose edit was undone, or discarded, since the
        # last flush: a kill with no wait restores what that flush had stored. The
        # flush that follows owes its removal.
        unsaved_paths = {os.path.realpath(doc["path"]) for doc in dirty if doc.get("path")}
        taken_back = [doc for doc in before
                      if doc.get("path") and not doc.get("dirty") and doc["path"] in disk_before
                      and os.path.realpath(doc["path"]) not in unsaved_paths
                      and (_back_of(doc, after) or {}).get("dirty")]
        if waited:
            out += [("data", f"the clean buffer {Path(doc['path']).name} came back after a kill -9 with unsaved "
                             f"text{killed_at}") for doc in taken_back]
        if waited:
            for doc in dirty:
                key = doc.get("path") or doc.get("title")
                beside_the_buffer = _result_beside_its_files_buffer(doc, dirty)
                if beside_the_buffer or _result_beside_another_result(doc, dirty):
                    # Not the file's text until it is kept: it comes back in an
                    # Untitled tab, and the file's own buffer on the file. With
                    # no unsaved buffer of the file, one of several merges'
                    # results comes back on the file and the others Untitled. A
                    # merge the session keeps comes back as the merge it was.
                    # Unless a save before the kill kept it: the killed process
                    # logged writing the result and its file holds it (an
                    # autosave writes both buffers, the last one stays; soak
                    # 3caa19fc36c2).
                    if doc.get("path") and (sha := logged_saves.get(str(doc["path"]))) and \
                            str(doc.get("sha256")).startswith(sha):
                        continue
                    shas = {doc.get("sha256"), *newer.get(_doc_key(doc), ())}
                    if not any(d.get("dirty") and d.get("sha256") in shas and
                               d.get("project") == doc.get("project") and
                               (not d.get("path") or (_doc_key(d) == _doc_key(doc) and
                                                      (not beside_the_buffer or d.get("surface") == "merge")))
                               for d in after):
                        beside = "its file's own buffer holds other unsaved text" if beside_the_buffer else \
                            "another merge of the file holds another unsaved result"
                        out.append(("data", f"the unsaved merge result for {Path(str(key)).name} did not come back "
                                            f"after a kill -9 ({beside}){killed_at}"))
                    continue
                back = _back_of(doc, after)
                if back is None and doc.get("path") and doc.get("sha256") and \
                        _sha256_file(Path(doc["path"])) == doc["sha256"]:
                    # Saved before the kill -- an autosave the kill landed in or after
                    # -- so the relaunch reopened the tab clean from its file and
                    # deferred, and `documents` lists no pending tab (soak 93826423aa06).
                    continue
                if doc.get("path") and (sha := logged_saves.get(str(doc["path"]))) and \
                        (back is None or (not back.get("dirty") and str(back.get("sha256")).startswith(sha))):
                    # The same, through the save's transforms: the autosave added a
                    # final newline or trimmed trailing whitespace, so neither the file
                    # nor the buffer that came back clean is the snapshot's text -- they
                    # are what the app logged writing (soak 4e1229a05d76's family, in
                    # 1bee2822b458's run; rtl.txt 4103 -> 4104 bytes in fd10a1441e1d's).
                    continue
                if back is None:
                    out.append(("data", f"the unsaved buffer {Path(str(key)).name} did not come back after a kill -9 "
                                        f"(the crash-safety flush had {CRASH_SAFETY_QUIET_S:.1f}s of quiet)"
                                        f"{killed_at}"))
                elif not back.get("dirty") and saving and doc.get("project") in saving and \
                        _back_of(doc, restored) is None:
                    continue  # back, then saved by the lap's own project switch, as configured
                elif doc.get("path") in touched and not back.get("dirty"):
                    # A buffer the trigger changed, back clean: a save -- the
                    # trigger's, or an autosave the edit set off -- wrote it
                    # before the kill, and then the file holds it. Its file is
                    # out of the disk check already (`touched`).
                    if _sha256_file(Path(str(doc["path"]))) != back.get("sha256"):
                        out.append(("data", f"the unsaved buffer {Path(str(key)).name} came back after a kill -9 "
                                            f"marked saved; its file does not hold it{killed_at}"))
                elif doc.get("path") and doc.get("path") == saved_path:
                    # Still unsaved, in the file a killed save was writing: a save
                    # may change the buffer on its way (trailing whitespace, a
                    # final newline, a formatter), so its text is not held to the
                    # staged or the edited one.
                    continue
                elif back.get("sha256") not in {doc.get("sha256"), *newer.get(_doc_key(doc), ())}:
                    out.append(("data", f"the unsaved buffer {Path(str(key)).name} came back after a kill -9 with "
                                        f"different content ({doc.get('bytes')} -> {back.get('bytes')} bytes)"
                                        f"{killed_at}"))
                elif not back.get("dirty"):
                    if doc.get("path") and _sha256_file(Path(str(doc["path"]))) == back.get("sha256"):
                        saved_before_kill.add(os.path.realpath(str(doc["path"])))
                        continue
                    out.append(("data", f"the unsaved buffer {Path(str(key)).name} came back after a kill -9 "
                                        f"marked saved; its file does not hold it{killed_at}"))
        # The files a restored dirty buffer was saved to (the lap's autosave), by
        # the file they resolve to: a clean tab can reach the same file by another
        # path -- a project rooted at qa-weird/loop, a link to qa-weird -- and the
        # save through the buffer's path changed the clean tab's file with it
        # (soak ce9c3a0386c3).
        # A buffer the lap saved is clean after it, in a project the lap left
        # with autosave on, and was not clean before it: loaded by the lap, or
        # back unsaved in the active project, which the lap leaves first (soak
        # e0bb186aee2b: rtl.txt back unsaved, saved as the lap left its project,
        # and a second project's clean tab on the same file "changed on disk").
        saved_files = {os.path.realpath(doc["path"]) for doc in [*dirty, *([] if waited else taken_back)]
                       if doc.get("path") and saving and doc.get("project") in saving
                       and ((first := _back_of(doc, restored)) is None or first.get("dirty"))
                       and (last := _back_of(doc, lapped)) is not None
                       and not last.get("dirty")} | saved_before_kill
        for path, sha in disk_before.items():
            if os.path.realpath(path) in saved_files:
                continue
            now = _sha256_file(Path(path))
            if sha is not None and now is not None and now != sha and not self._churned(path):
                out.append(("data", f"{Path(path).name} changed on disk across a kill -9 and relaunch, "
                                    f"and nothing saved it"))
        return out

    def _wait_restored(self, dirty: list[dict[str, Any]]) -> list[dict[str, Any]]:
        """Every project's documents, once the dirty ones are back (a restore lands
        over a few frames) or after a bounded wait."""
        deadline = time.monotonic() + 10 * q.SLOW_FACTOR
        after = self.documents(all_projects=True)
        while not _past(deadline):
            if all(_back_of(d, after) is not None for d in dirty):
                break
            time.sleep(0.2)
            after = self.documents(all_projects=True)
        return after

    def _of_active_project(self, docs: list[dict[str, Any]]) -> list[dict[str, Any]]:
        """The documents of the project now in front (`status`'s projectRoot); all
        of them when that cannot be asked, as before."""
        try:
            root = str(self.app.query("status").get("projectRoot") or "")
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return docs
        if not root:
            return docs
        return [doc for doc in docs if str(doc.get("project") or root) == root]

    def _autosave_mode(self) -> str | None:
        try:
            rows = self.app.query("settings")
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return None
        for row in rows if isinstance(rows, list) else []:
            if row.get("id") == "editor.autosave":
                return str(row.get("value"))
        return None

    def _load_restored_projects(self, dirty: list[dict[str, Any]]) -> set[str] | None:
        """A relaunch restores every project of the workspace, but only the active
        one loads its tabs; the others load on their first activation, and until
        then `documents` lists nothing of them -- their unsaved buffers read as
        lost (soak 55673209c35c). When a project owing one has not loaded, one lap
        of project-next activates each project once and ends where it began.

        None when there was no lap; else the roots it LEFT with
        `editor.autosave = on_focus_change`, whose dirty buffers that switch saved."""
        owed = {doc.get("project") for doc in dirty if doc.get("project")}
        if not owed:
            return None
        try:
            projects = self.app.query("projects")
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return None
        if not isinstance(projects, list):
            return None
        # `loaded` is absent from a binary that predates it: nothing to wait for.
        if not any(p.get("loaded") is False and p.get("root") in owed for p in projects):
            return None
        saving: set[str] = set()
        try:
            for _ in projects:
                if self._autosave_mode() == "on_focus_change":
                    now = next((p.get("root") for p in self.app.query("projects") if p.get("active")), None)
                    if now:
                        saving.add(now)
                self.app.send_line("project-next")
            if saving:
                self._wait_file_writes()
        except Exception:  # noqa: BLE001 - as above
            pass
        return saving

    def _wait_file_writes(self) -> None:
        """Until no save is being written: an autosave runs on a worker, and until
        it lands its buffer is unsaved and its file is either text."""
        deadline = time.monotonic() + 10 * q.SLOW_FACTOR
        while self.app.query("persistence").get("fileWritesInFlight") and not _past(deadline):
            time.sleep(0.05)

    def wait_staged(self, limit_s: float) -> bool | None:
        """Polls the `persistence` query until it answers staged: True when it did,
        False when it never did within `limit_s`, None from a binary that predates
        the query (a replay against an older build), which keeps the plain sleep.
        Its last answer stays in `last_staging`: which of armed, settled and
        writeFailing kept it from staged is the evidence a timeout needs.

        The flush runs on the main thread: a wait it spent computing is judged at
        a release build's speed (q.at_release_speed), or an unoptimised build busy
        with a 50 MB edit reads as a flush that never staged (soak 5fae008f5eb2)."""
        started = time.monotonic()
        sched_before = self._main_thread_cpu()
        while True:
            try:
                self.last_staging = self.app.query("persistence")
                if self.last_staging.get("staged"):
                    return True
            except q.QaFailure as failure:
                if "unknown query" in str(failure):
                    return None
                raise
            waited = time.monotonic() - started
            sched_now = self._main_thread_cpu()
            computing = sched_now - sched_before if sched_before is not None and sched_now is not None else 0.0
            if q.at_release_speed(waited, computing) >= limit_s:
                return False
            time.sleep(0.1)

    def _main_thread_cpu(self) -> float | None:
        """Seconds the app's main thread has spent on a CPU (App._main_thread_sched)."""
        sched = getattr(self.app, "_main_thread_sched", None)
        answer = sched() if callable(sched) else None
        return answer[0] if isinstance(answer, tuple) else None

    def _churned(self, path: str) -> bool:
        """The file churn, an external git step or a QA plugin rewrote it during the kill."""
        if Path(path).name in PLUGIN_WRITTEN_FILES:
            return True
        relative = _project_relative(self.app, path)
        recent = self.app.actions[-20:]
        return any(row.get("churn") == relative or "external" in row for row in recent)


# What the QA plugins write into the project themselves (`ctx.files.write_text` in
# tools/qa/plugins): qa-api at every callback the host makes, from zero again after
# a relaunch, so an open clean tab of its count changes across every kill (soak
# 4c7360b2d930).
PLUGIN_WRITTEN_FILES = frozenset({"qa-api-seen.txt", "qa-api-process.txt", "qa-broken-errors.txt",
                                  "qa-language-env.txt"})


def _project_relative(app: q.App, path: str) -> str:
    project = str(app.project or "")  # pragma: no mutate
    return path[len(project) + 1:] if project and path.startswith(project + "/") else path


# How long after the churn writes a file an open clean buffer may still reload
# it: inotify reports at once, the FileTreeWatcher poll fallback within its
# 750 ms interval, and the reload lands on the next frame.
CHURN_RELOAD_GRACE_S = 1.5


# The buffers whose history the undo rule holds for: an editor's, a diff's
# editable side and a merge's result (the `buffer` query's kinds). It was asked of
# editor buffers alone, so the two histories that interleave edits with model
# rebuilds -- a diff re-derived per keystroke, a merge choice patched into typed
# text -- were the ones it never saw.
UNDO_KINDS = frozenset({"editor", "compare", "merge"})

# How long the undo rule waits for the language server's outstanding answers
# before it reads the text (scaled by the slow factor). A format or a rename
# answered after that read lands as an edit of its own, which the undos then
# take back and the redos put back: the text comes out as format(before), from a
# history that was exact (soak 76e3925879dc).
LSP_ANSWER_WAIT_S = 3.0
# The chaos servers' latest reply (qa-chaos-lsp, qa-chaos-dap: a late answer, or
# the right one after a malformed first), and what RequestsSettle allows past it.
CHAOS_LONGEST_S = 2.0
SETTLE_S = CHAOS_LONGEST_S + 8.0
# How long one answer may keep leading to the next request before that is itself
# the finding (a stop asks for threads, then frames, scopes and variables).
SETTLE_CHAIN_S = 6 * SETTLE_S
# The key both chaos servers have in the status query's per-server counts: the
# language server's first language id, the debug adapter's type.
CHAOS_SERVER = "qachaos"


def _task_children(task: Path) -> list[str]:
    """The child pids one thread of a process started (/proc/PID/task/TID/children);
    none for a thread that exited since its task directory was listed."""
    try:
        return task.joinpath("children").read_text().split()
    except FileNotFoundError:
        return []


def in_flight_after(app: Any, field: str, wait_s: float, query: str = "status") -> int | None:
    """What the app still counts in flight under `field` of the `query` query
    (`status`: `lspRequestsInFlight`, `dapRequestsInFlight`; `persistence`:
    `fileWritesInFlight`; `buffer`: `savePending`) once it reaches none or `wait_s` (stretched by the
    slow factor) has passed; None when the app does not answer. A binary
    without the field -- an old finding's replay -- reads as none."""
    deadline = time.monotonic() + wait_s * q.SLOW_FACTOR
    while True:
        try:
            in_flight = int(app.query(query).get(field) or 0)
        except q.QaFailure:
            return None
        if in_flight == 0 or _past(deadline):
            return in_flight
        time.sleep(0.02)


class RequestsSettle:
    """Every request to a chaos language server or debug adapter ends --
    answered, failed or dropped -- soon after the server's last reply. The chaos
    servers (tools/qa/plugins/qa-chaos-lsp, qa-chaos-dap) answer each within
    CHAOS_LONGEST_S, late, twice, under the wrong id or with the wrong shape; a
    request the host still holds for one after that has lost its answer in the
    host, and waits for the request timeout (or forever, had the count gone
    below zero). The tooling profile's clangd and gdb are real servers with no
    such bound -- clangd's worker for a file the monkey mangled can stay busy
    past any wait (soak df8b71236f0c: every request for that file unanswered
    for 40 s) -- so only the chaos server's own requests are judged, from the
    status query's per-server counts (`by_server`).

    The language server's requests are also counted where they began (`field`:
    the assist that waits for each answer, the status bar's "Working..."): more
    of those than every server together still holds is an answer the host
    dropped without telling its asker, whichever server it was for. An app that
    does not answer is Liveness's to report. A binary from before the
    per-server counts is judged on its total, as it used to be.

    The answer to one debug-adapter request leads to the next, so something can
    be held all through the wait with nothing lost (soak 3264dac3c130: a launch
    checked right after it was asked for). `oldest_field` names the age of each
    server's oldest request: the wait starts again when that age drops or the
    count changes, up to SETTLE_CHAIN_S."""

    def __init__(self, app: Any, field: str, by_server: str, server: str, rule: str,
                 begun_field: str | None = None, oldest_field: str | None = None) -> None:
        self.app = app
        self.field = field
        self.by_server = by_server
        self.server = server
        self.rule = rule
        self.begun_field = begun_field
        self.oldest_field = oldest_field

    def _oldest_ms(self, status: dict[str, Any]) -> int:
        ages = status.get(self.oldest_field)
        return int(ages.get(CHAOS_SERVER) or 0) if isinstance(ages, dict) else 0

    def _unsettled(self, status: dict[str, Any]) -> tuple[int, int]:
        """(requests to the chaos server still held, requests begun that no
        server holds) in one status answer."""
        counts = status.get(self.by_server)
        if not isinstance(counts, dict):
            return int(status.get(self.field) or 0), 0
        held = int(counts.get(CHAOS_SERVER) or 0)
        if self.begun_field is None:
            return held, 0
        begun = int(status.get(self.begun_field) or 0)
        return held, max(0, begun - sum(int(n or 0) for n in counts.values()))

    def check(self) -> list[tuple[str, str]]:
        started = time.monotonic()
        deadline = started + SETTLE_S * q.SLOW_FACTOR
        last_deadline = started + SETTLE_CHAIN_S * q.SLOW_FACTOR
        last = None
        while True:
            try:
                status = self.app.query("status")
            except q.QaFailure:
                return []
            held, dropped = self._unsettled(status)
            oldest = self._oldest_ms(status)
            if last is not None and self.oldest_field in status and (held != last[0] or oldest < last[1]):
                deadline = min(time.monotonic() + SETTLE_S * q.SLOW_FACTOR, last_deadline)
            last = held, oldest
            if (held == 0 and dropped == 0) or _past(deadline):
                break
            time.sleep(0.02)
        found = []
        if held:
            found.append((self.rule, f"{held} {self.server} request(s) still in flight "
                                     f"{SETTLE_S:g} s after the chaos server's last reply was due"))
        if dropped:
            found.append((self.rule, f"the host counts {dropped} {self.server} request(s) in flight "
                                     f"that no server holds, {SETTLE_S:g} s on"))
        return found


def lsp_settle(app: Any) -> RequestsSettle:
    return RequestsSettle(app, "lspRequestsInFlight", "lspPendingByServer", "language-server", "lsp-settle",
                          begun_field="lspRequestsInFlight")


def dap_settle(app: Any) -> RequestsSettle:
    return RequestsSettle(app, "dapRequestsInFlight", "dapPendingByAdapter", "debug-adapter", "dap-settle",
                          oldest_field="dapOldestPendingMs")


class UndoAlgebra:
    """k undos then k redos are the identity on the text (the editing invariants'
    rule, sampled mid-run on whatever state the monkey reached)."""

    def __init__(self, app: q.App, rng: random.Random):
        self.app = app
        self.rng = rng
        # The text before and after the last check's undos and redos, for the
        # finding's evidence: {file name: bytes}.
        self.evidence: dict[str, bytes] = {}

    def pick(self) -> int:
        """How many undos the next check asks for (recorded, so a replay asks the same)."""
        return self.rng.randint(1, 4)

    def check(self, asked: int | None = None) -> list[tuple[str, str]]:
        app = self.app
        self.evidence = {}
        ui = app.last_ui or {}
        if ui.get("focus") != "editor" or (ui.get("overlay") or {}).get("visible") or ui.get("modal") \
                or (ui.get("menu") or {}).get("open"):
            return []
        if not self._lsp_answers_landed() or not self._save_landed():
            return []  # an edit may still be on its way: not this rule's case
        try:
            before = app.query("buffer")
        except q.QaFailure:
            return []
        if before.get("kind") not in UNDO_KINDS or before.get("readOnly") or "text" not in before:
            return []
        # Only the undos that undid something are owed a redo: at the bottom of the
        # history an undo does nothing, and the k redos then replayed edits the run
        # had undone earlier -- a changed text from a correct editor (soak
        # 1aa1784d1685, after twenty Ctrl+Z). An undo that applied moves the
        # buffer's content revision.
        asked = self.pick() if asked is None else asked
        started = time.monotonic()
        k = 0
        revision = before.get("revision")
        steps = [self._history_step("before", before)]
        for _ in range(asked):
            try:
                app.send_line("undo")
                now = app.query("buffer")
            except q.QaFailure:
                return []
            if now.get("path") != before.get("path") or now.get("kind") != before.get("kind"):
                return []
            steps.append(self._history_step("undo", now))
            if revision is None or now.get("revision") != revision:
                k += 1
                revision = now.get("revision")
        for _ in range(k):
            try:
                app.send_line("redo")
            except q.QaFailure:
                return []
        try:
            after = app.query("buffer")
        except q.QaFailure:
            return []
        if after.get("path") != before.get("path") or after.get("kind") != before.get("kind"):
            return []  # the commands moved focus somewhere else: not this rule's case
        if after.get("text") != before.get("text"):
            if self._churned_during_check(before.get("path"), started):
                # The monkey's ExternalChurn or an external step rewrote this file
                # under the clean buffer while the commands ran, and it reloaded: the
                # text moved for a reason that is not undo or redo (soak
                # d6710c671734, "churn 13\n" prepended between two undos).
                return []
            steps.append(self._history_step(f"{k} redo(s)", after))
            self.evidence = {"undo-before.txt": str(before["text"]).encode(),
                             "undo-after.txt": str(after.get("text") or "").encode(),
                             "undo-steps.txt": ("\n".join(steps) + "\n").encode()}
            return [("undo", f"{k} undo(s) then {k} redo(s) changed the text of "
                             f"{Path(before.get('path') or 'untitled').name} "
                             f"({len(before['text'])} -> {len(after.get('text') or '')} chars)")]
        return []

    @staticmethod
    def _history_step(label: str, reading: dict[str, Any]) -> str:
        """One line of the finding's undo-steps.txt: the buffer's revision and
        how many entries its history holds on each side after `label`. An undo
        that applied moves one entry from the undo side to the redo side; a
        revision that moved while the sides did not is an edit from somewhere
        else, and a redo side that ends deeper than it began is a redo that
        had been owed and did not run (soak d54631ea30df had neither a replay
        nor a recording to say which)."""
        return (f"{label}: revision {reading.get('revision', '-')}"
                f" undo {reading.get('undoDepth', '-')} redo {reading.get('redoDepth', '-')}")

    def _lsp_answers_landed(self) -> bool:
        """Whether the app has no language-server request outstanding, waiting
        up to LSP_ANSWER_WAIT_S. A request counts until its answer has been
        applied or dropped, so a format-document's edits are in the buffer once
        this is true."""
        return in_flight_after(self.app, "lspRequestsInFlight", LSP_ANSWER_WAIT_S) == 0

    def _save_landed(self) -> bool:
        """Whether no save of the buffer is on its way (`buffer.savePending`),
        waiting up to FILE_WRITE_WAIT_S. A save edits the buffer when it lands
        -- its formatter's result, the whitespace, newline and line-ending
        fixes -- so a text read before that is not the text the undos start
        from (soak 245c087519cd: Save All, then one undo and one redo of the
        final newline the save had just added, 3 -> 4 chars)."""
        return in_flight_after(self.app, "savePending", FILE_WRITE_WAIT_S, query="buffer") == 0

    def _churned_during_check(self, path: str | None, started: float) -> bool:
        """A write to `path` from outside the app, from the reload grace before
        the check began on: each row is recorded before its write, so a rewrite
        the check could have seen is already in the list."""
        if not path:
            return False
        if Path(path).name in PLUGIN_WRITTEN_FILES:
            return True
        relative = _project_relative(self.app, path)
        since = started - CHURN_RELOAD_GRACE_S
        return any(self._wrote_from_outside(row, relative) and row.get("t", since) >= since
                   for row in reversed(self.app.actions[-64:]))

    @staticmethod
    def _wrote_from_outside(row: dict[str, Any], relative: str) -> bool:
        """The churn's rewrite of the file, the monkey's external step on it, or
        a git step, which may rewrite any file. The external steps were not
        counted: an append 160 ms before an edit reached the buffer after the
        undo had made it clean, the reload dropped the history, and the redo
        had nothing to redo (soak c19406b0ce20, both sightings)."""
        if row.get("churn") == relative:
            return True
        step = str(row.get("external") or "")
        return bool(step) and (row.get("target") == relative or step.startswith("git-"))


class ResourceOracle:
    """Descriptors, threads, children and RSS of the app process, sampled."""

    # Growth over a run beyond the first sample after warm-up. Generous: a run
    # opens files, terminals and language servers on purpose; a leak per action
    # crosses these within a few hundred steps.
    FD_BUDGET = 256
    THREAD_BUDGET = 64
    CHILD_BUDGET = 48
    RSS_BUDGET_KB = 1_500_000
    # What one open terminal pane holds, measured (2026-11-12): its pty (3 fds),
    # its reader thread and its shell. Twenty opened and closed again return to
    # the baseline exactly, so terminals the run still has open are not a leak --
    # the terminal profile keeps 200 of them and every run "leaked" its budgets
    # (soak 6da9bc4a526a, d1e39df0281e, bdea62052550). Growth is measured past
    # what the open panes account for, with a little slack per pane.
    PER_PANE = {"fds": 4, "threads": 2, "children": 1, "rss_kb": 0}

    def __init__(self, app: q.App):
        self.app = app
        self.baseline: dict[str, int] | None = None
        self.pid: int | None = None
        self.samples: list[dict[str, int]] = []
        self.reported: set[str] = set()
        self.last_panes = 0
        # Files for a leak finding's bundle: what the app's children are and what
        # its descriptors point at. The counts alone said "grew by 108" and
        # nothing about what (soak d1e39df0281e, 6da9bc4a526a).
        self.evidence: dict[str, bytes] = {}
        # The app's thread names at the baseline, so a thread finding says which
        # kind of thread there are more of (`threads.txt`).
        self.baseline_threads: collections.Counter[str] = collections.Counter()
        # (monkey step, length of the action list, rss_kb) after every step, for the
        # finding's rss-timeline.txt: the samples every 50 steps said THAT 3.5 GB
        # were held after 150 steps, and nothing said which action took them
        # (soak e53948e728c8). One /proc read per step.
        self.rss_steps: list[tuple[int, int, int]] = []
        self.rss_pid: int | None = None

    def note_step(self, step: int) -> None:
        pid = self.app.pid if self.app.proc is not None and self.app.proc.poll() is None else None
        if pid is None:
            return
        if pid != self.rss_pid:
            self.rss_pid = pid
            self.rss_steps.clear()  # a relaunch: the new process starts afresh
        with contextlib.suppress(OSError, ValueError, IndexError):
            for line in Path(f"/proc/{pid}/status").read_text().splitlines():
                if line.startswith("VmRSS:"):
                    self.rss_steps.append((step, len(self.app.actions), int(line.split()[1])))
                    break  # pragma: no mutate

    def rss_timeline(self, jumps: int = 5, around: int = 3) -> str:
        """The run's rss after each step, thinned to 40 rows, then the steps with
        the largest growth, each with the actions recorded since the step before:
        which action took the memory."""
        if len(self.rss_steps) < 2:
            return ""
        stride = max(1, len(self.rss_steps) // 40)
        out = ["step  actions  rss_kb"]
        out += [f"{step:5d}  {actions:7d}  {rss}" for step, actions, rss in self.rss_steps[::stride]]
        deltas = sorted(((self.rss_steps[i][2] - self.rss_steps[i - 1][2], i) for i in range(1, len(self.rss_steps))),
                        reverse=True)[:jumps]
        actions = getattr(self.app, "actions", [])
        for delta, i in deltas:
            if delta <= 0:
                break
            (step0, from_action, _), (step1, to_action, _) = self.rss_steps[i - 1], self.rss_steps[i]
            out.append(f"\n+{delta} kB between step {step0} and step {step1} (actions {from_action}..{to_action}):")
            for row in actions[max(0, from_action - around):to_action]:
                text = json.dumps(row, ensure_ascii=False)  # pragma: no mutate
                out.append("  " + (text if len(text) <= 300 else text[:300] + f"... ({len(text)} chars)"))
        return "\n".join(out) + "\n"

    @staticmethod
    def _thread_names(pid: int) -> collections.Counter[str]:
        names: collections.Counter[str] = collections.Counter()
        with contextlib.suppress(OSError):
            for task in Path(f"/proc/{pid}/task").iterdir():
                with contextlib.suppress(OSError):
                    names[(task / "comm").read_text().strip()] += 1
        return names

    @staticmethod
    def memory_report(rollup: str, smaps: str) -> str:
        """`memory.txt`: the totals of smaps_rollup that say where the resident
        memory is, then the twelve mappings with the most of it, grouped by what
        they map ([heap], an anonymous region, a file)."""
        totals = ("Rss", "Pss", "Anonymous", "Swap", "Private_Dirty")
        lines = [line for line in rollup.splitlines() if line.partition(":")[0] in totals]
        by_name: collections.Counter[str] = collections.Counter()
        name = "?"
        for line in smaps.splitlines():
            head = line.split()
            if head and "-" in head[0] and ":" not in head[0] and len(head) >= 5:
                name = head[5] if len(head) >= 6 else "[anonymous]"
            elif line.startswith("Rss:"):
                by_name[name] += int(line.split()[1])
        lines.append("largest resident mappings (kB):")
        lines += [f"  {kb:10d}  {mapped}" for mapped, kb in by_name.most_common(12)]
        return "\n".join(lines) + "\n"

    @staticmethod
    def anonymous_regions(smaps: str, most: int = 8) -> list[tuple[int, int, int, str]]:
        """(resident kB, start, end, name) of the mappings no file backs -- [heap]
        and the unnamed ones, where malloc's big blocks and its threads' arenas
        are -- that hold the most resident memory, largest first."""
        regions: list[tuple[int, int, int, str]] = []
        span: tuple[int, int, str] | None = None
        for line in smaps.splitlines():
            head = line.split()
            if head and "-" in head[0] and ":" not in head[0] and len(head) >= 5:
                name = head[5] if len(head) >= 6 else ""
                low, _, high = head[0].partition("-")  # pragma: no mutate
                span = (int(low, 16), int(high, 16), name) if name in ("", "[heap]") else None
            elif line.startswith("Rss:") and span is not None:
                regions.append((int(line.split()[1]), *span))
        return sorted(regions, reverse=True)[:most]

    @staticmethod
    def describe_bytes(data: bytes) -> str:
        """What a sample of memory looks like: how much of it is zero, how much
        is text, and the text it starts with."""
        zero = sum(1 for byte in data if byte == 0)
        text = sum(1 for byte in data if 32 <= byte < 127 or byte in (9, 10))
        shown = "".join(chr(byte) if 32 <= byte < 127 else "." for byte in data[:96])
        return f"{100 * zero // len(data):3d}% zero {100 * text // len(data):3d}% text  |{shown}|"

    ARENA_ALIGNMENT = 64 * 1024 * 1024

    @staticmethod
    def contents_report(regions: list[tuple[int, int, int, str]], read: Any, samples: int = 6) -> str:
        """`memory-contents.txt`: each of the largest anonymous regions by itself
        -- one region of gigabytes is one table, dozens of 64 MB ones are the
        threads' malloc arenas -- with samples of what it holds, spread over it:
        a file's text, a table of pointers and a freed, zeroed arena each look
        like nothing else. `read(address, size)` is the process's memory, or
        b"" where it cannot be read."""
        lines = ["the anonymous regions with the most resident memory, and samples of each:"]
        for resident, start, end, name in regions:
            arena = "  (64 MB-aligned: a thread's malloc arena)" if start % ResourceOracle.ARENA_ALIGNMENT == 0 else ""
            lines.append(f"{resident:10d} kB resident of {(end - start) // 1024} kB at {start:x} {name or '[anonymous]'}{arena}")
            for index in range(samples):
                offset = (end - start) * index // samples // 4096 * 4096
                data = read(start + offset, 256)
                if data:
                    lines.append(f"    +{offset:#x}  {ResourceOracle.describe_bytes(data)}")
        return "\n".join(lines) + "\n"

    @staticmethod
    def _memory_contents(pid: int) -> str:  # pragma: no mutate
        try:  # pragma: no mutate
            smaps = Path(f"/proc/{pid}/smaps").read_text()  # pragma: no mutate
            memory = os.open(f"/proc/{pid}/mem", os.O_RDONLY)  # pragma: no mutate
        except OSError:  # pragma: no mutate
            return ""  # pragma: no mutate

        def read(address: int, size: int) -> bytes:  # pragma: no mutate
            try:  # pragma: no mutate
                return os.pread(memory, size, address)  # pragma: no mutate
            except OSError:  # pragma: no mutate
                return b""  # pragma: no mutate
        try:  # pragma: no mutate
            return ResourceOracle.contents_report(ResourceOracle.anonymous_regions(smaps), read)  # pragma: no mutate
        finally:  # pragma: no mutate
            os.close(memory)  # pragma: no mutate

    @staticmethod
    def _memory(pid: int) -> str:
        texts = []
        for name in ("smaps_rollup", "smaps"):
            try:
                texts.append(Path(f"/proc/{pid}/{name}").read_text())
            except OSError:
                texts.append("")  # pragma: no mutate
        return ResourceOracle.memory_report(*texts)

    @staticmethod
    def children_report(children: list[tuple[int, str, bytes]], uptime: float, ticks: int) -> str:
        """`children.txt`: each child (pid, its /proc stat, its raw cmdline) with its
        state, age and command line, under a count of them by program."""
        lines = ["pid state age_s  command"]
        kinds: collections.Counter[str] = collections.Counter()
        for child, stat, cmdline in children:
            fields = stat[stat.rfind(")") + 2:].split()
            if len(fields) <= 19 or not fields[19].isdigit():
                continue
            age = uptime - int(fields[19]) / ticks
            argv = cmdline.replace(b"\0", b" ").decode(errors="replace").strip()
            lines.append(f"{child} {fields[0]} {age:8.1f}  {argv[:200]}")
            kinds[Path(argv.partition(" ")[0]).name or "?"] += 1
        lines.insert(0, f"{len(children)} direct children by program: {dict(kinds.most_common())}")
        return "\n".join(lines) + "\n"

    @staticmethod
    def fd_kind(target: str) -> str:
        """What a descriptor points at, as fds.txt counts it: a pseudo-file's kind
        (`pipe`, `socket`, `anon_inode`), the terminal, a device, or a file by its
        extension."""
        if ":" in target and not target.startswith("/"):
            return target.partition(":")[0]
        if target.startswith("/dev/pts"):
            return "/dev/pts"
        if target.startswith("/dev"):
            return target
        return "file:" + Path(target).suffix

    @staticmethod
    def fds_report(targets: list[str]) -> str:
        kinds = collections.Counter(ResourceOracle.fd_kind(target) for target in targets)
        return "\n".join(f"{n:5d}  {kind}" for kind, n in kinds.most_common()) + "\n"

    @staticmethod
    def threads_report(now: collections.Counter[str], baseline: collections.Counter[str]) -> str:
        lines = ["threads by name: now (at the baseline, change)"]
        for thread, count in now.most_common():
            was = baseline.get(thread, 0)
            lines.append(f"  {count:4d}  ({was:4d}, {count - was:+d})  {thread}")
        for thread, was in baseline.items():
            if thread not in now:
                lines.append(f"     0  ({was:4d}, {-was:+d})  {thread}")
        return "\n".join(lines) + "\n"

    @staticmethod
    def _uptime(path: Path = Path("/proc/uptime")) -> float:
        """Seconds since boot, the clock /proc/<pid>/stat's start times count on;
        0.0 when it cannot be read."""
        try:
            return float(path.read_text().split()[0])
        except (OSError, ValueError, IndexError):
            return 0.0

    @staticmethod
    def _child_pids(pid: int) -> list[int]:
        try:
            return [int(c) for task in Path(f"/proc/{pid}/task").iterdir() for c in _task_children(task)]
        except (OSError, ValueError):
            return []

    @staticmethod
    def _read_child(pid: int) -> tuple[int, str, bytes] | None:
        try:
            return pid, Path(f"/proc/{pid}/stat").read_text(), Path(f"/proc/{pid}/cmdline").read_bytes()
        except OSError:
            return None

    @staticmethod
    def _fd_targets(pid: int) -> list[str]:
        targets = []
        try:
            descriptors = list(Path(f"/proc/{pid}/fd").iterdir())
        except OSError:
            return []
        for fd in descriptors:
            try:
                targets.append(os.readlink(fd))
            except OSError:
                continue
        return targets

    def _memory_views(self) -> str:  # pragma: no mutate
        """`memory-views.json`: what the app accounts to each open view (the
        `memory` query: text, undo history, layout and highlight caches) and
        their totals. A leak finding held 2.5 GB of heap for 100 MB of open
        documents (soak e53948e728c8) with nothing saying whether the documents'
        own caches and histories were that heap or something else held it."""
        try:
            return json.dumps(self.app.query("memory"), indent=1, sort_keys=True)
        except Exception as error:  # noqa: BLE001 - evidence, never the finding's failure
            return json.dumps({"error": str(error)})

    def _what_it_holds(self, pid: int) -> dict[str, bytes]:
        pids = self._child_pids(pid)
        children = [child for child in map(self._read_child, pids) if child is not None]
        out = {"children.txt": self.children_report(children, self._uptime(), os.sysconf("SC_CLK_TCK")).encode(),
               "fds.txt": self.fds_report(self._fd_targets(pid)).encode(),
               "threads.txt": self.threads_report(self._thread_names(pid), self.baseline_threads).encode(),
               "memory.txt": self._memory(pid).encode(),
               "memory-contents.txt": self._memory_contents(pid).encode(),
               "memory-views.json": self._memory_views().encode()}
        work = getattr(self.app, "work", None)
        logs = sorted(Path(work).glob("microide*.log"), key=lambda p: p.stat().st_mtime) if work else []
        log_text = ""
        for log in logs:
            with contextlib.suppress(OSError):
                log_text += log.read_text(errors="replace")
        binary = getattr(self.app, "binary", None)
        origins = terminal_origins(log_text, set(pids), Path(binary) if binary else None)
        if origins:
            out["children-origin.txt"] = origins.encode()
        if timeline := self.rss_timeline():
            out["rss-timeline.txt"] = timeline.encode()
        return out

    def sample(self) -> dict[str, int] | None:
        proc = self.app.proc
        if proc is None or proc.poll() is not None:
            return None
        pid = self.app.pid  # the app's own, not a recorder's (App.pid)
        if pid is None:
            return None
        if pid != self.pid:  # a relaunch starts a new baseline
            self.pid, self.baseline = pid, None
        base = Path(f"/proc/{pid}")
        try:
            fds = len(os.listdir(base / "fd"))
            status = (base / "status").read_text()
            fields = {key: value for key, _, value in (line.partition(":") for line in status.splitlines())}  # pragma: no mutate
            threads = int(fields["Threads"])
            rss = int(fields["VmRSS"].split()[0])
            children = sum(len(_task_children(task)) for task in (base / "task").iterdir())
        except (OSError, ValueError, KeyError):
            return None
        panes = self._terminal_panes()
        if panes is not None:
            self.last_panes = panes
        sample = {"fds": fds, "threads": threads, "rss_kb": rss, "children": children,
                  "panes": self.last_panes}
        self.samples.append(sample)
        if self.baseline is None:
            self.baseline = sample
            self.baseline_threads = self._thread_names(pid)
        return sample

    def _terminal_panes(self) -> int | None:
        """The terminal panes open in EVERY open project: one left in the background
        keeps its shells running, and `terminals` answers for the active project
        alone (soak 2d33d0bc377e: 70 shells of the project just switched away from
        read as a leak). A binary from before `projects` counted them answers
        `terminals` only. None when the app does not answer: the panes it had
        are still open, so `sample` keeps the last count (soak d1e39df0281e:
        a run that stopped answering with 84 panes open read none, and its
        shells and reader threads read as leaked)."""
        try:
            projects = self.app.query("projects")
            counted = [p["terminalPanes"] for p in projects
                       if isinstance(p, dict) and isinstance(p.get("terminalPanes"), int)] \
                if isinstance(projects, list) else []
            if counted:
                return sum(counted)
            tabs = self.app.query("terminals")
        except Exception:  # noqa: BLE001 - no answer: the caller keeps the last one
            return None
        tabs = tabs if isinstance(tabs, list) else tabs.get("tabs", [])
        return sum(max(1, len(tab.get("panes", []))) for tab in tabs)

    def check(self) -> list[tuple[str, str]]:
        sample = self.sample()
        if sample is None or self.baseline is None:
            return []
        out = []
        opened = max(0, sample.get("panes", 0) - self.baseline.get("panes", 0))
        budgets = {"fds": self.FD_BUDGET, "threads": self.THREAD_BUDGET, "children": self.CHILD_BUDGET,
                   "rss_kb": int(self.RSS_BUDGET_KB * max(1.0, q.SLOW_FACTOR / 2))}
        for name, budget in budgets.items():
            grown = sample[name] - self.baseline[name]
            held = self.PER_PANE[name] * opened
            over = grown - held - budget
            if over <= 0 or name in self.reported:
                continue
            # Asked only once the budget is passed: the answer walks every view.
            views = self.open_views_kb() if name == "rss_kb" else 0
            freed = self.freed_heap_kb() if name == "rss_kb" else 0
            if over <= views + freed:
                continue  # pragma: no mutate
            self.reported.add(name)
            if not self.evidence and self.pid is not None:
                self.evidence = self._what_it_holds(self.pid)
            out.append(("leak", f"the app's {name} grew by {grown} over the run "
                                f"({self.baseline[name]} -> {sample[name]}; budget {budget}"
                                + (f", plus {held} for {opened} more open terminal pane(s)" if held else "")
                                + (f", plus {views} its open views account for" if views else "")
                                + (f", plus {freed} its allocator holds freed" if freed else "")
                                + ")"))
        return out

    def freed_heap_kb(self) -> int:
        """What the app's allocator holds that the app has freed (the `status`
        query's heap.free), in kB. Resident, and not a leak: nothing owns it.
        A run over 50 MB diffs ended 1.94 GB above its baseline with 341 MB in
        its open views, and 1.1 GB of the rest was memory the app had given
        back to an allocator that keeps it (soak 141660795954). A binary
        without the figure, or one that does not answer, has freed nothing."""
        try:
            return int(self.app.query("status")["heap"]["free"]) // 1024
        except Exception:  # noqa: BLE001 - no answer, or no such figure in it: nothing freed
            return 0

    def open_views_kb(self) -> int:
        """What the app accounts to its open views (the `memory` query's totals:
        text, undo history, caches, a diff's tables), in kB. Memory in use for
        what is open is not a leak: two diffs of a 50 MB file held 2.2 GB, all of
        it given back when they closed, and were filed as one 38 times (soak
        e53948e728c8). A binary without the query, or one that does not answer,
        accounts for nothing and the budget stands."""
        try:
            totals = self.app.query("memory").get("totals") or {}
            return sum(int(value) for key, value in totals.items() if key != "documents") // 1024
        except Exception:  # noqa: BLE001 - no answer, or not this query's: nothing accounted
            return 0


def latency_subject(what: str) -> str:
    """What a slow answer was to, as its finding names it: a query by its verb, a
    command line by its command -- never by the line.

    `what` is the request as the driver labels it: `query 'ui'`, `hit-test`, or
    a command line's repr. The finding quoted that whole, and its signature
    masks a quoted text only up to 200 characters: `type` with a long argument
    was a signature per text typed (five of them open at once, for the one
    defect that a long line types slowly), while every other slow command, of
    whatever kind, shared the single `<q> took <n>s`.

    >>> latency_subject("query 'ui'"), latency_subject("hit-test")
    ('the ui query', 'hit-test')
    >>> latency_subject(repr('type "word word word"')), latency_subject(repr("format-document"))
    ('the type command', 'the format-document command')
    >>> latency_subject(repr("it's")), latency_subject("''")
    ('the it command', 'an empty command')
    """
    query = re.fullmatch(r"query '([\w-]+)'", what)
    if query:
        return f"the {query.group(1)} query"
    if what[:1] in "'\"" and what[-1:] == what[:1] and len(what) >= 2:
        try:
            line = ast.literal_eval(what)
        except (ValueError, SyntaxError):
            line = what[1:-1]  # pragma: no mutate
        verb = re.match(r"[\w-]+", str(line).lstrip())
        return f"the {verb.group(0)} command" if verb else "an empty command"
    return what


def waited_for_the_channels_own_flush(stall: str) -> bool:
    """The answer was late in the control channel's own wait: after every
    command it flushes the file writes, so that a save answers once the file
    holds the bytes. The soak runs its jobs at idle I/O priority, and under
    its load that wait is seconds of a disk the app was not given -- a wait no
    user's command makes (soak a5277452f7a1, 4fcc0bde5147: set-setting and
    git-worktrees, the stall stack in FileWriteService::Flush)."""
    return "FileWriteService::Flush" in stall and "ExecuteControlCommand" in stall


class Liveness:
    """Every control answer within `budget` seconds (stretched by the slow
    factor), its computing judged at a release build's speed (q.at_release_speed).
    One finding per run per query verb or command (latency_subject).

    Whose seconds they were is read off the app's main thread (App.note_latency:
    /proc's schedstat around the request). A thread that was runnable and not
    run was starved by the machine -- the soak fills every core on purpose --
    and that is not the app's latency: it is counted (`starved`) and not filed.
    So is an answer whose main thread slept in page faults (q.waited_for_pages).
    The 764 sightings of "query took Ns to answer" could not be told from that.
    What is filed says where the time went and carries the stack the app's
    stall watchdog printed (`evidence`)."""

    def __init__(self, app: q.App, budget: float = 2.5):
        self.app = app
        self.budget = budget * q.SLOW_FACTOR
        self.reported: set[str] = set()
        self.starved = 0
        self.evidence: dict[str, bytes] = {}

    def check(self) -> list[tuple[str, str]]:
        what, seconds = self.app.slowest_answer
        sched, stall = self.app.slowest_sched, self.app.slowest_stall
        waits = getattr(self.app, "slowest_waits", "")  # pragma: no mutate
        helpers = getattr(self.app, "slowest_helpers", None)
        profile = getattr(self.app, "slowest_profile", "")  # pragma: no mutate
        self.app.slowest_helpers = None
        self.app.slowest_profile = ""
        self.app.slowest_answer = ("", 0.0)
        self.app.slowest_sched, self.app.slowest_stall = None, ""
        self.app.slowest_waits = ""
        self.evidence = {}
        subject = latency_subject(what)
        if seconds <= self.budget or subject in self.reported:
            return []
        stall = self.app.resolve_stalls(stall)
        where = ""
        account = ""  # pragma: no mutate
        if sched is not None:
            ran, queued = sched
            if q.is_starved(seconds, queued):
                self.starved += 1
                return []
            account = q.sched_account(seconds, ran, queued)
            blocked = max(0.0, seconds - ran - queued)
            if blocked > ran and q.helpers_starved(helpers):
                # Blocked on the app's own threads, which the machine starved: the
                # soak's CPU renderer under full load (soak 049ca74b0cee, after the
                # lost-wake fix: every remaining sighting in libvulkan_lvp).
                self.starved += 1
                return []
            if blocked > ran and waited_for_the_channels_own_flush(stall):
                self.starved += 1
                return []
            if blocked > ran and q.waited_for_pages(waits):
                self.starved += 1
                return []
            judged = q.at_release_speed(seconds, ran)
            if judged <= self.budget:
                return []
            if judged != seconds:
                computing = min(seconds, ran)
                account += (f"\n{computing:.2f}s of it computing, counted as {computing / q.COMPUTE_FACTOR:.2f}s "
                            f"(this build computes {q.COMPUTE_FACTOR:g} times slower than a release one): "
                            f"{judged:.2f}s against the budget")
            where = "; its main thread was mostly " + ("computing" if ran >= blocked else
                                                       "blocked (I/O, a lock, a child)")
        self.reported.add(subject)
        # The request itself, whole, is evidence: which line, how long a text.
        self.evidence = {"latency.txt": "\n".join(filter(None, [
            f"{what} took {seconds:.2f}s (budget {self.budget:.1f}s)", account,
            "", "the app's stall watchdog during it (MICROIDE_TRACE_STALL_MS):" if stall else
            "the app's stall watchdog printed nothing during it (no single loop turn ran that long, "
            "or the binary predates the watchdog)", stall,
            "", "where the main thread sat while the answer was late (wchan, syscall nr and first arg; "
                "sampled every 0.2s):" if waits else "", waits])).encode() + b"\n"}
        if profile:
            # perf of the main thread while the answer was late: what it computed.
            self.evidence["latency-profile.txt"] = profile.encode()
        return [("latency", f"{subject} took {seconds:.2f}s to answer (budget {self.budget:.1f}s){where}")]


_FRAME_LINE = re.compile(r"microide redraw frame: frame=(\d+) reason=(\S+) requested=(\S+) rendered=(\S+) "
                         r".*? elapsed=([0-9.]+) ms")
_FRAME_PHASE = re.compile(r" (prepare|verify|present|cpu)=([0-9.]+)")


class FrameLatency:
    """A frame that took longer than `budget` to prepare and paint, read off the
    app's redraw trace (`microide redraw frame: ... elapsed=N ms`): the time
    between the input and the picture, which an answer's latency (Liveness)
    does not see when the slow part is the paint. One finding per run per frame
    reason; the redraw trace before it is the evidence.

    The time the redraw verifier took (`verify=`, a second full render and a
    pixel compare that only a QA run pays, inside a partial frame's `elapsed`)
    is not the frame's: three quarters of the slow frames the soak filed were
    partial ones (soak 7668ea621386). The evidence names where the rest went
    (`prepare=`, `present=`; what is left is the paint).

    What the frame spent computing (`cpu=`, the main thread's CPU time over the
    frame's own work) is judged at the speed of a release build
    (q.COMPUTE_FACTOR): the soak's default build is unoptimised, and the literal
    scan of a 50 MB document that kept soak 7668ea621386 open took 1268 ms in it
    and 55 in the release build. What it spent waiting -- on a file, a lock, a
    child, the GPU -- is as long in either, and counts whole."""

    def __init__(self, app: q.App, budget: float = 0.5):
        self.app = app
        self.budget_ms = budget * 1000.0 * q.SLOW_FACTOR
        self.offset: int | None = None
        self.reported: set[str] = set()
        self.evidence: dict[str, bytes] = {}
        self.starved = 0
        self._sched: tuple[tuple[float, float] | None, float | None, float] | None = None
        self._page_reads: int | None = None

    def _page_reads_since_last_check(self) -> int | None:
        """The main thread's waits for a page from the disk since the previous
        check: evidence only. A frame of 2700 ms with 52 of CPU, on a machine
        whose disk was stalled, could not be told from one that read a file
        (soak 15e11799a321)."""
        read = getattr(self.app, "_main_thread_page_reads", None)
        now = read() if callable(read) else None
        before, self._page_reads = self._page_reads, now if isinstance(now, int) else None
        return self._page_reads - before if before is not None and self._page_reads is not None else None

    def _sched_since_last_check(self) -> tuple[float | None, tuple[float, float] | None]:
        """Over the window since the previous check: the seconds the main thread
        was runnable and waiting for a CPU, and the app's other threads' (their
        queued seconds together, the window's length) -- what LivenessOracle
        reads around a request, read here around the steps whose frames it
        judges. None where /proc could not say."""
        main = getattr(self.app, "_main_thread_sched", None)
        helpers = getattr(self.app, "_helper_threads_queued", None)
        main_now = main() if callable(main) else None
        helpers_now = helpers() if callable(helpers) else None
        now = (main_now if isinstance(main_now, tuple) else None,
               helpers_now if isinstance(helpers_now, (int, float)) else None, time.monotonic())
        before, self._sched = self._sched, now
        if before is None:
            return None, None
        main_queued = now[0][1] - before[0][1] if now[0] is not None and before[0] is not None else None
        helper_window = ((max(0.0, now[1] - before[1]), now[2] - before[2])
                         if now[1] is not None and before[1] is not None else None)
        return main_queued, helper_window

    @staticmethod
    def _earlier_scopes(lines: list[str], index: int) -> list[str]:
        """The slow frame's `[perf]` scope lines above the forty quoted before it.
        The app prints a frame's scopes as they close and its damage traces
        after them, ten lines each: the forty lines before a slow frame were
        all damage, and the scope that took the time -- `RefreshBufferSearch`,
        1180 ms, soak 7668ea621386 -- was only in the log's tail. Back to the
        frame before, whose scopes are its own."""
        start = index
        while start > 0 and _FRAME_LINE.search(lines[start - 1]) is None:
            start -= 1
        return [line for line in lines[start:max(start, index - 40)] if line.startswith("[perf]")]

    def check(self) -> list[tuple[str, str]]:
        self.evidence = {}
        main_queued, helpers = self._sched_since_last_check()
        page_reads = self._page_reads_since_last_check()
        size = self.app._log_size()
        if self.offset is None or size < self.offset:  # pragma: no mutate
            self.offset = size
            return []
        text = self.app.log_since(self.offset, 4 * 1024 * 1024)
        self.offset = size
        lines = text.splitlines()
        for index, line in enumerate(lines):
            match = _FRAME_LINE.search(line)
            if match is None:
                continue
            phases = {name: float(ms) for name, ms in _FRAME_PHASE.findall(line)}
            present, verify = phases.get("present", 0.0), phases.get("verify", 0.0)
            # Preparing and painting are the app's; presenting is the renderer's.
            # Here that is a software rasterizer whose threads the soak's load
            # starves: a frame that prepared in 30 ms and painted in 5 waited
            # 503 ms in present with 0.06 ms of CPU, and was filed (soak
            # 20582af046cc on bd4e46103).
            took = float(match.group(5)) - verify - present
            computing = min(took, phases.get("cpu", 0.0))
            judged = q.at_release_speed(took, computing)
            if judged <= self.budget_ms:
                continue
            waiting_s = (took - computing) / 1000.0
            if waiting_s > computing / 1000.0 and (
                    (main_queued is not None and q.is_starved(waiting_s, main_queued))
                    or q.helpers_starved(helpers)):
                # A frame that mostly waited while the machine kept the main
                # thread, or the renderer's rasterizer threads, from a CPU: 820 ms
                # of which 17 computing, under the soak's full load (soak
                # 11e88fb8a903). Counted, as LivenessOracle counts such answers.
                self.starved += 1
                continue
            reason = match.group(2)
            if reason in self.reported:
                continue
            self.reported.add(reason)
            where = (f"{took:.0f} ms of the frame's own: prepare {phases['prepare']:.0f}, "
                     f"paint {took - phases['prepare']:.0f}; the renderer's {present:.0f} ms to present and "
                     f"the redraw verifier's {verify:.0f} ms not counted\n") if "prepare" in phases else ""
            if judged != took:
                where += (f"{computing:.0f} ms of it computing, counted as {computing / q.COMPUTE_FACTOR:.0f} "
                          f"(this build computes {q.COMPUTE_FACTOR:g} times slower than a release one): "
                          f"{judged:.0f} ms against the budget\n")
            if page_reads is not None:
                where += f"the main thread waited for {page_reads} pages from the disk since the previous check\n"
            trace = self._earlier_scopes(lines, index) + lines[max(0, index - 40):index + 1]
            self.evidence = {"frame-latency.txt": "\n".join(trace).encode() + b"\n" + where.encode()}
            return [("latency", f"a {reason} frame took {took:.0f} ms to prepare and paint "
                                f"({match.group(3)} requested, {match.group(4)} rendered; budget "
                                f"{self.budget_ms:.0f} ms)")]
        return []


def caret_bounds_reports(log: str, binary: Path | None = None) -> str:
    """Each `microide caret-bounds:` report in `log` with its backtrace lines;
    with `binary`, the frames resolved to function and file:line as a crash
    stack's are (the raw `microide(+0x...)` offsets cost a hand addr2line run to
    name ReplaceAllRanges in soak 872c8984d39b).

    >>> caret_bounds_reports("x\\nmicroide caret-bounds: here: f has its caret at 2:3\\n  #1 a\\n  #2 b\\ny\\n")
    'microide caret-bounds: here: f has its caret at 2:3\\n  #1 a\\n  #2 b\\n'
    """
    reports: list[list[str]] = []
    taking = False  # pragma: no mutate
    for line in log.splitlines():
        if "microide caret-bounds:" in line:
            taking = True
            reports.append([line])
        elif taking and line.startswith("  #"):
            reports[-1].append(line)
        else:
            taking = False  # pragma: no mutate
    if binary is None:
        return "".join(line + "\n" for report in reports for line in report)
    # The app numbers its frames ("  #1 module(+0x...) [0x...]"); the resolver
    # reads bare backtrace_symbols lines.
    return "".join(q.symbolize_backtrace("\n".join([report[0], *(re.sub(r"^\s*#\d+\s+", "", line)
                                                                   for line in report[1:])]), binary)
                   for report in reports)


class InvariantOracle:
    """The workspace's structural rules, asked of the app itself (the
    `invariants` query, ControlInvariantsQuery.h): groups against the split
    tree, tabs against their payloads, one Untitled number per buffer, one
    buffer per file, every caret inside its buffer, and (deep) the focused
    editor's layout tables against a fresh build.

    Asked every few steps, so a broken rule is found within a few actions of
    the one that broke it -- the symptom-reading oracles find it when it shows,
    which for the duplicated Untitled-N was a kill -9 hundreds of steps later."""

    def __init__(self, app: q.App):
        self.app = app
        self.reported: set[str] = set()
        self.evidence: dict[str, bytes] = {}
        self.unavailable = False
        self.checks = 0

    def check(self, deep: bool = False) -> list[tuple[str, str]]:
        self.evidence = {}
        if self.unavailable:
            return []
        try:
            answer = self.app.query("invariants", {"deep": deep})
        except q.AppGone:
            return []
        except q.QaFailure as failure:
            if "unknown query" in str(failure):
                self.unavailable = True  # a binary from before the query (an old finding's replay)
            return []
        self.checks += 1
        found = []
        for violation in answer.get("violations") or []:
            rule, detail = str(violation.get("rule")), str(violation.get("detail"))
            if rule in self.reported:
                continue
            self.reported.add(rule)
            found.append(("invariant", f"{rule}: {detail}"))
        if found:
            self.evidence = {"invariants.json": json.dumps(answer, indent=1).encode()}
            for name, verb, args in (("tabs.json", "tabs", None), ("documents.json", "documents", {"all": True}),
                                     ("editor.json", "editor", None)):
                with contextlib.suppress(Exception):
                    self.evidence[name] = json.dumps(self.app.query(verb, args), indent=1).encode()
            # The app's own report of the first caret it left outside a document,
            # with the stack that left it (MICROIDE_TRACE_CARET_BOUNDS) -- likely
            # steps before this check, and out of the log tail's reach.
            with contextlib.suppress(Exception):
                if reports := caret_bounds_reports(self.app.log_since(0, 8 * 1024 * 1024),
                                                   getattr(self.app, "binary", None)):
                    self.evidence["caret-bounds.txt"] = reports.encode()
        return found


def _utf8_boundaries(raw: bytes) -> set[int]:
    """The offsets in `raw` that are not inside a character: every well-formed
    UTF-8 sequence is one character, and every byte that is not part of one --
    a stray continuation byte in binary data, a cut-off lead -- is one on its own.
    Reading every 0x80-0xBF byte as "inside a character" called a span beside a
    lone 0x97 a split (soak 1b3aae58e0b7, 883 sightings on binary lines)."""
    out = {0}
    offset = 0
    for character in raw.decode("utf-8", "surrogateescape"):  # pragma: no mutate
        size = len(character.encode("utf-8", "surrogateescape"))  # pragma: no mutate
        offset += size
        out.add(offset)
    return out


class StructuralDiffOracle:
    """What the compare view's structural refinement claims, held against what it
    shows (the `compare` query: rows, hunks and each side's novel byte spans).

    - spans: inside their line, sorted, non-overlapping, on UTF-8 boundaries, and
      only where the row has that side and is not unchanged;
    - layout only: a hunk whose two sides are the same tokens (words and single
      punctuation characters) marks no token -- re-indenting, re-wrapping or re-spacing code costs
      nothing (checked where no string or comment could make whitespace matter);
    - a real change shows: a hunk whose sides differ beyond whitespace marks a
      token, or adds or deletes a row with text -- never "layout only".

    Rows with cut text (`textTruncated`) are skipped, and a cut row list is
    checked only up to the cut, hunk by complete hunk."""

    # The backtick too: it is a string quote of the diff's default syntax
    # (DiffSyntax::string_quotes) and its strings span lines, so re-indenting a
    # Markdown line of inline code changes a string's text (soak 96055d2c8eec,
    # 173 of its sightings: CHANGELOG.md continuation lines, the backtick marked).
    _QUOTES_OR_COMMENTS = ('"', "'", "`", "//", "/*", "#")
    # The diff's own token rule (src/compare/DiffSyntax.cpp): a word, a run of
    # ASCII operator characters as ONE token (`->`, `+=`, `.-`), or any other
    # single non-space character -- a bracket, a quote, `,` or `;`, a non-ASCII
    # symbol. Splitting every operator character, as this did, called deleting
    # the space in `-S . -B` layout only, though it fused `.` and `-` into the
    # operator `.-`: a real change of token, rightly marked (soak 96055d2c8eec,
    # 2026-11-21). Comments and strings, whose lexing differs by language, are
    # skipped below anyway.
    #
    # A word and a space are the diff's too, not Python's `\w` and `\s`
    # (WordTokenEnd, util::Utf8IsIdentifierCodepoint, IsSpaceByte): a word is
    # ASCII letters, digits, `_` and `$` and every non-ASCII character outside
    # the blocks below, so a combining mark belongs to the word it follows and a
    # line break between a letter and its marks makes two words of one (soak
    # 96055d2c8eec, 2026-12-19: "a" + U+0308 U+0304); only the ASCII blanks are
    # space, so a no-break space is a token of its own. A byte that is not UTF-8
    # (`_side_text` keeps it as a lone surrogate) is one too.
    _NOT_IN_A_WORD = ("\u00a0\u2000-\u206f\u2190-\u2bff\u3000-\u303f\udc80-\udcff\ufeff\ufffd"
                      "\U0001f000-\U0001fbff")
    _WORD = rf"(?:[A-Za-z0-9_$]|(?![{_NOT_IN_A_WORD}])[^\x00-\x7f])+"
    _OPERATORS = r"[!#%&*+\-./:<=>?@\\^|~\x00-\x08\x0e-\x1f\x7f]+"
    _TOKEN = re.compile(rf"{_WORD}|{_OPERATORS}|[^ \t\r\f\v\n]")

    @classmethod
    def _tokens(cls, text: str) -> list[str]:
        return cls._TOKEN.findall(text)

    @staticmethod
    def _side_bytes(row: dict, side: str) -> bytes:
        return bytes.fromhex(row[f"{side}Hex"]) if row.get(f"{side}Hex") \
            else str(row.get(f"{side}Text", "")).encode()

    @classmethod
    def _side_text(cls, row: dict, side: str) -> str:
        """The side's text with each byte that is not UTF-8 kept as itself (a lone
        surrogate), not as the U+FFFD the query's JSON shows for it: a line of
        Latin-1 bytes and the same line with real U+FFFD characters are different
        text, and the diff rightly marks them (soak 96055d2c8eec, 2026-12-19)."""
        return cls._side_bytes(row, side).decode("utf-8", "surrogateescape")  # pragma: no mutate

    def __init__(self, app: q.App):
        self.app = app
        self.evidence: dict[str, bytes] = {}

    def check(self) -> list[tuple[str, str]]:
        self.evidence = {}
        try:
            diff = self.app.query("compare")
        except Exception:  # noqa: BLE001 - a dead or busy app is another oracle's
            return []
        if not diff.get("available"):
            return []
        rows = diff.get("rows") or []
        found: list[tuple[str, str]] = []
        hunks: dict[int, list[dict[str, Any]]] = collections.defaultdict(list)
        for index, row in enumerate(rows):
            if (hunk := row.get("hunk")) is not None and hunk >= 0:
                hunks[hunk].append(row)
            if row.get("textTruncated"):
                continue
            for side, present in (("left", row.get("leftLine", 0) > 0), ("right", row.get("rightLine", 0) > 0)):
                spans = row.get(f"{side}Spans") or []
                if not spans:
                    continue
                where = f"row {index + 1} ({row.get('kind')}, {side} line {row.get(side + 'Line')})"
                if not present or row.get("kind") == "unchanged":
                    found.append(("diff", f"the {side} side of {where} marks novel tokens on a side "
                                          f"that {'is absent' if not present else 'did not change'}"))
                    continue
                # The spans are offsets into the line's real bytes: the JSON text of
                # a line that is not valid UTF-8 has U+FFFD in place of each bad
                # run, so such a side comes with its exact bytes as hex.
                raw = self._side_bytes(row, side)
                last = 0
                boundaries = _utf8_boundaries(raw)
                for start, end in spans:
                    if not (last <= start < end <= len(raw)):
                        found.append(("diff", f"the {side} side of {where} has a novel span [{start}, {end}) "
                                              f"outside its {len(raw)}-byte line or out of order"))
                        break
                    if any(at not in boundaries for at in (start, end)):
                        found.append(("diff", f"the {side} side of {where} has a novel span [{start}, {end}) "
                                              f"that splits a character"))
                        # The row as the query gave it, and the bytes the check
                        # read: a split is the app's or this check's, and only
                        # the row says which.
                        self.evidence.setdefault(f"split-span-row-{index + 1}.json", json.dumps(
                            {"row": row, "side": side, "bytes": raw.hex()}, indent=1).encode())
                        break
                    last = end
        complete = sorted(hunks)[:-1] if diff.get("rowsTruncated") else sorted(hunks)
        for hunk in complete:
            members = hunks[hunk]
            if any(r.get("textTruncated") for r in members):
                continue
            left = "\n".join(self._side_text(r, "left") for r in members if r.get("leftLine", 0) > 0)
            right = "\n".join(self._side_text(r, "right") for r in members if r.get("rightLine", 0) > 0)
            marked = any(r.get("leftSpans") or r.get("rightSpans") for r in members)
            # A hunk that starts inside a string or comment on one side (a quote
            # left open above it) is lexed as that literal's text there, so
            # layout can change its tokens (soak 96055d2c8eec, an indented README
            # line below an open backtick).
            if any(r.get("hunkEntersLiteral") for r in members):
                continue
            # Layout only means the same TOKENS, not the same characters once the
            # whitespace is gone: a line break inside an identifier splits it into
            # two, and marking both is right (soak 96055d2c8eec,
            # "cmake_minimum_required" -> "cmake" / "_minimum_required").
            if self._tokens(left) == self._tokens(right):
                if marked and not any(m in left + right for m in self._QUOTES_OR_COMMENTS):
                    found.append(("diff", f"hunk {hunk + 1} changes only whitespace and line breaks, "
                                          f"and marks tokens novel"))
                    self.evidence[f"structural-hunk-{hunk + 1}.json"] = json.dumps(members, indent=1).encode()
            elif not marked and not any(r.get("kind") in ("added", "deleted") and
                                        (r.get("leftText", "") + r.get("rightText", "")).strip()
                                        for r in members):
                found.append(("diff", f"hunk {hunk + 1} changes more than whitespace, and shows it as "
                                      f"layout only (no novel token, no added or deleted line)"))
                self.evidence[f"structural-hunk-{hunk + 1}.json"] = json.dumps(members, indent=1).encode()
        return found


class IdleOracle:
    """After a quiet second, the app's main thread sleeps: voluntary wakes per
    second of the thread named `microide` (its main thread) within a budget.
    Measured idle under Xvfb with the caret blinking: 40-60/s (2026-11-08); a
    busy loop or a timer firing per millisecond is thousands. Involuntary
    switches are left out: they count the machine's load, not the app."""

    BUDGET_PER_SECOND = 250.0
    FILES_MOVED = ("microide mirror-sync: pull path=", "microide mirror-sync: push path=")
    # What painting one frame costs the main thread in waits here: the software
    # rasterizer's threads and, twice over, the redraw verifier's second render
    # and readback. Measured idle with the caret blinking (2026-12-02): 11
    # wakes/s without the verifier, 77 with it, at two frames a second; a
    # sighting's 6 frames went with 382. The wakes of the frames painted are
    # the frames' -- 182 sightings of soak a64655101a5a counted them as a spin.
    WAKES_PER_FRAME = 100.0
    # An idle app paints the caret's blink, a notification leaving, a late
    # result: a few frames a second. A surface that keeps asking for frames is
    # the repaint loop the wake count used to stand in for.
    FRAME_BUDGET_PER_SECOND = 20.0

    def __init__(self, app: q.App):
        self.app = app
        self.reported = False
        self.evidence: str | None = None  # what the main thread did, when it fired

    def _main_thread_wakes(self) -> int | None:
        proc = self.app.proc
        if proc is None or proc.poll() is not None:
            return None
        try:
            pid = self.app.pid
            status = Path(f"/proc/{pid}/task/{pid}/status").read_text()
        except OSError:
            return None
        for line in status.splitlines():
            if line.startswith("voluntary_ctxt_switches:"):
                return int(line.split()[1])
        return None

    def _log_size(self) -> int:
        """How much the app has logged, 0 for an app that logs to no file."""
        log_path = getattr(self.app, "log_path", None)
        return log_path.stat().st_size if log_path is not None and log_path.exists() else 0

    def _thread_sample(self) -> str:
        """Every thread's CPU and switches so far (thread_cost), "" for no app."""
        proc = self.app.proc
        if proc is None or proc.poll() is not None:
            return ""
        return thread_cost.local_sample(self.app.pid)

    def _sample_main_thread(self) -> str:
        """Where the main thread is right now: its kernel wait channel and syscall."""
        proc = self.app.proc
        if proc is None:
            return ""
        base = Path(f"/proc/{self.app.pid}/task/{self.app.pid}")
        parts = []
        for name in ("wchan", "syscall"):
            try:
                parts.append(((base / name).read_text().split() or ["-"])[0])
            except OSError:
                parts.append("?")
        return " ".join(parts)

    def check(self) -> list[tuple[str, str]]:
        if self.reported:
            return []
        # Settled first: the app's own idle answer (App.settle_quiet waits on the
        # `idle` query), not a fixed second -- half of this oracle's two seconds,
        # every time it ran (profiled 2026-11-13). The window below is the measure.
        self.app.settle_quiet(most=1.0)
        screens = self._terminal_screens()
        actions = self.app.actions if isinstance(getattr(self.app, "actions", None), list) else []
        actions_before = len(actions)
        window = 1.0 * q.SLOW_FACTOR
        # What the wakes were: the main thread's wait channel and syscall sampled
        # through the window. The count alone said "too many" and nothing about
        # whom to blame -- a terminal streaming output, a timer, a lock (soak
        # a64655101a5a, every build since the oracle landed).
        # And who was busy: the main thread is woken BY something, and the wait
        # channel only says it was asleep in poll. Every thread's CPU and switches
        # over the window name the worker that kept waking it (a64655101a5a again:
        # 686 wakes a second during a remote pull, and no thread named).
        samples: list[str] = []
        threads_before = self._thread_sample()
        log_start, before, started = self._log_size(), self._main_thread_wakes(), time.monotonic()
        deadline = started + window
        while not _past(deadline):
            samples.append(self._sample_main_thread())
            time.sleep(window / 40)
        # The rates are over the time the window took, which a starved machine
        # stretches: 24 frames of a caret blinking at 530 ms, painted in 7.5 s, were
        # filed as 24 a second (soak 25e55e70072f; so were its other two kept sightings).
        log_end, after, seconds = self._log_size(), self._main_thread_wakes(), time.monotonic() - started
        seconds = max(window, seconds)
        threads = thread_cost.IdleCost(threads_before, self._thread_sample(), time.monotonic() - started)
        if before is None or after is None:
            return []
        # A terminal whose program wrote during the window painted what it wrote:
        # that is output, not an idle app (soak 25e55e70072f, a loop echoing a line
        # every 10 ms between the app's idle points). The next window measures again.
        if screens is not None and self._terminal_screens() != screens:
            return []
        # Likewise a file the external churn rewrote in the window: the tree and
        # the git status repaint what changed on disk, four times a second at the
        # churn's pace (soak 25e55e70072f on 9c39ef987, 23 frames in the window).
        if any("churn" in row or "external" in row for row in actions[actions_before:]):
            return []
        rate = (after - before) / seconds
        logged: list[str] = []
        if log_end > log_start:
            try:
                with open(self.app.log_path, "rb") as log:
                    log.seek(log_start)
                    logged = log.read(log_end - log_start).decode(errors="replace").splitlines()
            except OSError:
                pass
        # A mirror that moved files in the window is at work, not idle: a pull of 20,000
        # small files wakes the shell for each batch that lands (soak a64655101a5a, every
        # sighting that logged its window). One that never ends is the settle oracle's.
        if any(line.startswith(self.FILES_MOVED) for line in logged):
            return []
        frames = [line for line in logged if "redraw frame" in line]
        frame_rate = len(frames) / seconds
        stretch = max(1.0, q.SLOW_FACTOR)
        for_frames = frame_rate * self.WAKES_PER_FRAME
        woke = rate > self.BUDGET_PER_SECOND * stretch + for_frames
        repainted = frame_rate > self.FRAME_BUDGET_PER_SECOND * stretch
        if woke or repainted:
            reasons = collections.Counter(
                _trace_field(line, "reason=") for line in frames if "reason=" in line)
            self.evidence = "\n".join([
                f"voluntary wakes/s: {rate:.0f} (budget {self.BUDGET_PER_SECOND:.0f}, and {for_frames:.0f} "
                f"allowed for {frame_rate:.0f} frames/s at {self.WAKES_PER_FRAME:.0f} a frame)",
                f"frames in the window: {len(frames)} {dict(reasons)}",
                *self._repainted_regions(frames),
                f"log lines in the window: {len(logged)}, over {seconds:.2f} s ({window:.2f} s asked for)",
                f"threads in the window: {threads}",
                "main thread wchan + syscall, sampled:",
                *(f"  {count:3d}  {sample}" for sample, count in collections.Counter(samples).most_common()),
                "last log lines:",
                *(f"  {line}" for line in logged[-40:]),
            ]) + "\n"
            self.reported = True
            if woke:
                return [("idle", f"the main thread woke {rate:.0f} times a second while the app was idle "
                                 f"(budget {self.BUDGET_PER_SECOND:.0f})")]
            return [("idle", f"the app painted {frame_rate:.0f} frames a second while it was idle "
                             f"(budget {self.FRAME_BUDGET_PER_SECOND:.0f})")]
        return []

    def _query_terminals(self) -> Any:
        return self.app.query("terminals")

    def _terminal_screens(self) -> dict[tuple[Any, Any], Any] | None:
        """Each terminal pane's screen generation (it moves on every write the
        program's output makes to the screen), or None when it cannot be read."""
        try:
            tabs = self._query_terminals()
        except q.QaFailure:
            return None
        if not isinstance(tabs, list):
            return None
        return {(tab.get("tab"), pane.get("pane")): pane.get("screenGeneration")
                for tab in tabs if isinstance(tab, dict)
                for pane in tab.get("panes", []) if isinstance(pane, dict)}

    def _repainted_regions(self, frames: list[str]) -> list[str]:
        """What the idle frames repainted: each frame's dirty bounds (the app logs
        them), most common first, with the UI elements under each -- the frame log
        said "dirty=1" and nothing about which surface kept asking."""
        bounds = collections.Counter(_trace_field(line, "bounds=") for line in frames if "bounds=" in line)
        if not bounds:
            return []
        try:
            elements = (self.app.ui() or {}).get("elements", [])
        except Exception:  # noqa: BLE001 - evidence only
            elements = []
        out = []
        # Which event asked for each frame (the frame trace's `event=`: a wake
        # channel's name or SDL's event type), most common first: the requester
        # that keeps an idle app repainting.
        events = collections.Counter(_trace_field(line, " event=") for line in frames if " event=" in line)
        if events:
            out.append("frames by the event that asked for them: " +
                       ", ".join(f"{count} x {name}" for name, count in events.most_common(5)))
        out.append("repainted bounds (x,y,w,h), most common first:")
        for text, count in bounds.most_common(3):
            try:
                x, y, w, h = (int(v) for v in text.split(","))
            except ValueError:
                continue
            under = [e["name"] for e in elements
                     if len(e.get("rect") or ()) == 4 and e["rect"][0] < x + w and x < e["rect"][0] + e["rect"][2]
                     and e["rect"][1] < y + h and y < e["rect"][1] + e["rect"][3]]
            out.append(f"  {count:3d}  {text}  under: {', '.join(under[:12]) or '-'}")
        return out



# What a state record can be found as at the next start: its first bytes
# overwritten, cut in half, or not readable by this user.
STATE_FAULT_KINDS = ("corrupt", "short", "unreadable")
# The records a launch that names its project reads, as the files of the state
# tree (under <state>/microide; `{project}` is the launched project's folder
# name, which its records' directory starts with) and as the app's notice names
# them (PersistenceService.cpp's RecordText). The list of open projects is read
# only by a launch with no project, which the monkey's is not, and another
# project's records only once it is switched to.
STATE_FAULT_RECORDS = {
    "recents": ("recents", "the recent projects and files"),
    "project-session": ("projects/{project}-*/session", "the project session"),
    "project-settings": ("projects/{project}-*/config", "the project settings"),
}


def _notice_texts(app: Any) -> list[str]:
    """The text of every notification the app holds, oldest first."""
    return [row.get("message") or "" for row in app.query("notifications")]


def damage_state_record(path: Path, kind: str) -> bytes:
    """Leaves the record at `path` as a fault of `kind` would; the bytes it then
    holds (an unreadable record keeps its own).

    >>> import tempfile
    >>> record = Path(tempfile.mkdtemp()) / "recents"
    >>> _ = record.write_bytes(bytes(range(40)))
    >>> damage_state_record(record, "short") == bytes(range(20)) == record.read_bytes()
    True
    >>> damaged = damage_state_record(record, "corrupt")
    >>> len(damaged), damaged[16:] == bytes(range(16, 20)), damaged[:16] != bytes(range(16))
    (20, True, True)
    >>> damage_state_record(record, "unreadable") == damaged, oct(record.stat().st_mode & 0o777)
    (True, '0o0')
    """
    data = path.read_bytes()
    if kind == "short":
        data = data[:len(data) // 2]
        path.write_bytes(data)
    elif kind == "corrupt":
        data = bytes(byte ^ 0x5A for byte in data[:16]) + data[16:]
        path.write_bytes(data)
    elif kind == "unreadable":
        path.chmod(0)
    else:
        raise ValueError(f"unknown state fault {kind!r}")
    return data


class StateLoadFault:
    """A state record damaged while the app is closed, and what the next start
    owes the user (PersistenceService::LoadStructuredRecord): it starts, and it
    says which record -- by the name a person knows it by. Damage it could tell
    is set aside, the damaged bytes kept in the file the notice names; a record
    it could not read is left exactly as it was, whatever the session then
    does, and once it can be read again a start has nothing to say.

    Run only with no unsaved buffer: the quit then asks nothing, and the
    project session holds no text only it has. The start over the fault may
    still come up with unsaved text -- the record's previous version (`.bak`),
    which the reader falls back to, can hold a buffer since saved -- and a
    session that is not written cannot keep it, so that quit asks; the oracle
    answers Discard."""

    NOTICE_SECONDS = 10.0
    QUIT_SECONDS = 15.0

    def __init__(self, app: q.App):
        self.app = app
        # How each fault ended, for the run's summary: one that found no record
        # to damage judged nothing.
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _state(self) -> Path:
        return Path(self.app.work) / "state" / "microide"

    def record(self, role: str) -> Path | None:
        """The record of `role` the next start reads, if this run has written it
        and it is the only one it can be: two projects of one folder name keep
        their records side by side, and which is the launched one's is not in
        the name."""
        project = Path(self.app.project).name if self.app.project else ""
        pattern = STATE_FAULT_RECORDS[role][0].format(project=glob.escape(project))
        found = [path for path in self._state().glob(pattern) if path.is_file()]
        return found[0] if len(found) == 1 else None

    def _notices(self) -> list[str]:
        return _notice_texts(self.app)

    def _notice(self, *openings: str) -> str | None:
        """The first notification that starts with one of `openings`, waited for."""
        end = time.monotonic() + self.NOTICE_SECONDS * q.SLOW_FACTOR
        while True:
            for message in self._notices():
                if message.startswith(openings):
                    return message
            if time.monotonic() >= end:
                return None
            time.sleep(0.1)

    def run(self, kind: str, role: str) -> list[tuple[str, str]]:
        app = self.app
        name = STATE_FAULT_RECORDS[role][1]
        damaged: dict[str, Any] = {}

        def damage() -> None:
            record = self.record(role)
            if record is None:
                return
            damaged["record"] = record
            damaged["bytes"] = damage_state_record(record, kind)
        try:
            app.restart(between=damage, record=False)
            if "record" not in damaged:
                self.outcomes["no record"] += 1
                return []
            self.outcomes[kind] += 1
            what = f"{name} ({kind}: {damaged['record'].name})"
            if not app.alive():
                return [("data", f"the app did not start with a damaged state record: {what}")]
            if kind == "unreadable":
                return self._judge_unreadable(what, name, damaged["record"], damaged["bytes"])
            return self._judge_damaged(what, name, damaged["record"], damaged["bytes"])
        finally:
            record = damaged.get("record")
            if record is not None and record.exists() and not os.access(record, os.R_OK):
                record.chmod(0o600)

    def _judge_damaged(self, what: str, name: str, record: Path, damaged: bytes) -> list[tuple[str, str]]:
        told = self._notice(f"Found damage in {name}", f"Could not read {name}")
        if told is None:
            return [("data", f"a start over a damaged state record said nothing of it: {what}; "
                             f"the notifications: {self._notices()}")]
        if told.startswith("Could not read"):
            # Damage in the bytes that say which format it is: not set aside,
            # because a later version may be what wrote it.
            return self._left_alone(what, record, damaged)
        kept = re.search(r"The damaged file is kept as (\S+?)\.(?= |$)", told)
        aside = Path(kept.group(1)) if kept else None
        if aside is None or not aside.is_file():
            return [("data", f"the notice of a damaged state record names no file that exists: {what}; {told!r}")]
        if aside.read_bytes() != damaged:
            return [("data", f"the file kept of a damaged state record does not hold the damaged bytes: {what}; "
                             f"{aside.name} has {len(aside.read_bytes())} bytes, the record had {len(damaged)}")]
        return []

    def _quit_discarding(self) -> bool:
        """Quits the app, answering Discard if it asks about unsaved text;
        whether it is gone."""
        app = self.app
        app.send("quit", record=False)
        end = time.monotonic() + self.QUIT_SECONDS * q.SLOW_FACTOR
        answered = False  # pragma: no mutate
        while app.alive() and not _past(end):
            try:
                asks = app.ui().get("modal") == "unsaved-prompt"
            except q.QaFailure:
                asks = False  # pragma: no mutate
            if asks and not answered:
                answered = True
                self.outcomes["asked before the quit"] += 1
                with contextlib.suppress(q.QaFailure):
                    app.send_line("key right", record=False)
                    app.send_line("key return", record=False)
            time.sleep(0.1)  # pragma: no mutate
        return not app.alive()

    def _left_alone(self, what: str, record: Path, before: bytes) -> list[tuple[str, str]]:
        try:
            mode = record.stat().st_mode & 0o777
            record.chmod(0o600)  # pragma: no mutate
            now = record.read_bytes()
            record.chmod(mode)
        except OSError as error:
            return [("data", f"a state record the app could not read is gone: {what}; {error}")]
        if now != before:
            return [("data", f"a state record the app could not read was written over: {what}; "
                             f"{len(before)} bytes before, {len(now)} after")]
        return []

    def _judge_unreadable(self, what: str, name: str, record: Path, before: bytes) -> list[tuple[str, str]]:
        app = self.app
        if self._notice(f"Could not read {name}") is None:
            return [("data", f"a start over a state record it could not read said nothing of it: {what}; "
                             f"the notifications: {self._notices()}")]
        found: list[tuple[str, str]] = []

        def readable_again() -> None:
            # The quit wrote every record the session changed: not this one.
            found.extend(self._left_alone(what, record, before))
            if record.exists():
                record.chmod(0o600)
        if not self._quit_discarding():
            return [("expect", f"an app that could not read a state record neither quit nor asked: {what}")]
        app.restart(between=readable_again, record=False)
        if found:
            return found
        if not app.alive():
            return [("data", f"the app did not start once its state record could be read again: {what}")]
        time.sleep(1.0 * q.SLOW_FACTOR)
        still = [message for message in self._notices()
                 if message.startswith((f"Could not read {name}", f"Found damage in {name}"))]
        if still:
            return [("data", f"a state record that can be read again is still reported: {what}; {still[0]!r}")]
        return []


class ReminderClock:
    """A note's reminder when its time comes, without waiting for it: the
    `note-clock` query moves the clock the reminders read (and the app's alarm
    is set by) ahead to the earliest pending one.

    What the app owes: every reminder due by the new time rings -- soon after
    the move (its ring is claimed in the note's file first) it is marked
    unseen, its next time is none or later, and a notice names its note -- and
    none that is due later has. A reminder already overdue before the
    move is not judged: one found overdue at a start is held until the notes
    have synced (NoteReminderService's launch hold)."""

    TOLD_SECONDS = 10.0

    def __init__(self, app: q.App):
        self.app = app
        self.outcomes: collections.Counter[str] = collections.Counter()

    def run(self) -> list[tuple[str, str]]:
        try:
            before = self.app.query("note-clock")
            pending = [row["due"] for row in before.get("reminders") or [] if row.get("due", 0) > before["now"]]
            if not pending:
                self.outcomes["nothing pending"] += 1
                return []
            self.app.query("note-clock", {"advance": min(pending) - before["now"]})
            found, rung = self._once_claimed(before)
            for note in rung:
                name = Path(note).stem
                if not self._told(f"Reminder: {name}"):
                    found.append(f"the reminder of {note} rang and no notice names the note")
        except q.QaFailure:
            self.outcomes["no answer"] += 1
            return []
        self.outcomes["disagreed" if found else f"rang:{len(rung)}"] += 1
        return [("state", detail) for detail in found]

    def _once_claimed(self, before: dict[str, Any]) -> tuple[list[str], list[str]]:
        """The verdict on the clock as it stands once the rings have landed: a
        ring is claimed in the note's file off the shell thread, so the answer
        to the move itself still lists what is due as pending."""
        end = time.monotonic() + self.TOLD_SECONDS * q.SLOW_FACTOR
        while True:
            found, rung = self.judge(before, self.app.query("note-clock"))
            if not found or _past(end):
                return found, rung
            time.sleep(0.1)  # pragma: no mutate

    def _told(self, opening: str) -> bool:
        end = time.monotonic() + self.TOLD_SECONDS * q.SLOW_FACTOR
        while True:
            if any(message.startswith(opening) for message in _notice_texts(self.app)):
                return True
            if _past(end):
                return False
            time.sleep(0.1)  # pragma: no mutate

    @staticmethod
    def judge(before: dict[str, Any], after: dict[str, Any]) -> tuple[list[str], list[str]]:
        """(what is wrong, the notes whose reminder rang) between two answers
        of `note-clock`.

        >>> before = {"now": 100, "reminders": [{"note": "a.md", "due": 160, "unseen": False},
        ...     {"note": "b.md", "due": 9000, "unseen": False}, {"note": "late.md", "due": 50, "unseen": False}]}
        >>> ReminderClock.judge(before, {"now": 161, "reminders": [{"note": "a.md", "due": 0, "unseen": True},
        ...     {"note": "b.md", "due": 9000, "unseen": False}, {"note": "late.md", "due": 50, "unseen": False}]})
        ([], ['a.md'])
        >>> wrong, rung = ReminderClock.judge(before, {"now": 161, "reminders": [
        ...     {"note": "a.md", "due": 160, "unseen": False}, {"note": "b.md", "due": 0, "unseen": True}]})
        >>> for line in wrong:
        ...     print(line)
        the reminder of a.md was due at 160 and at 161 it has not rung (due 160, unseen False)
        the reminder of b.md is due at 9000 and at 161 it has rung or moved (due 0, unseen True)
        the reminder of late.md is gone after the clock moved
        """
        now = after["now"]
        rows = {row["note"]: row for row in after.get("reminders") or []}
        wrong: list[str] = []
        rung: list[str] = []
        for was in before.get("reminders") or []:
            note, due = was["note"], was.get("due", 0)
            row = rows.get(note)
            if row is None:
                wrong.append(f"the reminder of {note} is gone after the clock moved")
            elif before["now"] < due <= now:
                if row.get("unseen") and (row.get("due", 0) == 0 or row["due"] > now):
                    rung.append(note)
                else:
                    wrong.append(f"the reminder of {note} was due at {due} and at {now} it has not rung "
                                 f"(due {row.get('due')}, unseen {row.get('unseen')})")
            elif due > now and (row.get("due") != due or row.get("unseen") != was.get("unseen")):
                wrong.append(f"the reminder of {note} is due at {due} and at {now} it has rung or moved "
                             f"(due {row.get('due')}, unseen {row.get('unseen')})")
        return wrong, rung


def cold_start_spec(rng: random.Random, files: list[str]) -> dict[str, Any]:
    """A `--control-spec` for a cold start, drawn from `rng`: settings (one the
    app does not have among them), files to open, breakpoints with every
    option, function breakpoints, commands (one unknown). Paths are the
    project's own, relative."""
    named = [name for name in files if name and not name.endswith("/")] or ["README.md"]
    spec: dict[str, Any] = {
        "settings": {"editor.tab_size": rng.choice(("2", "3", "8")), "no.such_setting": "1"},
        "open": rng.sample(named, min(len(named), rng.randint(1, 2))),
        "commands": [rng.choice(("sidebar-show git", "sidebar-show search", "toggle-terminal")), "no-such-command"],
    }
    if rng.random() < 0.5:
        spec["settings"]["editor.wrap"] = rng.choice(("word", "off"))
    if rng.random() < 0.8:
        spec["breakpoints"] = [
            {"file": rng.choice(named), "line": rng.randint(1, 9),
             **rng.choice(({}, {"condition": "argc > 1"}, {"hitCondition": "3"}, {"logMessage": "at {argc}"},
                           {"enabled": False}, {"condition": "n == 2", "hitCondition": "2", "logMessage": "n"}))}
            for _ in range(rng.randint(1, 3))]
    if rng.random() < 0.6:
        spec["functionBreakpoints"] = [{"name": "main"},
                                       {"name": f"run_{rng.randint(1, 9)}", "condition": "x > 0", "enabled": False}]
    return spec


class ColdStartSpec:
    """A cold start from `--control --control-spec <file>`: the app is quit with
    nothing unsaved and started on a spec, as a script or an agent starts it.

    What the start owes (dev-docs/control/control-channel.md, "Cold-start
    spec"): it answers every entry on its output, `ok` or not with a reason;
    a setting it has holds the value asked and one it does not have is
    refused; every breakpoint and function breakpoint of the spec is set with
    its condition, hit condition, log message and enabled state; every file
    of `open` is a tab. And the settings are for that start only: the next
    plain start has the values from before."""

    def __init__(self, app: q.App):
        self.app = app
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _settings(self) -> dict[str, str]:
        return {row["id"]: row.get("value") for row in self.app.query("settings") if row.get("id")}

    def _applied(self) -> dict[str, dict[str, Any]]:
        applied: dict[str, dict[str, Any]] = {}
        if not self.app.log_path:
            return applied
        for line in self.app.log_path.read_text(errors="replace").splitlines():
            if line.startswith("{") and '"applied"' in line:
                try:
                    row = json.loads(line)
                except json.JSONDecodeError:
                    continue
                applied[row.get("applied", "")] = row
        return applied

    def run(self, spec: dict[str, Any]) -> list[tuple[str, str]]:
        app = self.app
        try:
            same_project = app.query("status").get("projectRoot") == str(app.project)
            before = self._settings()
            path = Path(app.work) / "cold-start-spec.json"
            path.write_text(json.dumps(spec))
            extra = list(app._extra_args)
            app._extra_args = extra + ["--control", "--control-spec", str(path)]
            try:
                app.restart(record=False)
            finally:
                app._extra_args = extra
            if not app.alive():
                self.outcomes["did not start"] += 1
                return [("state", "the app did not start from a control spec")]
            found = self.judge(spec, Path(app.project), self._applied(), set(before), self._settings(),
                               app.query("breakpoints"), app.query("function-breakpoints"),
                               [tab["path"] for tab in app.query("tabs") if tab.get("path")])
            app.restart(record=False)
            after = self._settings()
            found += [f"a control spec's setting outlived its start: {key} is {after.get(key)!r}, was {value!r}"
                      for key, value in sorted(before.items()) if same_project and key in spec.get("settings", {})
                      and after.get(key) != value]
        except q.QaFailure:
            self.outcomes["no answer"] += 1
            return []
        self.outcomes["disagreed" if found else "applied"] += 1
        return [("state", detail) for detail in found]

    @staticmethod
    def judge(spec: dict[str, Any], project: Path, applied: dict[str, dict[str, Any]], known: set[str],
              settings: dict[str, str], breakpoints: list[dict[str, Any]], functions: list[dict[str, Any]], tabs: list[str]) -> list[str]:
        found = []

        def answer(command: str) -> dict[str, Any] | None:
            row = applied.get(command)
            if row is None:
                found.append(f"a control spec's entry was not answered: {command}")
            elif not isinstance(row.get("ok"), bool) or (not row["ok"] and not row.get("error")):
                found.append(f"a control spec's entry was answered without a verdict or a reason: {row}")
            return row
        for key, value in sorted((spec.get("settings") or {}).items()):
            row = answer(f"set-setting {key} {value}")
            if row is None:
                continue
            if key not in known:
                if row.get("ok"):
                    found.append(f"a control spec's setting the app does not have was taken: {key}")
            elif row.get("ok") and settings.get(key) != value:
                found.append(f"a control spec set {key} to {value} and it is {settings.get(key)!r}")
        for command in spec.get("commands") or []:
            answer(command)
        for name in spec.get("open") or []:
            if str(project / name) not in tabs:
                found.append(f"a control spec's file is not open: {name}")
        held = {(entry.get("file"), row.get("line")): row for entry in breakpoints for row in entry.get("breakpoints", [])}
        last = {(str(project / want["file"]), want["line"]): want for want in spec.get("breakpoints") or []}
        for (file, line), want in sorted(last.items()):
            row = held.get((file, line))
            asked = (want.get("enabled", True), want.get("condition"), want.get("hitCondition"), want.get("logMessage"))
            if row is None:
                found.append(f"a control spec's breakpoint is not set: {want['file']}:{line}")
            elif (row.get("enabled"), row.get("condition"), row.get("hitCondition"), row.get("logMessage")) != asked:
                found.append(f"a control spec's breakpoint {want['file']}:{line} is {row}, asked {want}")
        named = {row.get("name"): row for row in functions}
        for want in spec.get("functionBreakpoints") or []:
            row = named.get(want["name"])
            if row is None:
                found.append(f"a control spec's function breakpoint is not set: {want['name']}")
            elif (row.get("enabled"), row.get("condition")) != (want.get("enabled", True), want.get("condition")):
                found.append(f"a control spec's function breakpoint {want['name']} is {row}, asked {want}")
        return found


class SelfAccount:
    """The app's two accounts of itself, asked at the end of every run and held
    against what the run can see.

    The `surface` query is the inventory the monkey's coverage is measured
    against, read from the app's registries "so it cannot drift": what the app
    shows right now -- its focus, sidebar view, panel content, overlay mode,
    every tab's kind, every command a menu row names -- must be in it. The
    `memory` query is what the leak oracle subtracts from the process's memory
    before it calls the rest a leak: its totals must be the sum of its rows,
    with the text and history of a buffer counted once however many views show
    it, or the budget moves by bytes nobody holds."""

    BYTE_FIELDS = ("textBytes", "undoHistory", "layoutCache", "highlightTokens", "highlightStates",
                   "caretCaches", "diff")
    ONCE_PER_DOCUMENT = ("textBytes", "undoHistory")

    def __init__(self, app: q.App):
        self.app = app
        self.outcomes: collections.Counter[str] = collections.Counter()

    def check(self) -> list[tuple[str, str]]:
        try:
            surface = self.app.query("surface")
            shown = self.shown(self.app.ui(), self.app.query("tabs"))
            memory = self.app.query("memory")
        except q.QaFailure:
            self.outcomes["no answer"] += 1
            return []
        found = self.surface_findings(surface, shown) + self.memory_findings(memory)
        self.outcomes["disagreed" if found else "agreed"] += 1
        return [("state", detail) for detail in found]

    @staticmethod
    def shown(ui: dict[str, Any], tabs: list[dict[str, Any]]) -> dict[str, set[str]]:
        """What the app shows now, by the inventory list that must name it."""
        def visible(part: str, field: str) -> set[str]:
            state = ui.get(part) or {}
            return {state[field]} if state.get("visible") and state.get(field) else set()
        return {
            "focusTargets": {ui["focus"]} if ui.get("focus") else set(),
            "sidebarViews": visible("sidebar", "view"),
            "panelContents": visible("panel", "content"),
            "overlayModes": visible("overlay", "mode"),
            "tabKinds": {tab["kind"] for tab in tabs if tab.get("kind")},
        }

    @staticmethod
    def surface_findings(surface: dict[str, Any], shown: dict[str, set[str]]) -> list[str]:
        """
        >>> inventory = {"commands": ["save"], "focusTargets": ["editor"], "tabKinds": ["editor"],
        ...              "menus": {"File": [{"label": "Save", "command": "save"}]},
        ...              "contextMenus": {"file": [{"label": "Open"}, {"label": "Cut", "command": "cut"}]}}
        >>> for line in SelfAccount.surface_findings(inventory, {"focusTargets": {"editor"}, "tabKinds": {"notes"}}):
        ...     print(line)
        the app shows a notes the surface inventory's tabKinds does not list
        the surface inventory's context menu file runs cut, which is not one of its commands
        """
        found = []
        for inventory, names in sorted(shown.items()):
            for name in sorted(names - set(surface.get(inventory) or [])):
                found.append(f"the app shows a {name} the surface inventory's {inventory} does not list")
        commands = set(surface.get("commands") or [])
        for kind, table in (("menu", surface.get("menus") or {}), ("context menu", surface.get("contextMenus") or {})):
            for title, rows in sorted(table.items()):
                for row in rows:
                    if "command" in row and row["command"] not in commands:
                        found.append(f"the surface inventory's {kind} {title} runs {row['command']}, "
                                     "which is not one of its commands")
        return found

    @classmethod
    def memory_findings(cls, memory: dict[str, Any]) -> list[str]:
        """
        >>> row = {"document": 0, "textBytes": 10, "undoHistory": 4, "layoutCache": 7, "path": "/p/a"}
        >>> second = {**row, "textBytes": 10, "undoHistory": 0}
        >>> for line in SelfAccount.memory_findings({"views": [row, second], "totals": {
        ...         "documents": 2, "textBytes": 10, "undoHistory": 4, "layoutCache": 14}}):
        ...     print(line)
        the memory account counts textBytes of /p/a again for a second view of the same buffer (10 bytes)
        the memory account's total textBytes is 10 and its rows add up to 20
        the memory account's totals say 2 documents and its rows show 1
        """
        views = memory.get("views") or []
        totals = memory.get("totals") or {}
        found = []
        seen: set[Any] = set()
        for view in views:
            if view.get("document") in seen:
                for field in cls.ONCE_PER_DOCUMENT:
                    if view.get(field):
                        found.append(f"the memory account counts {field} of {view.get('path')} again for a second "
                                     f"view of the same buffer ({view[field]} bytes)")
            seen.add(view.get("document"))
        for field in cls.BYTE_FIELDS:
            added = sum(int(view.get(field) or 0) for view in views)
            if int(totals.get(field) or 0) != added:
                found.append(f"the memory account's total {field} is {totals.get(field)} and its rows add up to {added}")
        if int(totals.get("documents") or 0) != len(seen):
            found.append(f"the memory account's totals say {totals.get('documents')} documents and its rows "
                         f"show {len(seen)}")
        return found


def _remote_of(app: Any, mirror: Path) -> dict[str, Any]:
    """The status query's `remote` when the project at `mirror` is in front,
    else {} (another project is, or the app did not answer)."""
    try:
        status = app.query("status")
    except q.QaFailure:
        return {}
    root = status.get("projectRoot")
    if not root or Path(root) != Path(mirror):
        return {}
    return status.get("remote") or {}


class HostStall:
    """The host stops answering: its server is stopped where it stands, so it
    reads nothing, answers nothing and closes nothing -- a host that hangs, or
    a network that drops packets without a reset. No kill tells the app; only
    its own heartbeat can (LinkHeartbeat: a ping every 2 s, dead after three
    unanswered).

    What the app owes: it notices -- the project stops saying it is connected,
    or a new session is up -- within the heartbeat's limit and some room. That
    nothing was lost while it lasted is the convergence oracle's, which the
    run asks next. (Whether a stalled session is gone from the host afterwards
    is not judged: the notes link and the terminals hold sessions of their
    own, which need not have given up in the seconds the stall lasts.)"""

    NOTICE_SECONDS = 30.0

    def __init__(self, app: q.App, host: Any, mirror: Path):
        self.app = app
        self.host = host
        self.mirror = mirror
        self.outcomes: collections.Counter[str] = collections.Counter()

    def run(self) -> list[tuple[str, str]]:
        if _remote_of(self.app, self.mirror).get("state") != "ready":
            self.outcomes["not connected"] += 1
            return []
        stalled = set(self.host.server_pids())
        if not stalled:
            self.outcomes["no server"] += 1
            return []
        self.host.fault("stall")
        try:
            noticed = self._noticed(stalled)
        finally:
            self.host.fault("resume")
        if not self.app.alive():
            self.outcomes["app died"] += 1
            return []
        if not noticed:
            self.outcomes["unnoticed"] += 1
            seconds = self.NOTICE_SECONDS * q.SLOW_FACTOR
            return [("remote", f"the host answered nothing for {seconds:.0f} s and the project went on "
                               "saying it is connected")]
        self.outcomes["noticed"] += 1
        return []

    def _noticed(self, stalled: set[int]) -> bool:
        end = time.monotonic() + self.NOTICE_SECONDS * q.SLOW_FACTOR
        while self.app.alive():
            if _remote_of(self.app, self.mirror).get("state") != "ready":
                return True
            if set(self.host.server_pids()) - stalled:
                return True
            if _past(end):
                return False
            time.sleep(0.2)  # pragma: no mutate
        return True  # pragma: no mutate


class PushRefused:
    """The host refuses a save: the file there is read-only in a directory that
    takes no new file, as after a chmod or on a full or read-only disk. The
    text is typed and saved in the editor all the same.

    What the app owes: the user is told which file the host did not take (a
    notice, and the project counts it blocked); the text is in the mirror --
    what was typed is not lost; the host's file is what it was; and once the
    host takes writes again the save arrives, by itself or at the latest by
    the row's Retry.

    A file with older unsaved edits that changed on disk under them is not
    saved at all: the app says so and asks in a banner which text to keep. No
    save reaches the host then, so there is no refusal to judge."""

    CHANGED_UNDER_EDITS = "changed on disk since it was opened"
    TOLD_SECONDS = 30.0
    ARRIVE_SECONDS = 30.0

    def __init__(self, app: q.App, mirror: Path, host_root: Path):
        self.app = app
        self.mirror = mirror
        self.host_root = host_root
        self.outcomes: collections.Counter[str] = collections.Counter()
        # Of the last finding: where the text was typed and what each side
        # holds (_keep_evidence).
        self.evidence: dict[str, bytes] = {}

    def _remote(self) -> dict[str, Any]:
        return _remote_of(self.app, self.mirror)

    def _keep_evidence(self, name: str, typed: dict[str, Any], replies: dict[str, Any]) -> None:
        """What says whether the app lost the text or the typing went to another
        view: the replies to the oracle's lines, the tab in front with its kind,
        dirty flag and text -- when the text had been typed and now -- the
        notices, the blocked count, and the mirror's file."""
        said = {"replies": replies, "typed": typed, "now": self._in_front(), "remote": self._remote(),
                "notifications": _notice_texts(self.app)}
        self.evidence = {"refused-save.json": json.dumps(said, indent=1).encode(),
                         "refused-mirror-file": (self.mirror / name).read_bytes()}

    def _in_front(self) -> dict[str, Any]:
        shown = self.app.query("ui")
        return {"tab": self.app.active_tab(), "buffer": self.app.query("buffer"),
                "ui": {key: shown.get(key) for key in ("focus", "modal", "prompt", "overlay", "menu")}}

    def candidate(self, files: list[str]) -> str | None:
        """The first of `files` both sides hold alike as a regular file of text,
        that the host's own programs may write."""
        for name in files:
            host, mirror = self.host_root / name, self.mirror / name
            try:
                if host.is_symlink() or not host.is_file() or not os.access(host, os.W_OK):
                    continue
                data = host.read_bytes()
                if data != mirror.read_bytes():
                    continue
                data.decode("utf-8")  # pragma: no mutate
            except (OSError, UnicodeDecodeError):
                continue
            return name
        return None

    def run(self, name: str, marker: str) -> list[tuple[str, str]]:
        """Types `marker` as the first line of `name` and saves it while the
        host refuses the write."""
        remote = self._remote()
        if not RemoteConvergence.settled(remote) or remote.get("blocked") or remote.get("conflicts"):
            self.outcomes["not settled"] += 1
            return []
        host_file = self.host_root / name
        before = host_file.read_bytes()
        modes = (host_file.stat().st_mode & 0o7777, host_file.parent.stat().st_mode & 0o7777)
        host_file.chmod(0o444)
        host_file.parent.chmod(0o555)
        try:
            replies = {line: self.app.send_line(line, record=False) for line in (
                f"open {q.quote_arg(str(self.mirror / name))}", "goto 1:1", "type " + q.quote_arg(marker + "\n"))}
            typed = self._in_front()
            replies["save"] = self.app.send_line("save", record=False)
            if self.CHANGED_UNDER_EDITS in str(replies["save"].get("error")):
                self.outcomes["changed on disk first"] += 1
                return []
            found = self._refused(name, marker, host_file, before)
            if found:
                self._keep_evidence(name, typed, replies)
        except q.QaFailure as error:
            self.outcomes["not typed"] += 1
            found = [] if not self.app.alive() else [("remote", f"a save the host refuses could not be made: {error}")]
        finally:
            host_file.parent.chmod(modes[1])
            host_file.chmod(modes[0])
        if found or not self.app.alive() or self._remote().get("conflicts"):
            return found
        if not self._arrived(host_file, marker):
            self.outcomes["not sent after"] += 1
            return [("remote", f"a save the host refused was not sent once the host took it: {name} "
                               f"({self._remote().get('blocked')} blocked)")]
        self.outcomes["refused and sent"] += 1
        return []

    def _refused(self, name: str, marker: str, host_file: Path, before: bytes) -> list[tuple[str, str]]:
        end = time.monotonic() + self.TOLD_SECONDS * q.SLOW_FACTOR
        while True:
            if self._remote().get("conflicts"):
                # The host's file had changed and the project did not know yet:
                # the save is a conflict the user is asked about, not a refusal.
                self.outcomes["became a conflict"] += 1
                return []
            notices = _notice_texts(self.app)
            told = any(message.startswith(f"Cannot save {name} on ") for message in notices)
            if told and self._remote().get("blocked"):
                break
            if _past(end):
                self.outcomes["not told"] += 1
                return [("remote", f"a save the host refused was not reported: {name} "
                                   f"({self._remote().get('blocked')} blocked; the notifications: {notices})")]
            time.sleep(0.2)  # pragma: no mutate
        if marker.encode() not in (self.mirror / name).read_bytes():
            self.outcomes["text lost"] += 1
            return [("data", f"the text of a save the host refused is not in the mirror: {name}")]
        if host_file.read_bytes() != before:
            self.outcomes["host changed"] += 1
            return [("remote", f"the host's file changed under a save it refused: {name}")]
        return []

    def _arrived(self, host_file: Path, marker: str) -> bool:
        seconds = self.ARRIVE_SECONDS * q.SLOW_FACTOR
        for retry in (False, True):
            if retry:
                self.app.send_line(f"remote-blocked {q.quote_arg(str(self.mirror))} retry", record=False)
            end = time.monotonic() + seconds
            while not _past(end):
                if marker.encode() in host_file.read_bytes() and not self._remote().get("blocked"):
                    return True
                time.sleep(0.2)  # pragma: no mutate
        return False


CONFLICT_WAYS = ("local", "remote", "merge")
CONFLICT_ROWS = {"local": "Keep Local", "remote": "Take Remote", "merge": "Merge"}


class ConflictRows:
    """A conflict settled in the Host Conflicts section: the file is changed on the
    host and typed into and saved in the editor while the two are apart, and once they meet the
    conflict's row is ticked and one of Keep Local, Take Remote and Merge is
    pressed -- the rows a person uses, which no command of the run reaches.

    What the app owes: it raises the conflict (neither side's line is taken
    over the other's silently); Keep Local leaves both sides with this
    machine's text, Take Remote with the host's, and the conflict is gone;
    Merge opens the merge of the two and takes neither side until it is
    resolved (the run then keeps this machine's, so it ends settled)."""

    RAISE_SECONDS = 60.0
    SETTLE_SECONDS = 60.0
    ROW_SECONDS = 10.0

    def __init__(self, app: q.App, mirror: Path, host_root: Path):
        self.app = app
        self.mirror = mirror
        self.host_root = host_root
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _remote(self) -> dict[str, Any]:
        return _remote_of(self.app, self.mirror)

    def _connect_failed(self) -> bool:
        """Disconnected with a reason: a disconnect that was asked for has none."""
        remote = self._remote()
        return remote.get("state") == "disconnected" and bool(remote.get("error"))

    def _press(self, label: str) -> bool:
        """Clicks the Host Conflicts row called `label` once two looks find it in
        one place: the save that made the conflict also refreshes the lists above
        it, and a click where the row was opens another. False when it is not shown."""
        name = f"row:git/{label}"
        place: list[float] = []

        def still() -> bool:
            was = list(place)
            place[:] = next((e["rect"] for e in self.app.elements("row", prefix="row:git/") if e.get("name") == name), [])
            return bool(place) and place == was
        if not _await(self.app, self.ROW_SECONDS, still):
            return False
        x, y, w, h = place
        self.app.send_line(f"pointer click {x + w / 2:.1f} {y + h / 2:.1f}", record=False)
        return True

    def run(self, name: str, how: str, marker: str) -> list[tuple[str, str]]:
        remote = self._remote()
        if not RemoteConvergence.settled(remote) or remote.get("blocked") or remote.get("conflicts"):
            self.outcomes["not settled"] += 1
            return []
        host_file, mirror_file = self.host_root / name, self.mirror / name
        before = host_file.read_text()
        theirs, typed = f"{marker} on the host\n" + before, f"{marker} on this machine "
        try:
            self.app.send_line("remote-disconnect", record=False)
            host_file.write_text(theirs)
            self.app.send_line(f"open {q.quote_arg(str(mirror_file))}", record=False)
            self.app.send_line("goto 1:1", record=False)
            self.app.send_line("type " + q.quote_arg(typed), record=False)
            self.app.send_line("save", record=False)
            if not _await(self.app, self.ROW_SECONDS, lambda: _text_or_blank(mirror_file).startswith(typed)):
                self.outcomes["not made"] += 1
                return []
            ours = _text_or_blank(mirror_file)
            self.app.send_line("remote-reconnect", record=False)
            return self._judge(name, how, theirs, ours)
        except q.QaFailure as error:
            self.outcomes["not made"] += 1
            return [] if not self.app.alive() else [("remote", f"a conflict on {name} could not be made: {error}")]

    def _judge(self, name: str, how: str, theirs: str, ours: str) -> list[tuple[str, str]]:
        host_file, mirror_file = self.host_root / name, self.mirror / name

        def sides() -> tuple[str, str]:
            return _text_or_blank(mirror_file), _text_or_blank(host_file)
        def met() -> bool:
            return bool(self._remote().get("conflicts")) or sides() != (ours, theirs)
        # A first connection that fails (soak a732c2b00fd4: ssh took 8 s on a
        # recorded run and the link was given up) leaves the project
        # disconnected with the reason and a Reconnect row: the app does not
        # retry by itself, so the run presses it once more. Still apart, the two
        # never met, and whether it connects at all is RemoteConvergence's to say.
        came = _await(self.app, self.RAISE_SECONDS, lambda: met() or self._connect_failed())
        if came and not met():
            self.app.send_line("remote-reconnect", record=False)
            came = _await(self.app, self.RAISE_SECONDS, met)
            if not came and self._connect_failed():
                self.outcomes["not connected"] += 1
                return []
        if not came:
            self.outcomes["nothing happened"] += 1
            return [("remote", f"{name} was changed on both sides while apart and after "
                               f"{self.RAISE_SECONDS * q.SLOW_FACTOR:.0f} s there is no conflict and neither moved")]
        if not self._remote().get("conflicts"):
            self.outcomes["taken silently"] += 1
            return [("data", f"{name} was changed on both sides while apart and one side was taken without a "
                             f"conflict: the mirror opens with {sides()[0].splitlines()[:1]}, the host's with "
                             f"{sides()[1].splitlines()[:1]}")]
        self.app.send_line("remote-conflicts", record=False)
        if not self._press(f"[ ] {name}") or not _await(
                self.app, self.ROW_SECONDS, lambda: any(e.get("name") == f"row:git/[x] {name}"
                                              for e in self.app.elements("row", prefix="row:git/"))):
            self.outcomes["row not ticked"] += 1
            return [("state", f"the conflict on {name} has no row in the Host Conflicts section that a click ticks")]
        if not self._press(CONFLICT_ROWS[how]):
            self.outcomes["no action row"] += 1
            return [("state", f"the Host Conflicts section shows no {CONFLICT_ROWS[how]} row")]
        if how == "merge":
            return self._merged(name, theirs, ours, sides)
        wanted = ours if how == "local" else theirs
        if not _await(self.app, self.SETTLE_SECONDS, lambda: sides() == (wanted, wanted) and not self._remote().get("conflicts")):
            self.outcomes[f"{how}: not settled"] += 1
            mirror, host = sides()
            return [("data" if mirror != wanted else "remote",
                     f"{CONFLICT_ROWS[how]} on the conflict of {name} did not leave both sides with "
                     f"{'this machine' if how == 'local' else 'the host'}'s text: the mirror opens with "
                     f"{mirror.splitlines()[:1]}, the host's with {host.splitlines()[:1]} "
                     f"({self._remote().get('conflicts')} conflicts)")]
        self.outcomes[f"{how}: settled"] += 1
        return []

    def _merged(self, name: str, theirs: str, ours: str, sides: Callable[[], tuple[str, str]]) -> list[tuple[str, str]]:
        opened = _await(self.app, self.ROW_SECONDS, lambda: (self.app.active_tab() or {}).get("kind") == "merge")
        untouched = sides() == (ours, theirs)
        self.app.send_line(f"remote-resolve {q.quote_arg(name)} local", record=False)
        _await(self.app, self.SETTLE_SECONDS, lambda: not self._remote().get("conflicts"))
        if not opened:
            self.outcomes["merge: not opened"] += 1
            return [("state", f"Merge on the conflict of {name} opened no merge")]
        if not untouched:
            self.outcomes["merge: a side taken"] += 1
            return [("data", f"Merge on the conflict of {name} changed a side before anything was resolved")]
        self.outcomes["merge: opened"] += 1
        return []


def _text_or_blank(path: Path) -> str:
    try:
        return path.read_text(errors="replace")
    except OSError:
        return ""


HOST_HISTORY_LINES = 1500


def history_rows(text: str, tag: str) -> list[int]:
    """The numbers of the tagged lines a terminal holds, in the order it holds them.

    >>> history_rows("$ seq\\nQA-H7-1\\nQA-H7-2\\n(gap)\\nQA-H7-4\\nQA-H70-9\\n", "QA-H7-")
    [1, 2, 4]
    """
    return [int(n) for n in re.findall(rf"^{re.escape(tag)}(\d+)\s*$", text, re.MULTILINE)]


def history_verdict(rows: list[int], last: int) -> str | None:
    """What is wrong with the lines 1..`last` a terminal paged back in, if anything.

    >>> history_verdict([1, 2, 3, 4], 4), history_verdict([], 4)
    (None, 'none of its 4 lines')
    >>> history_verdict([3, 4], 4), history_verdict([1, 2, 4], 4)
    ('only lines 3 to 4 of 4', 'line 3 missing between 2 and 4')
    >>> history_verdict([1, 2, 2, 3, 4], 4), history_verdict([3, 1, 2, 4], 4), history_verdict([1, 2, 3], 4)
    ('line 2 twice', 'line 1 after line 3', 'its last line is 3 of 4')
    """
    if not rows:
        return f"none of its {last} lines"
    for before, after in zip(rows, rows[1:]):
        if after < before:
            return f"line {after} after line {before}"
        if after == before:
            return f"line {after} twice"
        if after != before + 1:
            return f"line {before + 1} missing between {before} and {after}"
    if rows[-1] != last:
        return f"its last line is {rows[-1]} of {last}"
    if rows[0] != 1:
        return f"only lines {rows[0]} to {last} of {last}"
    return None


class HostHistory:
    """A host terminal's history paged back in: a program on the host prints
    numbered lines, far more than the host sends a terminal it attaches; the
    app is killed and started again, so the terminal is attached afresh with the
    tail of what the host holds (a connection that only broke resumes where it
    was, and has nothing to page); then the terminal is scrolled up until it
    stops growing.

    What the app owes: every line the program printed, once, in order -- the
    tail it was given, and above it the pages it fetches from the host as the
    user scrolls to them."""

    PRINT_SECONDS = 30.0
    ATTACH_SECONDS = 60.0
    PAGE_SECONDS = 60.0

    def __init__(self, app: q.App, mirror: Path, wait_staged: Callable[[float], bool | None]):
        self.app = app
        self.mirror = mirror
        self.wait_staged = wait_staged
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _text(self) -> str:
        try:
            return str(self.app.query("terminal-output", {"lines": 20000})["text"])
        except (q.QaFailure, KeyError):
            return ""

    def _comes_back(self, last: str) -> bool:
        """Whether the terminal in front shows `last`; the next one is brought
        to the front when it does not. A terminal the kill left out of the
        session is adopted into a last tab, and the one in front stays there
        (openspec/specs/remote-terminal)."""
        if _remote_of(self.app, self.mirror).get("state") != "ready":
            return False
        if last in self._text():
            return True
        self.app.send_line("term-next", record=False)
        return False

    def run(self, counter: int, lines: int = HOST_HISTORY_LINES) -> list[tuple[str, str]]:
        if not RemoteConvergence.settled(_remote_of(self.app, self.mirror)):
            self.outcomes["not settled"] += 1
            return []
        tag = f"QA-H{counter}-"
        last = f"{tag}{lines}"
        try:
            self.app.send_line("set-setting terminal.restore_sessions true", record=False)
            self.app.send_line("term sh -c " + q.quote_arg(f"seq 1 {lines} | sed s/^/{tag}/; exec sh"), record=False)
            if not _await(self.app, self.PRINT_SECONDS, lambda: last in self._text()):
                self.outcomes["not printed"] += 1
                return []
            if self.wait_staged(CRASH_SAFETY_STAGED_LIMIT_S * q.SLOW_FACTOR) is False:
                self.outcomes["session not written"] += 1
                return []
            self.app.crash_and_relaunch(restore_workspace=True)
            if not _await(self.app, self.ATTACH_SECONDS, lambda: self._comes_back(last)):
                self.outcomes["tail not back"] += 1
                return [] if not self.app.alive() else [
                    ("remote", f"a host terminal that printed {lines} lines did not show its last one again "
                               f"{self.ATTACH_SECONDS * q.SLOW_FACTOR:.0f} s after the app was started again")]
            held = len(history_rows(self._text(), tag))
            self._page_up(tag)
        except q.QaFailure as error:
            self.outcomes["not made"] += 1
            return [] if not self.app.alive() else [("remote", f"a host terminal's history could not be paged: {error}")]
        if not self.app.alive():
            self.outcomes["app died"] += 1
            return []
        wrong = history_verdict(history_rows(self._text(), tag), lines)
        self.outcomes["paged" if held < lines else "held whole"] += 1
        if wrong is None:
            return []
        self.outcomes["wrong"] += 1
        return [("data", f"a host terminal that printed {lines} lines and was given {held} of them when the app "
                         f"started again holds, scrolled to its top, {wrong}")]

    def _page_up(self, tag: str) -> None:
        """Wheels the terminal up until its first line is there, or until no
        line has been gained for a whole page limit."""
        geometry = self.app.ui().get("terminal")
        if not geometry:
            return
        x, y, w, h = geometry["rect"]
        rows = history_rows(self._text(), tag)
        most = len(rows)
        end = time.monotonic() + self.PAGE_SECONDS * q.SLOW_FACTOR
        while self.app.alive():
            if rows and min(rows) == 1:
                return
            if len(rows) > most:
                most = len(rows)
                end = time.monotonic() + self.PAGE_SECONDS * q.SLOW_FACTOR
            elif _past(end):
                return
            self.app.send_line(f"pointer wheel {x + w / 2:.1f} {y + h / 2:.1f} -40", record=False)
            time.sleep(0.2)  # pragma: no mutate
            rows = history_rows(self._text(), tag)


MIRROR_REMOVALS = ("plain", "unsent")


class MirrorRemoval:
    """A remote project's mirror removed (`remote-remove-mirror`): a second
    folder of the host is opened, closed again, and its mirror taken off this
    machine -- with everything sent, or with a save the host never got.

    What the app owes: the mirror goes, and the host's folder is what it was.
    With a save that never reached the host it refuses, says so and keeps the
    text, until it is asked again with `discard`."""

    OPEN_SECONDS = 60.0
    CLOSE_SECONDS = 20.0
    REMOVE_SECONDS = 60.0

    def __init__(self, app: q.App, mirror: Path, host_root: Path, host_name: str):
        self.app = app
        self.mirror = mirror
        self.host_root = host_root
        self.host_name = host_name
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _front(self) -> Path:
        try:
            return Path(str(self.app.query("status").get("projectRoot") or ""))
        except q.QaFailure:
            return Path("")

    def _opened(self, folder: Path) -> bool:
        remote = _remote_of(self.app, self._front())
        return remote.get("hostRoot") == str(folder) and RemoteConvergence.settled(remote) and \
            _text_or_blank(self._front() / "notes.txt") != ""

    def run(self, how: str, counter: int) -> list[tuple[str, str]]:
        if not RemoteConvergence.settled(_remote_of(self.app, self.mirror)):
            self.outcomes["not settled"] += 1
            return []
        folder = self.host_root.parent / f"qa-mirror-{counter}"
        theirs = {folder / "notes.txt": f"notes {counter}\n", folder / "src" / "a.cpp": f"int a{counter} = 0;\n"}
        (folder / "src").mkdir(parents=True)
        for path, text in theirs.items():
            path.write_text(text)
        try:
            return self._removed(how, counter, folder, theirs)
        except q.QaFailure as error:
            self.outcomes["not made"] += 1
            return [] if not self.app.alive() else [("remote", f"a mirror could not be removed: {error}")]
        finally:
            shutil.rmtree(folder, ignore_errors=True)
            if self.app.alive():
                with contextlib.suppress(q.QaFailure):
                    self.app.send_line("remote-reconnect", record=False)
                    self.app.send_line("remote-open " + q.quote_arg(f"{self.host_name}:{self.host_root}"), record=False)

    def _removed(self, how: str, counter: int, folder: Path, theirs: dict[Path, str]) -> list[tuple[str, str]]:
        self.app.send_line("remote-open " + q.quote_arg(f"{self.host_name}:{folder}"), record=False)
        if not _await(self.app, self.OPEN_SECONDS, lambda: self._opened(folder)):
            self.outcomes["not opened"] += 1
            return []
        second = self._front()
        typed = f"never sent {counter} "
        if how == "unsent":
            self.app.send_line("remote-disconnect", record=False)
            for line in (f"open {q.quote_arg(str(second / 'notes.txt'))}", "goto 1:1", "type " + q.quote_arg(typed), "save"):
                self.app.send_line(line, record=False)
            if not _await(self.app, self.CLOSE_SECONDS, lambda: _text_or_blank(second / "notes.txt").startswith(typed)):
                self.outcomes["not typed"] += 1
                return []
        self.app.send_line("project-close", record=False)
        if not _await(self.app, self.CLOSE_SECONDS, lambda: self._front() not in (second, Path(""))):
            self.outcomes["not closed"] += 1
            return []
        remove = "remote-remove-mirror " + q.quote_arg(str(second))
        self.app.send_line(remove, record=False)
        if how == "unsent":
            told = _await(self.app, self.REMOVE_SECONDS, lambda: any(
                text.startswith(f"Kept the mirror of {self.host_name}:{folder}") for text in _notice_texts(self.app)))
            if not _text_or_blank(second / "notes.txt").startswith(typed):
                self.outcomes["text lost"] += 1
                return [("data", "a mirror was removed with a save in it that never reached the host, and nobody "
                                 "asked to discard it")]
            if not told:
                self.outcomes["not told"] += 1
                return [("remote", f"{self.REMOVE_SECONDS * q.SLOW_FACTOR:.0f} s after a mirror with an unsent save was "
                                   f"to be removed, no notice says it was kept")]
            self.app.send_line(remove + " discard", record=False)
        if not _await(self.app, self.REMOVE_SECONDS, lambda: not second.exists()):
            self.outcomes["not removed"] += 1
            return [("remote", f"a closed project's mirror is still there {self.REMOVE_SECONDS * q.SLOW_FACTOR:.0f} s "
                               f"after it was removed: {_notice_texts(self.app)[-1:]}")]
        changed = [str(path.relative_to(folder)) for path, text in theirs.items() if _text_or_blank(path) != text]
        self.outcomes[f"{how}: removed"] += 1
        return [("data", f"removing a mirror changed the host's folder: {changed}")] if changed else []


class ControlSocketGone:
    """The control socket's file is deleted under the running app, as a cleaner
    of the runtime directory does. What the app owes: within seconds it listens
    at the same path again, and answers there."""

    BACK_SECONDS = 15.0

    def __init__(self, app: q.App):
        self.app = app
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _answers(self, path: str) -> bool:
        try:
            self.app._connect(path, 1.0).close()
        except OSError:
            return False
        return True

    def run(self) -> list[tuple[str, str]]:
        path = self.app.control_socket_path()
        if path is None or not self._answers(path):
            self.outcomes["no socket"] += 1
            return []
        Path(path).unlink()
        if not _await(self.app, self.BACK_SECONDS, lambda: self._answers(path)):
            self.outcomes["not back"] += 1
            return [] if not self.app.alive() else [
                ("state", f"the control socket's file was deleted and {self.BACK_SECONDS * q.SLOW_FACTOR:.0f} s later "
                          f"nothing listens at its path")]
        self.outcomes["back"] += 1
        return []


REFUSED_COMMIT_FILE = "qa-refused.txt"
REFUSING_HOOK = "#!/bin/sh\necho 'pre-commit: qa refuses this' >&2\nexit 1\n"


class RefusedCommit:
    """A commit the repository's pre-commit hook refuses, made in the Changes
    view as a person makes it: a file staged, the message typed, Ctrl+Enter.

    What the app owes: it says that the hook refused, and there is no commit;
    what was staged is staged still.

    The notice fades after ten seconds, which one slow look can take, so it is
    read from the numbered postings: any after the last one before the commit."""

    ROW_SECONDS = 15.0
    TOLD_SECONDS = 20.0

    def __init__(self, app: q.App, project: Path, git: Callable[..., str]):
        self.app = app
        self.project = project
        self.git = git
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _center(self, name: str) -> tuple[float, float] | None:
        element = next((e for e in self.app.elements(prefix=name) if e.get("name") == name), None)
        if element is None or not element.get("enabled", True):
            return None
        x, y, w, h = element["rect"]
        return x + w / 2, y + h / 2

    def _press(self, name: str) -> bool:
        """Clicks the button or field `name` where it is now; False when it is not there."""
        center = self._center(name)
        if center is None:
            return False
        self.app.send_line(f"pointer click {center[0]:.1f} {center[1]:.1f}", record=False)
        return True

    def run(self, counter: int) -> list[tuple[str, str]]:
        hooks = self.project / ".git" / "hooks"
        hook = hooks / "pre-commit"
        if not hooks.parent.is_dir() or hook.exists() or self.git("ls-files", "-u"):
            self.outcomes["not a repository to commit in"] += 1
            return []
        if self.app.query("status").get("projectRoot") != str(self.project):
            self.outcomes["another project in front"] += 1
            return []
        try:
            hooks.mkdir(exist_ok=True)
            hook.write_text(REFUSING_HOOK)
            hook.chmod(0o755)
            (self.project / REFUSED_COMMIT_FILE).write_text(f"refused {counter}\n")
            self.git("add", "-f", REFUSED_COMMIT_FILE)
            return self._refused(self.git("rev-parse", "HEAD"))
        except q.QaFailure as error:
            self.outcomes["not made"] += 1
            return [] if not self.app.alive() else [("state", f"a commit could not be made: {error}")]
        finally:
            hook.unlink(missing_ok=True)

    def _postings(self) -> list[dict[str, Any]]:
        return self.app.query("notifications", {"recent": True})

    def _refused(self, head: str) -> list[tuple[str, str]]:
        last_before = max((row["seq"] for row in self._postings()), default=0)
        self.app.send_line("sidebar-show git", record=False)
        self.app.send_line("git-refresh", record=False)
        if not all(_await(self.app, self.ROW_SECONDS, functools.partial(self._press, name))
                   for name in ("button:git/commit", "field:git/subject")):
            self.outcomes["no message field"] += 1
            return []
        self.app.send_line("type " + q.quote_arg("qa: refused by the hook"), record=False)
        self.app.send_line("key ctrl+enter", record=False)

        def told() -> bool:
            self._press("button:prompt/Commit Anyway")
            return any(row["seq"] > last_before and ("hook" in row["message"] or "pre-commit" in row["message"])
                       for row in self._postings())
        said = _await(self.app, self.TOLD_SECONDS, told)
        if self.git("rev-parse", "HEAD") != head:
            self.outcomes["committed"] += 1
            return [("data", "a commit the pre-commit hook refuses was made")]
        if not self.app.alive():
            self.outcomes["app died"] += 1
            return []
        if not said:
            self.outcomes["not told"] += 1
            return [("state", f"a commit the pre-commit hook refused: {self.TOLD_SECONDS * q.SLOW_FACTOR:.0f} s later no "
                              f"notice says so")]
        if REFUSED_COMMIT_FILE not in self.git("diff", "--cached", "--name-only").splitlines():
            self.outcomes["unstaged"] += 1
            return [("data", "a commit the pre-commit hook refused left its file unstaged")]
        self.outcomes["refused"] += 1
        return []


PULL_CUT_FILE = "qa-pull-cut.bin"
PULL_CUT_BLOCK = 64 * 1024


def pull_cut_bytes(counter: int, blocks: int = 384) -> bytes:
    """The file a pull is cut on: `blocks` blocks of 64 KiB, each opening with
    the fault's number and its own, so any two versions differ in every block
    and a file mixed from two names the block where one ends.

    >>> a, b = pull_cut_bytes(3, blocks=4), pull_cut_bytes(4, blocks=4)
    >>> len(a) == len(b) == 4 * PULL_CUT_BLOCK, a[:16], a[PULL_CUT_BLOCK:PULL_CUT_BLOCK + 16]
    (True, b'pull 3 block 0\\n.', b'pull 3 block 1\\n.')
    >>> [a[i * PULL_CUT_BLOCK:(i + 1) * PULL_CUT_BLOCK] == b[i * PULL_CUT_BLOCK:(i + 1) * PULL_CUT_BLOCK] for i in range(4)]
    [False, False, False, False]
    """
    return b"".join(f"pull {counter} block {block}\n".encode().ljust(PULL_CUT_BLOCK, b".")
                    for block in range(blocks))


def which_version(data: bytes | None, old: bytes | None, new: bytes) -> str:
    """What a file cut in its transfer holds: "old", "new", or how it is neither.

    >>> old, new = pull_cut_bytes(1, blocks=3), pull_cut_bytes(2, blocks=3)
    >>> which_version(old, old, new), which_version(new, old, new), which_version(None, None, new)
    ('old', 'new', 'old')
    >>> which_version(new[:PULL_CUT_BLOCK] + old[PULL_CUT_BLOCK:], old, new)
    'the new content up to byte 65541, then the old (196608 bytes)'
    >>> which_version(new[:100], old, new), which_version(None, old, new), which_version(b"", None, new)
    ('the first 100 bytes of the new content', 'no file, where the old content was', 'an empty file')
    >>> which_version(old[:10] + b"x" + old[11:], old, new)
    'neither content (196608 bytes, as the new up to byte 5)'
    """
    if data == old:
        return "old"
    if data == new:
        return "new"
    if data is None:
        return "no file, where the old content was"
    if not data:
        return "an empty file"
    if new.startswith(data):
        return f"the first {len(data)} bytes of the new content"
    same = next((at for at in range(min(len(data), len(new))) if data[at] != new[at]), min(len(data), len(new)))
    if same and old is not None and data[same:] == old[same:]:
        return f"the new content up to byte {same}, then the old ({len(data)} bytes)"
    return f"neither content ({len(data)} bytes, as the new up to byte {same})"


class PullCut:
    """A pull cut mid-transfer: the host rewrites a large file, and once the
    project owes its download the host's server is stopped where it stands
    and then killed -- a link that dies inside one file's transfer, which a
    cut between two steps of a run almost never is.

    What the app owes: the file in the mirror is the old content or the new,
    whole, at the cut and at every look until the new has arrived -- never a
    part of one or a mix of the two -- and once the link is back the new
    content arrives without anybody asking twice."""

    START_SECONDS = 20.0
    ARRIVE_SECONDS = 180.0

    def __init__(self, app: q.App, host: Any, mirror: Path, host_root: Path):
        self.app = app
        self.host = host
        self.mirror = mirror
        self.host_root = host_root
        self.outcomes: collections.Counter[str] = collections.Counter()

    def _read(self) -> bytes | None:
        try:
            return (self.mirror / PULL_CUT_FILE).read_bytes()
        except OSError:
            return None

    def run(self, counter: int) -> list[tuple[str, str]]:
        remote = _remote_of(self.app, self.mirror)
        if not RemoteConvergence.settled(remote):
            self.outcomes["not settled"] += 1
            return []
        old = self._read()
        new = pull_cut_bytes(counter)
        (self.host_root / PULL_CUT_FILE).write_bytes(new)
        self._owed(new)
        self.host.fault("stall")
        self.host.fault("server")
        held = which_version(self._read(), old, new)
        if held not in ("old", "new"):
            self.outcomes["mixed at the cut"] += 1
            return [("data", f"a pull cut mid-transfer left {PULL_CUT_FILE} in the mirror as {held}")]
        self.app.send_line("remote-reconnect", record=False)
        end = time.monotonic() + self.ARRIVE_SECONDS * q.SLOW_FACTOR
        while True:
            now = which_version(self._read(), old, new)
            if now == "new":
                self.outcomes[f"cut on the {held}, then whole"] += 1
                return []
            if now != "old":
                self.outcomes["mixed after the cut"] += 1
                return [("data", f"after a pull cut mid-transfer {PULL_CUT_FILE} was in the mirror as {now}")]
            if not self.app.alive():
                self.outcomes["app died"] += 1
                return []
            if _past(end):
                self.outcomes["never arrived"] += 1
                state = _remote_of(self.app, self.mirror)
                return [("remote", f"a pull cut mid-transfer did not complete once the link was back: "
                                   f"{PULL_CUT_FILE} is still the old content after "
                                   f"{self.ARRIVE_SECONDS * q.SLOW_FACTOR:.0f} s (state {state.get('state')}, "
                                   f"{state.get('filesPending')} pending)")]
            time.sleep(0.2)  # pragma: no mutate

    def _owed(self, new: bytes) -> None:
        """Until the project owes a download or the file is already whole (a
        fast link): the cut then falls inside the transfer or just past it."""
        end = time.monotonic() + self.START_SECONDS * q.SLOW_FACTOR
        while not _past(end):
            if _remote_of(self.app, self.mirror).get("filesPending") or self._read() == new:
                return
            time.sleep(0.02)  # pragma: no mutate


NOTES_HUB_OPS = ("create", "rewrite", "append", "delete", "folder", "rename")


def apply_to_notes_hub(hub: Path, op: str, counter: int) -> str:
    """One change of the second client: another machine's notes arriving on the
    hub, as files in the hub's notes folder. Picks its note by `counter` among
    the notes there (sorted), so a replay changes the same one; what it did.

    >>> import tempfile
    >>> hub = Path(tempfile.mkdtemp()) / "notes"
    >>> apply_to_notes_hub(hub, "create", 1), apply_to_notes_hub(hub, "folder", 2)
    ('created hub-1.md', 'created Hub 2/inside-2.md')
    >>> apply_to_notes_hub(hub, "append", 3), (hub / "hub-1.md").read_text().splitlines()[1:]
    ('appended to hub-1.md', ['written on another machine', 'added by the other machine 3'])
    >>> apply_to_notes_hub(hub, "rewrite", 4), (hub / "Hub 2/inside-2.md").read_text().splitlines()
    ('rewrote Hub 2/inside-2.md', ['# Rewritten 4', 'by the other machine'])
    >>> apply_to_notes_hub(hub, "rename", 5), apply_to_notes_hub(hub, "delete", 6)
    ('renamed hub-1.md to hub-1-moved-5.md', 'deleted Hub 2/inside-2.md')
    >>> (hub / ".sync").mkdir(); _ = (hub / ".sync" / "state.md").write_text("the hub's own")
    >>> apply_to_notes_hub(hub, "delete", 7), apply_to_notes_hub(hub, "delete", 8), sorted(p.name for p in hub.iterdir())
    ('deleted hub-1-moved-5.md', 'nothing to delete', ['.sync', 'Hub 2'])
    """
    hub.mkdir(parents=True, exist_ok=True)
    notes = sorted(path for path in hub.rglob("*.md")
                   if path.is_file() and path.relative_to(hub).parts[0] != ".sync")
    if op == "create":
        (hub / f"hub-{counter}.md").write_text(f"# From the hub {counter}\nwritten on another machine\n")
        return f"created hub-{counter}.md"
    if op == "folder":
        folder = hub / f"Hub {counter}"
        folder.mkdir(exist_ok=True)
        (folder / f"inside-{counter}.md").write_text(f"# Inside {counter}\nfrom the other machine\n")
        return f"created Hub {counter}/inside-{counter}.md"
    if not notes:
        return f"nothing to {op}"
    note = notes[counter % len(notes)]
    name = note.relative_to(hub).as_posix()
    if op == "rewrite":
        note.write_text(f"# Rewritten {counter}\nby the other machine\n")
        return f"rewrote {name}"
    if op == "append":
        with note.open("a") as out:
            out.write(f"added by the other machine {counter}\n")
        return f"appended to {name}"
    if op == "delete":
        note.unlink()
        return f"deleted {name}"
    if op == "rename":
        moved = note.with_name(f"{note.stem}-moved-{counter}.md")
        note.rename(moved)
        return f"renamed {name} to {moved.relative_to(hub).as_posix()}"
    raise ValueError(f"unknown notes hub change {op!r}")


def notes_tree(root: Path) -> dict[str, str]:
    """{relative path: sha256} of the notes under `root`; the sync's own folder
    (`.sync`) is each side's and not compared."""
    out = {}
    if not root.is_dir():
        return out
    for path in root.rglob("*"):
        rel = path.relative_to(root)
        if path.is_file() and rel.parts[0] != ".sync":
            out[rel.as_posix()] = _sha256_file(path) or "unreadable"
    return out


class NotesConvergence:
    """The notes on this machine and on the hub are the same files once the
    sync has nothing left to do: the `remote` profile links the app's notes to
    its loopback host (`notes.sync_host`), the run edits notes in the app while
    a second client changes the hub's (`apply_to_notes_hub`), and whatever
    both did -- an edit of one note on both sides, a delete against an edit, a
    rename -- the two folders must end alike: a merge on both, or the loser
    kept as a conflict copy on both, never a change on one side only.

    A note another program wrote here travels when the Notes place's watch
    reports it or `notes-sync` runs (openspec/specs/notes-sync), and the place
    need not be showing: so the check runs `notes-sync` first. It then waits
    for the sync to say `synced` with nothing waiting, and compares only then. A sync that is stopped with a reason, or holds a problem row,
    has asked the user: not compared. One that never settles is a finding."""

    SETTLE_SECONDS = 90.0
    AGREE_SECONDS = 15.0

    def __init__(self, app: q.App, hub: Path, local: Path):
        self.app = app
        self.hub = hub
        self.local = local
        self.evidence: dict[str, bytes] = {}
        self.outcomes: collections.Counter[str] = collections.Counter()
        self.end_by: float | None = None

    def _wait_end(self, seconds: float) -> float:
        end = time.monotonic() + seconds * q.SLOW_FACTOR
        return end if self.end_by is None else min(end, self.end_by)

    def _sync(self) -> dict[str, Any] | None:
        try:
            return self.app.ui().get("notesSync")
        except q.QaFailure:
            return None

    def check(self) -> list[tuple[str, str]]:
        self.evidence = {}
        if not self.app.alive():
            return []
        deadline = self._wait_end(self.SETTLE_SECONDS)
        asked = False  # pragma: no mutate
        while True:
            sync = self._sync()
            if sync is None:
                self.outcomes["unlinked"] += 1
                return []
            if sync.get("state") == "stopped" or sync.get("problems"):
                self.outcomes["asked the user"] += 1
                return []
            if not asked:
                asked = True
                try:
                    self.app.send_line("notes-sync", record=False)
                except q.QaFailure:
                    self.outcomes["unlinked"] += 1
                    return []
                time.sleep(0.3)  # pragma: no mutate
                continue
            if sync.get("state") == "synced" and not sync.get("waiting"):
                break
            if _past(deadline):
                if self.end_by is not None and _past(self.end_by):
                    self.outcomes["out-of-time"] += 1
                    return []
                self.outcomes["unsettled"] += 1
                self.evidence = {"notes-sync.json": json.dumps(sync, indent=1).encode()}
                return [("remote", f"the notes did not sync within {self.SETTLE_SECONDS * q.SLOW_FACTOR:.0f} s "
                                   f"(state {sync.get('state')}, {sync.get('waiting')} waiting: {sync.get('text')})")]
            time.sleep(0.3)  # pragma: no mutate
        deadline = self._wait_end(self.AGREE_SECONDS)
        while True:
            hub, local = notes_tree(self.hub), notes_tree(self.local)
            diff = RemoteConvergence.differing(hub, local)
            if not diff or _past(deadline):
                break
            time.sleep(0.3)  # pragma: no mutate
        if not diff:
            self.outcomes[f"agreed:{len(hub)}"] += 1
            return []
        again = self._sync() or {}
        if again.get("state") != "synced" or again.get("waiting") or again.get("problems"):
            self.outcomes["moved on"] += 1
            return []
        self.outcomes["differ"] += 1

        def side(path: str) -> str:
            return ("only on the hub" if path not in local else "only on this machine" if path not in hub
                    else "differs")
        self.evidence = {"notes-trees.json": json.dumps({"hub": hub, "local": local}, indent=1, sort_keys=True).encode()}
        return [("remote", f"the notes are synced and the hub's differ from this machine's in {len(diff)} file(s): "
                           + ", ".join(f"{path} ({side(path)})" for path in diff[:4]))]


class SecondNotesClient:
    """A second machine linked to the notes hub, as an app of its own: both hold
    the same notes, both lose the hub, both change them -- each appends a line
    to one note, each rewrites another, one deletes what the other edits -- and
    both come back. `apply_to_notes_hub` writes the hub's files with no session,
    so what the hub keeps per machine and a sync decides from two tables is
    reached only here.

    What the sync owes: the hub and both machines end with the same files, and
    every text written on either machine is in one of them on each (merged, or
    in a conflict copy; an edit beats a delete)."""

    MEET_SECONDS = 90.0

    def __init__(self, app: q.App, hub: Path, local: Path, host_name: str, launch: Callable[[], Any]):
        self.app = app
        self.hub = hub
        self.local = local
        self.host_name = host_name
        self.launch = launch
        self.evidence: dict[str, bytes] = {}
        self.outcomes: collections.Counter[str] = collections.Counter()

    @staticmethod
    def _synced(app: Any) -> bool:
        sync = app.ui().get("notesSync") or {}
        return sync.get("state") == "synced" and not sync.get("waiting")

    @staticmethod
    def _link(app: Any, host_name: str) -> None:
        app.send_line("set-setting notes.sync_host " + q.quote_arg(host_name), record=False)

    def run(self, counter: int) -> list[tuple[str, str]]:
        self.evidence = {}
        try:
            if not self._synced(self.app):
                self.outcomes["not settled"] += 1
                return []
            with self.launch() as other:
                return self._met(other, f"two-{counter}")
        except q.QaFailure as error:
            self.outcomes["not made"] += 1
            return [] if not self.app.alive() else [("remote", f"two machines could not share the notes: {error}")]
        finally:
            if self.app.alive():
                with contextlib.suppress(q.QaFailure):
                    self._link(self.app, self.host_name)

    def _met(self, other: Any, name: str) -> list[tuple[str, str]]:
        theirs = Path(other.work) / "data" / "microide" / "notes"
        both, folders = (self.app, other), (self.local, theirs)

        def alike() -> bool:
            for app in both:
                app.send_line("notes-sync", record=False)
            return all(self._synced(app) for app in both) and \
                notes_tree(self.local) == notes_tree(self.hub) == notes_tree(theirs)
        appended, rewritten, edited = (f"{name}-{what}.md" for what in ("appended", "rewritten", "edited"))
        self.local.mkdir(parents=True, exist_ok=True)
        for note in (appended, rewritten, edited):
            (self.local / note).write_text("both have this\n")
        self._link(other, self.host_name)
        if not _await(other, self.MEET_SECONDS, alike):
            return self._apart(theirs, "were never the same on two linked machines")
        for app in both:
            self._link(app, "")
        for folder, who in zip(folders, ("here", "there")):
            (folder / appended).write_text(f"both have this\nappended {who}\n")
            (folder / rewritten).write_text(f"rewritten {who}\n")
        (theirs / edited).write_text("both have this\nedited there\n")
        self.app.send_line(f"open {q.quote_arg(str(self.local / edited))}", record=False)
        self.app.send_line("notes-delete", record=False)
        if not _await(self.app, self.MEET_SECONDS, lambda: not (self.local / edited).exists()):
            self.outcomes["not deleted"] += 1
            return []
        for app in both:
            self._link(app, self.host_name)
        if not _await(other, self.MEET_SECONDS, alike):
            return self._apart(theirs, "differ after two machines changed them apart")
        for copy in sorted(self.local.glob(f"{name}-* (conflict*")):
            self.app.send_line(f"open {q.quote_arg(str(copy))}", record=False)
        held = "".join(_text_or_blank(path) for path in sorted(self.hub.glob(f"{name}-*")))
        lost = [line for line in ("appended here", "appended there", "rewritten here", "rewritten there",
                                  "edited there") if line not in held]
        if lost:
            self.outcomes["text lost"] += 1
            self.evidence = {"notes-kept.txt": held.encode()}
            return [("data", f"two machines changed the notes {name}-* apart and synced, and no note holds: "
                             f"{', '.join(lost)}")]
        self.outcomes["met"] += 1
        return []

    def _apart(self, theirs: Path, how: str) -> list[tuple[str, str]]:
        self.outcomes["apart"] += 1
        self.evidence = {"notes-trees.json": json.dumps(
            {"hub": notes_tree(self.hub), "here": notes_tree(self.local), "there": notes_tree(theirs)},
            indent=1, sort_keys=True).encode()}
        return [("remote", f"{self.MEET_SECONDS * q.SLOW_FACTOR:.0f} s on, the notes {how}")]


class RemoteConvergence:
    """A remote project's mirror and the host's directory hold the same files once
    the connection has nothing left to do: the `remote` profile's oracle, after
    link cuts, server kills and changes on both sides.

    It waits for the project to settle (ready, nothing pending or unsent) and
    compares the two trees only then, and only when the editor has no conflict or
    held delete open -- those are divergence the user has been asked about. A
    project that does not settle at all is a finding of its own."""

    SETTLE_SECONDS = 90.0
    AGREE_SECONDS = 15.0

    def __init__(self, app: q.App, mirror: Path, host_root: Path, open_line: str):
        self.app = app
        self.mirror = mirror
        self.host_root = host_root
        # What brings the project back in front when the run left it (another
        # project switched to, this one closed): `remote-open host:root`.
        self.open_line = open_line
        self.evidence: dict[str, bytes] = {}
        # How each check ended, for the run's summary: an oracle that only ever
        # skipped (another project in front, a conflict open) checked nothing.
        self.outcomes: collections.Counter[str] = collections.Counter()
        # The monotonic time every wait of a check ends by, when the run has one
        # (the job's hard timeout less what the run needs to finish). A wait it
        # cuts short is no verdict: "did not settle" is said of a whole window.
        self.end_by: float | None = None

    @classmethod
    def window_seconds(cls) -> float:
        """The longest a check waits when nothing moves: the run keeps this much
        of its job for the last one."""
        return (cls.SETTLE_SECONDS + cls.AGREE_SECONDS) * q.SLOW_FACTOR

    def _wait_end(self, seconds: float) -> float:
        """The end of a wait of `seconds` from now, and no later than `end_by`."""
        end = time.monotonic() + seconds
        return end if self.end_by is None else min(end, self.end_by)

    def _out_of_time(self) -> bool:
        if self.end_by is None or not _past(self.end_by):
            return False
        self.outcomes["out-of-time"] += 1
        return True

    def _remote(self) -> dict[str, Any]:
        """The status query's `remote`, which describes the ACTIVE project: with
        another project in front (the run switched, or closed this one) it is
        not this one's, and the answer is {"elsewhere": True}."""
        try:
            status = self.app.query("status")
        except q.QaFailure:
            return {}
        root = status.get("projectRoot")
        if not root or Path(root) != self.mirror:
            return {"elsewhere": True}
        return status.get("remote") or {}

    @staticmethod
    def sendable(remote: dict[str, Any]) -> int:
        """The unsent saves the project can send. An edit to a file the host lists
        as unreadable is unsent too, and waits untried until a listing says the
        host can read it (`unsentUntilHostReads`): a project with only those owes
        nothing it can do (soak 464a40fee2bd, 74 sightings of "0 pending, 1
        unsent" after the monkey typed into a file made mode 000 on the host).

        >>> RemoteConvergence.sendable({"unsentPushes": 3, "unsentUntilHostReads": 1})
        2
        >>> RemoteConvergence.sendable({"unsentPushes": 1}), RemoteConvergence.sendable({})
        (1, 0)
        """
        return (remote.get("unsentPushes") or 0) - (remote.get("unsentUntilHostReads") or 0)

    @classmethod
    def settled(cls, remote: dict[str, Any]) -> bool:
        return (remote.get("state") == "ready" and not remote.get("filesPending")
                and not cls.sendable(remote))

    @staticmethod
    def owed(remote: dict[str, Any]) -> int | None:
        """The files still to fetch and push; None when the status does not say.

        >>> RemoteConvergence.owed({"filesPending": 7, "unsentPushes": 2}), RemoteConvergence.owed({})
        (9, None)
        """
        counts = [remote.get("filesPending"), remote.get("unsentPushes")]
        if all(count is None for count in counts):
            return None
        return sum(count or 0 for count in counts)

    def _side_evidence(self, path: str) -> dict[str, bytes]:
        """{file name: bytes} of `path` on each side, and a line of sizes and
        mtimes, for the finding's evidence directory."""
        name = path.replace("/", "__")
        out: dict[str, bytes] = {}
        stamps = []
        for side, root in (("host", self.host_root), ("mirror", self.mirror)):
            target = Path(root) / path
            try:
                out[f"diff-{name}.{side}"] = target.read_bytes()[:1 << 20]
                info = target.stat()
                stamps.append(f"{side}: {info.st_size} bytes, mtime_ns {info.st_mtime_ns}")
            except OSError as error:
                stamps.append(f"{side}: {error.strerror}")
        out[f"diff-{name}.txt"] = ("\n".join(stamps) + "\n").encode()
        # What the sync engine decided about the path (MICROIDE_TRACE_MIRROR_SYNC):
        # the sides say THAT they differ, this which push, delete or resolution
        # left them so (soak 37ec61829b08 said only "only in the mirror").
        history = _logged_history(self.app, "microide mirror-sync:", path)
        if history:
            out[f"diff-{name}.sync.txt"] = ("\n".join(history) + "\n").encode()
        return out

    @staticmethod
    def differing(host: dict[str, str], mirror: dict[str, str]) -> list[str]:
        """Paths whose content differs, or that one side has and the other not.

        >>> RemoteConvergence.differing({"a": "1", "b": "2"}, {"a": "1", "b": "3", "c": "4"})
        ['b', 'c']
        """
        return sorted(k for k in set(host) | set(mirror) if host.get(k) != mirror.get(k))

    def check(self) -> list[tuple[str, str]]:
        import remote_host  # the monkey's other profiles never load it
        self.evidence = {}
        if not self.app.alive():
            return []
        # Stretched like every other wait of the driver's: recorded, the app
        # runs on one core at a third of its speed (MQA_SLOW_FACTOR 3, chaos 5),
        # and a reconnect and five pulls that take 30 s then take 90. The plain
        # 90 s made "did not settle" a finding of the recorded and the
        # sanitizer cells for a project that was settling.
        settle_seconds = self.SETTLE_SECONDS * q.SLOW_FACTOR
        deadline = self._wait_end(settle_seconds)
        remote = self._remote()
        if remote.get("elsewhere"):
            # Not a verdict to skip: reopening it is a path of its own (the
            # project switched back to, or reopened after a close), and the
            # comparison is owed either way. Not recorded: a replay of the
            # oracle sends it again.
            self.outcomes["reopened"] += 1
            try:
                self.app.send_line(self.open_line, record=False)
            except q.QaFailure:
                pass
            remote = self._remote()
        asked_back = False  # pragma: no mutate
        least_owed = self.owed(remote)
        while True:
            if remote.get("state") == "disconnected" and not asked_back:
                # The run disconnected on purpose (remote-disconnect, a menu row): the
                # comparison is owed once it is back, so the oracle asks for that. A
                # replay of the oracle sends it again; it is not recorded twice.
                # Whenever the project says so, not only at the first look: a
                # disconnect asked for while the session was reconnecting takes
                # effect once that attempt has ended (soak 7c931807f648: two seconds
                # later, after this check had read "reconnecting", and the project
                # then stayed disconnected for the whole wait).
                asked_back = True
                try:
                    self.app.send_line("remote-reconnect", record=False)
                except q.QaFailure:
                    pass
                deadline = self._wait_end(settle_seconds)
            if self.settled(remote) or _past(deadline):
                break
            time.sleep(0.5)
            remote = self._remote()
            owed = self.owed(remote)
            if owed is not None and (least_owed is None or owed < least_owed):
                # Still moving: a wide tree takes minutes to fetch on a slow build,
                # and what the deadline catches is a project that stopped.
                least_owed = owed
                deadline = self._wait_end(settle_seconds)
        if not self.settled(remote) and self._out_of_time():
            # The job ends: the wait was cut short of its window (soak a4d46bd5fdb4
            # waited the whole 450 s past the job's hard timeout, was killed, and
            # the job had no result at all).
            return []
        if remote.get("elsewhere"):
            self.outcomes["elsewhere"] += 1
            return [("remote", f"the remote project is not in front {settle_seconds:.0f} s after "
                               f"`{self.open_line.split()[0]}` asked for it")]
        if not self.settled(remote):
            # What the project says about itself: a refused push or a paused sync
            # posts a notification, and a screenshot cuts its text off.
            try:
                notices = self.app.query("notifications", {"recent": True})
            except q.QaFailure:
                notices = []
            self.outcomes["unsettled"] += 1
            self.evidence = {"remote-status.json": json.dumps(
                {"remote": remote, "notifications": notices}, indent=1).encode()}
            return [("remote", f"the remote project did not settle within {settle_seconds:.0f} s "
                               f"(state {remote.get('state')}, {remote.get('filesPending')} pending, "
                               f"{remote.get('unsentPushes')} unsent)")]
        if remote.get("conflicts") or remote.get("heldDeletes"):
            self.outcomes["conflicted"] += 1
            return []
        if remote.get("blocked"):
            # Saves the host refused for the path itself (soak 464a40fee2bd: one onto
            # a dangling link, one over a file made unreadable there): not unsent --
            # `settled` holds -- and each has a row with Retry and Replace on Host.
            # Those files differ on purpose until the user chooses.
            self.outcomes["blocked"] += 1
            return []
        agree_seconds = self.AGREE_SECONDS * q.SLOW_FACTOR
        fewest = None
        while True:
            host, mirror = remote_host.content_set(self.host_root, self.mirror)
            diff = self.differing(host, mirror)
            if fewest is None or len(diff) < fewest:
                # Still coming together: the host's watch hands a wide tree over in
                # parts of a few hundred files, and between two of them the project
                # owes nothing (soak d72bb34fe05d: 11635 of 20000 were there).
                fewest = len(diff)
                deadline = self._wait_end(agree_seconds)
            if not diff or _past(deadline):
                break
            time.sleep(0.5)
        if not diff:
            self.outcomes[f"agreed:{len(host)}"] += 1
            return []
        if self._out_of_time():
            return []
        remote = self._remote()
        if remote.get("conflicts") or remote.get("heldDeletes") or remote.get("blocked") or \
                not self.settled(remote):
            self.outcomes["moved"] += 1
            return []  # something new arrived while it compared: not a verdict
        self.outcomes["differed"] += 1
        self.evidence = {"trees.txt": "\n".join(
            f"{path}: host {host.get(path, 'absent')[:12]} mirror {mirror.get(path, 'absent')[:12]}"
            for path in diff).encode()}
        # Both sides' bytes for the first few, with their mtimes: a hash says they
        # differ, not which side moved last -- the side the sync failed to carry.
        for path in diff[:3]:
            self.evidence.update(self._side_evidence(path))
        # And what the engine was told about the host's tree as a whole: each
        # listing, watch delta and repository move with what it planned and held.
        # A file's own lines say what was done to it, never that a delta naming
        # it was dropped or that no listing came after the host changed (soak
        # 461981061920: 13400 files gone on the host, kept in the mirror, 0 held).
        listings = _logged_lines(self.app, "microide mirror-sync:", " manifest=", 60)
        if listings:
            self.evidence["listings.txt"] = ("\n".join(listings) + "\n").encode()
        first = diff[0]
        where = "only on the host" if first not in mirror else "only in the mirror" if first not in host \
            else "with different content"
        return [("remote", f"the settled mirror and the host differ in {len(diff)} file(s); "
                           f"{Path(first).name} is {where}")]
