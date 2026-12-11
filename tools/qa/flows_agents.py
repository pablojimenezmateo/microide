"""The Agents roster: programs in terminals report their state with OSC 7501 and
the sidebar's live dock lists them across every project tab, the ones that need
the user first; a click brings the project and its terminal forward."""

from __future__ import annotations

from typing import Callable

import microide_qa as q
from flows_common import active_root, step, terminal_tabs


def _report(app: q.App, payload: str) -> None:
    app.type(f"printf '\\033]7501;{payload}\\007'\n")


def _agents(app: q.App) -> list[dict]:
    return app.query("ui").get("agents", [])


def _states(app: q.App) -> list[tuple[str, str, bool]]:
    return [(r["id"], r["state"], r["needsYou"]) for pane in _agents(app) for r in pane["records"]]


def _holds(app: q.App) -> None:
    held = app.query("invariants")
    app.expect(held.get("ok") is True, f"the workspace's rules hold ({held.get('violations')})")


def flow_agents_view(app: q.App) -> None:
    """A blocked agent in one project is listed, needing the user, from another
    project's expanded dock; malformed and over-long reports change nothing; a
    child record nests under it and a clear drops it; a click on the row brings
    the first project and its terminal forward; a finished record shown with the
    window focused is seen and stops needing the user; the next prompt (OSC 133
    A) drops the transient records and keeps the result; the shell's exit drops
    what is left of the transient ones."""
    assert app.project is not None
    home = str(app.project)
    app.send("term")
    app.send("focus", "panel")
    app.wait_until(lambda: bool(terminal_tabs(app)), 5.0, "a terminal")

    _report(app, "state=blocked:kind=question:app=qa-agent:msg=V2hpY2ggYnJhbmNoPw")
    app.wait_until(lambda: _states(app) == [("", "blocked", True)], 5.0, "the blocked report")
    for bad in ("state=sleeping:app=qa-agent", "state=done:id=a//b", "state=done:msg=A",
                "state=done:app=" + "x" * 40, "state=done:id=" + "/".join(["s"] * 9)):
        _report(app, bad)
    _report(app, "state=working:id=" + "w" * 40)
    step(app, "malformed reports", 0.6)
    app.expect(_states(app) == [("", "blocked", True)], f"malformed reports change nothing ({_states(app)})")

    _report(app, "state=working:id=sub:title=U3RlcA")
    app.wait_until(lambda: len(_states(app)) == 2, 5.0, "the child record")
    _report(app, "state=clear:id=sub")
    app.wait_until(lambda: len(_states(app)) == 1, 5.0, "the child's clear")

    other = app.work / "agents-other"
    other.mkdir(exist_ok=True)
    (other / "a.txt").write_text("a\n")
    app.send("project-open", str(other))
    app.wait_until(lambda: active_root(app) == str(other), 8.0, "the second project in front")
    app.send("sidebar-show", "agents")
    app.wait_until(lambda: any(e["name"] == "row:dock/qa-agent" for e in app.elements("row")), 5.0,
                   "the other project's agent listed in this project's dock")
    agent = _agents(app)
    app.expect(len(agent) == 1 and agent[0]["project"] != next(
        (i for i, p in enumerate(app.query("projects")) if p.get("active")), None) and not agent[0]["remote"],
        f"the row is the first project's local agent ({agent})")
    _holds(app)

    app.click_named("row:dock/qa-agent")
    app.wait_until(lambda: active_root(app) == home, 5.0, "the agent's project forward")
    app.wait_until(lambda: any(e["name"] == "button:dock/line" and e.get("active") for e in app.elements("button")),
                   5.0, "the expanded dock follows")
    app.expect(_states(app) == [("", "blocked", True)], f"a blocked agent still needs the user ({_states(app)})")

    app.send("focus", "panel")
    _report(app, "state=done:id=job:app=qa-job")
    app.wait_until(lambda: ("job", "done", False) in _states(app), 5.0,
                   "a result shown with the window focused is seen")
    app.type("printf '\\033]133;A\\007'\n")
    app.wait_until(lambda: _states(app) == [("job", "done", False)], 5.0,
                   "the prompt drops the transient records and keeps the result")
    _report(app, "state=working:id=left")
    app.wait_until(lambda: len(_states(app)) == 2, 5.0, "a working record before the exit")
    app.type("exit\n")
    app.wait_until(lambda: all(state != "working" for _, state, _ in _states(app)), 8.0,
                   "the shell's exit drops the transient records")
    _holds(app)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "agents-view": flow_agents_view,
}
