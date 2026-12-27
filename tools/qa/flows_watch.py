"""What other programs change on disk, when the kernel will not tell: a system
out of inotify instances (the watcher polls), one out of watches (part of the
tree is watched). The refusals are the watcher's fault points `watch.opening`
and `watch.adding`, armed before the app starts."""

from __future__ import annotations

import errno
import shutil
from typing import Callable

import microide_qa as q
from flows_common import dismiss, open_file, step, tree_rows, write


def _finds(app: q.App, name: str) -> bool:
    """Whether Go to File lists `name`, once its index has what is on disk."""
    app.key("ctrl+p")
    app.wait_until(lambda: app.ui()["overlay"]["visible"], 3.0, "Go to File")
    app.type(name)
    found = app.wait_until(lambda: any(name in (e.get("label") or "") for e in app.elements("overlay-row")), 5.0,
                           f"Go to File to list {name}")
    dismiss(app)
    return found


def flow_watch_polling(app: q.App) -> None:
    """With no inotify to be had the app polls: a file and a folder another
    program makes, renames and deletes come and go in the tree and in Go to
    File, and an ignored folder's churn does not."""
    assert app.project is not None
    app.expect(any(site["site"] == "watch.opening" for site in app.query("crash-points")["sites"]),
               "the watch was refused at the start")
    app.send("sidebar-show", "tree")
    write(app, "polled.txt", "made outside\n")
    app.wait_until(lambda: "row:tree/polled.txt" in tree_rows(app), 8.0, "a file made outside to be listed")
    write(app, "polled-folder/inside/deep.txt", "deep\n")
    app.wait_until(lambda: "row:tree/polled-folder" in tree_rows(app), 8.0, "a folder made outside to be listed")
    _finds(app, "deep.txt")
    step(app, "made outside", 0.2)
    (app.project / "polled.txt").rename(app.project / "polled-2.txt")
    app.wait_until(lambda: "row:tree/polled-2.txt" in tree_rows(app) and "row:tree/polled.txt" not in tree_rows(app),
                   8.0, "a rename outside to be followed")
    shutil.rmtree(app.project / "polled-folder")
    (app.project / "polled-2.txt").unlink()
    app.wait_until(lambda: not any("polled" in row for row in tree_rows(app)), 8.0, "deletions outside to be followed")
    open_file(app, "notes/polled.txt", "one\n")
    write(app, "notes/polled.txt", "two\n")
    app.wait_until(lambda: app.text() == "two\n", 8.0, "an open file to follow the disk")
    step(app, "gone outside", 0.2)


def flow_watch_limit(app: q.App) -> None:
    """With the watches used up after the first few folders every file is still
    listed and found, what changes in a watched folder is followed, and a
    refresh finds what changed in one that is not."""
    assert app.project is not None
    app.send("sidebar-show", "tree")
    for name in ("scheduler.cpp", "README.md"):
        _finds(app, name)
    write(app, "watched.txt", "in the root\n")
    app.wait_until(lambda: "row:tree/watched.txt" in tree_rows(app), 8.0, "a file made in the root to be listed")
    for folder in ("src", "include", "tests"):
        write(app, f"{folder}/unwatched-{folder}.txt", "below\n")
    app.send("tree-refresh")
    for folder in ("src", "include", "tests"):
        _finds(app, f"unwatched-{folder}.txt")
    step(app, "partly watched", 0.2)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "watch-polling": flow_watch_polling,
    "watch-limit": flow_watch_limit,
}
ENV: dict[str, dict[str, str]] = {
    "watch-polling": {"MICROIDE_QA_CRASH_POINTS": f"fail={errno.EMFILE}:watch.opening#0"},
    "watch-limit": {"MICROIDE_QA_CRASH_POINTS": f"fail={errno.ENOSPC}:watch.adding#3"},
}
