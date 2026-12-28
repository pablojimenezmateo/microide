"""Resilience flows: what happens when things go wrong around the editor -- the app
killed mid-session, a project much bigger than the fixture.
"""

from __future__ import annotations

import os
import re
import subprocess
import time
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import open_file, read, step


def flow_crash_recovery(app: q.App) -> None:
    """Killed with SIGKILL a few seconds after an edit (past the session flush's
    2.5 s debounce), the app comes back with the edit unsaved in its tab and the
    file on disk untouched -- VS Code's hot-exit backup, for a crash."""
    open_file(app, "notes/crash.txt", "before\n")
    app.click_text(1, 1)
    app.type("edited ")
    step(app, "edit", 0.3)
    app.expect(app.buffer().get("dirty") is True, "the edit makes the tab dirty")
    time.sleep(4.0)  # past the 2.5 s session-flush debounce
    app.crash_and_relaunch()
    app.expect(read(app, "notes/crash.txt") == "before\n",
               f"the crash leaves the file on disk alone ({read(app, 'notes/crash.txt')!r})")
    app.wait_until(lambda: (app.buffer().get("path") or "").endswith("notes/crash.txt"), 8.0,
                   "the crashed session's tab to come back")
    buffer = app.buffer()
    app.expect(buffer.get("dirty") is True and buffer.get("text") == "edited before\n",
               f"the unsaved edit survives the crash ({buffer.get('dirty')}, {buffer.get('text')!r})")


def _signal_and_relaunch(app: q.App, signo: int, label: str) -> None:
    """Sends `signo` to the app (the process itself, as a session manager or a
    closing terminal does), expects it to EXIT on its own, then starts it again."""
    import os
    import signal as _signal
    # Not app.proc: recorded, that is rr, which keeps a SIGHUP to itself (soak
    # 3823b3f9969d).
    os.kill(app.pid, signo)
    try:
        app.proc.wait(timeout=10 * q.SLOW_FACTOR)
    except Exception:
        app.expect(False, f"{label}: the app did not exit (an unsaved-changes prompt held it?)")
        os.killpg(app.proc.pid, _signal.SIGKILL)
        app.proc.wait(timeout=5)
    app.expect(app.proc.returncode == 0, f"{label}: a clean exit, not a kill (status {app.proc.returncode})")
    app.crash_and_relaunch()  # nothing left to kill: it only starts the app again


def flow_signal_quit(app: q.App) -> None:
    """SIGTERM (logout, shutdown) with an unsaved buffer AND its close prompt open,
    then SIGHUP (the launching terminal closed): each quits the way a window close
    does, the unsaved text kept for the next start and the file left alone. Before,
    SIGTERM was ignored while the prompt was open (the session manager then
    SIGKILLs) and SIGHUP killed the app with nothing saved since the last flush."""
    import signal as _signal
    open_file(app, "notes/term.txt", "before\n")
    app.click_text(1, 1)
    app.type("edited ")
    step(app, "edit", 0.3)
    app.key("ctrl+w")  # the unsaved-changes prompt: nobody will answer it
    app.wait_until(lambda: app.ui().get("modal") == "unsaved-prompt", 5.0, "closing the unsaved tab to ask first")
    _signal_and_relaunch(app, _signal.SIGTERM, "SIGTERM")
    app.wait_until(lambda: (app.buffer().get("path") or "").endswith("notes/term.txt"), 8.0,
                   "the unsaved tab to come back after SIGTERM")
    buffer = app.buffer()
    app.expect(buffer.get("dirty") is True and buffer.get("text") == "edited before\n",
               f"SIGTERM kept the unsaved edit ({buffer.get('dirty')}, {buffer.get('text')!r})")
    app.expect(read(app, "notes/term.txt") == "before\n", "and left the file on disk alone")
    app.click_text(1, 1)
    app.type("again ")
    step(app, "edit", 0.3)
    _signal_and_relaunch(app, _signal.SIGHUP, "SIGHUP")  # at once: no flush debounce to lean on
    app.wait_until(lambda: (app.buffer().get("path") or "").endswith("notes/term.txt"), 8.0,
                   "the unsaved tab to come back after SIGHUP")
    buffer = app.buffer()
    app.expect(buffer.get("text") == "again edited before\n",
               f"SIGHUP kept the newest edit too ({buffer.get('text')!r})")


def flow_crash_restore_external_change(app: q.App) -> None:
    """Killed with an unsaved edit; while the app is down another program changes
    the file; after the relaunch, Ctrl+S on the restored buffer must REFUSE (the
    changed-on-disk banner) rather than write the backup over that change -- which
    it did, silently, until 2026-11-02 (TD-2026-11-02-429)."""
    import os
    import signal as _signal
    open_file(app, "notes/shared.txt", "before\n")
    app.click_text(1, 1)
    app.type("mine ")
    step(app, "edit", 0.3)
    time.sleep(4.0)  # past the session flush's debounce
    os.killpg(app.proc.pid, _signal.SIGKILL)
    app.proc.wait(timeout=5)
    path = app.project / "notes" / "shared.txt"
    path.write_text("theirs, written while microide was down\n")
    app.crash_and_relaunch()
    app.wait_until(lambda: (app.buffer().get("path") or "").endswith("notes/shared.txt"), 8.0,
                   "the unsaved tab to come back")
    app.expect(app.buffer().get("dirty") is True, "restored dirty")
    app.send("focus", "editor")
    app.key("ctrl+s")
    app.settle(0.6)
    app.expect(read(app, "notes/shared.txt") == "theirs, written while microide was down\n",
               f"the save did not overwrite the other program's change ({read(app, 'notes/shared.txt')!r})")
    app.expect(app.buffer().get("dirty") is True and "mine before" in (app.buffer().get("text") or ""),
               "the restored text is kept, unsaved")


# The soak runs the driver from a snapshot that is no repository, and names one.
REPOSITORY = Path(os.environ.get("MQA_REPOSITORY") or Path(__file__).resolve().parents[2])


def _timed(app: q.App, predicate, budget: float, label: str) -> float | None:
    """Waits for `predicate` up to 4x `budget`; a finding when it took longer than
    `budget` (slow) or never happened (broken). Returns the seconds it took.
    The budget is for a release build: MQA_SLOW_FACTOR stretches it as it does
    every wait, since on an instrumented one both the app and each polling query
    (a control client of the same binary) run that much slower -- Ctrl+End on
    a 64 MiB file measured 3.1 s against 2.0 on the ASan lane (huge-file)."""
    budget *= q.SLOW_FACTOR
    start = time.monotonic()
    ok = app.wait_until(predicate, budget * 4 / q.SLOW_FACTOR, label)
    took = time.monotonic() - start
    if ok:
        app.expect(took <= budget, f"{label} took {took:.2f}s (budget {budget:.1f}s)")
        return took
    return None


def flow_big_repo(app: q.App) -> None:
    """This repository (~4.6k files) as the project, from a shared clone: the tree
    lists it, Go to File finds a deep file, Find in Files lists hits, and the git
    view takes 300 changed files and Stage All -- each within a budget."""
    clone = app.work / "big-repo"
    subprocess.run(["git", "clone", "-q", "--shared", str(REPOSITORY), str(clone)], check=True)
    app.send("project-open", str(clone))
    app.send("sidebar-show", "tree")
    _timed(app, lambda: any(e["name"] == "row:tree/src" for e in app.elements("row")), 3.0,
           "the tree to list the big project")
    app.send("focus", "editor")
    app.key("ctrl+p")
    step(app, "ctrl+p", 0.2)
    app.type("RemoteHostSession.cpp")
    if _timed(app, lambda: (app.ui()["overlay"].get("count") or 0) > 0, 2.0,
              "Go to File to find a deep file") is None:
        # What the finder ranked over: an empty index, a truncated one, one rooted
        # elsewhere, or scans superseded by watcher batches all read "No matching
        # files" on screen (CI qa-asan, twice, with nothing to tell them apart).
        app.expect(False, f"Go to File's index when it found nothing: {app.ui()['overlay'].get('index')}")
    app.key("Return")
    _timed(app, lambda: (app.active_tab() or {}).get("title") == "RemoteHostSession.cpp", 2.0,
           "the deep file to open")
    app.key("ctrl+shift+f")
    step(app, "find in files", 0.3)
    app.type("ProcessLauncher")
    _timed(app, lambda: sum(1 for e in app.elements("row") if e["name"].startswith("row:search/")) > 5, 5.0,
           "Find in Files to list hits across the project")
    app.key("Escape")
    # 300 changed files: the git view lists them, and Stage All stages them.
    sources = sorted(p for p in (clone / "src").rglob("*.cpp"))[:300]
    app.expect(len(sources) == 300, f"the clone has 300 sources to change ({len(sources)})")
    for path in sources:
        with path.open("a") as handle:
            handle.write("// qa\n")
    app.key("ctrl+shift+g")
    app.send("git-refresh")
    app.send("focus", "sidebar")

    def header_counts_300() -> bool:
        app.key("Home")  # the section header sits above the rows the view may be scrolled to
        return any(re.match(r"^Unstaged 300\b", e.get("label") or "") for e in app.elements("row", prefix="row:git/"))
    _timed(app, header_counts_300, 5.0, "the git view to count 300 changes")
    stage = next((e for e in app.elements("button") if e["name"] == "button:git/stage-all"), None)
    if stage is None:
        app.expect(False, "no Stage All button")
        return
    app.click(*app.center(stage))
    _timed(app, lambda: subprocess.run(["git", "-C", str(clone), "diff", "--cached", "--name-only"],
                                       capture_output=True, text=True).stdout.count("\n") >= 300, 5.0,
           "Stage All to stage the 300 files")


def flow_huge_file(app: q.App) -> None:
    """A 64 MiB log opens without freezing the window, goes to its end, takes an
    edit at the last line and undoes it; a 2 MiB single line takes End and a typed
    character."""
    assert app.project is not None
    huge = app.project / "notes" / "huge.log"
    huge.parent.mkdir(parents=True, exist_ok=True)
    line = "2026-10-19T12:00:00Z INFO microide qa huge-file line with some padding text {:08d}\n"
    with huge.open("w") as handle:
        for i in range(800_000):
            handle.write(line.format(i))
    app.send("open", "notes/huge.log")
    _timed(app, lambda: (app.buffer().get("lineCount") or 0) >= 800_000, 8.0, "the 64 MiB file to load")
    app.expect(app.alive() and bool(app.ui()), "the window answers while it loads")
    app.send("focus", "editor")
    app.key("ctrl+End")
    _timed(app, lambda: (app.cursors() or [(0, 0)])[0][0] >= 800_000, 2.0, "Ctrl+End to reach the last line")
    # `buffer` omits the text past 1 MiB: the dirty flag and the caret say it.
    app.type("tail-edit")
    _timed(app, lambda: app.buffer().get("dirty") is True and (app.cursors() or [(0, 0)])[0][1] >= 10, 2.0,
           "an edit at the end of a 64 MiB buffer")
    app.key("ctrl+z")
    _timed(app, lambda: app.buffer().get("dirty") is False, 2.0, "undo of it (the buffer clean again)")

    wide = app.project / "notes" / "wide.txt"
    wide.write_text("x" * (2 * 1024 * 1024) + "\n")
    app.send("open", "notes/wide.txt")
    _timed(app, lambda: (app.active_tab() or {}).get("title") == "wide.txt", 4.0, "the 2 MiB line to open")
    app.send("focus", "editor")
    app.key("End")
    app.type("Z")
    _timed(app, lambda: (app.cursors() or [(0, 0)])[0] == (1, 2 * 1024 * 1024 + 2), 2.0,
           f"a character typed at the end of a 2 MiB line (caret {app.cursors()[:1]})")


def flow_state_dump(app: q.App) -> None:
    """`microide dump-state <file>` decodes every persisted record file a session
    wrote -- the user config, the project config, the session, the recents --
    and names what it holds (the debug reader of the binary format; a CLI,
    reached by nothing else)."""
    import subprocess
    assert app.project is not None
    open_file(app, "src/scheduler.cpp")
    app.send("open", "src/main.cpp")
    app.send("set-setting", "editor.font_size", "14")
    app.restart()
    step(app, "after a restart", 0.5)
    files = sorted(p for base in (app.work / "state" / "microide", app.work / "config" / "microide")
                   for p in base.rglob("*") if p.is_file() and "plugins" not in p.parts and p.suffix not in (".log", ".txt", ".lua"))
    app.expect(len(files) >= 3, f"a session leaves persisted files to dump ({[str(f.relative_to(app.work)) for f in files]})")
    dumped = 0
    for path in files:
        result = subprocess.run([str(app.binary), "dump-state", str(path)], capture_output=True, text=True,
                                env=app.tool_env, timeout=20)
        if result.returncode != 0:
            app.expect(False, f"dump-state {path.relative_to(app.work)}: exit {result.returncode}: {result.stderr.strip()[:200]}")
            continue
        app.expect(bool(result.stdout.strip()), f"dump-state {path.relative_to(app.work)} prints the records")
        dumped += 1
    print(f"state-dump: {dumped} of {len(files)} files decoded", flush=True)
    result = subprocess.run([str(app.binary), "dump-state", str(app.project / "README.md")], capture_output=True,
                            text=True, env=app.tool_env, timeout=20)
    app.expect(result.returncode != 0 and "dump-state failed" in result.stderr,
               f"a file that is not a record file is refused with why ({result.returncode}, {result.stderr.strip()[:120]!r})")
    all_text = " ".join(subprocess.run([str(app.binary), "dump-state", str(p)], capture_output=True, text=True,
                                       env=app.tool_env, timeout=20).stdout for p in files)
    # The dump is structural: tags, lengths and decoded counts, not the strings.
    app.expect("decoded.workspace_session.project_count: 1" in all_text, "the session dump decodes its project")
    app.expect(any(line.startswith("decoded.") and "settings_count: 1" in line for line in all_text.splitlines()),
               "a config dump counts the setting the session wrote")


def flow_quit_cannot_keep_text(app: q.App) -> None:
    """Quitting while the session cannot be written (the disk is full for it)
    would lose unsaved text, so it asks: Cancel stays, Save all writes the files
    of every project, the one behind included, and then quits."""
    assert app.project is not None
    behind = app.work / "behind"
    (behind / "notes").mkdir(parents=True)
    (behind / "notes" / "far.txt").write_text("far\n")
    app.send("project-open", str(behind))
    app.wait_until(lambda: len(app.query("projects") or []) == 2, 8.0, "the second project to open")
    app.send("open", str(behind / "notes" / "far.txt"))
    app.wait_until(lambda: app.text() == "far\n", 5.0, "its file to open")
    app.click_text(1, 1)
    app.query("crash-points", {"arm": "fail=ENOSPC:durable.renaming@session#0"})
    app.type("edited ")
    app.send("project-open", str(app.project))
    open_file(app, "notes/near.txt", "near\n")
    app.click_text(1, 1)
    app.type("edited ")
    app.wait_until(lambda: app.text() == "edited near\n", 3.0, "the edit to land")

    def choose(choice: str) -> bool:
        if not app.wait_until(lambda: app.ui().get("modal") == "unsaved-prompt", 5.0, "the quit to ask"):
            return False
        button = next((e for e in app.elements("button", prefix="button:prompt/") if e.get("label", "").startswith(choice)), None)
        if app.expect(button is not None, f"the prompt offers {choice}", f"{app.elements('button', prefix='button:prompt/')}"):
            app.click(*app.center(button))
        return button is not None

    app.send("quit")
    if not choose("Cancel"):
        return
    app.wait_until(lambda: app.ui().get("modal") is None, 3.0, "Cancel to stay")
    app.expect(app.text() == "edited near\n" and read(app, "notes/near.txt") == "near\n", "with everything as it was")
    step(app, "stayed", 0.2)
    app.send("quit")
    if not choose("Save"):
        return
    app.expect(app.wait_gone(15.0 * q.SLOW_FACTOR), "Save all writes and quits")
    app.expect(read(app, "notes/near.txt") == "edited near\n", "the front project's file is saved", read(app, "notes/near.txt"))
    app.expect((behind / "notes" / "far.txt").read_text() == "edited far\n", "and the one behind it",
               (behind / "notes" / "far.txt").read_text())
    app.crash_and_relaunch()


FLOWS: dict[str, Callable[[q.App], None]] = {
    "quit-cannot-keep-text": flow_quit_cannot_keep_text,
    "state-dump": flow_state_dump,
    "big-repo": flow_big_repo,
    "huge-file": flow_huge_file,
    "crash-recovery": flow_crash_recovery,
    "signal-quit": flow_signal_quit,
    "crash-restore-external-change": flow_crash_restore_external_change,
}
