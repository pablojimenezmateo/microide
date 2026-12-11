"""UX flows: the editor behaviours a VS Code user does without thinking, each
checked for its effect -- navigation history, caret motion and selection growth,
indentation, the find widget's options, the terminal clipboard, git's discard and
unstage, and notifications.
"""

from __future__ import annotations

import subprocess
from typing import Callable

import microide_qa as q
from flows_common import (close_settings, dismiss, expect_cursors, expect_text, git, messages, open_file,
                          read, search_hit_names, step, terminal_tabs, tree_rows, write)


def _numbered(count: int, prefix: str = "line") -> str:
    return "".join(f"{prefix} {i}\n" for i in range(1, count + 1))


def _where(app: q.App) -> tuple[str, int]:
    return (app.active_tab() or {}).get("title", ""), app.cursors()[0][0] if app.cursors() else 0


def _goto(app: q.App, line: int) -> None:
    app.key("ctrl+g")
    step(app, "ctrl+g", 0.2)
    app.type(str(line))
    app.key("Return")
    step(app, f"go to line {line}", 0.25)


def _menu_row(app: q.App, menu: str, label: str) -> dict | None:
    app.click_named(f"menu:{menu}")
    step(app, f"{menu} menu", 0.25)
    return next((e for e in app.elements("menu-item")
                 if e["name"] == f"menu-item:{menu}/{label}"), None)


# ---- navigation ------------------------------------------------------------


def flow_nav_history(app: q.App) -> None:
    """Jump far in a file, switch to another; Alt+Left walks back through both
    places, Alt+Right forward again, the Go menu does the same and greys out at
    either end, a file closed since is reopened, and a focused terminal keeps
    the keys (VS Code's Go Back / Go Forward)."""
    open_file(app, "notes/long.txt", _numbered(120))
    _goto(app, 90)
    open_file(app, "notes/short.txt", "alpha\nbeta\ngamma\n")
    app.click_text(2, 3)
    step(app, "caret in short.txt")

    app.key("alt+Left")
    app.wait_until(lambda: _where(app) == ("long.txt", 90), 3.0, "Alt+Left to go back to long.txt:90")
    app.key("alt+Left")
    app.wait_until(lambda: _where(app) == ("long.txt", 1), 3.0, "Alt+Left again to long.txt:1")
    step(app, "back twice")
    # Whatever the session opened before long.txt is further back still: walk to
    # the oldest place, where Go Back greys out and Go Forward does not.
    for _ in range(6):
        before = _where(app)
        app.key("alt+Left")
        step(app, "alt+Left towards the oldest place", 0.2)
        if _where(app) == before:
            break
    row = _menu_row(app, "Go", "Go Back")
    app.expect(row is not None and row.get("enabled") is False,
               f"at the oldest place Go > Go Back is disabled ({row})")
    forward = next((e for e in app.elements("menu-item") if e["name"] == "menu-item:Go/Go Forward"), None)
    app.expect(forward is not None and forward.get("enabled") is True,
               f"and Go > Go Forward is enabled ({forward})")
    dismiss(app)
    for _ in range(8):
        if _where(app) == ("long.txt", 90):
            break
        app.key("alt+Right")
        step(app, "alt+Right towards long.txt:90", 0.2)
    app.expect(_where(app) == ("long.txt", 90), f"Alt+Right walks forward to long.txt:90 ({_where(app)})")

    # The next place is a closed file: going forward reopens it, caret and all.
    close = next((e for e in app.elements("button", prefix="button:close-tab/")
                  if e["name"].endswith("/short.txt")), None)
    app.expect(close is not None, "short.txt has a close button")
    if close:
        app.click(*app.center(close))
        step(app, "close short.txt", 0.3)
    app.send("focus", "editor")
    app.key("alt+Right")
    app.wait_until(lambda: _where(app) == ("short.txt", 2), 3.0,
                   "Alt+Right to reopen short.txt with the caret on line 2")
    expect_cursors(app, [(2, 3)], "the caret is back where it was in short.txt")

    # A focused terminal keeps Alt+Left for the shell / its panes.
    app.key("ctrl+grave")
    app.wait_until(lambda: app.ui()["panel"]["visible"], 5.0, "the terminal")
    app.send("focus", "panel")
    step(app, "focus the terminal", 0.3)
    app.key("alt+Left")
    step(app, "alt+Left in the terminal", 0.3)
    app.expect(_where(app)[0] == "short.txt",
               f"Alt+Left in a focused terminal does not navigate ({_where(app)})")
    app.key("ctrl+grave")
    step(app, "hide the terminal", 0.3)


def flow_caret_motion(app: q.App) -> None:
    """Home toggles between the first non-blank and column 1, End, word motion
    and word selection, Ctrl+Home/End, PageDown/PageUp move the caret a page,
    Ctrl+Down scrolls without moving it, Ctrl+L grows the selection by lines and
    Shift+Alt+Right expands it (VS Code's cursor commands)."""
    body = "    alpha beta_gamma (delta)\n" + _numbered(150)
    open_file(app, "notes/motion.txt", body)
    app.click_text(1, 15)
    app.key("End")
    step(app, "End")
    expect_cursors(app, [(1, 29)], "End goes to the end of the line")
    app.key("Home")
    step(app, "Home")
    expect_cursors(app, [(1, 5)], "Home goes to the first non-blank character")
    app.key("Home")
    step(app, "Home again")
    expect_cursors(app, [(1, 1)], "Home again goes to column 1")
    app.key("Home")
    step(app, "Home a third time")
    expect_cursors(app, [(1, 5)], "and back to the first non-blank")

    app.key("ctrl+Right")
    step(app, "ctrl+Right")
    expect_cursors(app, [(1, 10)], "Ctrl+Right goes to the end of the word")
    app.key("ctrl+Right")
    step(app, "ctrl+Right again")
    expect_cursors(app, [(1, 21)], "an underscore does not split a word")
    app.key("ctrl+Left")
    step(app, "ctrl+Left")
    expect_cursors(app, [(1, 11)], "Ctrl+Left goes to the start of the word")
    app.key("ctrl+shift+Right")
    step(app, "ctrl+shift+Right")
    app.expect(app.buffer().get("selectedText") == "beta_gamma",
               f"Ctrl+Shift+Right selects to the end of the word ({app.buffer().get('selectedText')!r})")
    app.key("ctrl+BackSpace")
    step(app, "ctrl+BackSpace with a selection")
    app.expect(app.text().startswith("    alpha  (delta)\n"),
               f"Ctrl+Backspace with a selection deletes the selection ({app.text()[:30]!r})")
    app.key("ctrl+z")
    step(app, "undo")

    app.key("ctrl+End")
    step(app, "ctrl+End")
    expect_cursors(app, [(152, 1)], "Ctrl+End goes to the end of the document")
    app.key("ctrl+Home")
    step(app, "ctrl+Home")
    expect_cursors(app, [(1, 1)], "Ctrl+Home goes to the start")
    visible = app.buffer().get("visibleCount", 0)
    app.key("Next")
    step(app, "PageDown")
    after_page = app.cursors()[0][0]
    app.expect(visible > 5 and abs(after_page - 1 - visible) <= 2,
               f"PageDown moves the caret about a page ({visible} rows visible, caret on {after_page})")
    app.expect(app.buffer().get("scrollLine", 0) > 1, "and scrolls the view with it")
    app.key("Prior")
    step(app, "PageUp")
    app.expect(app.cursors()[0][0] <= 2, f"PageUp brings the caret back up ({app.cursors()})")

    caret = app.cursors()
    top = app.buffer().get("scrollLine", 0)
    app.key("ctrl+Down")
    app.key("ctrl+Down")
    step(app, "ctrl+Down twice")
    app.expect(app.buffer().get("scrollLine", 0) == top + 2,
               f"Ctrl+Down scrolls one line each ({top} -> {app.buffer().get('scrollLine')})")
    app.expect(app.cursors() == caret, f"without moving the caret ({caret} -> {app.cursors()})")
    app.key("ctrl+Up")
    app.key("ctrl+Up")
    step(app, "ctrl+Up twice")

    app.click_text(3, 3)
    app.key("ctrl+l")
    step(app, "ctrl+l")
    app.expect(app.buffer().get("selectedText") == "line 2\n",
               f"Ctrl+L selects the line ({app.buffer().get('selectedText')!r})")
    app.key("ctrl+l")
    step(app, "ctrl+l again")
    app.expect(app.buffer().get("selectedText") == "line 2\nline 3\n",
               f"Ctrl+L again adds the next line ({app.buffer().get('selectedText')!r})")

    app.click_text(1, 23)
    app.key("shift+alt+Right")
    step(app, "shift+alt+Right")
    first = app.buffer().get("selectedText")
    app.key("shift+alt+Right")
    step(app, "shift+alt+Right again")
    second = app.buffer().get("selectedText")
    app.expect(first == "delta" and second in ("(delta)", "alpha beta_gamma (delta)",
                                                "    alpha beta_gamma (delta)"),
               f"Expand Selection grows word -> brackets ({first!r} -> {second!r})")
    app.key("shift+alt+Left")
    step(app, "shift+alt+Left")
    app.expect(app.buffer().get("selectedText") == "delta",
               f"Shrink Selection returns to the word ({app.buffer().get('selectedText')!r})")
    app.key("Escape")


def flow_indentation(app: q.App) -> None:
    """Tab and Shift+Tab indent and outdent every selected line and keep the
    selection; Shift+Tab without one outdents the caret's line; Enter after an
    opening brace indents; Backspace in leading spaces removes one level."""
    open_file(app, "src/indent.cpp", "int f() {\nreturn 1;\n}\na\nb\n")
    unit = " " * app.buffer().get("tabSize", 4) if app.buffer().get("softTabs") else "\t"
    app.click_text(4, 1)
    app.key("shift+Down")
    app.key("shift+End")
    app.key("Tab")
    step(app, "Tab over two lines")
    expect_text(app, f"int f() {{\nreturn 1;\n}}\n{unit}a\n{unit}b\n", "Tab indents each selected line")
    app.expect(app.buffer().get("selectedText") == f"{unit}a\n{unit}b"
               or app.buffer().get("selectedText", "").endswith("a\n" + unit + "b"),
               f"the selection stays on the lines ({app.buffer().get('selectedText')!r})")
    app.key("shift+Tab")
    step(app, "Shift+Tab over two lines")
    expect_text(app, "int f() {\nreturn 1;\n}\na\nb\n", "Shift+Tab outdents them again")

    app.click_text(2, 1)
    app.key("Tab")
    step(app, "Tab at line start")
    expect_text(app, f"int f() {{\n{unit}return 1;\n}}\na\nb\n", "Tab at the start of a line indents it")
    app.key("End")
    app.key("shift+Tab")
    step(app, "Shift+Tab with no selection")
    expect_text(app, "int f() {\nreturn 1;\n}\na\nb\n", "Shift+Tab with the caret anywhere outdents the line")

    app.click_text(1, 10)
    app.key("Return")
    step(app, "Enter after the brace")
    expect_text(app, f"int f() {{\n{unit}\nreturn 1;\n}}\na\nb\n", "Enter after { indents the new line")
    expect_cursors(app, [(2, len(unit) + 1)], "the caret sits at the indent")
    if app.buffer().get("softTabs"):
        app.key("BackSpace")
        step(app, "Backspace in the indent")
        expect_text(app, "int f() {\n\nreturn 1;\n}\na\nb\n", "Backspace in leading spaces removes one level")


def flow_find_options(app: q.App) -> None:
    """The find widget's whole-word and regex toggles by Alt+W / Alt+R and by
    click, Ctrl+H from the find field, a regex replace with a capture group, the
    query seeded from the word under the caret, and Find in Selection (Alt+L)
    limiting the count and Replace All to the selection."""
    open_file(app, "notes/options.txt", "cat catalog cat\nid=12 id=345\nscat\n")
    app.click_text(1, 6)
    app.key("ctrl+f")
    step(app, "ctrl+f on a word", 0.3)
    app.expect(app.field_text("field:find/search") == "catalog",
               f"Ctrl+F seeds the query from the word under the caret ({app.field_text('field:find/search')!r})")
    app.key("ctrl+a")
    app.type("cat")
    step(app, "query cat", 0.3)
    app.expect(app.ui()["overlay"]["count"] == 4, f"cat matches four times ({app.ui()['overlay']['count']})")
    app.key("alt+w")
    step(app, "alt+w", 0.3)
    app.expect(app.element("button:find/whole-word").get("active") is True, "Alt+W turns whole word on")
    app.expect(app.ui()["overlay"]["count"] == 2,
               f"whole word leaves the two standalone cats ({app.ui()['overlay']['count']})")
    app.click_named("button:find/whole-word")
    step(app, "click whole word off", 0.3)
    app.expect(app.element("button:find/whole-word").get("active") is False, "a click turns it off")
    app.key("alt+r")
    step(app, "alt+r", 0.3)
    app.expect(app.element("button:find/regex").get("active") is True, "Alt+R turns regex on")
    app.click_named("field:find/search")
    app.key("ctrl+a")
    app.type(r"id=(\d+)")
    step(app, "regex query", 0.3)
    app.expect(app.ui()["overlay"]["count"] == 2, f"the regex matches both ids ({app.ui()['overlay']['count']})")
    app.key("ctrl+h")
    step(app, "ctrl+h", 0.3)
    app.click_named("field:find/replace")
    app.key("ctrl+a")
    app.type("n$1")
    step(app, "replacement with a group", 0.2)
    app.click_named("button:find/replace-all")
    step(app, "replace all", 0.3)
    expect_text(app, "cat catalog cat\nn12 n345\nscat\n", "a regex replace substitutes $1")
    app.click_named("button:find/regex")
    step(app, "regex off", 0.3)
    app.key("Escape")
    step(app, "close find", 0.2)

    # Find in Selection (Alt+L): the matches, the count and Replace All keep to
    # the selection the toggle was turned on over, shaded in the editor.
    app.click_text(1, 1)
    app.click_text(2, 9, modifiers=("shift",))  # lines 1-2, through "n345"
    step(app, "select two lines", 0.2)
    app.key("ctrl+h")
    step(app, "ctrl+h over a selection", 0.3)
    app.click_named("field:find/search")
    app.key("ctrl+a")
    app.type("n")
    step(app, "query n", 0.3)
    unscoped = app.ui()["overlay"]["count"]
    app.key("alt+l")
    step(app, "alt+l", 0.3)
    app.expect(app.element("button:find/in-selection").get("active") is True, "Alt+L turns Find in Selection on")
    app.expect(app.ui()["overlay"]["count"] == 2,
               f"in the selection only n12 and n345 match, not catalog or scat (all: {unscoped}, "
               f"scoped: {app.ui()['overlay']['count']})")
    app.click_named("field:find/replace")
    app.key("ctrl+a")
    app.type("id=")
    app.click_named("button:find/replace-all")
    step(app, "replace all in the selection", 0.3)
    expect_text(app, "cat catalog cat\nid=12 id=345\nscat\n", "Replace All keeps to the selection")
    app.click_named("button:find/in-selection")
    step(app, "click find in selection off", 0.3)
    app.expect(app.element("button:find/in-selection").get("active") is False, "a click turns it off")
    app.key("Escape")
    step(app, "close find", 0.2)
    dismiss(app)


# ---- quick open and undo ------------------------------------------------------


def flow_quick_open(app: q.App) -> None:
    """Ctrl+P with `file:line` opens at the line; `>` switches to commands and `:`
    to Go to Line, keeping what follows; a click on a row opens it; Escape returns
    the editor untouched."""
    write(app, "notes/target.txt", "".join(f"row {i}\n" for i in range(1, 41)))
    open_file(app, "notes/start.txt", "start\n")
    app.key("ctrl+p")
    step(app, "ctrl+p", 0.3)
    app.type("target.txt:25")
    step(app, "type target.txt:25", 0.4)
    rows = app.elements("overlay-row")
    app.expect(any("target.txt" in r.get("label", "") for r in rows),
               f"file:line still lists the file ({[r.get('label') for r in rows][:4]})")
    app.key("Return")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") == "target.txt", 3.0, "target.txt to open")
    app.wait_until(lambda: app.cursors()[:1] == [(25, 1)], 3.0, "the caret on line 25")

    app.key("ctrl+p")
    step(app, "ctrl+p", 0.3)
    app.type(">sort lines")
    step(app, "type >sort lines", 0.3)
    overlay = app.ui()["overlay"]
    app.expect(overlay.get("mode") == "command-palette" and overlay.get("query") == ">sort lines",
               f"> switches to commands, keeping the prefix and the rest ({overlay})")
    app.expect(overlay.get("count", 0) >= 2, f"the sort commands are listed ({overlay.get('count')})")
    dismiss(app)

    app.key("ctrl+p")
    step(app, "ctrl+p", 0.3)
    app.type(":7")
    step(app, "type :7", 0.3)
    overlay = app.ui()["overlay"]
    app.expect(overlay.get("kind") == "go-to-line" and overlay.get("query") == ":7",
               f": switches to Go to Line with :7 ({overlay})")
    app.key("Return")
    step(app, "Enter", 0.3)
    app.expect(app.cursors()[:1] == [(7, 1)], f"Go to Line lands on 7 ({app.cursors()})")

    app.key("ctrl+p")
    step(app, "ctrl+p", 0.3)
    app.expect(app.ui()["overlay"].get("query") == "", "the next Ctrl+P opens empty")
    app.type("start")
    step(app, "type start", 0.3)
    row = next((r for r in app.elements("overlay-row") if "start.txt" in r.get("label", "")), None)
    app.expect(row is not None, "start.txt is listed")
    if row:
        app.click(*app.center(row))
        app.wait_until(lambda: (app.active_tab() or {}).get("title") == "start.txt", 3.0,
                       "a click on the row to open it")
    before = app.text()
    app.key("ctrl+p")
    app.type("zzz")
    app.key("Escape")
    step(app, "escape the finder", 0.3)
    app.expect(app.text() == before and not app.ui()["overlay"]["visible"],
               "Escape leaves the editor as it was")


def flow_undo_semantics(app: q.App) -> None:
    """Undo restores the selection an edit replaced; a paste, a multi-caret edit
    and a line move each undo in one step; a new edit after undo drops redo; undo
    brings the caret back to the edit."""
    open_file(app, "notes/undo.txt", "alpha beta gamma\n" + "".join(f"pad {i}\n" for i in range(80)))
    app.click_text(1, 7)
    app.key("ctrl+d")
    step(app, "select beta")
    app.type("BETA")
    step(app, "type over the selection")
    app.expect(app.text().startswith("alpha BETA gamma\n"), f"typing replaces the selection ({app.text()[:20]!r})")
    app.key("ctrl+z")
    step(app, "undo the replacement")
    app.expect(app.text().startswith("alpha beta gamma\n"), f"undo restores the word ({app.text()[:20]!r})")
    app.expect(app.buffer().get("selectedText") == "beta",
               f"undo restores the selection the edit replaced ({app.buffer().get('selectedText')!r})")

    app.key("Escape")
    app.click_text(1, 1)
    app.key("ctrl+alt+Down")
    app.key("ctrl+alt+Down")
    step(app, "three carets")
    app.type("> ")
    step(app, "type at three carets")
    app.expect(app.text().startswith("> alpha beta gamma\n> pad 0\n> pad 1\n"),
               f"each caret typed ({app.text()[:40]!r})")
    app.key("ctrl+z")
    step(app, "undo the multi-caret edit")
    app.expect(app.text().startswith("alpha beta gamma\npad 0\npad 1\n"),
               f"one undo takes back every caret's edit ({app.text()[:40]!r})")
    app.key("Escape")

    app.click_text(2, 1)
    app.key("End")
    app.key("shift+Home")
    app.key("ctrl+c")
    app.click_text(1, 1)
    app.key("ctrl+v")
    step(app, "paste")
    pasted = app.text()
    app.key("ctrl+z")
    step(app, "undo the paste")
    app.expect(app.text().startswith("alpha beta gamma\n") and app.text() != pasted,
               f"one undo takes back the paste ({app.text()[:30]!r})")

    app.click_text(1, 1)
    app.key("alt+Down")
    step(app, "move the line down")
    app.key("ctrl+z")
    step(app, "undo the move")
    app.expect(app.text().startswith("alpha beta gamma\npad 0\n"), f"one undo takes back the move ({app.text()[:30]!r})")

    app.key("ctrl+End")
    app.type("tail")
    step(app, "type at the end")
    app.key("ctrl+Home")
    step(app, "go to the top")
    app.key("ctrl+z")
    step(app, "undo far from the edit")
    app.expect(app.cursors()[0][0] >= 80, f"undo brings the caret back to the edit ({app.cursors()})")
    app.expect(app.buffer().get("scrollLine", 0) > 40, "and scrolls it into view")
    app.type("x")
    step(app, "a new edit after undo")
    text = app.text()
    app.key("ctrl+shift+z")
    step(app, "redo after a new edit")
    app.expect(app.text() == text, "a new edit drops the redo history")


# ---- mouse and wrapping -------------------------------------------------------


def flow_mouse_and_wrap(app: q.App) -> None:
    """Shift+wheel scrolls a long line sideways; Alt+Z wraps it, Down steps one
    wrapped row, End stops at the row's end and a second End at the line's; a
    double-click on the tab strip's empty space opens an untitled editor."""
    long_line = " ".join(f"w{i:03d}" for i in range(120))
    open_file(app, "notes/wide.txt", long_line + "\nshort\n")
    pane = app.pane()
    x, y = pane["textX"] + 200, pane["rows"][0]["y"] + pane["lineHeight"] / 2
    app.wheel(x, y, 3, modifiers=("shift",))
    step(app, "shift+wheel down", 0.3)
    app.expect(app.pane()["scrollColumn"] > 0,
               f"Shift+wheel scrolls the long line sideways (scrollColumn {app.pane()['scrollColumn']})")
    app.wheel(x, y, -6, modifiers=("shift",))
    step(app, "shift+wheel up", 0.3)
    app.expect(app.pane()["scrollColumn"] == 0, "and back to column 0")

    if not app.buffer().get("softWrap"):
        app.key("alt+z")
        step(app, "alt+z", 0.3)
    app.expect(app.buffer().get("softWrap") is True, "Alt+Z turns soft wrap on")
    app.click_text(1, 3)
    app.key("Down")
    step(app, "Down on a wrapped line")
    app.expect(app.cursors()[0][0] == 1 and app.cursors()[0][1] > 3,
               f"Down steps to the line's next wrapped row ({app.cursors()})")
    app.click_text(1, 3)
    app.key("End")
    step(app, "End")
    first_end = app.cursors()[0]
    app.expect(first_end[0] == 1 and first_end[1] < len(long_line) + 1,
               f"End stops at the end of the wrapped row ({first_end})")
    app.key("End")
    step(app, "End again")
    expect_cursors(app, [(1, len(long_line) + 1)], "a second End goes to the end of the line")
    app.key("alt+z")
    step(app, "alt+z off", 0.3)
    app.expect(app.buffer().get("softWrap") is False, "Alt+Z turns it off again")

    strip = app.ui()["surfaces"]["tabStrip"]
    tabs_before = len(app.elements("tab"))
    app.click(strip[0] + strip[2] - 100, strip[1] + strip[3] / 2, clicks=2)
    step(app, "double-click the tab strip", 0.4)
    app.expect(len(app.elements("tab")) == tabs_before + 1 and
               (app.active_tab() or {}).get("title", "").lower().startswith("untitled"),
               f"a double-click on the strip opens an untitled editor ({app.active_tab()})")


# ---- project search ----------------------------------------------------------------


def flow_search_options(app: q.App) -> None:
    """The search view's options: Ctrl+Shift+F seeds the selected word, the case
    and regex toggles narrow the hits, include/exclude globs scope them, and the
    keyboard opens a hit."""
    write(app, "notes/q1.txt", "Quokka quokka\nQUOKKA\n")
    write(app, "notes/q2.md", "quokka\n")
    open_file(app, "notes/q2.md")
    app.click_text(1, 2)
    app.key("ctrl+d")
    step(app, "select quokka")
    app.key("ctrl+shift+f")
    step(app, "ctrl+shift+f", 0.5)
    app.expect(app.field_text("field:search/query") == "quokka",
               f"Ctrl+Shift+F seeds the selected word ({app.field_text('field:search/query')!r})")
    if app.field_text("field:search/query") != "quokka":
        app.click_named("field:search/query")
        app.key("ctrl+a")
        app.type("quokka")
    app.wait_until(lambda: len(search_hit_names(app)) >= 3, 5.0, "case-insensitive hits in both files")
    all_hits = search_hit_names(app)
    app.click_named("button:search/case")
    step(app, "match case on", 0.6)
    app.wait_until(lambda: 0 < len(search_hit_names(app)) < len(all_hits), 5.0,
                   f"match case to drop QUOKKA and Quokka ({all_hits})")
    app.click_named("button:search/case")
    step(app, "match case off", 0.6)

    app.click_named("button:search/mode")
    step(app, "regex mode", 0.4)
    app.click_named("field:search/query")
    app.key("ctrl+a")
    app.type("^QUOK")
    step(app, "regex ^QUOK", 0.8)
    app.wait_until(lambda: len(search_hit_names(app)) >= 1, 5.0, "the regex to match line starts")
    hits = search_hit_names(app)
    app.expect(all(h.endswith(":1") or h.endswith(":2") for h in hits) and len(hits) <= 4,
               f"^ anchors at line starts ({hits})")
    app.click_named("button:search/mode")
    step(app, "back to literal", 0.4)
    app.click_named("field:search/query")
    app.key("ctrl+a")
    app.type("quokka")
    step(app, "literal quokka", 0.8)

    if not any(e["name"] == "field:search/include" for e in app.elements("field")):
        app.click_named("button:search/scope")
        step(app, "show include/exclude", 0.4)
    include = app.wait_for("field:search/include", 2.0)
    app.expect(include is not None, "the scope toggle shows the include field")
    if include:
        app.click(*app.center(include))
        app.type("*.md")
        app.key("Return")
        step(app, "include *.md", 0.8)
        app.wait_until(lambda: search_hit_names(app) and all(".md:" in h for h in search_hit_names(app)), 5.0,
                       f"include *.md to keep only q2.md ({search_hit_names(app)})")
        app.click(*app.center(app.element("field:search/include")))
        app.key("ctrl+a")
        app.key("BackSpace")
        app.key("Return")
        step(app, "clear include", 0.6)
        exclude = app.element("field:search/exclude")
        app.click(*app.center(exclude))
        app.type("notes/**")
        app.key("Return")
        step(app, "exclude notes/**", 0.8)
        app.wait_until(lambda: not any(h.startswith("row:search/notes/") for h in search_hit_names(app)), 5.0,
                       f"exclude notes/** to drop the notes hits ({search_hit_names(app)})")
        app.click(*app.center(app.element("field:search/exclude")))
        app.key("ctrl+a")
        app.key("BackSpace")
        app.key("Return")
        step(app, "clear exclude", 0.6)
    app.wait_until(lambda: len(search_hit_names(app)) >= 3, 5.0, "all hits back")
    app.send("focus", "sidebar")
    step(app, "focus the results", 0.2)
    app.key("Down")
    app.key("Down")
    app.key("Return")
    step(app, "Enter on a hit", 0.5)
    app.expect((app.active_tab() or {}).get("title") in ("q1.txt", "q2.md"),
               f"Enter on a result opens its file ({(app.active_tab() or {}).get('title')})")
    dismiss(app)


# ---- editor groups by keyboard ------------------------------------------------------


def _groups(app: q.App) -> list[dict]:
    return app.editor_state().get("groups", [])


def _focused_group(app: q.App) -> int:
    return next((i for i, g in enumerate(_groups(app)) if g.get("focused")), -1)


def flow_groups_keyboard(app: q.App) -> None:
    """Editor groups without the mouse: Ctrl+\\ splits, Ctrl+1/Ctrl+2 and the Ctrl+K
    Ctrl+arrow chords focus, Ctrl+K Ctrl+Shift+arrow moves a group, Ctrl+K Ctrl+0 /
    Ctrl+K Ctrl+J fold and unfold everything, and closing a group's last editor
    closes the group."""
    open_file(app, "src/scheduler.cpp")
    app.key("ctrl+backslash")
    step(app, "ctrl+\\", 0.4)
    app.expect(len(_groups(app)) == 2 and _focused_group(app) == 1,
               f"Ctrl+\\ splits right and focuses the new group ({len(_groups(app))}, {_focused_group(app)})")
    app.key("ctrl+1")
    step(app, "ctrl+1", 0.3)
    app.expect(_focused_group(app) == 0, f"Ctrl+1 focuses the first group ({_focused_group(app)})")
    app.key("ctrl+2")
    step(app, "ctrl+2", 0.3)
    app.expect(_focused_group(app) == 1, f"Ctrl+2 focuses the second ({_focused_group(app)})")
    app.key("ctrl+k")
    app.key("ctrl+Left")
    step(app, "ctrl+k ctrl+Left", 0.3)
    app.expect(_focused_group(app) == 0, f"Ctrl+K Ctrl+Left focuses the group to the left ({_focused_group(app)})")
    app.key("ctrl+k")
    app.key("ctrl+Right")
    step(app, "ctrl+k ctrl+Right", 0.3)
    app.expect(_focused_group(app) == 1, f"Ctrl+K Ctrl+Right focuses the group to the right ({_focused_group(app)})")

    app.send("open", "src/main.cpp")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") == "main.cpp", 3.0, "main.cpp in group 2")
    app.send("focus", "editor")
    app.key("ctrl+k")
    app.key("ctrl+shift+Left")
    step(app, "ctrl+k ctrl+shift+Left", 0.4)
    groups = _groups(app)
    first_titles = [t.get("title") for t in groups[0].get("tabs", [])] if groups else []
    app.expect("main.cpp" in first_titles and _focused_group(app) == 0,
               f"Ctrl+K Ctrl+Shift+Left moves the group (with main.cpp) to the left ({first_titles})")

    app.key("ctrl+k")
    app.key("ctrl+0")
    step(app, "ctrl+k ctrl+0", 0.4)
    app.expect(len(app.buffer().get("folded", [])) > 0,
               f"Ctrl+K Ctrl+0 folds everything ({app.buffer().get('folded')})")
    app.key("ctrl+k")
    app.key("ctrl+j")
    step(app, "ctrl+k ctrl+j", 0.4)
    app.expect(not app.buffer().get("folded"), f"Ctrl+K Ctrl+J unfolds everything ({app.buffer().get('folded')})")

    before = len(_groups(app))
    for _ in range(4):
        if len(_groups(app)) < before:
            break
        app.key("ctrl+w")
        step(app, "ctrl+w", 0.3)
    app.expect(len(_groups(app)) == before - 1,
               f"closing a group's last editor closes the group ({before} -> {len(_groups(app))})")


# ---- settings by keyboard -------------------------------------------------------------


def flow_settings_keyboard(app: q.App) -> None:
    """Settings by keyboard: the filter, Space on the selected row toggles it and
    the editor follows, the row's reset button puts the default back, a category
    jumps to its settings, Ctrl+W closes the tab, and the next Ctrl+, opens unfiltered."""
    open_file(app, "src/main.cpp")
    app.key("ctrl+comma")
    step(app, "ctrl+,", 0.4)
    app.type("line numbers")
    step(app, "filter", 0.4)
    row = app.wait_for("setting:editor.line_numbers", 2.0)
    app.expect(row is not None and row.get("selected") is True,
               f"the only row left is selected ({row})")
    before = (row or {}).get("label")
    app.key("Down")
    app.key("space")
    step(app, "Space", 0.3)
    after = app.element("setting:editor.line_numbers").get("label")
    app.expect(before != after, f"Space toggles the selected setting ({before} -> {after})")
    reset = next((e for e in app.elements("button", prefix="button:setting/editor.line_numbers/")
                  if e["name"].endswith("/reset")), None)
    app.expect(reset is not None, "a changed setting offers Reset")
    if reset:
        app.click(*app.center(reset))
        step(app, "Reset", 0.3)
        app.expect(app.element("setting:editor.line_numbers").get("label") == before,
                   f"Reset puts the default back ({app.element('setting:editor.line_numbers').get('label')})")
    app.click_named("field:settings/filter")
    app.key("ctrl+a")
    app.key("BackSpace")
    step(app, "clear the filter", 0.3)
    debugger = app.wait_for("settings-category:Debugger", 2.0)
    if debugger:
        app.click(*app.center(debugger))
        step(app, "the Debugger category", 0.3)
        names = [r["name"] for r in app.elements("setting")]
        app.expect(bool(names) and names[0].startswith("setting:debug."),
                   f"a category scrolls its settings to the top ({names[:3]})")
    close_settings(app)
    app.expect((app.active_tab() or {}).get("title") == "main.cpp" and app.ui()["focus"] == "editor",
               f"Ctrl+W closes Settings back to the file ({app.active_tab()}, {app.ui()['focus']})")
    app.key("ctrl+comma")
    step(app, "ctrl+, again", 0.4)
    app.expect(app.field_text("field:settings/filter") == "", "Settings reopens unfiltered")
    close_settings(app)


# ---- completion by keyboard ------------------------------------------------------------


def flow_completion_keys(app: q.App) -> None:
    """Completion by keyboard: Down/Up move the selection, Tab accepts it as Enter
    does, a second Ctrl+Space keeps one list up, and the list closes when the
    caret leaves the word."""
    from flows_lsp_debug import _lsp_ready, _require
    if not _require(app, "clangd") or not _lsp_ready(app):
        return
    app.click_text(19, 9)
    app.key("End")
    app.key("Return")
    app.type("queue_.")
    app.wait_until(lambda: app.ui()["overlay"].get("mode") == "completion"
                   and app.ui()["overlay"].get("count", 0) > 5, 10.0, "member completion after '.'")
    step(app, "completion up", 0.3)
    first = app.ui()["overlay"].get("selected")
    app.key("Down")
    app.key("Down")
    step(app, "Down Down")
    app.expect(app.ui()["overlay"].get("selected") == (first or 0) + 2,
               f"Down moves the selection ({first} -> {app.ui()['overlay'].get('selected')})")
    app.key("Up")
    step(app, "Up")
    app.expect(app.ui()["overlay"].get("selected") == (first or 0) + 1, "Up moves it back")
    chosen = next((e.get("label", "") for e in app.elements("overlay-row") if e.get("selected")), "")
    app.key("Tab")
    step(app, "Tab", 0.5)
    line = app.text().split("\n")[19]
    name = chosen.strip().split("(")[0].split(" ")[0]
    app.expect(not app.ui()["overlay"]["visible"] and bool(name) and f"queue_.{name}" in line,
               f"Tab accepts the selected item ({chosen!r} -> {line!r})")
    app.key("ctrl+z")
    step(app, "undo the accept")

    app.key("ctrl+space")
    app.wait_until(lambda: app.ui()["overlay"].get("mode") == "completion", 10.0, "Ctrl+Space completions")
    count = app.ui()["overlay"].get("count", 0)
    app.key("ctrl+space")
    step(app, "Ctrl+Space again", 0.8)
    app.expect(app.ui()["overlay"].get("mode") == "completion" and app.ui()["overlay"].get("count", 0) > 0,
               f"a second Ctrl+Space keeps the list ({count} -> {app.ui()['overlay'].get('count')})")
    # Home/End drive the list here (it has no query field); a word motion is the
    # caret leaving the word.
    app.key("ctrl+Left")
    app.key("ctrl+Left")
    step(app, "ctrl+Left twice", 0.4)
    app.expect(not app.ui()["overlay"]["visible"], "moving the caret out of the word closes the list")
    app.key("End")
    for _ in range(len("queue_.")):
        app.key("BackSpace")
    step(app, "clean up")


# ---- debugger by keyboard ----------------------------------------------------------------


def flow_debug_keys(app: q.App) -> None:
    """The debugger by keyboard: F9 toggles a breakpoint on the caret's line, F5
    starts a session from a plugin's launch configuration (`${workspaceFolder}`
    expanded) and continues, Ctrl+Shift+F5
    restarts it onto the breakpoint, the Breakpoints pane's Delete removes one,
    Shift+F5 stops."""
    from flows_lsp_debug import _require, _state
    if not _require(app, "gdb"):
        return
    assert app.project is not None
    # The launch configuration is the QA-only qa-launch plugin's: configurations
    # come from plugins (there is no launch.json import).
    app.send("set-setting", "debug.enabled", "true")
    open_file(app, "src/scheduler.cpp")
    app.click_text(19, 5)
    app.key("F9")
    step(app, "F9", 0.3)
    lines = [b["line"] for f in app.query("breakpoints") for b in f["breakpoints"]]
    app.expect(lines == [19], f"F9 sets a breakpoint on the caret's line ({lines})")
    app.key("F9")
    step(app, "F9 again", 0.3)
    lines = [b["line"] for f in app.query("breakpoints") for b in f["breakpoints"]]
    app.expect(lines == [], f"F9 again removes it ({lines})")
    app.key("F9")
    step(app, "F9 once more", 0.3)

    app.key("F5")
    step(app, "F5", 0.6)
    if app.ui()["overlay"].get("mode") == "quick-pick" or app.elements("overlay-row"):
        app.key("Return")
        step(app, "pick the launch configuration", 0.5)
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") == 19, 40.0,
                   "F5 to start and stop at the breakpoint")
    step(app, "stopped", 0.5)
    app.key("F5")
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") == 19, 15.0,
                   "F5 to continue onto the breakpoint's next hit")
    app.key("ctrl+shift+F5")
    step(app, "ctrl+shift+F5", 1.0)
    app.wait_until(lambda: _state(app).get("stopped") and _state(app).get("line") == 19, 40.0,
                   "Ctrl+Shift+F5 to restart onto the breakpoint")

    app.send("debug-pane-breakpoints")
    step(app, "breakpoints pane", 0.5)
    rows = app.elements("debug-row", prefix="debug-row:breakpoints/")
    app.expect(bool(rows), "the Breakpoints pane lists the breakpoint")
    if rows:
        # A click on a row goes to the breakpoint's line (focusing the editor), and a
        # click on the open section's header would collapse it: the command above
        # already gave the section the keyboard, so walk to the row with it.
        # A live session lists its exception filters above the breakpoints.
        for _ in range(12):
            selected = next((e for e in app.elements("debug-row", prefix="debug-row:breakpoints/")
                             if e.get("selected")), {})
            if "scheduler.cpp:19" in selected.get("label", ""):
                break
            app.key("Down")
            step(app, "Down", 0.15)
        app.key("Delete")
        step(app, "Delete", 0.4)
        lines = [b["line"] for f in app.query("breakpoints") for b in f["breakpoints"]]
        app.expect(lines == [], f"Delete in the Breakpoints pane removes it ({lines})")
    app.key("shift+F5")
    app.wait_until(lambda: not _state(app).get("stopped") and not _state(app).get("frames"), 15.0,
                   "Shift+F5 to stop the session")


# ---- terminal by keyboard ----------------------------------------------------------------


def _active_terminal(app: q.App) -> int:
    return next((i for i, t in enumerate(terminal_tabs(app)) if t.get("active")), -1)


def flow_terminal_keys(app: q.App) -> None:
    """The terminal by keyboard: Ctrl+Shift+` opens another, Ctrl+PageDown/PageUp
    cycle them, Shift+PageUp pages back through the scrollback and a keystroke
    snaps to the bottom, Ctrl+Shift+\\ splits and Ctrl+Shift+Left/Right move
    between the panes (Alt+Left/Right stay the shell's word motion), and a pane
    whose shell exited relaunches on Enter."""
    if not app.ui()["panel"]["visible"]:
        app.key("ctrl+grave")
        app.wait_until(lambda: app.ui()["panel"]["visible"], 5.0, "the terminal")
    app.send("focus", "panel")
    step(app, "focus the terminal", 0.3)
    before = len(terminal_tabs(app))
    app.key("ctrl+shift+grave")
    app.wait_until(lambda: len(terminal_tabs(app)) == before + 1, 5.0, "Ctrl+Shift+` to open a terminal")
    step(app, "second terminal", 0.4)
    active = _active_terminal(app)
    app.key("ctrl+Prior")
    step(app, "ctrl+PageUp", 0.3)
    app.expect(_active_terminal(app) != active, f"Ctrl+PageUp switches terminal ({active} -> {_active_terminal(app)})")
    app.key("ctrl+Next")
    step(app, "ctrl+PageDown", 0.3)
    app.expect(_active_terminal(app) == active, "Ctrl+PageDown switches back")

    app.type("seq 1 400\n")
    app.wait_until(lambda: "400" in app.query("terminal-output").get("text", ""), 5.0, "the output")
    step(app, "scrollback", 0.3)
    geometry = app.ui().get("terminal") or {}
    bottom = geometry.get("firstRow")
    app.key("shift+Prior")
    step(app, "shift+PageUp", 0.3)
    paged = (app.ui().get("terminal") or {}).get("firstRow")
    app.expect(paged is not None and bottom is not None and paged < bottom,
               f"Shift+PageUp pages back through the scrollback ({bottom} -> {paged})")
    app.type("x")
    step(app, "type", 0.3)
    app.expect((app.ui().get("terminal") or {}).get("firstRow") == bottom,
               "a keystroke snaps the view back to the bottom")
    app.key("BackSpace")

    app.key("ctrl+shift+backslash")
    step(app, "split", 0.5)
    tabs = terminal_tabs(app)
    panes = next((t.get("panes", []) for t in tabs if t.get("active")), [])
    app.expect(len(panes) == 2, f"Ctrl+Shift+\\ splits the terminal ({panes})")
    right = next((i for i, p in enumerate(panes) if p.get("active")), -1)
    app.key("alt+Left")
    step(app, "alt+Left", 0.3)
    panes = next((t.get("panes", []) for t in terminal_tabs(app) if t.get("active")), [])
    app.expect(next((i for i, p in enumerate(panes) if p.get("active")), -1) == right,
               f"Alt+Left is the shell's, not a pane move ({panes})")
    app.key("ctrl+shift+Left")
    step(app, "ctrl+shift+Left", 0.3)
    panes = next((t.get("panes", []) for t in terminal_tabs(app) if t.get("active")), [])
    app.expect(next((i for i, p in enumerate(panes) if p.get("active")), -1) != right,
               f"Ctrl+Shift+Left moves to the other pane ({panes})")
    app.key("ctrl+shift+Right")
    step(app, "ctrl+shift+Right", 0.3)

    def active_pane() -> dict:
        panes = next((t.get("panes", []) for t in terminal_tabs(app) if t.get("active")), [])
        return next((p for p in panes if p.get("active")), {})

    # An exited shell stays on screen with its output (by design, TD-2026-07-17A-130)
    # and Enter relaunches it in place.
    app.type("exit\n")
    app.wait_until(lambda: active_pane().get("running") is False, 5.0, "exit to end the pane's shell")
    app.wait_until(lambda: "[process exited]" in app.query("terminal-output").get("text", ""), 3.0,
                   "the pane to say the process exited")
    app.key("Return")
    app.wait_until(lambda: active_pane().get("running") is True, 5.0, "Enter to relaunch the shell")
    app.type("echo relaunched-$((7*6))\n")
    app.wait_until(lambda: "relaunched-42" in app.query("terminal-output").get("text", ""), 5.0,
                   "the relaunched shell to answer")


# ---- files: recents and auto-save ------------------------------------------------


def flow_recents_and_autosave(app: q.App) -> None:
    """An empty Quick Open leads with the files opened most recently, newest
    first; auto-save `on_focus_change` writes a dirty file when another tab takes
    the editor, and `after_delay` writes it once typing stops."""
    open_file(app, "notes/first.txt", "first\n")
    open_file(app, "notes/second.txt", "second\n")
    open_file(app, "notes/third.txt", "third\n")
    app.key("ctrl+p")
    step(app, "ctrl+p", 0.4)
    labels = [r.get("label", "") for r in app.elements("overlay-row")]
    order = [name for label in labels for name in ("third.txt", "second.txt", "first.txt") if name in label]
    app.expect(order[:3] == ["third.txt", "second.txt", "first.txt"],
               f"an empty Quick Open lists the recent files newest first ({labels[:5]})")
    dismiss(app)

    app.send("set-setting", "editor.autosave", "on_focus_change")
    open_file(app, "notes/second.txt")
    app.key("ctrl+End")
    app.type("autosaved on focus change")
    step(app, "type in second.txt")
    app.expect(read(app, "notes/second.txt") == "second\n", "nothing is written while the tab has the editor")
    app.send("open", "notes/third.txt")
    app.wait_until(lambda: "autosaved on focus change" in read(app, "notes/second.txt"), 3.0,
                   "switching tabs to write second.txt")

    app.send("set-setting", "editor.autosave", "after_delay")
    app.send("set-setting", "editor.autosave.delay_ms", "300")
    open_file(app, "notes/first.txt")
    app.key("ctrl+End")
    app.type("autosaved after a delay")
    app.wait_until(lambda: "autosaved after a delay" in read(app, "notes/first.txt"), 4.0,
                   "the delay to write first.txt")
    app.wait_until(lambda: not app.buffer().get("dirty"), 2.0, "the tab to be clean after the auto-save")
    app.send("set-setting", "editor.autosave", "off")


# ---- plugin-contributed UI ------------------------------------------------------------


def flow_plugins_ui(app: q.App) -> None:
    """What the bundled demo plugins put on screen, driven as a user would: a
    status item whose click runs the plugin's command and updates it, a plugin
    colour scheme picked from the palette, a plugin surface opened as a panel tab
    and closed again, and a buffer carrying TODO/BUG markers the decoration
    plugins annotate."""
    status = None
    app.wait_until(lambda: any("Index" in e.get("label", "") for e in app.elements("status")), 10.0,
                   "the demo plugin's status item")
    status = next((e for e in app.elements("status") if "Index" in e.get("label", "")), None)
    if status:
        for _ in range(4):
            current = next((e for e in app.elements("status") if e["name"] == status["name"]), {})
            if current.get("label") == "Indexed":
                break
            app.click(*app.center(current or status))
            step(app, "click the status item", 0.4)
        app.expect(any(e.get("label") == "Indexed" for e in app.elements("status")),
                   f"clicking the status item runs its command until it reads Indexed "
                   f"({[e.get('label') for e in app.elements('status')]})")

    open_file(app, "notes/markers.txt", "first line\n// TODO: tidy this\nint x; // BUG: off by one\n")
    step(app, "decorated buffer", 0.6)
    app.click_text(3, 1)
    app.type("y")
    step(app, "type on a decorated line", 0.4)
    app.key("ctrl+z")
    step(app, "undo", 0.3)

    if palette_run(app, "surface-preview.show", "surface"):
        app.wait_until(lambda: len(app.elements("panel-tab")) > 0 and app.ui()["panel"]["visible"], 5.0,
                       "the plugin surface to open as a panel tab")
        step(app, "surface shown", 0.4)
        tabs = [t.get("label", "") for t in app.elements("panel-tab")]
        app.expect(any(t for t in tabs), f"the surface has a panel tab ({tabs})")
        # Its hit region (the chart's title bar) runs the plugin's refresh.
        region = app.wait_for("button:surface/surface-preview.refresh", 3.0)
        if app.expect(region is not None, f"the surface's hit region is named "
                                          f"({[e['name'] for e in app.elements('button', prefix='button:surface/')]})"):
            before = app.ui().get("actions", {}).get("dispatched", 0)
            app.click(*app.center(region))
            step(app, "click the surface's hit region", 0.4)
            actions = app.ui().get("actions", {})
            app.expect(actions.get("last") == "surface-preview.refresh" and actions.get("dispatched", 0) > before,
                       f"a click in the surface's hit region runs its command ({actions})")
        if palette_run(app, "surface-preview.hide", "surface"):
            step(app, "surface hidden", 0.4)

    # No colour-theme picker (TD-2026-10-18-363): the plugin's scheme is listed
    # and applied by name.
    listed = app.send("colorscheme", "list").get("feedback", "")
    app.expect("midnight" in listed, f"the plugin's colour scheme is listed ({listed[:200]!r})")
    applied = app.send("colorscheme", "presentation.demo.midnight")
    step(app, "apply the plugin's scheme", 0.6)
    app.expect(applied.get("ok") is True, f"the plugin's scheme applies ({applied})")
    app.send("colorscheme", "dark")
    step(app, "back to dark", 0.4)


def palette_run(app: q.App, command: str, hint: str) -> bool:
    """Runs `command` from the palette by typing it and picking the first row
    whose label or command mentions `hint`; False (and a finding) if none."""
    app.key("ctrl+shift+p")
    step(app, "palette", 0.3)
    app.type(command)
    step(app, f"type {command}", 0.4)
    rows = app.elements("overlay-row")
    if not rows:
        app.expect(False, f"the palette lists {command}")
        dismiss(app)
        return False
    app.key("Return")
    step(app, f"run {command}", 0.5)
    return True


# ---- git ---------------------------------------------------------------------


def _git_row_menu(app: q.App, name: str, label_prefix: str) -> bool:
    """Right-clicks the git view's row for `name` and clicks the context menu row
    whose label starts with `label_prefix`."""
    row = app.wait_for(f"row:git/{name}", 5.0)
    app.expect(row is not None, f"the git view lists {name}")
    if row is None:
        return False
    app.click(*app.center(row), button=3)
    step(app, f"right-click {name}", 0.3)
    item = next((e for e in app.elements("menu-item", prefix="menu-item:context/")
                 if e.get("label", "").startswith(label_prefix)), None)
    app.expect(item is not None, f"{name}'s context menu offers {label_prefix} "
                                 f"({[e.get('label') for e in app.elements('menu-item')]})")
    if item is None:
        dismiss(app)
        return False
    app.click(*app.center(item))
    step(app, f"{label_prefix} {name}", 0.4)
    return True


def flow_git_commit_body(app: q.App) -> None:
    """A commit message with a body: the subject, then the body field typed over
    several lines with Enter, Backspace and the arrows (its own editor, not the
    file's), Ctrl+Enter commits, and git has the subject, a blank line and the
    body as typed. `wb-git` commits a subject only; the body's key path ran at a
    fraction (TD-364)."""
    write(app, "src/main.cpp", read(app, "src/main.cpp") + "// body\n")
    git(app, "add", "src/main.cpp")
    app.key("ctrl+shift+g")
    if not app.wait_until(lambda: app.element("button:git/commit").get("enabled", True), 5.0, "Commit to be enabled"):
        return
    app.click_named("button:git/commit")
    subject = app.wait_for("field:git/body", 3.0) and app.wait_for("field:git/subject", 1.0)
    if not app.expect(subject is not None, "Commit opens the message panel"):
        return
    app.click(*app.center(subject))
    app.type("qa: subject")
    body = app.wait_for("field:git/body", 3.0)
    if not app.expect(body is not None, "the panel has a body field"):
        return
    app.click(*app.center(body))
    app.type("first body line")
    app.key("Return")
    app.type("second linx")
    app.key("BackSpace")
    app.type("e")
    app.key("Up")
    app.key("End")
    app.type("!")
    step(app, "type the body", 0.3)
    app.expect(app.field_text("field:git/body") == "first body line!\nsecond line",
               f"the body takes Enter, Backspace and the arrows ({app.field_text('field:git/body')!r})")
    app.expect(not app.buffer().get("dirty"), "and none of it reaches the open file")
    app.key("ctrl+Return")
    app.wait_until(lambda: git(app, "log", "-1", "--format=%s") == "qa: subject", 6.0, "the commit")
    step(app, "commit with a body", 0.4)
    message = git(app, "log", "-1", "--format=%B").strip()
    app.expect(message == "qa: subject\n\nfirst body line!\nsecond line",
               f"git has the subject, a blank line and the body ({message!r})")


def flow_git_discard_all(app: q.App) -> None:
    """The git view's Discard All, over a modified file, a new untracked folder
    and a staged new file: refused while an affected tab has unsaved edits (and
    says which), Cancel keeps everything, Discard All restores the tracked file
    on disk and in its open tab and moves the untracked and the added file to the
    trash, their emptied folder with them, leaving git clean.

    Discard All was clicked by nothing (TD-364: the sidebar's actions at 41 %)."""
    assert app.project is not None
    original = read(app, "src/main.cpp")
    write(app, "src/main.cpp", original + "// discard all\n")
    write(app, "scratch/deep/untracked.txt", "untracked\n")
    write(app, "notes/added.txt", "added\n")
    git(app, "add", "notes/added.txt")
    open_file(app, "src/main.cpp")
    app.key("ctrl+shift+g")
    app.wait_until(lambda: app.element("row:git/untracked.txt") and app.element("row:git/added.txt"), 5.0,
                   "the git view to list the new files")
    step(app, "git view with three changes", 0.3)

    def discard_all_prompt() -> bool:
        button = app.element("button:git/discard-all")
        if not app.expect(bool(button), "the git view shows Discard All"):
            return False
        app.click(*app.center(button))
        return app.wait_until(lambda: app.ui().get("modal") == "prompt", 3.0, "Discard All to ask first")

    def prompt_button(prefix: str) -> dict | None:
        return next((e for e in app.elements("button", prefix="button:prompt/")
                     if e.get("label", "").startswith(prefix)), None)

    # A dirty tab for an affected file blocks it, by name.
    app.send("focus", "editor")
    app.click_text(1, 1)
    app.type("x")
    app.wait_until(lambda: app.buffer().get("dirty"), 3.0, "the edit to dirty main.cpp")
    if discard_all_prompt():
        confirm = prompt_button("Discard")
        if app.expect(confirm is not None, "the prompt has a Discard All button"):
            app.click(*app.center(confirm))
            step(app, "Discard All with main.cpp unsaved", 0.4)
            app.expect(any("main.cpp" in m for m in messages(app)),
                       f"it refuses and names the unsaved file ({messages(app)[-3:]})")
            app.expect(read(app, "src/main.cpp").endswith("// discard all\n") and (app.project / "notes/added.txt").exists(),
                       "and changes nothing")
    app.send("focus", "editor")
    app.key("ctrl+z")
    app.wait_until(lambda: not app.buffer().get("dirty"), 3.0, "the undo to clean the buffer")

    if discard_all_prompt():
        cancel = prompt_button("Cancel")
        if app.expect(cancel is not None, "the prompt has Cancel"):
            app.click(*app.center(cancel))
            step(app, "Cancel Discard All", 0.3)
            app.expect(read(app, "src/main.cpp").endswith("// discard all\n") and (app.project / "scratch/deep/untracked.txt").exists(),
                       "Cancel keeps every change")
    if discard_all_prompt():
        confirm = prompt_button("Discard")
        if app.expect(confirm is not None, "the prompt has a Discard All button"):
            app.click(*app.center(confirm))
            app.wait_until(lambda: read(app, "src/main.cpp") == original, 5.0, "the tracked file restored")
            app.wait_until(lambda: git(app, "status", "--porcelain") == "", 5.0, "git to be clean")
            step(app, "Discard All", 0.5)
            app.expect(git(app, "status", "--porcelain") == "", f"nothing is left changed ({git(app, 'status', '--porcelain')!r})")
            app.expect(not (app.project / "notes/added.txt").exists() and not (app.project / "scratch").exists(),
                       "the added and untracked files are gone, and the folder they emptied")
            trash = app.work / "data" / "Trash" / "files"  # XDG_DATA_HOME
            names = {p.name for p in trash.iterdir()} if trash.exists() else set()
            app.expect(any(n.startswith("untracked") for n in names) and any(n.startswith("added") for n in names),
                       f"both went to the trash, not oblivion ({sorted(names)})")
            app.send("focus", "editor")
            app.wait_until(lambda: app.text() == original, 3.0, "the open tab to show the restored file")
            app.expect(app.text() == original and not app.buffer().get("dirty"),
                       "the open tab shows the file as committed")


def flow_git_discard(app: q.App) -> None:
    """An untracked file shows in the git view; Stage and Unstage follow the index
    both ways; Discard asks first, Cancel keeps the change, Discard restores the
    file on disk and in its open editor; Stage All takes everything."""
    original = read(app, "src/main.cpp")
    write(app, "src/main.cpp", original + "// discard me\n")
    write(app, "src/scheduler.cpp", read(app, "src/scheduler.cpp") + "// stage me\n")
    write(app, "notes/untracked.txt", "new\n")
    open_file(app, "src/main.cpp")
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    app.expect(app.wait_for("row:git/untracked.txt", 5.0) is not None,
               "an untracked file shows in the git view")

    if _git_row_menu(app, "scheduler.cpp", "Stage"):
        app.wait_until(lambda: git(app, "diff", "--cached", "--name-only") == "src/scheduler.cpp", 5.0,
                       "Stage to put scheduler.cpp in the index")
    if _git_row_menu(app, "scheduler.cpp", "Unstage"):
        app.wait_until(lambda: git(app, "diff", "--cached", "--name-only") == "", 5.0,
                       "Unstage to take it out of the index again")

    if _git_row_menu(app, "main.cpp", "Discard"):
        app.expect(app.ui().get("modal") == "prompt", "Discard asks before throwing the change away")
        cancel = next((e for e in app.elements("button", prefix="button:prompt/")
                       if e.get("label") == "Cancel"), None)
        if cancel:
            app.click(*app.center(cancel))
            step(app, "cancel the discard", 0.3)
            app.expect(read(app, "src/main.cpp").endswith("// discard me\n"), "Cancel keeps the change")
    if _git_row_menu(app, "main.cpp", "Discard"):
        confirm = next((e for e in app.elements("button", prefix="button:prompt/")
                        if e.get("label", "").startswith("Discard")), None)
        app.expect(confirm is not None, f"the prompt has a Discard button "
                                        f"({[e['name'] for e in app.elements('button', prefix='button:prompt/')]})")
        if confirm:
            app.click(*app.center(confirm))
            step(app, "confirm the discard", 0.5)
            app.wait_until(lambda: read(app, "src/main.cpp") == original, 5.0, "the file restored on disk")
            app.wait_until(lambda: not any(e["name"] == "row:git/main.cpp" for e in app.elements("row")),
                           5.0, "main.cpp to leave the git view")
            app.send("open", "src/main.cpp")
            app.wait_until(lambda: "// discard me" not in app.text(), 5.0,
                           "the open editor to follow the discard")
    app.key("ctrl+shift+g")
    step(app, "git view again", 0.3)
    stage_all = app.wait_for("button:git/stage-all", 3.0)
    if stage_all:
        app.click(*app.center(stage_all))
        step(app, "Stage All", 0.6)
        app.wait_until(lambda: set(git(app, "diff", "--cached", "--name-only").splitlines())
                       == {"src/scheduler.cpp", "notes/untracked.txt"}, 5.0,
                       "Stage All to stage the change and the untracked file")


def flow_git_remote(app: q.App) -> None:
    """Remote workflows against a local bare repository: Publish Branch, the Sync
    button pushing a commit (its label counting what is ahead), and Fetch / Pull
    bringing in another clone's commit -- the open, clean editor reloading it."""
    assert app.project is not None
    remote = app.project.parent / "remote.git"
    other = app.project.parent / "other-clone"
    subprocess.run(["git", "init", "--bare", "-q", str(remote)], check=True)
    git(app, "remote", "add", "origin", str(remote))
    branch = git(app, "rev-parse", "--abbrev-ref", "HEAD")
    open_file(app, "README.md")
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    app.send("git-refresh")
    step(app, "refresh", 0.5)

    if _palette_contains(app, "git: publish branch"):
        app.wait_until(lambda: subprocess.run(["git", "--git-dir", str(remote), "rev-parse", branch],
                                              capture_output=True, text=True).returncode == 0, 10.0,
                       "Publish Branch to push the branch to origin")

    write(app, "notes/ahead.txt", "ahead\n")
    git(app, "add", "notes/ahead.txt")
    git(app, "commit", "-q", "-m", "qa: ahead by one")
    app.send("git-refresh")
    app.wait_until(lambda: "1\u2191" in _branch_label(app), 10.0,
                   f"the branch button to count the commit ahead ({_branch_label(app)!r})")
    sync = app.wait_for("button:toolbar/git-sync", 2.0)
    if sync:
        app.click(*app.center(sync))
        step(app, "click Sync", 1.0)
        app.wait_until(lambda: subprocess.run(["git", "--git-dir", str(remote), "rev-parse", branch],
                                              capture_output=True, text=True).stdout.strip()
                       == git(app, "rev-parse", "HEAD"), 10.0, "Sync to push the commit")

    subprocess.run(["git", "clone", "-q", "-b", branch, str(remote), str(other)], check=True)
    (other / "README.md").write_text((other / "README.md").read_text() + "upstream line\n")
    for args in (["add", "README.md"], ["-c", "user.name=QA", "-c", "user.email=qa@example.com",
                                        "commit", "-q", "-m", "qa: upstream"], ["push", "-q"]):
        subprocess.run(["git", *args], cwd=other, check=True)
    if _palette_contains(app, "git: fetch"):
        app.send("git-refresh")
        app.wait_until(lambda: "1\u2193" in _branch_label(app), 10.0,
                       f"Fetch to count the commit behind ({_branch_label(app)!r})")
    if _palette_contains(app, "git: pull"):
        app.wait_until(lambda: "upstream line" in read(app, "README.md"), 10.0, "Pull to bring the commit in")
        app.send("open", "README.md")
        app.wait_until(lambda: "upstream line" in app.text(), 5.0, "the clean editor to reload the pulled file")


def _branch_label(app: q.App) -> str:
    return next((e.get("label", "") for e in app.elements("button") if e["name"] == "button:git/branch"), "")


def _palette_contains(app: q.App, label: str) -> bool:
    """Runs the palette row whose label starts with `label` (case-insensitive)."""
    app.key("ctrl+shift+p")
    step(app, "palette", 0.3)
    app.type(label)
    step(app, f"type {label}", 0.4)
    row = next((r for r in app.elements("overlay-row") if r.get("label", "").lower().startswith(label)), None)
    app.expect(row is not None, f"the palette lists {label!r} ({[r.get('label') for r in app.elements('overlay-row')][:5]})")
    if row is None:
        dismiss(app)
        return False
    app.click(*app.center(row))
    step(app, f"run {label}", 1.0)
    return True


def flow_compare_keys(app: q.App) -> None:
    """A diff by keyboard: Alt+] / Alt+[ step between the changes, the working side
    takes an edit that Ctrl+S writes, and Alt+O opens the working file beside the
    diff."""
    text = "".join(f"line {i}\n" for i in range(1, 61))
    write(app, "notes/diff.txt", text)
    git(app, "add", "notes/diff.txt")
    git(app, "commit", "-q", "-m", "qa: diff fixture")
    changed = text.replace("line 5\n", "line five\n").replace("line 40\n", "line forty\n")
    write(app, "notes/diff.txt", changed)
    app.key("ctrl+shift+g")
    step(app, "git view", 0.5)
    row = app.wait_for("row:git/diff.txt", 5.0)
    if row is None:
        return
    app.click(*app.center(row))
    app.wait_until(lambda: q.loaded_diff(app.active_tab()), 5.0, "the diff to open")
    step(app, "compare tab", 0.5)
    app.send("focus", "editor")
    def line() -> int:
        return app.cursors()[0][0] if app.cursors() else 0

    app.expect(line() == 5, f"the diff opens on its first change ({app.cursors()})")
    app.key("alt+bracketright")
    step(app, "alt+]", 0.3)
    app.expect(line() == 40, f"Alt+] steps to the next change ({app.cursors()})")
    app.key("alt+bracketleft")
    step(app, "alt+[", 0.3)
    app.expect(line() == 5, f"Alt+[ steps back to the first ({app.cursors()})")

    app.key("End")
    app.type(" edited")
    step(app, "type on the working side", 0.3)
    app.key("ctrl+s")
    app.wait_until(lambda: " edited\n" in read(app, "notes/diff.txt"), 3.0, "Ctrl+S to write the working side")
    app.key("alt+o")
    app.wait_until(lambda: (app.active_tab() or {}).get("kind") == "editor"
                   and (app.active_tab() or {}).get("title") == "diff.txt", 3.0, "Alt+O to open the working file")
    tabs_before = [t.get("kind") for g in app.editor_state().get("groups", []) for t in g.get("tabs", [])]
    app.expect("compare" in tabs_before, f"the compare tab stays open beside it ({tabs_before})")


# ---- terminal ----------------------------------------------------------------


def flow_terminal_clipboard(app: q.App) -> None:
    """Copy in the editor and paste into the shell with Ctrl+Shift+V; select the
    shell's output with the mouse and Ctrl+Shift+C it into an editor; the same
    through the terminal's context menu."""
    open_file(app, "notes/clip.txt", "echo qa-paste-$((50+5))\n")
    app.click_text(1, 1)
    app.key("End")
    app.key("shift+Home")
    app.key("ctrl+c")
    step(app, "copy the command")
    if not app.ui()["panel"]["visible"]:
        app.key("ctrl+grave")
        app.wait_until(lambda: app.ui()["panel"]["visible"], 5.0, "the terminal")
    app.send("focus", "panel")
    step(app, "focus the terminal", 0.3)

    def output() -> str:
        return app.query("terminal-output").get("text", "")

    app.type("clear\n")
    step(app, "clear", 0.4)
    app.key("ctrl+shift+v")
    app.key("Return")
    app.wait_until(lambda: "qa-paste-55" in output(), 5.0, "Ctrl+Shift+V to paste the command into the shell")

    surface = app.ui()["surfaces"]["bottomPanel"]
    if not surface:
        app.expect(False, "the bottom panel has a surface")
        return
    x, y, w, h = surface
    # Drag over the output row, located by its transcript row.
    lines = output().split("\n")
    row = next((i for i, line in enumerate(lines) if line.strip() == "qa-paste-55"), None)
    app.expect(row is not None, f"the output row is in the transcript ({lines[-6:]})")
    if row is None:
        return
    app.drag(*app.terminal_point(row, 0), *app.terminal_point(row, len("qa-paste-55")))
    step(app, "drag over the output", 0.3)
    app.key("ctrl+shift+c")
    step(app, "ctrl+shift+c", 0.2)
    app.key("ctrl+n")
    step(app, "untitled", 0.3)
    app.send("focus", "editor")
    app.key("ctrl+v")
    step(app, "paste", 0.3)
    # The shell's OUTPUT (55), not the command the clipboard held before.
    app.expect("qa-paste-55" in app.text(),
               f"the terminal selection pastes into the editor ({app.text()[:120]!r})")

    # The context menu's Paste does what Ctrl+Shift+V does.
    app.click_text(1, 1)
    app.key("ctrl+a")
    app.type("echo qa-menu-$((60+6))")
    app.key("ctrl+a")
    app.key("ctrl+c")
    step(app, "copy the second command")
    app.send("focus", "panel")
    app.click(x + w / 2, y + h / 2, button=3)
    step(app, "right-click the terminal", 0.3)
    paste = next((e for e in app.elements("menu-item") if e.get("label", "").startswith("Paste")), None)
    app.expect(paste is not None, f"the terminal's context menu offers Paste "
                                  f"({[e['name'] for e in app.elements('menu-item')]})")
    if paste:
        app.click(*app.center(paste))
        step(app, "Paste from the menu", 0.3)
        app.key("Return")
        app.wait_until(lambda: "qa-menu-66" in output(), 5.0, "the menu's Paste to reach the shell")
    dismiss(app)
    # Leave the untitled buffer clean so the run ends without a prompt.
    app.send("focus", "editor")
    app.key("ctrl+a")
    app.key("Delete")


# ---- file tree ---------------------------------------------------------------


def _tree_selected(app: q.App) -> list[str]:
    return [e["name"] for e in app.elements("row", prefix="row:tree/") if e.get("selected")]


def flow_tree_keys(app: q.App) -> None:
    """The explorer by keyboard: the tree follows the active editor, typing
    selects by name, F2 renames and Delete deletes (asking first), a folder made
    from the context menu, Collapse All."""
    write(app, "notes/alpha.txt", "a\n")
    write(app, "notes/beta.txt", "b\n")
    app.click_named("sidebar-view:tree")
    step(app, "tree view", 0.3)
    open_file(app, "notes/beta.txt")
    app.wait_until(lambda: _tree_selected(app) == ["row:tree/beta.txt"], 3.0,
                   "the tree to select the active editor's file")
    app.send("focus", "sidebar")
    step(app, "focus the tree", 0.2)
    app.type("al")
    step(app, "type al", 0.2)
    app.expect(_tree_selected(app) == ["row:tree/alpha.txt"],
               f"typing selects the entry whose name starts with it ({_tree_selected(app)})")

    app.key("F2")
    step(app, "F2", 0.3)
    prompt = app.ui().get("prompt") or {}
    app.expect(prompt.get("kind") == "input" and prompt.get("input") == "alpha.txt",
               f"F2 asks for alpha.txt's new name ({prompt})")
    if prompt.get("kind") == "input":
        app.key("ctrl+a")
        app.type("gamma.txt")
        app.key("Return")
        step(app, "rename to gamma.txt", 0.5)
        assert app.project is not None
        app.wait_until(lambda: (app.project / "notes" / "gamma.txt").exists()
                       and not (app.project / "notes" / "alpha.txt").exists(), 3.0, "the rename on disk")
        app.wait_until(lambda: "row:tree/gamma.txt" in tree_rows(app), 3.0, "the tree to show gamma.txt")

    app.send("focus", "sidebar")
    app.type("ga")
    step(app, "select gamma", 0.2)
    app.key("Delete")
    step(app, "Delete", 0.3)
    prompt = app.ui().get("prompt") or {}
    app.expect(prompt.get("kind") == "confirm", f"Delete asks first ({prompt})")
    confirm = next((e for e in app.elements("button", prefix="button:prompt/")
                    if e.get("label") == "Delete"), None)
    if confirm:
        app.click(*app.center(confirm))
        step(app, "confirm Delete", 0.5)
        assert app.project is not None
        app.wait_until(lambda: not (app.project / "notes" / "gamma.txt").exists(), 3.0, "the delete on disk")
        app.wait_until(lambda: "row:tree/gamma.txt" not in tree_rows(app), 3.0, "the tree to drop it")
    dismiss(app)

    notes = app.wait_for("row:tree/notes", 2.0)
    if notes:
        app.click(*app.center(notes), button=3)
        step(app, "right-click notes", 0.3)
        new_folder = next((e for e in app.elements("menu-item", prefix="menu-item:context/")
                           if e.get("label", "").startswith("New Folder")), None)
        app.expect(new_folder is not None, "a folder's context menu offers New Folder")
        if new_folder:
            app.click(*app.center(new_folder))
            step(app, "New Folder", 0.3)
            app.type("drafts")
            app.key("Return")
            step(app, "name drafts", 0.5)
            assert app.project is not None
            app.wait_until(lambda: (app.project / "notes" / "drafts").is_dir(), 3.0, "the folder on disk")
            app.wait_until(lambda: "row:tree/drafts" in tree_rows(app), 3.0, "the tree to show drafts")
        dismiss(app)
    collapse = app.wait_for("button:toolbar/tree-collapse-all", 2.0)
    app.expect(collapse is not None, "the tree header has Collapse All")
    if collapse:
        app.click(*app.center(collapse))
        step(app, "Collapse All", 0.3)
        app.expect("row:tree/beta.txt" not in tree_rows(app),
                   f"Collapse All folds every folder ({tree_rows(app)[:8]})")


# ---- notifications ---------------------------------------------------------------


def flow_notifications(app: q.App) -> None:
    """A message toasts and is named on screen; a click dismisses it; several
    stack newest first; the keyboard route (Focus Notifications) reaches them and
    Escape gives the editor back."""
    open_file(app, "notes/toast.txt", "plain\n")
    app.key("F8")  # no problems anywhere: a toast says so
    app.wait_until(lambda: any(e["name"].startswith("notification:") for e in app.elements("notification")),
                   3.0, "F8 with no problems to toast")
    toast = next(iter(app.elements("notification")), None)
    app.expect(toast is not None and "problem" in toast.get("label", "").lower(),
               f"the toast says there are no problems ({toast})")
    if toast:
        app.click(*app.center(toast))
        step(app, "click the toast", 0.3)
        app.expect(not app.elements("notification"), "a click dismisses the toast")
    app.key("F8")
    step(app, "F8 again", 0.2)
    app.key("ctrl+g")
    step(app, "ctrl+g", 0.2)
    app.type("x")
    app.key("Return")
    step(app, "go to line x", 0.3)
    toasts = app.elements("notification")
    app.expect(len(toasts) >= 1, f"the toasts stack ({[t.get('label') for t in toasts]})")
    dismiss(app)
    app.key("ctrl+shift+p")
    step(app, "palette", 0.3)
    app.type("focus notifications")
    step(app, "query", 0.3)
    palette_rows = app.elements("overlay-row")
    app.expect(bool(palette_rows), "the palette lists Focus Notifications")
    if palette_rows:
        app.key("Return")
        step(app, "Focus Notifications", 0.3)
        focused = [t for t in app.elements("notification") if t.get("active")]
        app.expect(len(focused) == 1, f"Focus Notifications puts the keyboard on a toast ({focused})")
        app.key("Delete")
        step(app, "Delete the focused toast", 0.3)
        app.key("Escape")
        step(app, "Escape the toasts", 0.3)
        app.expect(app.ui()["focus"] == "editor", f"Escape gives the editor the keyboard back ({app.ui()['focus']})")
    dismiss(app)


def flow_chrome_segments(app: q.App) -> None:
    """The chrome VS Code makes interactive (TD-2026-10-18-361): the status bar's
    LF/CRLF segment opens Change End of Line Sequence -- choosing CRLF is an edit
    (the file dirty, Ctrl+Z puts LF back clean, the disk untouched until saved,
    then written with CRLF); its Spaces/Tabs segment opens the indentation pick;
    a breadcrumb segment, and Ctrl+Shift+., browse the folder's entries, where a
    subfolder browses on and a file opens."""
    open_file(app, "chrome/deep/one.txt", "one\r\n\ttwo\r\n")
    write(app, "chrome/deep/two.txt", "2\n")

    def line_ending() -> str:
        return next((e for e in app.elements("status") if e["name"] == "status:line-ending"), {}).get("label", "")

    app.expect(line_ending() == "CRLF", f"a CRLF file shows its line ending ({line_ending()!r})")
    app.click_named("status:line-ending")
    app.wait_until(lambda: app.ui()["overlay"].get("title") == "Change End of Line Sequence", 3.0,
                   "the end-of-line pick")
    app.expect(app.ui()["overlay"].get("count") == 2, f"it offers LF and CRLF ({app.ui()['overlay']})")
    app.type("lf")
    app.key("Return")
    step(app, "choose LF", 0.3)
    app.expect(line_ending() == "" and (app.active_tab() or {}).get("dirty"),
               f"the file is LF, the default the bar does not repeat, and dirty ({line_ending()!r}, {app.active_tab()})")
    app.key("ctrl+z")
    step(app, "undo", 0.2)
    app.expect(not (app.active_tab() or {}).get("dirty") and line_ending() == "CRLF",
               "undoing it leaves the file clean and CRLF again")
    app.key("ctrl+y")
    app.key("ctrl+s")
    app.wait_until(lambda: b"\r\n" not in (app.project / "chrome/deep/one.txt").read_bytes(), 3.0,
                   "the save to write LF")
    app.expect((app.project / "chrome/deep/one.txt").read_bytes() == b"one\n\ttwo\n",
               "saved, the file is written with LF")

    app.click_named("status:indent")
    app.wait_until(lambda: app.ui()["overlay"].get("title") == "Indentation", 3.0, "the indentation pick")
    app.expect(app.ui()["overlay"].get("title") == "Indentation",
               "a tab-indented file's Tabs segment opens the indentation pick")
    app.key("Escape")

    app.send("focus", "editor")
    app.key("ctrl+shift+period")
    app.wait_until(lambda: app.ui()["overlay"].get("title") == "chrome/deep", 3.0, "the folder pick")
    rows = [r.get("label", "") for r in app.elements("overlay-row")]
    app.expect(any(r.startswith("two.txt") for r in rows), f"Ctrl+Shift+. lists the file's folder ({rows})")
    app.type("two")
    app.key("Return")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") == "two.txt", 3.0, "Enter to open two.txt")
    app.expect((app.active_tab() or {}).get("title") == "two.txt", "a file in the pick opens")
    band = app.ui()["surfaces"]["breadcrumb"]
    app.click(band[0] + 16, band[1] + band[3] / 2)  # the first segment, "chrome"
    app.wait_until(lambda: app.ui()["overlay"].get("title") == "chrome", 3.0, "the breadcrumb's folder pick")
    app.expect(app.ui()["overlay"].get("title") == "chrome",
               f"a click on a breadcrumb segment browses that folder ({app.ui()['overlay']})")
    app.type("deep")
    app.key("Return")
    app.wait_until(lambda: app.ui()["overlay"].get("title") == "chrome/deep", 3.0, "a subfolder to browse on")
    app.expect(app.ui()["overlay"].get("title") == "chrome/deep", "a subfolder in the pick browses into it")
    app.key("Escape")
    dismiss(app)


# ---- the Remote menu --------------------------------------------------------

REMOTE_MENU_ROWS = ("Open Folder on Host…", "Show Status", "Show Changed on Host", "File History…", "Show Conflicts",
                    "Show Host Server Log",
                    "Forward a Port…", "Stop Forwarding a Port…", "Reconnect", "Disconnect",
                    "Stop Host Server", "Remove Mirror…")


def flow_remote_menu(app: q.App) -> None:
    """remote-menu: the remote verbs in one top-level menu, prefix-free, with
    nothing connected -- Open Folder on Host… live, the rest dimmed but present;
    the keyboard walks only the live row and Enter runs it (the host prompt); File
    no longer carries the twin; the palette still finds the verbs by "remote".
    (The status segment's click needs a host: tools/qa/remote.py scenario M.)"""
    labels = [e["label"] for e in app.elements("menu")]
    if not app.expect("Remote" in labels, f"the bar shows a Remote menu ({labels})"):
        return
    app.expect(labels.index("Remote") == labels.index("Git") + 1 and labels[labels.index("Remote") + 1] == "Terminal",
               f"Remote sits between Git and Terminal ({labels})")
    app.click_named("menu:Remote")
    step(app, "open the Remote menu", 0.2)
    app.expect(app.ui()["menu"]["menu"] == "Remote", "the click opens the Remote menu")
    rows = app.elements("menu-item", prefix="menu-item:Remote/")
    app.expect(tuple(r["label"] for r in rows) == REMOTE_MENU_ROWS,
               f"the Remote menu lists the remote verbs in order ({[r['label'] for r in rows]})")
    for row in rows:
        live = row["label"] == "Open Folder on Host…"
        app.expect(row.get("enabled") is live,
                   f"{row['label']} is {'available' if live else 'dimmed'} with no host connected")
    app.expect(app.element("menu-item:Remote/Open Folder on Host…").get("active") is True,
               "the menu opens on its first live row")
    app.key("Down")
    step(app, "Down in the Remote menu")
    app.expect(app.element("menu-item:Remote/Open Folder on Host…").get("active") is True,
               "Down skips the dimmed rows (the only live row stays active)")
    app.key("Return")
    step(app, "run Open Folder on Host…", 0.25)
    ui = app.ui()
    app.expect(not ui["menu"]["open"] and ui.get("modal") == "prompt",
               f"Enter runs the row: the host prompt opens (menu open={ui['menu']['open']}, modal={ui.get('modal')})")
    dismiss(app)

    app.click_named("menu:File")
    step(app, "open File", 0.2)
    file_rows = [e["label"] for e in app.elements("menu-item", prefix="menu-item:File/")]
    app.expect(not any("Host" in label for label in file_rows), f"File has no Open Folder on Host twin ({file_rows})")
    dismiss(app)

    app.key("ctrl+shift+p")
    step(app, "command palette", 0.2)
    app.type("remote")
    step(app, "type remote", 0.25)
    found = [e["label"] for e in app.elements("overlay-row")]
    app.expect(any(label.startswith("Remote: Show Status") for label in found),
               f"the palette keeps the Remote: prefix and finds the verbs by it ({found[:6]})")
    dismiss(app)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "nav-history": flow_nav_history,
    "chrome-segments": flow_chrome_segments,
    "caret-motion": flow_caret_motion,
    "indentation": flow_indentation,
    "find-options": flow_find_options,
    "git-discard": flow_git_discard,
    "git-discard-all": flow_git_discard_all,
    "git-commit-body": flow_git_commit_body,
    "terminal-clipboard": flow_terminal_clipboard,
    "notifications": flow_notifications,
    "tree-keys": flow_tree_keys,
    "quick-open": flow_quick_open,
    "undo-semantics": flow_undo_semantics,
    "mouse-and-wrap": flow_mouse_and_wrap,
    "search-options": flow_search_options,
    "groups-keyboard": flow_groups_keyboard,
    "settings-keyboard": flow_settings_keyboard,
    "completion-keys": flow_completion_keys,
    "debug-keys": flow_debug_keys,
    "terminal-keys": flow_terminal_keys,
    "recents-and-autosave": flow_recents_and_autosave,
    "plugins-ui": flow_plugins_ui,
    "git-remote": flow_git_remote,
    "compare-keys": flow_compare_keys,
    "remote-menu": flow_remote_menu,
}

PLUGINS: dict[str, tuple[str, ...]] = {
    "completion-keys": ("cpp-lsp",),
    "debug-keys": ("gdb-dap", "qa-launch"),
    "plugins-ui": ("presentation-demo", "eol-annotations", "surface-preview", "todo-highlight"),
}
