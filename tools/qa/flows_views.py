"""The Problems and Tests sidebar views, driven as a person drives them.

`lsp-diagnostics` checks only that the Problems view lists a row (and needs
clangd); nothing opened the Tests view at all. The coverage build of the suite
ran none of the selection, open or run paths behind either view (TD-2026-10-18-364).
The qa-api plugin publishes the problems, so this runs without a language server.
"""

from __future__ import annotations

from typing import Callable

import microide_qa as q
from flows_common import active_title, open_file, step


def _rows(app: q.App, view: str) -> list[dict]:
    return [e for e in app.elements("row") if e["name"].startswith(f"row:{view}/")]


def _selected(app: q.App, view: str) -> str:
    row = next((e for e in _rows(app, view) if e.get("selected")), None)
    return row["name"].split("/", 1)[1] if row else ""


def _line(app: q.App) -> int:
    return app.cursors()[0][0] if app.cursors() else 0


def _problem_count(app: q.App) -> str:
    return app.element("status:problems").get("label", "") if any(
        e["name"] == "status:problems" for e in app.elements("status")) else ""


def flow_problems_tests_views(app: q.App) -> None:
    """Problems: three problems in two files list in the view, each file's row above
    its own, worst first; Down/Up move the
    selection, Enter opens the selected one at its line, a click opens another
    (in the other file), and clearing them empties the view and the status bar.
    Tests: discovery lists the active file's test, Enter opens it at its line, `r`
    runs it and the row shows it passed."""
    open_file(app, "other.qaapi", "other one\nother two\n")
    open_file(app, "notes.qaapi", "line one\nline two\nline three\nline four\n")
    reply = app.send("qa.api.problems")
    app.expect(bool(reply.get("ok")), f"the plugin publishes its problems ({reply})")
    app.wait_until(lambda: _problem_count(app) not in ("", "0"), 5.0, "the status bar to count the problems")
    app.key("ctrl+shift+m")
    step(app, "ctrl+shift+m", 0.4)
    app.expect(app.ui()["sidebar"]["view"] == "problems", f"Ctrl+Shift+M shows the Problems view ({app.ui()['sidebar']})")
    app.wait_until(lambda: len(_rows(app, "problems")) == 5, 5.0, "the three problems to list under their two files")
    rows = _rows(app, "problems")
    names = [r["name"] for r in rows]
    app.expect(names == ["row:problems/notes.qaapi", "row:problems/qa error on two", "row:problems/qa warning on three",
                         "row:problems/other.qaapi", "row:problems/qa info in other"],
               f"each file heads its problems, worst first ({names})")
    labels = [r.get("label", "") for r in rows]
    app.expect(labels[:2] == ["notes.qaapi  2", "qa error on two  2:1"] if len(labels) >= 2 else False,
               f"a file row counts its problems and a problem row gives its line:col ({labels})")
    if len(rows) != 5:
        return
    rows = rows[1:]

    # By keyboard: the first row is selected, Down moves, Up moves back.
    app.click(*app.center(rows[0]))
    step(app, "click the first problem", 0.3)
    first = _selected(app, "problems")
    app.send("focus", "sidebar")
    app.key("Down")
    step(app, "Down", 0.2)
    second = _selected(app, "problems")
    app.expect(second and second != first, f"Down moves the selection ({first!r} -> {second!r})")
    app.key("Up")
    step(app, "Up", 0.2)
    app.expect(_selected(app, "problems") == first, f"Up moves it back ({_selected(app, 'problems')!r})")

    # Enter opens the selected problem where it is.
    for target, title, line in (("qa warning on three", "notes.qaapi", 3), ("qa info in other", "other.qaapi", 1)):
        row = next((r for r in _rows(app, "problems") if r["name"] == f"row:problems/{target}"), None)
        if not app.expect(row is not None, f"the {target!r} row is listed"):
            continue
        app.click(*app.center(row))
        step(app, f"select {target}", 0.2)
        app.send("focus", "sidebar")
        app.key("Return")
        app.wait_until(lambda: active_title(app) == title, 3.0, f"Enter to open {title}")
        step(app, f"open {target}", 0.3)
        app.expect(active_title(app) == title and _line(app) == line,
                   f"Enter opens {target!r} at {title}:{line} ({active_title(app)}, {app.cursors()})")
        app.expect(app.ui().get("focus") == "editor", f"and the editor takes the keyboard ({app.ui().get('focus')})")

    reply = app.send("qa.api.problems.clear")
    app.wait_until(lambda: not _rows(app, "problems"), 5.0, "the cleared problems to leave the view")
    step(app, "problems cleared", 0.3)
    app.expect(not _rows(app, "problems"), f"clearing them empties the view ({[r['name'] for r in _rows(app, 'problems')]})")
    app.expect(_problem_count(app) in ("", "0"), f"and the status bar's count ({_problem_count(app)!r})")

    # Tests: discover in the active file, open, run.
    open_file(app, "notes.qaapi")
    reply = app.send("tests-discover")
    app.expect(bool(reply.get("ok")), f"tests-discover runs ({reply})")
    app.send("sidebar-show", "tests")
    app.wait_until(lambda: bool(_rows(app, "tests")), 5.0, "the discovered test to list")
    step(app, "the Tests view", 0.3)
    rows = _rows(app, "tests")
    if not app.expect(rows and rows[0]["name"] == "row:tests/QA case", f"the Tests view lists QA case ({[r['name'] for r in rows]})"):
        return
    app.click_text(4, 1)
    app.click(*app.center(rows[0]))
    step(app, "select QA case", 0.2)
    app.send("focus", "sidebar")
    app.key("Return")
    app.wait_until(lambda: app.ui().get("focus") == "editor", 3.0, "Enter to open the test")
    step(app, "open QA case", 0.3)
    app.expect(active_title(app) == "notes.qaapi" and _line(app) == 1,
               f"Enter opens the test at its line ({active_title(app)}, {app.cursors()})")
    app.click(*app.center(_rows(app, "tests")[0]))
    app.send("focus", "sidebar")
    app.key("r")
    app.wait_until(lambda: "passed" in (_rows(app, "tests") or [{}])[0].get("label", ""), 5.0, "the run to report")
    step(app, "run QA case", 0.3)
    label = (_rows(app, "tests") or [{}])[0].get("label", "")
    app.expect("passed" in label, f"r runs the selected test and its row shows it passed ({label!r})")


def _close_all_tabs(app: q.App) -> None:
    for _ in range(12):
        if not app.elements("tab"):
            return
        app.key("ctrl+w")
        step(app, "ctrl+w", 0.15)


def _welcome_links(app: q.App) -> dict[str, dict]:
    return {e["name"].split("/", 1)[1]: e for e in app.elements("link", "link:welcome/")}


def flow_welcome(app: q.App) -> None:
    """Welcome: with every tab closed the page names the folder, then its path
    (and branch), lists START links each with its key chord, and shows RECENT
    only once a file was opened; a link runs its action and a recent row opens
    its file."""
    _close_all_tabs(app)
    app.wait_until(lambda: bool(app.ui().get("welcome")), 3.0, "the welcome page to show")
    welcome = app.ui().get("welcome") or {}
    app.expect(bool(welcome.get("title")) and bool(welcome.get("detail")),
               f"the page names the folder and its path ({welcome})")
    links = _welcome_links(app)
    starts = ["New Text File", "Open File…", "Find in Project…", "Command Palette…"]
    app.expect(all(name in links for name in starts), f"START lists its links ({sorted(links)})")
    app.expect(all(links[name].get("label") for name in starts if name in links),
               f"each START link shows its chord ({[(n, links[n].get('label')) for n in starts if n in links]})")
    app.expect(bool(welcome.get("recent")) == any(name not in starts for name in links),
               f"RECENT shows exactly when there are recent files ({welcome}, {sorted(links)})")

    app.click(*app.center(links["Find in Project…"]))
    step(app, "click Find in Project…", 0.3)
    app.expect(app.ui()["sidebar"]["view"] == "search", f"the link opens Search ({app.ui()['sidebar']})")

    open_file(app, "welcome-recent.txt", "recent\n")
    _close_all_tabs(app)
    app.wait_until(lambda: "welcome-recent.txt" in _welcome_links(app), 3.0, "the closed file to be recent")
    links = _welcome_links(app)
    app.expect((app.ui().get("welcome") or {}).get("recent") is True and "welcome-recent.txt" in links,
               f"RECENT lists the file just closed ({sorted(links)})")
    if "welcome-recent.txt" in links:
        app.click(*app.center(links["welcome-recent.txt"]))
        app.wait_until(lambda: active_title(app) == "welcome-recent.txt", 3.0, "the recent file to open")
        app.expect(active_title(app) == "welcome-recent.txt", f"a recent row opens its file ({active_title(app)})")


FLOWS: dict[str, Callable[[q.App], None]] = {"problems-tests-views": flow_problems_tests_views, "welcome": flow_welcome}
PLUGINS: dict[str, tuple[str, ...]] = {"problems-tests-views": ("qa-api",)}
