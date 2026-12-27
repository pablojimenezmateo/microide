"""Notes kept on a hub, over a stand-in for ssh (`stand_in_host`): what the user is told
when a side cannot do what the other did, and that no text is lost while they decide."""

from __future__ import annotations

import fcntl
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import step
from stand_in_host import StandInHost


class Hub:
    """The app's notes and those of a stand-in host, linked."""

    def __init__(self, app: q.App, name: str = "hub"):
        self.app = app
        self.host = StandInHost(app, name)
        self.there = self.host.folder(".local/share/microide/notes")
        self.here = app.work / "data/microide/notes"
        self.here.mkdir(parents=True, exist_ok=True)

    def link(self) -> None:
        self.host.set("notes.sync_host", self.host.name)

    def unlink(self) -> None:
        self.host.set("notes.sync_host", "")

    def line(self) -> dict:
        return self.app.query("ui").get("notesSync") or {}

    def until(self, condition: Callable[[], bool], what: str) -> None:
        if not self.app.wait_until(condition, 30.0, what):
            raise q.QaFailure(f"{what} did not happen: {self.line()}")

    def synced(self) -> None:
        self.until(lambda: self.line().get("state") == "synced" and self.line().get("waiting") == 0, "the sync to finish")

    def problem(self, text: str) -> str:
        """The problem that says `text`, once the user is shown it, in its words."""
        found: list[str] = []

        def there() -> bool:
            found[:] = [row["text"] for row in self.line().get("problems", []) if text in row["text"]]
            return bool(found)

        self.until(there, f"the user to be told {text!r}")
        return found[0]

    def solved(self, text: str) -> None:
        self.until(lambda: not any(text in row["text"] for row in self.line().get("problems", [])),
                   f"{text!r} to be said no more")

    def arrives(self, path: Path, text: str) -> None:
        self.until(lambda: path.is_file() and path.read_text() == text, f"{path} to read {text!r}")

    def choose(self, problem: str, item: str) -> None:
        """`item` of the menu of the problem's row in the Notes place."""
        self.app.send("notes-sync-problems")
        row = f"row:notes/{problem}"
        self.until(lambda: self.app.element(row) is not None, f"{row} in the Notes place")
        self.app.click(*self.app.center(self.app.element(row)), button=3)
        self.app.wait_for(f"menu-item:context/{item}", 5.0)
        self.app.click_named(f"menu-item:context/{item}")


def flow_notes_hub_deletes(app: q.App) -> None:
    """Most of the notes removed on the hub at once: they stay here until the user
    says, kept notes go back to the hub, and removed ones go to the trash."""
    hub = Hub(app)
    with hub.host:
        for n in range(130):
            (hub.there / f"n{n:03}.md").write_text(f"note {n}\n")
        hub.link()
        hub.arrives(hub.here / "n129.md", "note 129\n")
        hub.synced()

        def remove() -> str:
            for n in range(120):
                (hub.there / f"n{n:03}.md").unlink()
            return hub.problem("The hub removed 120 notes at once")

        row = remove()
        app.expect(len(list(hub.here.glob("n*.md"))) == 130, "nothing is removed here before the user says")
        hub.choose(row, "Keep Them")
        hub.arrives(hub.there / "n000.md", "note 0\n")
        hub.synced()
        app.expect(len(list(hub.there.glob("n*.md"))) == 130, "the kept notes are on the hub again")
        hub.choose(remove(), "Delete Them")
        hub.until(lambda: len(list(hub.here.glob("n*.md"))) == 10, "the notes to be removed here")
        hub.synced()
        app.expect(len(list((app.work / "data/Trash/files").glob("n*.md"))) == 120, "they are in the trash")
    step(app, "many notes removed on the hub")


def flow_notes_hub_problems(app: q.App) -> None:
    """What sync cannot do is said and stays said: a note the hub cannot read, a trash
    that takes nothing, a history that cannot be written, and the notes catch up once
    each is put right."""
    hub = Hub(app)
    with hub.host:
        (hub.there / "plan.md").write_text("plan\n")
        (hub.there / "gone.md").write_text("gone\n")
        (hub.there / "secret.md").write_text("secret\n")
        (hub.there / "secret.md").chmod(0)
        hub.link()
        hub.arrives(hub.here / "plan.md", "plan\n")
        hub.problem("1 file")
        (hub.there / "secret.md").chmod(0o600)
        hub.arrives(hub.here / "secret.md", "secret\n")
        hub.solved("could not be read")

        trash = app.work / "data/Trash"
        trash.mkdir(exist_ok=True)
        trash.chmod(0o500)
        (hub.there / "gone.md").unlink()
        hub.problem("removed on the hub could not be moved to the trash here")
        app.expect((hub.here / "gone.md").read_text() == "gone\n", "the note is not deleted instead")
        trash.chmod(0o700)
        hub.choose(hub.problem("could not be moved to the trash here"), "Dismiss")
        hub.solved("could not be moved to the trash here")

        versions = hub.here / ".sync" / "replaced-versions"
        versions.mkdir(exist_ok=True)
        versions.chmod(0o500)
        (hub.there / "plan.md").write_text("plan, changed there\n")
        hub.problem("was not updated from the hub, because Note History could not keep the text here")
        app.expect((hub.here / "plan.md").read_text() == "plan\n", "the text here is not replaced without a copy")
        versions.chmod(0o700)
        app.send("notes-sync")
        hub.arrives(hub.here / "plan.md", "plan, changed there\n")
        hub.solved("could not keep the text here")
    step(app, "what sync cannot do")


def flow_notes_hub_changes(app: q.App) -> None:
    """The notes linked with another hub, with a sync state that is damaged, and while
    another window syncs them: nothing is lost and the user is told."""
    first = Hub(app)
    with first.host:
        (first.there / "plan.md").write_text("plan\n")
        first.link()
        first.arrives(first.here / "plan.md", "plan\n")
        first.synced()
        first.unlink()
        second = Hub(app, "other")
        with second.host:
            (second.there / "theirs.md").write_text("theirs\n")
            second.link()
            second.arrives(second.here / "theirs.md", "theirs\n")
            row = second.problem("These notes were last synced with another hub")
            second.arrives(second.there / "plan.md", "plan\n")
            second.synced()
            second.choose(row, "Dismiss")
            second.solved("last synced with another hub")

            second.unlink()
            (second.here / ".sync/state").write_bytes(b"not a table")
            (second.here / ".sync/state.log").write_bytes(b"nor a log")
            for backup in (second.here / ".sync").glob("state*.bak"):
                backup.unlink()
            second.link()
            second.problem("The notes sync state could not be read. It was set aside in ")
            second.synced()
            app.expect((second.here / "plan.md").read_text() == "plan\n" and (second.here / "theirs.md").is_file(),
                       "the notes are all there after the state was made anew")

            second.unlink()
            with (second.here / ".sync/lock").open("r+") as lock:
                fcntl.flock(lock, fcntl.LOCK_EX)
                second.link()
                second.until(lambda: "Another microide window" in second.line().get("reason", ""), "the user to be told another window syncs")
                (second.there / "later.md").write_text("later\n")
            second.arrives(second.here / "later.md", "later\n")
            second.synced()

            second.unlink()
            second.there.rename(second.there.with_name("notes-away"))
            second.there.symlink_to(second.here)
            second.link()
            second.until(lambda: "This machine is the hub" in second.line().get("reason", ""), "to be told it is its own hub")
            second.unlink()
    step(app, "another hub")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "notes-hub-deletes": flow_notes_hub_deletes,
    "notes-hub-problems": flow_notes_hub_problems,
    "notes-hub-changes": flow_notes_hub_changes,
}
