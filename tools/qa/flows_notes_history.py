"""What follows a note through time: a reminder that repeats, and the versions
of a note that were kept before it was changed.

The reminders' clock is moved (`note-clock`), never waited for."""

from __future__ import annotations

import time
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import messages, step
from flows_notes import (_active_note, _expect_disk, _folder, _menu, _name_in_prompt, _new_note, _notes_root,
                         _prompt_open, _reminder_toasts, _row, _show_place)


def _reminders(app: q.App) -> dict[str, dict]:
    return {row["note"]: row for row in app.query("note-clock")["reminders"]}


def _due(app: q.App, note: str) -> time.struct_time | None:
    row = _reminders(app).get(note)
    return time.localtime(row["due"]) if row is not None and row["due"] else None


def flow_notes_reminder_repeats(app: q.App) -> None:
    """A reminder's times as a person writes them: a weekday one, one on named
    days, one on a date; what cannot be read, does not exist or has passed is
    refused with why and leaves the reminder as it was. It follows its note
    through a rename, a move and a folder's rename, rings when its time comes
    and is due again on its next day, goes with a deleted note and comes back
    with Undo."""
    _show_place(app)
    note = _new_note(app, "standup")
    if note is None:
        return
    app.type("daily standup\n")
    if not _expect_disk(app, note, "daily standup\n", "a pause writes the note", timeout=8.0):
        return

    for when, days, hour, minute in (("every weekday at 7:15", range(5), 7, 15), ("every mon wed 18:40", (0, 2), 18, 40),
                                     ("friday 8:30", (4,), 8, 30), ("daily", range(7), 9, 0)):
        app.send("notes-remind", when)
        due = _due(app, "standup.md")
        app.expect(due is not None and due.tm_wday in days and (due.tm_hour, due.tm_min) == (hour, minute),
                   f"`{when}` is due at {hour}:{minute:02} on a day it names", f"{due}")
    kept = _reminders(app)
    for when, why in (("2031-02-30", "does not exist"), ("2001-01-01", "already passed"), ("25:61", "does not exist"),
                      ("soon", "Can't read that time"), ("every", "Can't read that time"),
                      ("every day at 9 at 10", "Can't read that time"), ("today friday", "Can't read that time")):
        reply = app.send("notes-remind", when)
        app.expect(not reply.get("ok") and why in reply.get("error", ""), f"`{when}` is refused and says why", f"{reply}")
    app.expect(_reminders(app) == kept, "a refused time leaves the reminder as it was", f"{kept} {_reminders(app)}")
    step(app, "times read and refused", 0.2)

    app.send("notes-rename")
    if not _prompt_open(app):
        return
    app.key("ctrl+a")
    _name_in_prompt(app, "morning")
    app.wait_until(lambda: "morning.md" in _reminders(app), 5.0, "the reminder to follow the rename")
    app.expect(_reminders(app) == {"morning.md": {**kept["standup.md"], "note": "morning.md"}},
               "a renamed note keeps its reminder", f"{_reminders(app)}")
    _folder(app, "Team").mkdir()
    app.send("notes-move", "Team", str(_folder(app) / "morning.md"))
    app.wait_until(lambda: "Team/morning.md" in _reminders(app), 5.0, "the reminder to follow the move")
    app.send("sidebar-show", "notes")
    app.wait_until(lambda: _row(app, "Team") is not None, 5.0, "Team's row")
    if not _menu(app, "Team", "Rename…") or not _prompt_open(app):
        return
    app.key("ctrl+a")
    _name_in_prompt(app, "Crew")
    app.wait_until(lambda: set(_reminders(app)) == {"Crew/morning.md"}, 5.0, "the reminder to follow its folder")
    step(app, "the reminder follows its note", 0.2)

    before = app.query("note-clock")
    first = before["reminders"][0]["due"]
    app.query("note-clock", {"advance": first - before["now"]})
    app.wait_until(lambda: bool(_reminder_toasts(app, "morning")), 5.0, "the reminder to ring")
    app.wait_until(lambda: _reminders(app)["Crew/morning.md"]["due"] > first, 5.0, "the next time to be set")
    again = _due(app, "Crew/morning.md")
    app.expect(again is not None and (again.tm_hour, again.tm_min) == (9, 0)
               and again.tm_yday != time.localtime(first).tm_yday, "it is due again on the next day at its time", f"{again}")
    app.expect(_reminders(app)["Crew/morning.md"]["unseen"] is True, "and is unseen until it is opened")
    app.click_named("button:notification/Open Note")
    app.wait_until(lambda: not _reminders(app)["Crew/morning.md"]["unseen"], 5.0, "Open Note to acknowledge it")
    app.expect(_active_note(app, "morning"), "Open Note shows the note")
    step(app, "it rang", 0.2)

    held = _reminders(app)
    app.send("notes-delete")
    crew = _folder(app, "Crew") / "morning.md"
    app.wait_until(lambda: not crew.exists() and not _reminders(app), 5.0, "the note and its reminder to go")
    if not app.wait_for("button:notification/Undo", 5.0):
        return
    app.click_named("button:notification/Undo")
    app.wait_until(crew.exists, 5.0, "Undo to put the note back")
    app.wait_until(lambda: _reminders(app) == held, 5.0, f"and its reminder with it ({_reminders(app)})")
    _expect_disk(app, crew, "daily standup\n", "the note is back as it was")
    app.send("open", str(crew))
    app.wait_until(lambda: _active_note(app, "morning"), 5.0, "the note to open")
    app.send("notes-remind-clear")
    app.wait_until(lambda: not _reminders(app), 5.0, "Remove Note Reminder to remove it")
    step(app, "delete, undo, remove", 0.2)


def _versions(app: q.App, note: str) -> list[Path]:
    return sorted((_notes_root(app) / ".sync" / "history" / note).glob("*.md"))


def flow_notes_history(app: q.App) -> None:
    """Note History: the text a save replaced is kept, listed by its time, and
    opens beside the note's text now. Restore as a Copy writes it beside the
    note; Replace With This Version puts it in the note and keeps what it
    replaced, so the list is longer by that; a note never changed has none, and
    says so."""
    assert app.project is not None
    root = _notes_root(app)
    root.mkdir(parents=True, exist_ok=True)
    note = root / "recipe.md"
    note.write_text("two eggs\n")
    _show_place(app)
    app.send("open", str(note))
    if not app.wait_until(lambda: _active_note(app, "recipe"), 5.0, "the note to open"):
        return
    app.send("notes-history")
    app.wait_until(lambda: any("No earlier version of recipe" in m for m in messages(app)), 5.0,
                   "a note never changed to say it has no version")
    app.send("focus", "editor")
    app.key("ctrl+End")
    app.type("three spoons of flour\n")
    if not _expect_disk(app, note, "two eggs\nthree spoons of flour\n", "a pause writes the note", timeout=8.0):
        return

    app.send("notes-history")
    app.wait_until(lambda: len(app.elements("overlay-row")) == 1, 5.0, "the one kept version to be listed")
    step(app, "the versions", 0.2)
    app.key("Return")
    if not app.wait_until(lambda: (app.active_tab() or {}).get("kind") == "compare", 5.0, "the version beside the note"):
        return
    step(app, "a version open", 0.3)
    app.send("notes-history-restore")
    copy = root / "recipe (restored).md"
    app.wait_until(copy.is_file, 5.0, "Restore as a Copy to write one")
    _expect_disk(app, copy, "two eggs\n", "the copy holds the version's text")
    _expect_disk(app, note, "two eggs\nthree spoons of flour\n", "and the note is as it was")
    step(app, "restored as a copy", 0.2)

    version = _versions(app, "recipe.md")[0]
    app.send("notes-history-restore", str(version))
    second = root / "recipe (restored 2).md"
    app.wait_until(second.is_file, 5.0, "a second copy to take the next name")
    app.send("notes-history-replace", str(version))
    _expect_disk(app, note, "two eggs\n", "Replace With This Version puts it in the note")
    app.expect([v.read_text() for v in _versions(app, "recipe.md")] == ["two eggs\n", "two eggs\nthree spoons of flour\n"],
               "and the text it replaced is a version now", f"{_versions(app, 'recipe.md')}")
    app.send("open", str(note))
    app.wait_until(lambda: _active_note(app, "recipe") and app.text() == "two eggs\n", 5.0,
                   "the note's tab to show the version")
    version.unlink()
    app.send("notes-history-replace", str(version))
    app.wait_until(lambda: any("Cannot read that version" in m for m in messages(app)), 5.0,
                   "a version that is gone to be refused")
    _expect_disk(app, note, "two eggs\n", "and the note is left alone")
    step(app, "replaced by a version", 0.2)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "notes-reminder-repeats": flow_notes_reminder_repeats,
    "notes-history": flow_notes_history,
}
