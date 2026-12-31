"""Language-server and debugger flows against the real tools: clangd (through
plugins/cpp-lsp) and gdb (plugins/gdb-dap) on the taskflow fixture. A flow skips
itself, loudly, when the tool is not installed -- not running is not a pass, so
it records a finding unless MQA_ALLOW_MISSING_TOOLS=1.
"""

from __future__ import annotations

import contextlib
import os
import shutil
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import open_file, read, step, write


def _require(app: q.App, tool: str) -> bool:
    # gdb traces the program it debugs, and rr stops the whole recording, the
    # app with it, at a ptrace it cannot record (soak 660a0f10f81d: gdb read the
    # shadow stack's registers).
    if tool == "gdb" and app.recording:
        return False
    if shutil.which(tool):
        return True
    if os.environ.get("MQA_ALLOW_MISSING_TOOLS") != "1":
        app.expect(False, f"{tool} is not installed; this flow cannot run (MQA_ALLOW_MISSING_TOOLS=1 to skip)")
    return False


def _lsp_ready(app: q.App, relative: str = "src/scheduler.cpp") -> bool:
    write(app, "compile_flags.txt", "-Iinclude\n-std=c++17\n")
    open_file(app, relative)
    return app.wait_until(lambda: app.lsp_ready(), 30.0,
                          "clangd to be ready")


def _hover(app: q.App, line: int, column: int, timeout: float = 8.0) -> dict | None:
    # A card already up is another symbol's -- the pointer starts at the screen's
    # centre, over whatever text is there -- and a poll can be answered before the
    # app has seen the move: clear it first, so the card read is this one's.
    if app.ui()["popups"]["hover"] is not None:
        x, y, w, h = app.ui()["surfaces"]["sidebar"]
        app.move(x + w / 2, y + h - 20)
        app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "the card already up to go")
    app.move(*app.text_point(line, column))
    found: dict = {}

    def shown() -> bool:
        hover = app.ui()["popups"]["hover"]
        if hover and hover.get("text"):
            found.update(hover)
            return True
        return False
    return found if app.wait_until(shown, timeout, f"a hover at {line}:{column}") else None


def flow_lsp_hover(app: q.App) -> None:
    """Hover a member and a type: the card shows clangd's answer as text."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    hover = _hover(app, 9, 8)  # queue_
    step(app, "hover queue_", 0.3)
    if hover:
        text = hover["text"]
        app.expect("queue_" in text and "std::vector<Task>" in text,
                   f"the hover names the member and its type ({text!r})")
        app.expect("###" not in text and "`" not in text,
                   f"the hover is text, not markdown source ({text!r})")
        x, y, w, h = hover["rect"]
        app.expect(w > 0 and h > 0 and x >= 0 and y >= 0, "the card has a rect on screen")
    # Moving away dismisses it.
    surface = app.ui()["surfaces"]["sidebar"]
    app.move(surface[0] + 20, surface[1] + surface[3] - 30)
    app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "the hover to go away")
    step(app, "move away")


def flow_lsp_show_hover(app: q.App) -> None:
    """Show Hover by keyboard (Ctrl+K Ctrl+I): the card for the caret's symbol with
    the pointer elsewhere; Escape puts it away, and so does moving the caret."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    app.click_text(9, 8)
    step(app, "caret on queue_", 0.3)
    surface = app.ui()["surfaces"]["sidebar"]
    app.move(surface[0] + 20, surface[1] + surface[3] - 30)  # the pointer well away
    app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "no card under the pointer")
    shown: dict = {}

    def card() -> bool:
        hover = app.ui()["popups"]["hover"]
        if hover and hover.get("text"):
            shown.update(hover)
            return True
        return False
    app.key("ctrl+k")
    app.key("ctrl+i")
    app.wait_until(card, 8.0, "Ctrl+K Ctrl+I to show the hover at the caret")
    step(app, "show hover", 0.3)
    app.expect("queue_" in shown.get("text", ""), f"the card is the caret's symbol ({shown.get('text')!r})")
    app.key("Escape")
    app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "Escape to put the card away")
    step(app, "escape", 0.2)
    app.expect(app.buffer().get("cursors", [{}])[0].get("line") == 9, "Escape left the caret where it was")
    app.key("ctrl+k")
    app.key("ctrl+i")
    app.wait_until(card, 8.0, "the card again")
    app.key("Down")
    app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "a caret move to put the card away")
    step(app, "caret moved", 0.2)


def flow_lsp_navigation(app: q.App) -> None:
    """F12 and Ctrl+click go to a definition; Shift+F12 lists references."""
    if not _require(app, "clangd") or not _lsp_ready(app, "src/main.cpp"):
        return
    # `scheduler.add(` on line 7 of main.cpp: the method is defined in scheduler.cpp.
    # Without a project index (no compile_commands.json) clangd answers with the
    # declaration in the header, as it does for VS Code; with one, the source.
    targets = {"scheduler.hpp": 17, "scheduler.cpp": 8}
    app.click_text(7, 16)
    app.key("F12")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") in targets, 10.0,
                   "F12 to open the definition's file")
    step(app, "F12", 0.3)
    title = (app.active_tab() or {}).get("title")
    app.expect(app.cursors()[0][0] == targets.get(title),
               f"F12 lands on Scheduler::add in {title} ({app.cursors()})")
    open_file(app, "src/main.cpp")
    app.wait_until(lambda: app.lsp_ready(), 15.0, "clangd")
    # The pointer still rests where F12 was pressed, so add()'s hover is back up
    # (below the line: there is no room above line 7) and covers line 12. A press
    # on a hover card is the card's, as in VS Code; move off it first.
    surface = app.ui()["surfaces"]["sidebar"]
    app.move(surface[0] + 20, surface[1] + surface[3] - 30)
    app.wait_until(lambda: app.ui()["popups"]["hover"] is None, 4.0, "the hover to close")
    app.click_text(12, 34, modifiers=("ctrl",))  # the `run` of scheduler.run()
    run_targets = {"scheduler.hpp": 18, "scheduler.cpp": 12}
    app.wait_until(lambda: (app.active_tab() or {}).get("title") in run_targets, 10.0,
                   "Ctrl+click to go to the definition")
    step(app, "ctrl+click", 0.3)
    title = (app.active_tab() or {}).get("title")
    app.expect(app.cursors()[0][0] == run_targets.get(title),
               f"Ctrl+click lands on Scheduler::run in {title} ({app.cursors()})")
    app.key("shift+F12")

    app.wait_until(lambda: app.ui()["panel"]["content"] == "output" and any(
        "References" in e.get("label", "") and e.get("active") for e in app.elements("panel-tab")),
        10.0, "Shift+F12 to show the references")
    step(app, "shift+F12", 0.3)


def flow_lsp_completion(app: q.App) -> None:
    """Member completion narrows as you type and Enter accepts the selection."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    app.click_text(19, 9)
    app.key("End")
    app.key("Return")
    app.type("queue_.")
    app.wait_until(lambda: app.ui()["overlay"].get("mode") == "completion"
                   and app.ui()["overlay"].get("count", 0) > 5, 10.0, "member completion after '.'")
    step(app, "completion up", 0.3)
    before = app.ui()["overlay"].get("count", 0)
    app.type("emp")
    step(app, "type emp", 0.8)
    labels = [e["label"] for e in app.elements("overlay-row")]
    app.expect(app.ui()["overlay"].get("count", 0) < before and all("emp" in l for l in labels),
               f"typing narrows the list ({labels})")
    target = next((e for e in app.elements("overlay-row") if "empty" in e["label"]), None)
    if target:
        app.click(*app.center(target))
        step(app, "click empty()", 0.5)
        line = app.text().split("\n")[19]
        app.expect("queue_.empty" in line, f"clicking a completion accepts it ({line!r})")
    app.expect(not app.ui()["overlay"]["visible"], "accepting closes the list")
    app.key("ctrl+z")
    step(app, "undo the completion")
    app.key("ctrl+space")
    step(app, "ctrl+space", 1.0)
    app.expect(app.ui()["overlay"].get("mode") == "completion", "ctrl+space asks for completions")
    app.key("Escape")
    step(app, "Escape")
    app.expect(not app.ui()["overlay"]["visible"], "Escape closes the list")


def flow_lsp_diagnostics(app: q.App) -> None:
    """Break the code: the problem shows in the status bar, the problems view and
    a hover; Alt+F8 jumps to it; fixing it clears everything."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    app.click_text(16, 19)  # after "int total = 0"
    app.key("End")
    app.type(" int broken = ;")
    step(app, "introduce an error", 0.3)
    app.wait_until(lambda: any(ch.isdigit() and ch != "0"
                               for ch in app.element("status:problems").get("label", "0")
                               if True) if any(e["name"] == "status:problems" for e in app.elements("status")) else False,
                   15.0, "the status bar to count the problem")
    app.key("ctrl+Home")
    app.key("alt+F8")
    step(app, "alt+F8", 0.5)
    app.expect(app.cursors()[0][0] == 16, f"Alt+F8 jumps to the problem's line ({app.cursors()})")
    app.key("ctrl+shift+m")
    step(app, "ctrl+shift+m", 0.5)
    app.expect(app.ui()["sidebar"]["view"] == "problems", "ctrl+shift+m shows the problems view")
    rows = [e for e in app.elements("row") if e["name"].startswith("row:problems/")]
    app.expect(bool(rows), "the problems view lists the error")
    hover = _hover(app, 16, 33)
    app.expect(hover is not None and hover.get("kind") == "diagnostic",
               f"hovering the error shows the diagnostic ({hover})")
    app.send("focus", "editor")
    for _ in range(14):
        app.key("BackSpace")
    step(app, "remove the error", 0.3)
    app.wait_until(lambda: not any(e["name"] == "status:problems" and any(c.isdigit() and c != "0" for c in e.get("label", ""))
                                   for e in app.elements("status")), 15.0, "the problem to clear")
    # A squiggle over a symbol: the card is the problem, then what the symbol is
    # (TD-2026-10-22-383: the diagnostic used to hide the symbol's hover).
    app.key("End")
    app.type(" int bad = queue_;")
    app.wait_until(lambda: any(e["name"] == "status:problems" and any(c.isdigit() and c != "0" for c in e.get("label", ""))
                               for e in app.elements("status")), 15.0, "the type error")
    step(app, "a type error on a symbol", 0.3)
    # clangd puts the error on the declared name, `bad`.
    column = app.text().splitlines()[15].find(" bad ") + 3
    card: dict = {}
    # One hover, then wait for THAT card to gain its symbol section with the
    # pointer kept on the cell: the problem shows at once, the symbol a server
    # round trip later, and leaving the card asks again on return (VS Code's
    # rule). Re-hovering on every poll left the cell each time, so on a slower
    # runner the answer never landed (QA lsp-diagnostics, on CI). A one-pixel
    # nudge within the cell is a fresh rest, which asks again if the first answer
    # was a cancellation.
    _hover(app, 16, column)
    x, y = app.text_point(16, column)
    nudge = iter(range(10**6))

    def both() -> bool:
        hover = app.ui()["popups"]["hover"] or {}
        card.clear()
        card.update(hover)
        text = hover.get("text", "")
        if hover.get("kind") == "diagnostic" and "viable" in text.lower() and "int bad" in text:
            return True
        app.move(x + (next(nudge) % 2), y)
        return False
    app.wait_until(both, 20.0, "the squiggle's card to show the problem and the symbol")
    text = card.get("text", "")
    # The symbol leads with its declaration (D4): clangd's "### variable `bad`"
    # title row is dropped, its code block is the header.
    app.expect(text.lower().find("viable") < text.find("int bad"),
               f"the problem comes first, then the symbol ({card})")
    step(app, "problem and symbol in one card", 0.2)
    app.send("focus", "editor")
    for _ in range(len(" int bad = queue_;")):
        app.key("BackSpace")


def flow_lsp_rename(app: q.App) -> None:
    """F2 opens an input over the symbol, prefilled and selected, with a line
    saying how far the rename reaches; Escape cancels, typing replaces the name
    and Return renames it everywhere it is used."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    app.click_text(17, 10)  # `ran`
    before = app.text()
    app.key("F2")
    step(app, "F2", 0.5)
    prompt = app.ui().get("prompt") or {}
    app.expect(prompt.get("kind") == "input" and prompt.get("input") == "ran",
               f"F2 asks for the new name, starting from the old one ({prompt})")
    line = before.split("\n")[16]
    start = line.find("ran")
    pane = app.pane()
    row = next(r for r in pane["rows"] if r["line"] == 17)
    symbol_x = pane["textX"] + (start - pane["scrollColumn"]) * pane["charWidth"]
    x, y, w, h = app.element("field:prompt")["rect"]
    app.expect(y <= row["y"] + 1 and y + h >= row["y"] + pane["lineHeight"] - 1,
               f"the input sits on the symbol's line ({x, y, w, h} over row y {row['y']})")
    app.expect(abs(x + 6 - symbol_x) <= 1.5 and x + w >= symbol_x + 3 * pane["charWidth"],
               f"the input covers `ran` ({x, y, w, h}, the symbol at x {symbol_x})")
    app.wait_until(lambda: "reference" in ((app.ui().get("prompt") or {}).get("detail") or ""), 10.0,
                   "the reach line from the references")
    detail = (app.ui().get("prompt") or {}).get("detail")
    app.expect(any(e["name"] == "status:prompt/reach" for e in app.elements("status")),
               f"the reach line is on screen ({detail!r})")
    app.key("Escape")
    step(app, "Escape", 0.3)
    app.expect(app.ui().get("prompt") is None and app.text() == before, "Escape cancels and changes nothing")
    app.key("F2")
    step(app, "F2 again", 0.5)
    app.type("count")
    app.key("Return")
    app.wait_until(lambda: "++count" in app.text() and "int count = 0" in app.text(), 10.0,
                   "the rename to reach every use")
    step(app, "renamed", 0.3)
    app.expect(" ran" not in app.text(), "no use of the old name is left")


def flow_lsp_format(app: q.App) -> None:
    """Format Document rewrites badly formatted code."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    write(app, "src/ugly.cpp", "int   f( int a ){return a+1 ;}\n")
    open_file(app, "src/ugly.cpp")
    app.wait_until(lambda: app.lsp_ready(), 15.0, "clangd")
    app.key("ctrl+shift+i")
    app.wait_until(lambda: app.text() != "int   f( int a ){return a+1 ;}\n", 10.0,
                   "Format Document to change the text")
    step(app, "formatted", 0.3)
    app.expect("return a + 1;" in app.text(), f"the code is formatted ({app.text()!r})")


def _state(app: q.App) -> dict:
    return app.query("debug-state")


def flow_debug_session(app: q.App) -> None:
    """A whole gdb session: breakpoint by gutter click, launch, stop, step
    over/in/out, read a variable by hover and in the Variables pane, continue
    back onto the breakpoint, stop with Shift+F5, remove the breakpoint."""
    if not _require(app, "gdb"):
        return
    assert app.project is not None
    app.send("set-setting", "debug.enabled", "true")
    open_file(app, "src/scheduler.cpp")
    app.click(*app.gutter_point(19, "breakpoint"))
    step(app, "click the breakpoint gutter", 0.3)
    files = app.query("breakpoints")
    lines = [b["line"] for f in files for b in f["breakpoints"]]
    app.expect(lines == [19], f"a gutter click sets a breakpoint on line 19 ({lines})")
    app.send("debug-run", "--type", "gdb", str(app.project / "taskflow"))
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") == 19, 40.0,
                   "the program to stop at the breakpoint")
    step(app, "stopped", 0.5)
    app.expect(app.ui()["surfaces"]["rightPane"] is not None, "the debug pane opens on the first stop")
    app.expect((app.active_tab() or {}).get("title") == "scheduler.cpp", "the stop shows its file")
    app.key("F10")
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") != 19, 15.0,
                   "F10 to step over")
    step(app, "F10", 0.5)
    hover = _hover(app, 19, 10)  # total
    app.expect(hover is not None and hover.get("kind") == "debug-value" and hover["text"].strip().isdigit(),
               f"hovering a variable while stopped shows its value ({hover})")
    app.send("debug-pane-variables")
    step(app, "variables pane", 0.8)
    app.key("F5")
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") == 19, 15.0,
                   "F5 to continue back onto the breakpoint")
    step(app, "F5 back onto the breakpoint", 0.5)
    app.key("F11")
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") != 19, 15.0,
                   "F11 to step")
    step(app, "F11", 0.5)
    app.key("shift+F5")
    app.wait_until(lambda: not _state(app).get("stopped") and not _state(app).get("frames"), 15.0,
                   "Shift+F5 to stop the session")
    step(app, "shift+F5", 0.8)
    app.click(*app.gutter_point(19, "breakpoint"))
    step(app, "click the breakpoint again", 0.3)
    files = app.query("breakpoints")
    app.expect(not [b for f in files for b in f["breakpoints"]],
               f"a second gutter click removes the breakpoint ({files})")


def flow_lsp_workspace_edits(app: q.App) -> None:
    """A language server's workspace edits, through the qa-lsp plugin's scripted
    server: F2 renames a name in the open file AND in a file that is not open
    (written on disk), a code action creates one file and renames another (the
    tree follows), and a code lens's server command comes back as
    workspace/applyEdit into the open buffer.

    clangd renames across files only with an index the fixture does not build,
    so these paths ran at a fraction in the coverage build (TD-364: LspService at
    61 %)."""
    assert app.project is not None
    write(app, "lsp/other.qalsp", "qa_name in other\nnot this\n")
    write(app, "lsp/old.qalsp", "old\n")
    open_file(app, "lsp/main.qalsp", "qa_name = 1\nuse qa_name\n")
    if not app.wait_until(lambda: app.lsp_ready(), 15.0,
                          "the qa-lsp server to be ready"):
        return

    app.click_text(2, 6)
    app.key("F2")
    if app.wait_until(lambda: (app.ui().get("prompt") or {}).get("kind") == "input", 3.0, "F2's rename prompt"):
        app.key("ctrl+a")
        app.type("qa_renamed")
        app.key("Return")
        # A rename reaching a file that is not open asks first, and says so.
        if app.wait_until(lambda: app.ui().get("modal") == "prompt", 5.0, "the rename across files to ask first"):
            step(app, "Rename Across Files asks", 0.3)
            apply = next((e for e in app.elements("button", prefix="button:prompt/")
                          if e.get("label", "").startswith("Rename")), None)
            if app.expect(apply is not None, "the prompt offers Rename & Save"):
                app.click(*app.center(apply))
        app.wait_until(lambda: app.text() == "qa_renamed = 1\nuse qa_renamed\n", 5.0, "the rename in the open file")
        step(app, "rename across files", 0.4)
        app.expect(app.text() == "qa_renamed = 1\nuse qa_renamed\n", f"the open file is renamed ({app.text()!r})")
        app.wait_until(lambda: read(app, "lsp/other.qalsp").startswith("qa_renamed"), 5.0, "the closed file's rename")
        app.expect(read(app, "lsp/other.qalsp") == "qa_renamed in other\nnot this\n",
                   f"the file that is not open is renamed on disk ({read(app, 'lsp/other.qalsp')!r})")
        app.expect(not any(t.get("title") == "other.qalsp" for t in app.query("tabs")),
                   "without opening a tab for it")
        app.key("ctrl+s")

    app.click_text(1, 1)
    app.key("ctrl+period")
    if app.wait_until(lambda: any("create and rename" in (e.get("label") or "") for e in app.elements("overlay-row")),
                      5.0, "the server's code action"):
        row = next(e for e in app.elements("overlay-row") if "create and rename" in (e.get("label") or ""))
        app.click(*app.center(row))
        app.wait_until(lambda: (app.project / "lsp" / "renamed.qalsp").exists(), 5.0, "the code action's file operations")
        step(app, "code action with file operations", 0.4)
        app.expect((app.project / "lsp" / "created.qalsp").exists()
                   and read(app, "lsp/created.qalsp") == "made by the code action\n",
                   "the code action creates created.qalsp with its text")
        app.expect((app.project / "lsp" / "renamed.qalsp").exists() and not (app.project / "lsp" / "old.qalsp").exists(),
                   "and renames old.qalsp to renamed.qalsp")
        app.click_named("sidebar-view:tree")
        app.wait_until(lambda: "row:tree/renamed.qalsp" in [e["name"] for e in app.elements("row")], 5.0,
                       "the tree to show the renamed file")

    # The code lens: its command runs on the server, which answers with a
    # workspace/applyEdit into the open (clean) buffer.
    app.send("focus", "editor")
    if app.buffer().get("dirty"):
        app.key("ctrl+s")
    lens = app.wait_for("button:lens/QA lens", 8.0)
    if app.expect(lens is not None, f"the server's code lens shows at the end of line 1 "
                                    f"({[e['name'] for e in app.elements('button', prefix='button:lens/')]})"):
        app.click(*app.center(lens))
        app.wait_until(lambda: app.text().startswith("lens ran\n"), 5.0, "the lens command's edit")
        step(app, "code lens ran", 0.3)
        app.expect(app.text() == "lens ran\nqa_renamed = 1\nuse qa_renamed\n",
                   f"the server's workspace/applyEdit lands in the buffer ({app.text()!r})")



def _batch_folder(app: q.App) -> dict[str, str]:
    """The folder the scripted server's batch works on, as it is before it."""
    assert app.project is not None
    folder = app.project / "lsp" / "batch"
    shutil.rmtree(folder, ignore_errors=True)
    for name, text in {"new.txt": "the new text\n", "target.txt": "the old text\n", "new-folder/a.txt": "new a\n",
                       "folder/a.txt": "old a\n", "folder/b.txt": "old b\n", "emptied.txt": "had text\n",
                       "gone/deep/c.txt": "c\n", "gone.txt": "gone\n"}.items():
        write(app, f"lsp/batch/{name}", text)
    (folder / "empty").mkdir()
    return _tree_of(app)


def _tree_of(app: q.App) -> dict[str, str]:
    """Every entry below lsp/batch: a file's text, a folder as "/". An entry the
    app takes away while this reads is not there."""
    assert app.project is not None
    folder = app.project / "lsp" / "batch"
    tree = {}
    for parent, folders, files in os.walk(folder):
        below = Path(parent).relative_to(folder)
        tree.update({str(below / name): "/" for name in folders})
        for name in files:
            with contextlib.suppress(FileNotFoundError):
                tree[str(below / name)] = (Path(parent) / name).read_text()
    return tree


def _run_code_action(app: q.App, title: str) -> bool:
    app.send("focus", "editor")
    app.click_text(1, 1)
    app.key("ctrl+period")
    row: dict = {}

    def offered() -> bool:
        row.update(next((e for e in app.elements("overlay-row") if (e.get("label") or "").strip() == title), {}))
        return bool(row)
    if not app.wait_until(offered, 5.0, f"the action {title!r}"):
        return False
    app.click(*app.center(row))
    return True


def flow_lsp_replace_files(app: q.App) -> None:
    """A code action whose file operations replace and delete: a file renamed
    over a file that is open, a folder over a folder, a file created over one, a
    folder deleted with what it holds. The tree ends as the operations say, and
    the open file shows its new text. The same batch with a last operation that
    cannot be done puts every file back byte for byte and says so. All of it
    again with hard links refused, with the exchange of two paths refused, and
    for target.txt with both: what a filesystem that has neither makes the app do instead."""
    after = {"target.txt": "the new text\n", "folder": "/", "folder/a.txt": "new a\n", "emptied.txt": "",
             "made": "/", "made/deep": "/", "made/deep/fresh.txt": ""}
    _batch_folder(app)
    open_file(app, "lsp/main.qalsp", "qa_name = 1\n")
    if not app.wait_until(lambda: app.lsp_ready(), 15.0, "the qa-lsp server to be ready"):
        return
    for refused in ("", "tree-op.linking-aside", "tree-op.exchanging", "tree-op.*@target.txt"):
        how = f"with {refused} refused" if refused else "as this filesystem does it"
        before = _batch_folder(app)
        open_file(app, "lsp/batch/target.txt")
        app.wait_until(lambda: app.text() == "the old text\n", 5.0, "target.txt to show its old text")
        open_file(app, "lsp/main.qalsp")
        if refused:
            app.query("crash-points", {"arm": f"fail=EPERM:{refused}#0"})

        if not _run_code_action(app, "QA: replace files and fail"):
            return
        app.wait_until(lambda: app.ui()["overlay"].get("error") == "Could not apply fix", 5.0,
                       "the list to say the action could not be done")
        app.expect(_tree_of(app) == before, f"a batch that fails half way puts everything back, {how}",
                   f"{_tree_of(app)}")
        step(app, f"the failed batch, {how}", 0.2)
        app.key("Escape")

        if not _run_code_action(app, "QA: replace files"):
            return
        app.wait_until(lambda: _tree_of(app) == after, 5.0, f"the batch to be done, {how} ({_tree_of(app)})")
        app.query("crash-points", {"disarm": True})
        open_file(app, "lsp/batch/target.txt")
        app.wait_until(lambda: app.text() == "the new text\n" and not app.buffer().get("dirty"), 5.0,
                       f"the open file to show the text that replaced it, {how}")
        step(app, f"the batch, {how}", 0.2)
        app.key("ctrl+w")


def flow_lsp_declaration_implementation(app: q.App) -> None:
    """Go to Declaration lands on the header's declaration; Go to Implementation
    (Ctrl+F12) on a method nothing overrides finds nothing and SAYS so (VS Code's
    "No implementation found"), leaving the caret where it was; Go to Definition
    on a blank line says it found none."""
    if not _require(app, "clangd") or not _lsp_ready(app, "src/main.cpp"):
        return
    app.click_text(7, 16)  # `scheduler.add(`
    step(app, "caret on add", 0.3)
    app.send("goto-declaration")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") == "scheduler.hpp", 8.0,
                   "Go to Declaration to open the header")
    app.expect(app.cursors()[0][0] == 17, f"it lands on add's declaration ({app.cursors()})")
    open_file(app, "src/main.cpp")
    app.click_text(7, 16)
    before = [n.get("message") for n in app.query("notifications")]
    app.key("ctrl+F12")
    app.wait_until(lambda: any(m == "No implementation found"
                               for m in [n.get("message") for n in app.query("notifications")]), 8.0,
                   "Go to Implementation to say it found none")
    app.expect((app.active_tab() or {}).get("title") == "main.cpp" and app.cursors()[0] == (7, 16),
               f"and stay where it was ({app.cursors()}, before {before})")
    app.click_text(11, 1)  # a blank line: nothing to go to
    app.key("F12")
    app.wait_until(lambda: any(m and m.startswith("No definition")
                               for m in [n.get("message") for n in app.query("notifications")]), 8.0,
                   "Go to Definition on a blank line to say it found none")
    app.expect((app.active_tab() or {}).get("title") == "main.cpp", "and stay in the file")


def _problems(app: q.App) -> bool:
    """Whether the status bar counts any problem."""
    return any(e["name"] == "status:problems" and any(c.isdigit() and c != "0" for c in e.get("label", ""))
               for e in app.elements("status"))


def flow_lsp_snippet_mirrors(app: q.App) -> None:
    """clangd keeps up with a snippet's mirrors. Typing into a placeholder edits
    every copy of it, and the incremental sync sent clangd only the last edit, so
    after `name = name + 1;` became `total = total + 1;` clangd still read
    `total = name + 1;` and reported `name` undeclared until the next full sync
    (TD-2026-11-03-431). The problem the defaults raise must clear."""
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    # No automatic list: clangd's answer to "mirr" can land after any check for
    # it and before the Tab, which then accepts its fuzzy match instead of
    # expanding the snippet (std::move_iterator<typename Iterator>, plus an
    # #include <iterator> that shifted every line -- qa-asan on CI, 2026-11-09).
    # The popup is not what this flow is about.
    app.send("set-setting", "editor.quickSuggestions", "false")
    app.click_text(16, 1)  # "    int total = 0;" inside Scheduler::run
    app.key("End")
    app.key("Return")
    app.type("mirr")
    app.key("Tab")
    step(app, "Tab expands mirr", 0.3)
    line = app.buffer().get("text", "").split("\n")[16].strip()
    app.expect(line == "name = name + 1;", f"mirr expands with its defaults ({line!r})")
    app.wait_until(lambda: _problems(app), 20.0, "clangd to report the default name undeclared")
    app.type("total")
    step(app, "type into the mirrored placeholder", 0.3)
    line = app.buffer().get("text", "").split("\n")[16].strip()
    app.expect(line == "total = total + 1;", f"every mirror took the typing ({line!r})")
    app.wait_until(lambda: not _problems(app), 20.0,
                   "the problem to clear: clangd's copy has every mirror's edit")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "lsp-hover": flow_lsp_hover,
    "lsp-show-hover": flow_lsp_show_hover,
    "lsp-navigation": flow_lsp_navigation,
    "lsp-declaration-implementation": flow_lsp_declaration_implementation,
    "lsp-completion": flow_lsp_completion,
    "lsp-diagnostics": flow_lsp_diagnostics,
    "lsp-rename": flow_lsp_rename,
    "lsp-format": flow_lsp_format,
    "dbg-session": flow_debug_session,
    "lsp-workspace-edits": flow_lsp_workspace_edits,
    "lsp-replace-files": flow_lsp_replace_files,
    "lsp-snippet-mirrors": flow_lsp_snippet_mirrors,
}

PLUGINS: dict[str, tuple[str, ...]] = {
    **{name: ("cpp-lsp",) for name in FLOWS if name.startswith("lsp-")},
    "dbg-session": ("gdb-dap",),
    "lsp-workspace-edits": ("qa-lsp",),
    "lsp-replace-files": ("qa-lsp",),
    "lsp-snippet-mirrors": ("cpp-lsp", "qa-snippets"),
}
