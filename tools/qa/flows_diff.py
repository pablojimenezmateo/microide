"""The diff view's own commands, each with a receipt.

`commands-run` runs every command once as a smoke pass and the Git menu sweep is
a dry run, so the diff's toggles and copies were never checked for what they DO:
Ignore Whitespace hiding a whitespace-only change, Show Whitespace, Copy Change /
Copy File as Patch (the patch read back by pasting it, then proven exact with
`git apply --check -R` against the working tree), Copy Path, and stepping
between the files of a commit under review.
"""

from __future__ import annotations

from typing import Callable

import microide_qa as q
from flows_common import dismiss, git, git_run, open_conflict, open_file, read, read_if_there, step, write
from flows_coverage import palette
from flows_scrollbars import drag_thumb

BASE = "".join(f"line {i}\n" for i in range(1, 31))


def _diff_tab(app: q.App) -> dict:
    """The focused group's active tab as the `editor` query reports it."""
    state = app.editor_state()
    for group in state.get("groups", []):
        for tab in group.get("tabs", []):
            if tab.get("active") and group.get("focused"):
                return tab
    return {}


def _run(app: q.App, label: str) -> bool:
    """Runs a palette row by its label (typed, the row clicked)."""
    app.key("ctrl+shift+p")
    step(app, "palette", 0.3)
    app.type(label)
    step(app, f"type {label}", 0.3)
    row = next((r for r in app.elements("overlay-row") if r.get("label", "").startswith(label)), None)
    if not app.expect(row is not None, f"the palette lists {label!r}"):
        dismiss(app)
        return False
    app.click(*app.center(row))
    step(app, label, 0.4)
    return True


def _paste_into_scratch(app: q.App, back_to: str, kind: str = "compare") -> str:
    """The clipboard, read by pasting it into a scratch file (the real paste
    path), then the diff tab `back_to` activated again."""
    open_file(app, "notes/scratch.txt", "")
    app.key("ctrl+a")
    app.key("ctrl+v")
    step(app, "paste", 0.3)
    text = app.text()
    app.key("ctrl+a")
    app.key("Delete")
    app.key("ctrl+s")
    app.click_named(back_to)
    app.wait_until(lambda: _diff_tab(app).get("kind") == kind, 5.0, f"the {kind} tab again")
    app.send("focus", "editor")
    step(app, "back to the diff", 0.3)
    return text


def flow_diff_commands(app: q.App) -> None:
    """Toggles and copies on a working-tree diff with one whitespace-only change
    and one real change."""
    assert app.project is not None
    write(app, "notes/ws.txt", BASE)
    git(app, "add", "notes/ws.txt")
    git(app, "commit", "-q", "-m", "qa: whitespace fixture")
    changed = BASE.replace("line 5\n", "line 5   \n").replace("line 20\n", "line twenty\n")
    write(app, "notes/ws.txt", changed)
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    row = app.wait_for("row:git/ws.txt", 5.0)
    if row is None:
        return
    app.click(*app.center(row))
    if not app.wait_until(lambda: q.loaded_diff(_diff_tab(app)), 5.0, "the diff to open"):
        return
    app.send("focus", "editor")
    step(app, "the diff", 0.5)
    tab_name = next((e["name"] for e in app.elements("tab") if e.get("active")), None) \
        or next((e["name"] for e in app.elements("tab") if "ws.txt" in e["name"]), "")
    app.expect(_diff_tab(app).get("changes") == 2,
               f"the diff shows the whitespace change and the real one ({_diff_tab(app)})")

    if _run(app, "Diff: Toggle Ignore Whitespace"):
        app.wait_until(lambda: _diff_tab(app).get("ignoreWhitespace") is True, 3.0, "ignore whitespace on")
        app.expect(_diff_tab(app).get("changes") == 1,
                   f"ignoring whitespace hides the whitespace-only change ({_diff_tab(app)})")
    if _run(app, "Diff: Toggle Ignore Whitespace"):
        app.wait_until(lambda: _diff_tab(app).get("ignoreWhitespace") is False, 3.0, "ignore whitespace off")
        app.expect(_diff_tab(app).get("changes") == 2, f"and it comes back ({_diff_tab(app)})")
    for state in (True, False):
        if _run(app, "Diff: Toggle Show Whitespace"):
            app.wait_until(lambda: _diff_tab(app).get("showWhitespace") is state, 3.0,
                           f"show whitespace {'on' if state else 'off'}")
            app.expect(_diff_tab(app).get("showWhitespace") is state,
                       f"Show Whitespace toggles to {state} ({_diff_tab(app)})")

    # The copies go through the clipboard, which the Wayland backend's injected
    # input cannot reach (TD-2026-10-19-366).
    if app.wayland:
        return
    if _run(app, "Diff: Copy Path"):
        pasted = _paste_into_scratch(app, tab_name)
        app.expect(pasted.strip().endswith("notes/ws.txt"), f"Copy Path copies the file's path ({pasted!r})")

    # The caret on the real change: Copy Change as Patch takes that hunk.
    app.key("ctrl+Home")
    app.key("alt+bracketright")
    app.key("alt+bracketright")
    step(app, "the second change", 0.3)
    if _run(app, "Diff: Copy Change as Patch"):
        pasted = _paste_into_scratch(app, tab_name)
        app.expect("@@" in pasted and "-line 20" in pasted and "+line twenty" in pasted
                   and "line 5   " not in pasted,
                   f"Copy Change as Patch copies the change at the caret, alone ({pasted!r})")

    if _run(app, "Diff: Copy File as Patch"):
        pasted = _paste_into_scratch(app, tab_name)
        app.expect("+line twenty" in pasted and "+line 5   " in pasted,
                   f"Copy File as Patch copies both changes ({pasted!r})")
        patch = app.project.parent / "qa-file.patch"
        patch.write_text(pasted if pasted.endswith("\n") else pasted + "\n")
        verify = git_run(app, "apply", "--check", "-R", str(patch))
        app.expect(verify.returncode == 0,
                   f"the copied patch is exact: it reverse-applies to the working tree ({verify.stderr!r})")


def flow_diff_review_files(app: q.App) -> None:
    """A commit touching three files, reviewed: Next/Previous File in Review step
    through them in order and stop at the ends."""
    assert app.project is not None
    for name in ("a", "b", "c"):
        write(app, f"notes/review-{name}.txt", f"{name} one\n{name} two\n")
    git(app, "add", "notes")
    git(app, "commit", "-q", "-m", "qa: review base")
    for name in ("a", "b", "c"):
        write(app, f"notes/review-{name}.txt", f"{name} one\n{name} TWO\n")
    git(app, "commit", "-q", "-am", "qa: review three files")
    reply = app.send("review-commit", "HEAD")
    if not app.expect(bool(reply.get("ok")), f"review-commit HEAD runs ({reply})"):
        return
    if not app.wait_until(lambda: _diff_tab(app).get("reviewFiles") == 3, 8.0, "a review of three files"):
        app.expect(False, f"the review names its three files ({_diff_tab(app)})")
        return
    app.send("focus", "editor")
    step(app, "the review", 0.5)
    seen = [(_diff_tab(app).get("reviewFileIndex"), _diff_tab(app).get("title"))]
    for _ in range(3):
        _run(app, "Diff: Next File in Review")
        seen.append((_diff_tab(app).get("reviewFileIndex"), _diff_tab(app).get("title")))
    app.expect([index for index, _ in seen] == [1, 2, 3, 3],
               f"Next File steps 1 -> 2 -> 3 and stops at the last ({seen})")
    app.expect(len({title for _, title in seen[:3]}) == 3, f"each step shows another file ({seen})")
    back = []
    for _ in range(3):
        _run(app, "Diff: Previous File in Review")
        back.append(_diff_tab(app).get("reviewFileIndex"))
    app.expect(back == [2, 1, 1], f"Previous File steps back and stops at the first ({back})")


def flow_merge_commands(app: q.App) -> None:
    """The merge editor's commands from the palette: Copy Incoming / Copy Current
    Side of the conflict (read back by pasting), then Git: Accept Remote taking
    the whole file's incoming side, staged."""
    assert app.project is not None
    if not open_conflict(app):
        return
    merge_tab = next((e["name"] for e in app.elements("tab") if e.get("active")), "")
    # The copies go through the clipboard (not on the Wayland backend: TD-2026-10-19-366).
    for label, want, not_want in () if app.wayland else (("Merge: Copy Remote Side", "line 2 incoming", "line 2 current"),
                                  ("Merge: Copy Local Side", "line 2 current", "line 2 incoming")):
        if _run(app, label):
            pasted = _paste_into_scratch(app, merge_tab, "merge")
            app.expect(want in pasted and not_want not in pasted,
                       f"{label} copies that side of the conflict alone ({pasted!r})")
    if _run(app, "Git: Accept Remote"):
        path = app.project / "notes" / "merge.txt"
        app.wait_until(lambda: "<<<<<<<" not in path.read_text(), 8.0, "the file to take the incoming side")
        text = path.read_text()
        app.expect("line 2 incoming\n" in text and "line 10 incoming\n" in text and "current" not in text,
                   f"Accept Remote takes the incoming side of every conflict ({text!r})")
        app.wait_until(lambda: "UU" not in git(app, "status", "--porcelain"), 8.0, "the file to be resolved")
        status = git(app, "status", "--porcelain", "notes/merge.txt")
        app.expect(status.startswith("M ") or status == "",
                   f"and marks it resolved in the index ({status!r})")


def _merge(app: q.App) -> dict:
    return next((t for g in app.editor_state().get("groups", []) for t in g.get("tabs", [])
                 if t.get("kind") == "merge" and t.get("active")), {})


def flow_merge_toolbar(app: q.App) -> None:
    """The merge editor's header and its keys: Next / Previous step the selected
    conflict; Base shows and hides the ancestor pane; the palette's Jump to Next
    Unresolved Conflict finds the conflict left; Alt+R resets a resolved
    conflict; Resolved refuses while a conflict is open, and once both are
    resolved and saved it stages the file; the header's More menu opens the
    result file.

    `merge-mouse` accepts sides and saves; the toolbar's other buttons, the reset
    (reachable from nothing until this flow looked for it) and Mark Resolved's
    refusal and staging ran at under half in the coverage build (TD-364)."""
    assert app.project is not None
    if not open_conflict(app):
        return
    merge = _merge(app)
    app.expect(merge.get("conflicts") == 2 and merge.get("unresolved") == 2 and merge.get("selectedConflict") == 1,
               f"the merge opens on the first of two open conflicts ({merge})")

    def press(name: str, label: str) -> bool:
        button = app.element(f"button:merge/{name}")
        if not app.expect(bool(button), f"the toolbar shows {name} ({[e['name'] for e in app.elements('button', prefix='button:merge/')]})"):
            return False
        app.click(*app.center(button))
        step(app, label, 0.3)
        return True

    if press("merge-next-conflict", "Next"):
        app.expect(_merge(app).get("selectedConflict") == 2, f"Next selects the second conflict ({_merge(app)})")
    if press("merge-previous-conflict", "Previous"):
        app.expect(_merge(app).get("selectedConflict") == 1, f"Previous goes back to the first ({_merge(app)})")
    if press("merge-toggle-base", "Base"):
        app.expect(_merge(app).get("basePane") is True, f"Base shows the ancestor pane ({_merge(app)})")
        app.check("the base pane out")
        press("merge-toggle-base", "Base again")
        app.expect(_merge(app).get("basePane") is False, f"and hides it again ({_merge(app)})")

    # Resolve the first, reset it with Alt+R, resolve it again.
    app.send("focus", "editor")
    app.key("alt+i")
    app.wait_until(lambda: _merge(app).get("unresolved") == 1, 3.0, "Alt+I to resolve the first conflict")
    app.key("alt+r")
    app.wait_until(lambda: _merge(app).get("unresolved") == 2, 3.0, "Alt+R to reset it")
    step(app, "Alt+R", 0.3)
    app.expect(_merge(app).get("unresolved") == 2, f"Alt+R puts the conflict back ({_merge(app)})")
    app.key("alt+i")
    app.wait_until(lambda: _merge(app).get("unresolved") == 1, 3.0, "Alt+I again")

    if palette(app, "merge: jump to next unresolved"):
        app.expect(_merge(app).get("selectedConflict") == 2, f"the jump finds the conflict left ({_merge(app)})")
    if press("merge-mark-resolved", "Resolved with a conflict open"):
        merge = _merge(app)
        app.expect(not merge.get("markedResolved") and merge.get("status"),
                   f"Mark Resolved refuses while a conflict is open, and says why ({merge})")
        app.expect("UU" in git(app, "status", "--porcelain", "notes/merge.txt"),
                   "and leaves the file conflicted in the index")
    app.send("focus", "editor")
    app.key("alt+c")
    app.wait_until(lambda: _merge(app).get("unresolved") == 0, 3.0, "Alt+C to resolve the second")
    press("save", "Save")
    app.wait_until(lambda: not _merge(app).get("dirty"), 3.0, "the result to save")
    if press("merge-mark-resolved", "Resolved"):
        app.wait_until(lambda: "UU" not in git(app, "status", "--porcelain", "notes/merge.txt"), 5.0, "the file to be staged")
        text = (app.project / "notes" / "merge.txt").read_text()
        app.expect("line 2 incoming\n" in text and "line 10 current\n" in text and "<<<<<<<" not in text,
                   f"the result holds each conflict's choice ({text!r})")
        status = git(app, "status", "--porcelain", "notes/merge.txt")
        app.expect(status.startswith("M ") or status == "", f"Mark Resolved stages it ({status!r})")
    # Open Result File, in the header's More menu: the result in an editor of its own.
    if press("more", "More") and app.expect(
            any(e.get("command") == "merge-open-result" for e in app.elements("menu-item")),
            f"More lists Open Result File ({[e.get('command') for e in app.elements('menu-item')]})"):
        app.click(*app.center(next(e for e in app.elements("menu-item") if e.get("command") == "merge-open-result")))
        step(app, "Open Result File", 0.3)
        app.wait_until(lambda: (app.active_tab() or {}).get("kind") == "editor", 3.0, "Open Result to open an editor")
        tab = app.active_tab() or {}
        app.expect(tab.get("kind") == "editor" and tab.get("title") == "merge.txt",
                   f"Open Result opens merge.txt in an editor ({tab})")
        app.expect("line 2 incoming" in app.text() and "line 10 current" in app.text(),
                   "showing the resolved text")


def _outgoing(app: q.App) -> set[str]:
    """The git view's Outgoing files (the rows after the Outgoing header)."""
    rows = [e for e in app.elements("row", prefix="row:git/")]
    names, inside = set(), False
    for row in rows:
        label = row.get("label", "")
        if label.startswith("Outgoing"):
            inside = True
            continue
        if inside and row["name"].endswith(".txt"):
            names.add(row["name"].split("/", 1)[1])
    return names


def flow_git_outgoing_base(app: q.App) -> None:
    """The Outgoing section's base, from its dropdown: Auto lists the branch's
    files against main; Previous commit (HEAD~1) narrows to the last commit's;
    "Branch or commit…" opens a picker that Up/Down walk and Enter takes, and
    picking main lists the branch's files again.

    The dropdown and the base picker were reached by nothing (TD-364)."""
    git(app, "checkout", "-q", "-b", "qa-base")
    write(app, "notes/first.txt", "first\n")
    git(app, "add", "-A")
    git(app, "commit", "-q", "-m", "qa: first")
    write(app, "notes/second.txt", "second\n")
    git(app, "add", "-A")
    git(app, "commit", "-q", "-m", "qa: second")
    app.send("git-refresh")
    app.key("ctrl+shift+g")
    if not app.wait_until(lambda: _outgoing(app) == {"first.txt", "second.txt"}, 8.0,
                          "the branch's two files under Outgoing"):
        app.expect(False, f"Outgoing lists both files ({_outgoing(app)})")
        return
    step(app, "outgoing against main", 0.3)

    def choose(label_prefix: str) -> bool:
        button = app.wait_for("button:git/outgoing-base")
        if not app.expect(bool(button), "the Outgoing header has its base dropdown"):
            return False
        app.click(*app.center(button))
        app.wait_until(lambda: any(e.get("label", "").startswith(label_prefix) for e in app.elements("menu-item")),
                       3.0, "the base menu")
        item = next((e for e in app.elements("menu-item") if e.get("label", "").startswith(label_prefix)), None)
        if not app.expect(item is not None, f"the base menu offers {label_prefix!r} "
                                            f"({[e.get('label') for e in app.elements('menu-item')]})"):
            return False
        app.click(*app.center(item))
        step(app, f"base: {label_prefix}", 0.3)
        return True

    if choose("Previous commit"):
        app.wait_until(lambda: _outgoing(app) == {"second.txt"}, 8.0, "Outgoing to narrow to the last commit")
        app.expect(_outgoing(app) == {"second.txt"}, f"against HEAD~1 only the last commit's file is outgoing ({_outgoing(app)})")
    if choose("Branch or commit"):
        app.wait_until(lambda: app.ui()["overlay"].get("visible") and (app.ui()["overlay"].get("count") or 0) > 0, 5.0,
                       "the base picker to list refs")
        overlay = app.ui()["overlay"]
        app.expect(overlay.get("visible") and (overlay.get("count") or 0) > 1, f"the picker lists branches and commits ({overlay})")
        app.key("Down")
        moved = app.ui()["overlay"].get("selected")
        app.key("Up")
        app.expect(moved == 1 and app.ui()["overlay"].get("selected") == 0,
                   f"Down and Up walk the picker ({moved}, {app.ui()['overlay'].get('selected')})")
        app.type("main")
        app.wait_until(lambda: (app.ui()["overlay"].get("count") or 0) >= 1, 3.0, "main in the picker")
        app.key("Return")
        app.wait_until(lambda: _outgoing(app) == {"first.txt", "second.txt"}, 8.0, "Outgoing against main again")
        step(app, "base: main from the picker", 0.3)
        app.expect(_outgoing(app) == {"first.txt", "second.txt"}, f"picking main lists both again ({_outgoing(app)})")
    if choose("Auto"):
        app.wait_until(lambda: _outgoing(app) == {"first.txt", "second.txt"}, 8.0, "Outgoing back on Auto")


def flow_diff_hunk_keys(app: q.App) -> None:
    """A diff's hunk keys, with the read-only side focused (a click on it): ]
    reaches a change, `a` stages it alone, `c` unstages it, j / k move the
    selection a row, and `d` asks before discarding the change -- Cancel keeps
    it, Discard reverts just that hunk on disk.

    These letters act only once the working side is not taking the typing, and
    nothing pressed them (TD-364: the compare key path at half)."""
    assert app.project is not None
    text = "".join(f"line {i}\n" for i in range(1, 41))
    write(app, "notes/hunks.txt", text)
    git(app, "add", "notes/hunks.txt")
    git(app, "commit", "-q", "-m", "qa: hunk fixture")
    write(app, "notes/hunks.txt", text.replace("line 5\n", "line FIVE\n").replace("line 30\n", "line THIRTY\n"))
    app.key("ctrl+shift+g")
    row = app.wait_for("row:git/hunks.txt", 5.0)
    if not app.expect(row is not None, "the git view lists hunks.txt"):
        return
    app.click(*app.center(row))
    if not app.wait_until(lambda: q.loaded_diff(app.active_tab()), 5.0, "the diff to open"):
        return
    divider = app.wait_for("divider:compare", 3.0)
    surface = app.ui()["surfaces"]["editorSurface"]
    if not app.expect(divider is not None, "the diff shows its divider"):
        return
    app.click(surface[0] + (divider["rect"][0] - surface[0]) * 0.5, surface[1] + surface[3] * 0.5)
    step(app, "click the read-only side", 0.3)
    app.key("Home")
    app.key("bracketright")
    step(app, "] to the first change", 0.3)

    def staged() -> str:
        return git(app, "diff", "--cached", "--unified=0", "notes/hunks.txt")

    app.key("a")
    app.wait_until(lambda: "+line FIVE" in staged(), 5.0, "a to stage the change")
    app.expect("+line FIVE" in staged() and "THIRTY" not in staged(),
               f"`a` stages that change alone ({staged()!r})")
    app.key("c")
    app.wait_until(lambda: staged() == "", 5.0, "c to unstage it")
    app.expect(staged() == "", f"`c` unstages it ({staged()!r})")

    before = app.ui()
    app.key("j")
    app.key("k")
    step(app, "j / k", 0.2)
    app.check("j / k move the selection")
    del before

    app.key("bracketright")
    step(app, "] to the second change", 0.3)

    def discard_prompt() -> bool:
        app.key("d")
        return app.wait_until(lambda: app.ui().get("modal") == "prompt", 3.0, "d to ask before discarding")

    if discard_prompt():
        cancel = next((e for e in app.elements("button", prefix="button:prompt/") if e.get("label") == "Cancel"), None)
        if app.expect(cancel is not None, "the discard prompt has Cancel"):
            app.click(*app.center(cancel))
            step(app, "cancel the discard", 0.3)
            app.expect("line THIRTY" in read(app, "notes/hunks.txt"), "Cancel keeps the change")
    if discard_prompt():
        confirm = next((e for e in app.elements("button", prefix="button:prompt/")
                        if e.get("label", "").startswith("Discard")), None)
        if app.expect(confirm is not None, "the discard prompt has Discard"):
            app.click(*app.center(confirm))
            app.wait_until(lambda: (now := read_if_there(app, "notes/hunks.txt")) is not None
                           and "line THIRTY" not in now, 5.0, "the hunk to be discarded")
            step(app, "discard the second change", 0.4)
            disk = read(app, "notes/hunks.txt")
            app.expect("line 30\n" in disk and "line FIVE\n" in disk,
                       f"Discard reverts that change alone ({[l for l in disk.splitlines() if 'FIVE' in l or ' 30' in l or 'THIRTY' in l]})")


def flow_merge_panes(app: q.App) -> None:
    """The merge editor's panes by mouse, on a file long enough to scroll: the
    dividers drag and a double-click puts them back; the wheel brings a conflict
    below the fold into view; the current side's accept button and the result's
    Base take those choices.

    `merge-mouse` accepts the incoming side and Both; the dividers, the wheel and
    the other accept buttons ran at under half in the coverage build (TD-364)."""
    assert app.project is not None
    base = "".join(f"line {i}\n" for i in range(1, 91))
    sides = {"incoming": base, "current": base}
    for side in sides:
        for n in (2, 80):
            sides[side] = sides[side].replace(f"line {n}\n", f"line {n} {side}\n")
    write(app, "notes/long.txt", base)
    git(app, "add", "notes/long.txt")
    git(app, "commit", "-q", "-m", "qa: long merge base")
    git(app, "checkout", "-q", "-b", "qa-long-incoming")
    write(app, "notes/long.txt", sides["incoming"])
    git(app, "commit", "-q", "-am", "qa: incoming")
    git(app, "checkout", "-q", "-")
    write(app, "notes/long.txt", sides["current"])
    git(app, "commit", "-q", "-am", "qa: current")
    app.expect(git_run(app, "merge", "qa-long-incoming").returncode != 0, "the merge conflicts")
    app.send("git-refresh")
    app.send("review-conflicts")
    if not app.wait_until(lambda: (app.active_tab() or {}).get("kind") == "merge", 8.0, "a merge tab"):
        return
    step(app, "merge tab", 0.5)

    # The dividers: a drag moves one, a double-click puts it back.
    divider = app.wait_for("divider:merge/0", 3.0)
    if app.expect(divider is not None, f"the merge shows its dividers ({[e['name'] for e in app.elements('divider')]})"):
        x0 = divider["rect"][0]
        cx, cy = app.center(divider)
        app.drag(cx, cy, cx - 120, cy, steps=10)
        step(app, "drag the left divider", 0.3)
        moved = (app.element("divider:merge/0") or {}).get("rect", [x0])[0]
        app.expect(moved < x0 - 60, f"the divider follows the drag ({x0} -> {moved})")
        cx, cy = app.center(app.element("divider:merge/0") or divider)
        app.click(cx, cy, clicks=2)
        step(app, "double-click the divider", 0.3)
        back = (app.element("divider:merge/0") or {}).get("rect", [0])[0]
        app.expect(abs(back - x0) < 4, f"a double-click restores it ({x0} -> {back})")

    # The wheel: the second conflict (line 80) is below the fold until scrolled to.
    def named(name: str) -> bool:
        return any(e["name"] == name for e in app.elements("button", prefix="button:merge/"))

    def second_visible() -> bool:
        return named("button:merge/1/accept-current")
    app.expect(not second_visible(), "the second conflict starts below the fold")
    surface = app.ui()["surfaces"]["editorSurface"]
    for _ in range(12):
        if second_visible():
            break
        app.wheel(surface[0] + surface[2] * 0.2, surface[1] + surface[3] * 0.6, 5)
        app.settle(0.15)
    step(app, "wheel down", 0.3)
    app.expect(second_visible(), "the wheel scrolls the second conflict into view")
    if second_visible():
        app.hover_named("button:merge/1/accept-current")
        step(app, "hover accept current", 0.2)
        app.click_named("button:merge/1/accept-current")
        step(app, "accept current", 0.3)

    for _ in range(12):
        if named("button:merge/0/result-base"):
            break
        app.wheel(surface[0] + surface[2] * 0.5, surface[1] + surface[3] * 0.6, -5)
        app.settle(0.15)
    if app.expect(named("button:merge/0/result-base"), "the wheel scrolls back to the first conflict"):
        app.hover_named("button:merge/0/result-base")
        step(app, "hover result Base", 0.2)
        app.click_named("button:merge/0/result-base")
        step(app, "result Base", 0.3)
    app.click_named("button:merge/save")
    path = app.project / "notes" / "long.txt"
    app.wait_until(lambda: "<<<<<<<" not in path.read_text(), 5.0, "Save to write the resolved file")
    text = path.read_text()
    app.expect("line 2\n" in text and "line 2 incoming" not in text and "line 2 current" not in text,
               f"the first conflict took the base ({[l for l in text.splitlines() if l.startswith('line 2')][:3]})")
    app.expect("line 80 current\n" in text and "line 80 incoming" not in text,
               f"the second took the current side ({[l for l in text.splitlines() if l.startswith('line 80')]})")


def flow_git_stash_switch(app: q.App) -> None:
    """Git: Stash Changes puts a change away (the file and its open buffer go back
    to HEAD, git has one stash) and Git: Pop Stash brings it back; Git: Switch
    Branch... lists the branches and switching reloads the open buffer from the
    other branch, then back. No flow ran either beyond `commands-run`'s smoke
    pass (TD-364)."""
    assert app.project is not None
    base = "stash base\n"
    write(app, "notes/stash.txt", base)
    git(app, "add", "notes/stash.txt")
    git(app, "commit", "-q", "-m", "qa: stash fixture")
    open_file(app, "notes/stash.txt")
    write(app, "notes/stash.txt", "stash base\nchanged\n")
    app.wait_until(lambda: "changed" in app.text(), 5.0, "the open buffer to take the change")

    def stash_count() -> int:
        return len([line for line in git(app, "stash", "list").splitlines() if line.strip()])

    def answer_prompt(text: str) -> None:
        if app.ui().get("modal") == "prompt":
            app.type(text)
            app.key("Return")
            step(app, "answer the prompt", 0.3)

    if _run(app, "Git: Stash Changes"):
        answer_prompt("qa stash")
        app.wait_until(lambda: stash_count() == 1, 5.0, "the stash")
        app.expect(stash_count() == 1 and read(app, "notes/stash.txt") == base,
                   f"Stash Changes puts the change away ({stash_count()} stash, {read(app, 'notes/stash.txt')!r})")
        app.wait_until(lambda: app.text() == base, 5.0, "the buffer to reload")
        app.expect(app.text() == base, f"and the open buffer shows HEAD again ({app.text()!r})")
    if _run(app, "Git: Pop Stash"):
        app.wait_until(lambda: stash_count() == 0, 5.0, "the pop")
        app.expect(stash_count() == 0 and "changed" in read(app, "notes/stash.txt"),
                   f"Pop Stash brings it back ({stash_count()} stash, {read(app, 'notes/stash.txt')!r})")
        app.wait_until(lambda: "changed" in app.text(), 5.0, "the buffer to reload")
        app.expect("changed" in app.text(), f"and the open buffer shows it ({app.text()!r})")

    # Switch to another branch and back, the open buffer following.
    git(app, "checkout", "-q", "--", "notes/stash.txt")
    home = git(app, "branch", "--show-current").strip()
    git(app, "checkout", "-q", "-b", "qa-other")
    write(app, "notes/stash.txt", "on the other branch\n")
    git(app, "commit", "-q", "-am", "qa: other branch")
    git(app, "checkout", "-q", home)
    app.wait_until(lambda: app.text() == base, 5.0, "the buffer to follow the checkout")

    def branch() -> str:
        return git(app, "branch", "--show-current").strip()

    if _run(app, "Git: Switch Branch"):
        row = next((r for r in app.elements("overlay-row") if r.get("label", "").startswith("qa-other")), None)
        if app.expect(row is not None, f"the branch picker lists qa-other ({[r.get('label') for r in app.elements('overlay-row')]})"):
            app.click(*app.center(row))
            app.wait_until(lambda: branch() == "qa-other", 5.0, "the switch")
            app.expect(branch() == "qa-other", f"choosing it switches the branch ({branch()})")
            app.wait_until(lambda: app.text() == "on the other branch\n", 5.0, "the buffer to reload")
            app.expect(app.text() == "on the other branch\n", f"and the open buffer follows ({app.text()!r})")
        dismiss(app)
    app.send_line(f"git-switch-branch {home}")
    app.wait_until(lambda: branch() == home, 5.0, "the switch back")
    app.expect(branch() == home and app.text() == base,
               f"git-switch-branch {home} switches back ({branch()}, {app.text()!r})")
    app.check("git stash and switch")


def _element_or_none(app: q.App, name: str) -> dict | None:
    return next((e for e in app.elements() if e.get("name") == name), None)


def _focused_group_index(app: q.App) -> int:
    groups = app.editor_state().get("groups", [])
    return next((i for i, g in enumerate(groups) if g.get("focused")), -1)


def flow_diff_in_split(app: q.App) -> None:
    """TD-2026-11-11-439: a diff and a merge in one pane of a split paint, lay out
    and take clicks inside that pane. They used to take the whole editor column:
    the other pane's editor was not drawn, and the diff's buttons sat under that
    pane's tab strip, where a click reached whichever the hit test met first."""
    assert app.project is not None
    write(app, "notes/split.txt", BASE)
    git(app, "add", "notes/split.txt")
    git(app, "commit", "-q", "-m", "qa: split diff fixture")
    write(app, "notes/split.txt", BASE.replace("line 20\n", "line twenty\n"))
    open_file(app, "notes/left.txt", "the left pane\n")
    app.send("split-right", "notes/left.txt")
    if not app.wait_until(lambda: len(app.editor_state().get("groups", [])) == 2, 5.0, "a second group"):
        return
    diff_group = _focused_group_index(app)
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    row = app.wait_for("row:git/split.txt", 5.0)
    if row is None:
        return
    app.click(*app.center(row))
    if not app.wait_until(lambda: q.loaded_diff(_diff_tab(app)), 5.0, "the diff to open"):
        return
    app.send("focus", "editor")
    step(app, "the diff in the right pane", 0.5)
    app.expect(_focused_group_index(app) == diff_group, "the diff opened in the focused pane")
    split = _element_or_none(app, "divider:editor/0")
    divider = _element_or_none(app, "divider:compare")
    if app.expect(split is not None and divider is not None, "the split and the diff's divider are shown"):
        split_x = split["rect"][0]
        app.expect(divider["rect"][0] > split_x,
                   f"the diff lays out inside its pane, right of the split ({divider['rect']} vs {split['rect']})")
        # A click into the other pane focuses it; the diff stays in its own.
        left_pane_x = split_x - 120
        app.click(left_pane_x, divider["rect"][1] + 40)
        step(app, "click the left pane", 0.4)
        app.expect(_focused_group_index(app) != diff_group, "a click into the left pane focuses it")
        app.expect((app.active_tab() or {}).get("kind") != "compare",
                   "the left pane's own tab is in front there, not the diff")
        app.click(divider["rect"][0] - 60, divider["rect"][1] + 40)
        step(app, "click the diff's pane", 0.4)
        app.expect(_focused_group_index(app) == diff_group and _diff_tab(app).get("kind") == "compare",
                   "a click into the unfocused diff focuses its pane")

    # A merge in the same pane: its toolbar and dividers stay right of the split.
    if not open_conflict(app):
        return
    step(app, "the merge in the right pane", 0.4)
    split = _element_or_none(app, "divider:editor/0")
    if split is not None:
        stray = [e["name"] for e in app.elements("button", prefix="button:merge/") + app.elements("divider", prefix="divider:merge/")
                 if e["rect"][0] < split["rect"][0]]
        app.expect(not stray, f"every merge control sits in the merge's pane ({stray})")


def flow_diff_moved_code(app: q.App) -> None:
    """TD-2026-11-11-443: a function cut from the top of a file and pasted at
    the bottom is drawn as moved on both sides, not as removed and added; a lone
    brace moved the same way is not."""
    assert app.project is not None
    helper = "void helper() {\n  do_work(alpha, beta);\n  finish(gamma);\n}\n"
    middle = "".join(f"keep_{i}();\n" for i in range(12))
    write(app, "notes/moved.c", helper + middle)
    git(app, "add", "notes/moved.c")
    git(app, "commit", "-q", "-m", "qa: moved-code fixture")
    write(app, "notes/moved.c", middle + helper)
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    row = app.wait_for("row:git/moved.c", 5.0)
    if row is None:
        return
    app.click(*app.center(row))
    if not app.wait_until(lambda: q.loaded_diff(_diff_tab(app)), 5.0, "the diff to open"):
        return
    step(app, "the diff", 0.5)
    tab = _diff_tab(app)
    app.expect(tab.get("movedLeftLines") == 4 and tab.get("movedRightLines") == 4,
               f"the moved function is drawn as moved where it left and where it landed ({tab})")


def _shown_sides(app: q.App) -> tuple[str, str, int]:
    """What the diff in front shows: each side's text put back together from its
    rows, and how many rows it calls unchanged."""
    diff = app.query("compare")
    rows = diff.get("rows") or []
    left, right = ("\n".join(row[f"{side}Text"] for row in rows if row.get(f"{side}Line", 0) > 0)
                   for side in ("left", "right"))
    return left, right, sum(row.get("kind") == "unchanged" for row in rows)


def flow_diff_large_files(app: q.App) -> None:
    """Two large files with no line of their own in common -- a log and its next
    version, and two unrelated ones -- and two shell scripts whose here-documents
    differ: the diff shows every line of both files once, in order, and as many
    unchanged rows as the edits left, the empty one after the last newline among
    them."""
    repeated = [f"value {i % 40}" for i in range(1600)]
    edited = repeated[:300] + ["inserted"] * 3 + repeated[300:900] + repeated[905:] + ["at the end"]
    script = "cat <<'EOF' | sort\n  $not a variable\nEOF\ncat <<-WORD\n\t'open quote\n\tWORD\necho done\n"
    cases = (("the next version of a log", repeated, edited, len(repeated) - 4),
             ("unrelated files", repeated + ["same"] * 2, [f"other {i % 40}" for i in range(1500)] + ["same"] * 2, 3),
             ("here-documents", script.splitlines(), script.replace("not a", "still no").splitlines(), 7))
    for number, (what, before, after, unchanged) in enumerate(cases):
        left, right = ("".join(f"{line}\n" for line in lines) for lines in (before, after))
        names = [f"notes/{number}-{side}.sh" for side in ("before", "after")]
        for name, text in zip(names, (left, right)):
            write(app, name, text)
        app.send("compare-files", *names)
        if not app.wait_until(lambda: q.loaded_diff(_diff_tab(app)) and _shown_sides(app)[:2] == (left, right), 10.0,
                              f"the diff of {what} to show both files whole"):
            return
        app.expect(_shown_sides(app)[2] == unchanged, f"{what}: what did not change is called unchanged",
                   f"{_shown_sides(app)[2]} rows, not {unchanged}")
        app.key("ctrl+End")
        step(app, what, 0.3)
        app.key("ctrl+w")


def _merge_files(app: q.App, *, marked: bool = False) -> dict[str, str]:
    """A merge's four files (base, remote, local, output), long and wide enough
    to scroll both ways, with a conflict at the top and one near the end; with
    `marked` the output holds git's markers, so both are still to resolve."""
    base = [f"line {i}" + (" wide" * 80 if i == 30 else "") for i in range(1, 121)]
    sides = {}
    for side in ("base", "remote", "local"):
        lines = list(base)
        for at in (2, 110):
            lines[at] += f" {side}" if side != "base" else ""
        sides[side] = "\n".join(lines) + "\n"
    for side, text in sides.items():
        write(app, f"merge/{side}.txt", text)
    out = sides["local"].splitlines()
    for at in (110, 2) if marked else ():
        out[at:at + 1] = ["<<<<<<< HEAD", f"{base[at]} local", "=======", f"{base[at]} remote", ">>>>>>> remote"]
    write(app, "merge/out.txt", "\n".join(out) + "\n")
    return sides


def _open_merge(app: q.App, *, marked: bool = False) -> bool:
    assert app.project is not None
    _merge_files(app, marked=marked)
    app.send("merge", *(str(app.project / "merge" / f"{name}.txt") for name in ("base", "remote", "local", "out")))
    if not app.wait_until(lambda: _diff_tab(app).get("kind") == "merge", 8.0, "a merge tab"):
        return False
    step(app, "merge tab", 0.4)
    return True


def _merge_result(app: q.App) -> list[str]:
    """The merge's result, line by line, once it has an edit (`documents`)."""
    assert app.project is not None
    path = str(app.project / "merge" / "out.txt")
    held = [doc for doc in app.query("documents", {"content": path}) if "contentHex" in doc]
    return bytes.fromhex(held[0]["contentHex"]).decode().split("\n") if held else []


def _thumb(app: q.App, name: str) -> float:
    bar = app.element(f"scrollbar:{name}") or {}
    return bar.get("thumb", [0, 0])[0 if name.endswith("/h") else 1]


def flow_merge_result_mouse(app: q.App) -> None:
    """The merge's result pane by mouse: its scrollbars by a click in the track
    and a drag of the thumb, a click that puts the caret where it is, a
    double-click that takes a word, a drag that selects across lines, a
    middle-click that pastes the selection; and a click on a side's conflict
    selects it."""
    open_file(app, "README.md")
    line_height = app.pane()["lineHeight"]
    if not _open_merge(app):
        return
    middle = (app.center(app.element("divider:merge/0"))[0] + app.center(app.element("divider:merge/1"))[0]) / 2
    _, top, _, height = app.ui()["surfaces"]["editorSurface"]
    y = top + height * 0.6

    def typed_line(mark: str) -> int:
        """Types `mark` at the caret and says which line it landed on, from 1."""
        app.type(mark)
        app.wait_until(lambda: any(mark in line for line in _merge_result(app)), 3.0, f"{mark} in the result")
        return next((n for n, line in enumerate(_merge_result(app), 1) if mark in line), 0)

    app.click(middle, y)
    near = typed_line("QTOP")
    x, bar_y, w, h = app.element("scrollbar:merge")["rect"]
    app.click(x + w / 2, bar_y + h - 4)
    app.wait_until(lambda: _thumb(app, "merge") > bar_y, 3.0, "a click in the track to scroll")
    drag_thumb(app, "merge", to_end=True)
    app.click(middle, y)
    far = typed_line("QEND")
    app.expect(near < 60 < far, "a click lands on the line shown there, at the top and at the end", f"{near}, {far}")
    drag_thumb(app, "merge/h", to_end=True)
    app.expect(_thumb(app, "merge/h") > x * 0.1, "the horizontal thumb scrolls sideways")
    drag_thumb(app, "merge/h", to_end=False)
    drag_thumb(app, "merge", to_end=False)
    step(app, "scrolled by its bars", 0.2)

    before = _merge_result(app)
    app.click(middle, y, clicks=2)
    app.type("WORD")
    app.wait_until(lambda: _merge_result(app) != before, 3.0, "a double-click's word to be typed over")
    changed = [(a, b) for a, b in zip(before, _merge_result(app)) if a != b]
    app.expect(len(changed) == 1 and "WORD" in changed[0][1], "a double-click takes one word of one line", f"{changed}")
    lines = len(_merge_result(app))
    app.drag(middle, y, middle, y - 4 * line_height)
    app.type("X")
    app.wait_until(lambda: len(_merge_result(app)) < lines - 1, 3.0, "a drag's selection across lines to be typed over")
    app.key("ctrl+z")
    app.click(middle, y, clicks=2)
    app.click(middle, y - 6 * line_height, button=2)
    app.settle(0.2)
    step(app, "selected and pasted", 0.2)

    for conflict, to_end in ((2, True), (1, False)):
        drag_thumb(app, "merge", to_end=to_end)
        accept = app.wait_for(f"button:merge/{conflict - 1}/accept-incoming", 3.0)
        if accept is None:
            continue
        ax, ay, _, _ = accept["rect"]
        app.click(app.ui()["surfaces"]["editorSurface"][0] + 60, ay + 4)
        app.wait_until(lambda: _diff_tab(app).get("selectedConflict") == conflict, 3.0,
                       f"a click on conflict {conflict}'s side to select it")
    step(app, "conflicts selected", 0.2)


def flow_merge_crash(app: q.App) -> None:
    """Killed with a merge half done -- one conflict resolved, the result typed
    in -- the merge comes back as it was: the same text unsaved in its result,
    the same conflicts open, the file untouched; Save then writes it."""
    if not _open_merge(app, marked=True):
        return
    on_disk = read(app, "merge/out.txt")
    app.click_named("button:merge/0/accept-incoming")
    step(app, "one side taken", 0.2)
    app.key("ctrl+Home")
    app.type("typed by hand\n")
    app.wait_until(lambda: _merge_result(app)[:1] == ["typed by hand"], 3.0, "the typed line in the result")
    before, open_before = _merge_result(app), _diff_tab(app).get("unresolved")
    app.wait_until(lambda: app.query("persistence").get("staged"), 8.0, "the session to be written")
    app.crash_and_relaunch()
    if not app.wait_until(lambda: _diff_tab(app).get("kind") == "merge", 8.0, "the merge to come back"):
        return
    app.expect(_merge_result(app) == before, "the result comes back as it was typed", f"{_merge_result(app)[:4]}")
    app.expect(_diff_tab(app).get("unresolved") == open_before == 1, "with the conflict that was open",
               f"{open_before}, {_diff_tab(app)}")
    app.expect(read(app, "merge/out.txt") == on_disk, "and the file as it was on disk")
    app.click_named("button:merge/save")
    app.wait_until(lambda: read(app, "merge/out.txt").split("\n") == before, 5.0, "Save to write what was restored")
    step(app, "restored and saved", 0.3)


def flow_merge_deleted_file(app: q.App) -> None:
    """A file one side deleted and the other changed: taking the deletion and
    marking it resolved deletes the file and stages that; the merge has no
    conflict left."""
    assert app.project is not None
    write(app, "notes/doomed.txt", "one\ntwo\n")
    git(app, "add", "notes/doomed.txt")
    git(app, "commit", "-q", "-m", "qa: a file")
    git(app, "checkout", "-q", "-b", "qa-deletes")
    git(app, "rm", "-q", "notes/doomed.txt")
    git(app, "commit", "-q", "-m", "qa: delete it")
    git(app, "checkout", "-q", "-")
    write(app, "notes/doomed.txt", "one\ntwo changed\n")
    git(app, "commit", "-q", "-am", "qa: change it")
    app.expect(git_run(app, "merge", "qa-deletes").returncode != 0, "the merge conflicts")
    app.send("git-refresh")
    app.send("review-conflicts")
    if not app.wait_until(lambda: _diff_tab(app).get("kind") == "merge", 8.0, "a merge tab"):
        return
    step(app, "deleted against changed", 0.3)
    app.click_named("button:merge/0/accept-incoming")
    app.send("merge-mark-resolved")
    app.wait_until(lambda: _diff_tab(app).get("status") == "Marked resolved (deleted).", 5.0,
                   f"the deletion to be the resolution ({_diff_tab(app).get('status')!r})")
    app.expect(not (app.project / "notes" / "doomed.txt").exists(), "the file is deleted")
    app.expect(git(app, "ls-files", "-u") == "" and git(app, "ls-files", "notes/doomed.txt") == "",
               "and git has no conflict left for it", git(app, "status", "--short"))
    step(app, "resolved by deletion", 0.3)


def flow_merge_kinds(app: q.App) -> None:
    """One merge with every kind of file conflict git reports but a plain edit on both
    sides: each opens, says what it is, and is settled with a whole side."""
    assert app.project is not None

    def put(name: str, content: bytes) -> None:
        (app.project / name).write_bytes(content)

    def text(name: str, second: str = "two") -> bytes:
        return f"{name} one\n{name} {second}\n{name} three\n".encode()

    for name in ("deleted-here", "deleted-there", "renamed", "endings"):
        put(f"{name}.txt", text(name))
    put("picture.bin", b"\0base")
    git(app, "config", "core.autocrlf", "false")
    git(app, "add", "-A")
    git(app, "commit", "-q", "-m", "qa: kinds base")
    git(app, "checkout", "-q", "-b", "qa-kinds")
    put("deleted-here.txt", text("deleted-here", "changed"))
    git(app, "rm", "-q", "deleted-there.txt")
    git(app, "mv", "renamed.txt", "renamed-there.txt")
    put("endings.txt", text("endings", "2").replace(b"\n", b"\r\n"))
    put("picture.bin", b"\0there")
    put("both.txt", b"added there\n")
    git(app, "add", "-A")
    git(app, "commit", "-q", "-m", "qa: kinds there")
    git(app, "checkout", "-q", "-")
    git(app, "rm", "-q", "deleted-here.txt")
    put("deleted-there.txt", text("deleted-there", "changed"))
    git(app, "mv", "renamed.txt", "renamed-here.txt")
    put("endings.txt", text("endings", "2"))
    put("picture.bin", b"\0here")
    put("both.txt", b"added here\n")
    git(app, "add", "-A")
    git(app, "commit", "-q", "-m", "qa: kinds here")
    app.expect(git_run(app, "merge", "qa-kinds").returncode != 0, "the merge conflicts")
    app.send("git-refresh")
    app.key("ctrl+shift+g")
    app.wait_until(lambda: app.elements("row", prefix="row:git/renamed.txt"), 8.0, "the conflicts to be listed")
    app.expect(git(app, "status", "--short").split("\n") == [
        "AA both.txt", "DU deleted-here.txt", "UD deleted-there.txt", "UU endings.txt", "UU picture.bin",
        "AU renamed-here.txt", "UA renamed-there.txt", "DD renamed.txt"], "git has one conflict of each kind", git(app, "status", "--short"))

    def settle(name: str, side: str, wanted: bytes | None) -> None:
        """Opens `name`'s conflict, takes `side` (nothing when "") and marks it resolved."""
        app.click_named(f"row:git/{name}")
        app.wait_until(lambda: _diff_tab(app).get("title") == f"merge: {name}", 5.0, f"the merge of {name}")
        step(app, f"open {name}", 0.3)
        if side:
            app.click_named(f"button:merge/0/accept-{side}")
        app.send("merge-mark-resolved")
        app.wait_until(lambda: _diff_tab(app).get("markedResolved"), 5.0, f"{name} to be resolved ({_diff_tab(app).get('status')!r})")
        app.expect(git(app, "ls-files", "-u", "--", name) == "", f"git has no conflict left for {name}")
        path = app.project / name
        app.expect((path.read_bytes() if path.exists() else None) == wanted, f"{name} is what was chosen",
                   f"{path.read_bytes() if path.exists() else None!r}")

    settle("both.txt", "incoming", b"added there\n")
    settle("deleted-here.txt", "current", None)
    settle("deleted-there.txt", "current", text("deleted-there", "changed"))
    app.click_named("row:git/picture.bin")
    app.wait_until(lambda: _diff_tab(app).get("title") == "merge: picture.bin", 5.0, "the merge of picture.bin")
    app.send("merge-mark-resolved")
    app.wait_until(lambda: "keep a whole side with Accept Local or Accept Remote" in _diff_tab(app).get("status", ""), 5.0,
                   "a binary file to need a side")
    app.click_named("button:merge/0/accept-incoming")
    app.wait_until(lambda: git(app, "ls-files", "-u", "--", "picture.bin") == "", 8.0, "Accept Remote to settle the binary file")
    app.expect((app.project / "picture.bin").read_bytes() == b"\0there", "with the remote side's bytes")
    app.wait_until(lambda: _diff_tab(app).get("title") != "merge: picture.bin", 5.0, "its merge to close")
    settle("renamed.txt", "", None)
    settle("renamed-here.txt", "", text("renamed"))
    settle("renamed-there.txt", "", text("renamed"))
    settle("endings.txt", "", text("endings", "2"))
    app.expect(git_run(app, "commit", "-q", "-m", "qa: merged").returncode == 0, "the merge can be committed",
               git(app, "status", "--short"))
    step(app, "every kind settled", 0.3)


def flow_merge_markers_left(app: q.App) -> None:
    """Mark Resolved on a result with a conflict's markers left in it, typed
    after every conflict was resolved, asks first and goes to the marker; an edit
    makes it ask again, and choosing it twice on one text stages the file."""
    if not open_conflict(app):
        return
    app.send("focus", "editor")
    app.key("alt+i")
    app.wait_until(lambda: _merge(app).get("unresolved") == 1, 3.0, "the first conflict to be resolved")
    app.click_named("button:merge/1/accept-incoming")
    app.wait_until(lambda: _merge(app).get("unresolved") == 0, 3.0, "the second conflict to be resolved")
    app.key("ctrl+Home")
    app.type("<<<<<<< mine\n")

    def asked() -> bool:
        return "Choose Mark Resolved again" in (_merge(app).get("status") or "")

    app.click_named("button:merge/merge-mark-resolved")
    app.wait_until(asked, 5.0, f"the markers to be asked about ({_merge(app).get('status')!r})")
    app.expect("UU" in git(app, "status", "--porcelain", "notes/merge.txt"), "and the file is not staged yet")
    app.key("End")
    app.type(" again")
    app.wait_until(lambda: _merge(app).get("dirty"), 3.0, "the edit to land")
    app.click_named("button:merge/merge-mark-resolved")
    app.wait_until(lambda: not _merge(app).get("dirty") and asked(), 5.0, "a changed text to be asked about again")
    app.expect("UU" in git(app, "status", "--porcelain", "notes/merge.txt"), "an edited result is not staged by the first press")
    app.expect(read(app, "notes/merge.txt").startswith("<<<<<<< mine again\n"),
               "the caret went to the marker's line", read(app, "notes/merge.txt")[:40])
    app.click_named("button:merge/merge-mark-resolved")
    app.wait_until(lambda: "UU" not in git(app, "status", "--porcelain", "notes/merge.txt"), 5.0, "the second press to stage it")
    step(app, "resolved with markers", 0.3)


def flow_diff_drag_past_the_edge(app: q.App) -> None:
    """A selection dragged past a compare's bottom or left edge scrolls it and
    takes what comes: the copied text runs from the press to the last line."""
    lines = [f"row {i}" + (" wide" * 80 if i % 10 == 5 else "") for i in range(1, 151)]
    write(app, "sel/left.txt", "\n".join(f"old {n}" if n % 4 == 0 else line for n, line in enumerate(lines)) + "\n")
    write(app, "sel/right.txt", "\n".join(lines) + "\n")
    app.send("compare-files", "sel/left.txt", "sel/right.txt")
    if not app.wait_until(lambda: _diff_tab(app).get("kind") == "compare", 8.0, "a compare tab"):
        return
    bar = app.wait_for("scrollbar:compare", 5.0)
    if bar is None:
        return
    x, y, w, h = app.ui()["surfaces"]["editorSurface"]
    bar_x, bar_y, _, bar_h = bar["rect"]
    app.expect(bar_x > x + w / 2, "the compare scrolls by a bar on its right")
    start = (x + w * 0.75, bar_y + bar_h * 0.3)
    app.drag(*start, start[0] + 20, y + h + 30, steps=6,
             before_release=lambda: app.wait_until(
                 lambda: _thumb(app, "compare") + app.element("scrollbar:compare")["thumb"][3] >= bar_y + bar_h - 3,
                 10.0, "the held drag to scroll to the end"))
    app.key("ctrl+c")
    app.settle(0.2)
    app.expect(app.buffer().get("kind") == "compare", "the drag keeps the compare")
    step(app, "dragged past the bottom", 0.2)
    drag_thumb(app, "compare", to_end=False)
    if app.expect(drag_thumb(app, "compare/h", to_end=True), "lines too wide for the pane have a horizontal bar",
                  f"{[e['name'] for e in app.elements(prefix='scrollbar:')]}"):
        before = _thumb(app, "compare/h")
        app.drag(*start, x + w * 0.25, start[1] + 20, steps=6,
                 before_release=lambda: app.wait_until(lambda: _thumb(app, "compare/h") < before - 5, 10.0,
                                                       "the held drag to scroll sideways"))
        step(app, "dragged past the left edge", 0.2)
    open_file(app, "sel/pasted.txt", "")
    app.key("ctrl+v")
    app.wait_until(lambda: bool(app.text()), 3.0, "the copied text to be pasted")
    app.expect(all(f"row {n}" in app.text() for n in (60, 100, 140)), "every line passed was selected",
               f"{len(app.text())} {app.text()[-60:]!r}")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "diff-large-files": flow_diff_large_files,
    "merge-result-mouse": flow_merge_result_mouse,
    "merge-crash": flow_merge_crash,
    "merge-kinds": flow_merge_kinds,


    "merge-markers-left": flow_merge_markers_left,
    "diff-drag-past-edge": flow_diff_drag_past_the_edge,
    "merge-deleted-file": flow_merge_deleted_file,
    "merge-commands": flow_merge_commands,
    "merge-panes": flow_merge_panes,
    "diff-hunk-keys": flow_diff_hunk_keys,
    "git-outgoing-base": flow_git_outgoing_base,
    "merge-toolbar": flow_merge_toolbar,
    "diff-commands": flow_diff_commands,
    "diff-review-files": flow_diff_review_files,
    "git-stash-switch": flow_git_stash_switch,
    "diff-in-split": flow_diff_in_split,
    "diff-moved-code": flow_diff_moved_code,
}
