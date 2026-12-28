"""Notes: Markdown files the app keeps for the user outside every project, under
XDG_DATA_HOME/microide/notes, in one tree of folders the user owns.

A note saves itself: closing its tab or pausing in it writes the file, without
a prompt. So every step here is checked against the bytes on disk -- after a
close, after a reopen, after an image dropped on it, after a delete into the
desktop trash -- not only against the buffer.
"""

from __future__ import annotations

import re
import struct
import time
import zlib
from pathlib import Path
from typing import Callable
from urllib.parse import unquote

import microide_qa as q
from flows_common import messages, step, titles


def _notes_root(app: q.App) -> Path:
    return app.work / "data" / "microide" / "notes"


def _folder(app: q.App, folder: str = "") -> Path:
    """A notes folder by its path relative to the notes root; "" is the root."""
    return _notes_root(app) / folder if folder else _notes_root(app)


def _disk(path: Path | None) -> str | None:
    return path.read_text() if path is not None and path.is_file() else None


def _show_place(app: q.App) -> None:
    app.send("sidebar-show", "notes")
    app.wait_for("button:toolbar/more", 5.0)
    step(app, "show the Notes place", 0.2)


def _note_row(app: q.App, name: str) -> str | None:
    """The element name of `name`'s row (`row:notes/<folder>/<name>`, `row:notes/<name>` at the root)."""
    return next((e["name"] for e in app.elements("row", prefix="row:notes/") if e["name"].endswith(f"/{name}")), None)


def _row(app: q.App, path: str) -> dict | None:
    """The row named by its path relative to the notes root (`Work/Clients`, `Work/Clients/acme`)."""
    return next((e for e in app.elements("row", prefix="row:notes/") if e["name"] == f"row:notes/{path}"), None)


def _rows(app: q.App) -> list[str]:
    return [e["name"].removeprefix("row:notes/") for e in app.elements("row", prefix="row:notes/")]


def _active_note(app: q.App, name: str) -> bool:
    return app.buffer().get("path", "").endswith(f"/{name}.md") and bool(app.buffer().get("available"))


def _prompt_open(app: q.App) -> bool:
    return app.wait_until(lambda: app.ui().get("modal") == "prompt"
                          and (app.ui().get("prompt") or {}).get("kind") == "input", 3.0, "a name prompt")


def _context_labels(app: q.App) -> list[str]:
    return [e.get("label", "") for e in app.elements("menu-item")]


def _pick_from_plus(app: q.App, label: str) -> bool:
    app.click_named("button:toolbar/more")
    item = app.wait_for(f"menu-item:More Actions/{label}", 3.0)
    step(app, f"the + menu before {label}", 0.2)
    if not app.expect(bool(item), f"the + menu offers {label}"):
        return False
    app.click_named(f"menu-item:More Actions/{label}")
    return True


def _new_note(app: q.App, name: str, folder: str = "") -> Path | None:
    """New Note, the name typed into its prompt: at the root from the header's + menu, whatever row is
    selected, or in `folder` by the command."""
    if folder:
        app.send("notes-new", folder)
    else:
        if not _pick_from_plus(app, "New Note…"):
            return None
    if not app.wait_until(lambda: app.ui().get("modal") == "prompt"
                          and (app.ui().get("prompt") or {}).get("kind") == "input", 3.0, "the New Note prompt"):
        return None
    app.type(name)
    app.key("Return")
    if not app.wait_until(lambda: _active_note(app, name), 5.0, f"the new note {name} to open"):
        return None
    step(app, f"create {name}", 0.2)
    note = _folder(app, folder) / f"{name}.md"
    app.expect(note.is_file(), f"{name}.md is created in {folder or 'the notes root'} ({note})")
    return note


def _expect_disk(app: q.App, path: Path | None, expected: str, label: str, timeout: float = 5.0) -> bool:
    ok = app.wait_until(lambda: _disk(path) == expected, timeout, label)
    return app.expect(ok, f"{label}: the file holds {_disk(path)!r}, want {expected!r}")


def flow_notes_lifecycle(app: q.App) -> None:
    """A note created from the place's header, typed into, closed without a
    prompt, reopened from its row and typed into again: the file follows each
    step byte for byte, and no tab is listed as unsaved work."""
    _show_place(app)
    note = _new_note(app, "plan")
    if note is None:
        return
    app.expect(_disk(note) == "", "a new note starts empty on disk")
    app.type("first line\n")
    step(app, "type in the note", 0.2)
    app.key("ctrl+w")
    app.expect(app.ui().get("modal") != "prompt", "closing a modified note asks nothing")
    _expect_disk(app, note, "first line\n", "closing the note writes it")
    app.expect(not any(t.endswith("plan.md") or t == "plan" for t in titles(app)), "its tab is gone")

    app.wait_until(lambda: _note_row(app, "plan") is not None, 5.0, "plan's row")
    row = _note_row(app, "plan")
    if not app.expect(row is not None, "the note is listed in the place"):
        return
    app.click_named(row)
    if not app.wait_until(lambda: _active_note(app, "plan"), 5.0, "the note to reopen from its row"):
        return
    step(app, "reopen from the row", 0.2)
    app.expect(app.text() == "first line\n", f"the reopened note reads what was written ({app.text()!r})")
    app.send("focus", "editor")
    app.key("ctrl+End")
    app.type("second\n")
    _expect_disk(app, note, "first line\nsecond\n", "a pause writes the note with no save", timeout=8.0)
    step(app, "the note saved itself", 0.2)


def flow_notes_quick_from_terminal(app: q.App) -> None:
    """Ctrl+Shift+B while the terminal has the keyboard opens the quick note
    `notes` at the notes root with the editor focused and the caret at its end; a second time,
    with text in it, the caret lands after that text."""
    if not app.ui()["panel"]["visible"]:
        app.key("ctrl+grave")
        app.wait_until(lambda: app.ui()["panel"]["visible"], 5.0, "the terminal")
    app.send("focus", "panel")
    step(app, "focus the terminal", 0.3)
    app.key("ctrl+shift+b")
    if not app.wait_until(lambda: _active_note(app, "notes"), 5.0, "the quick note to open from the terminal"):
        return
    step(app, "quick note from the terminal", 0.2)
    note = _folder(app) / "notes.md"
    app.expect(_disk(note) == "", f"the quick note is created empty at the root ({note})")
    app.type("buy milk\n")
    app.key("ctrl+w")
    _expect_disk(app, note, "buy milk\n", "the quick note writes on close")

    app.send("focus", "panel")
    step(app, "back to the terminal", 0.2)
    app.key("ctrl+shift+b")
    if not app.wait_until(lambda: _active_note(app, "notes"), 5.0, "the quick note to open again"):
        return
    app.type("call the bank\n")
    app.key("ctrl+w")
    _expect_disk(app, note, "buy milk\ncall the bank\n", "the caret was at the end of the note's text")


def _png(width: int = 4, height: int = 3) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    rows = b"".join(b"\x00" + bytes([200, 60, 30]) * width for _ in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def flow_notes_drop_image(app: q.App) -> None:
    """An image dropped on a note is copied into its folder's attachments/ and
    linked at the caret as `![stem](attachments/<name>)`; the dropped file stays
    where it was, and the link reaches the note's file."""
    _show_place(app)
    note = _new_note(app, "pics")
    if note is None:
        return
    app.type("Before\n")
    step(app, "type before the drop", 0.2)
    image = app.work / "diagram.png"
    image.write_bytes(_png())
    x, y, w, h = app.ui()["surfaces"]["editorSurface"]
    app.drop(x + w / 2, y + h / 2, image)
    link = "![diagram](attachments/diagram.png)"
    if not app.wait_until(lambda: link in app.text(), 5.0, "the image link at the caret"):
        app.expect(False, f"dropping an image on a note links it ({app.text()!r})")
        return
    step(app, "drop an image on the note", 0.3)
    stored = note.parent / "attachments" / "diagram.png"
    app.expect(stored.is_file() and stored.read_bytes() == image.read_bytes(),
               f"the image is copied byte for byte into {stored}")
    app.expect(image.is_file() and image.read_bytes() == _png(), "the dropped file is left where it was")
    app.expect(_active_note(app, "pics"), "the note stays the active tab, nothing else opened")
    app.key("ctrl+w")
    _expect_disk(app, note, "Before\n" + link, "the note's file holds the link")


def _linked(note: Path) -> list[Path]:
    """The files a note's links lead to, read as Markdown reads them."""
    found = []
    for angled, bare in re.findall(r"\]\((?:<((?:\\.|[^<>\n])*)>|((?:\\.|[^ ()\\])*))\)", note.read_text()):
        found.append(note.parent / unquote(re.sub(r"\\([!-/:-@\[-`{-~])", r"\1", angled or bare)))
    return found


def flow_notes_attachments(app: q.App) -> None:
    """Files with awkward names dropped on a note, the note moved to a folder that has
    other files by those names, and back: every link still leads to the bytes that were
    dropped, and a file another note links stays for it."""
    _show_place(app)
    note = _new_note(app, "files")
    if note is None:
        return
    dropped: dict[str, bytes] = {}
    names = ("plain.txt", "a (1) [x].png", "100%25 sure.txt", "back\\slash <b>.md", "caf\u00e9.png", ".hidden", "no-extension")
    app.type("Files:\n")
    for number, name in enumerate(names):
        source = app.work / "dropped" / name
        source.parent.mkdir(exist_ok=True)
        dropped[name] = f"{number} {name}".encode()
        source.write_bytes(dropped[name])
        x, y, w, h = app.ui()["surfaces"]["editorSurface"]
        before = app.text()
        app.drop(x + w / 2, y + h / 2, source)
        if not app.wait_until(lambda: app.text() != before, 5.0, f"{name} to be linked"):
            return
        app.type("\n")

    def intact(where: Path, when: str) -> None:
        links = _linked(where)
        app.expect([path.read_bytes() if path.is_file() else path for path in links] == list(dropped.values()),
                   f"{when} every link leads to what was dropped", f"{links}\n{where.read_text()}")

    app.key("ctrl+w")
    app.wait_until(lambda: note.read_text().count("](") == len(names), 8.0, "the note to be written")
    intact(note, "as dropped")

    shared = _folder(app) / "other.md"
    shared.write_text("[mine too](attachments/plain.txt)\n")
    there = _folder(app, "Team") / "attachments"
    there.mkdir(parents=True)
    for name in names[:4]:
        (there / name).write_bytes(b"theirs")
    (there / names[4]).write_bytes(dropped[names[4]])
    app.send("notes-move", "Team", str(note))
    moved = _folder(app, "Team") / "files.md"
    app.wait_until(lambda: moved.is_file() and not note.exists(), 8.0, "the note to move")
    intact(moved, "moved among files of the same names")
    app.expect(all((there / name).read_bytes() == b"theirs" for name in names[:4]), "the files that were there are untouched")
    app.expect([path.name for path in (_folder(app) / "attachments").iterdir()] == ["plain.txt"],
               "only the file another note links stays behind", f"{list((_folder(app) / 'attachments').iterdir())}")

    app.send("open", str(moved))
    app.wait_until(lambda: _active_note(app, "files"), 5.0, "the moved note to open")
    (_folder(app) / "attachments" / "caf\u00e9.png").write_bytes(b"another")
    app.send("notes-move", "", str(moved))
    app.wait_until(lambda: note.is_file() and not moved.exists(), 8.0, "the open note to move back")
    app.key("ctrl+w")
    app.wait_until(lambda: "café-2.png" in note.read_text(), 8.0, "the link to its renamed file to be written")
    intact(note, "moved while it is open")
    step(app, "attachments with awkward names", 0.2)

    locked = _folder(app, "Locked")
    locked.mkdir()
    locked.chmod(0o500)
    app.send("notes-move", "Locked", str(note))
    app.wait_until(lambda: any("Could not move the note" in text for text in messages(app)), 5.0,
                   "a move into a folder that cannot be written to be refused")
    intact(note, "after a move that failed")
    locked.chmod(0o700)
    app.expect(not list(locked.iterdir()), "nothing of it is left there", f"{list(locked.iterdir())}")


def flow_notes_delete(app: q.App) -> None:
    """Delete on a note's row moves its file to the desktop trash without asking,
    closes its open tab and removes its row."""
    _show_place(app)
    note = _new_note(app, "scratch")
    if note is None:
        return
    app.type("to be thrown away\n")
    _expect_disk(app, note, "to be thrown away\n", "a pause writes the note", timeout=8.0)
    app.wait_until(lambda: _note_row(app, "scratch") is not None, 5.0, "scratch's row")
    row = _note_row(app, "scratch")
    if not app.expect(row is not None, "the note is listed in the place"):
        return
    app.click(*app.center(app.element(row)), button=3)
    app.settle(0.2)
    app.click_named("menu-item:context/Delete")
    trashed = app.work / "data" / "Trash" / "files" / "scratch.md"
    app.wait_until(lambda: not note.exists() and trashed.is_file(), 5.0, "the note to move to the trash")
    step(app, "delete the note", 0.3)
    app.expect(app.ui().get("modal") != "prompt", "Delete asks nothing")
    app.expect(not note.exists(), "the note leaves its folder")
    app.expect(_disk(trashed) == "to be thrown away\n",
               f"the trash holds the note with its last text ({_disk(trashed)!r})")
    app.expect(not any("scratch" in t for t in titles(app)), f"its tab is closed ({titles(app)})")
    app.expect(_note_row(app, "scratch") is None, "its row is removed")

    app.send("set-setting", "editor.autosave.delay_ms", "60000")
    draft = _new_note(app, "draft")
    if draft is None:
        return
    app.type("typed before the delete")
    app.settle(0.3)
    app.expect(_disk(draft) == "", f"the typed text is not written yet ({_disk(draft)!r})")
    app.wait_until(lambda: _note_row(app, "draft") is not None, 5.0, "draft's row")
    app.click(*app.center(app.element(_note_row(app, "draft"))), button=3)
    app.settle(0.2)
    app.click_named("menu-item:context/Delete")
    trashed_draft = app.work / "data" / "Trash" / "files" / "draft.md"
    app.wait_until(lambda: not draft.exists() and trashed_draft.is_file(), 5.0, "draft to move to the trash")
    app.expect(_disk(trashed_draft) == "typed before the delete",
               f"a note deleted straight after typing goes to the trash with what its tab showed ({_disk(trashed_draft)!r})")
    app.send("set-setting", "editor.autosave.delay_ms", "1000")
    step(app, "delete a note before its edits are saved", 0.3)


def _notified(app: q.App) -> list[str]:
    """What `tools/qa/desktopbin/notify-send` recorded, one argument per line."""
    path = app.work / "run" / "notify-send-args"
    return path.read_text().splitlines() if path.exists() else []


def _reminder_toasts(app: q.App, name: str) -> list[str]:
    return [m for m in (n.get("message", "") for n in app.query("notifications"))
            if m.startswith(f"Reminder: {name}")]


def _rail_detail(app: q.App) -> str:
    return next((e.get("detail", "") for e in app.elements("sidebar-view") if e["name"] == "sidebar-view:notes"), "")


def _row_detail(app: q.App, name: str) -> str | None:
    row = _note_row(app, name)
    return app.element(row).get("detail", "") if row is not None else None


def flow_notes_reminder(app: q.App) -> None:
    """`notes-remind 3s` on a note: before it is due the row shows a clock and
    its time; when it is due the desktop gets one notification (the summary
    names the note, the body is its first line), a sticky toast offers Snooze
    and Open Note, the row turns to an attention dot and the Notes rail item
    counts it; Open Note opens the note and clears all of it. Then a reminder
    set for 2 s, the app quit before it is due and started after: it fires once
    at launch, worded as overdue, and never while the app was closed."""
    _show_place(app)
    note = _new_note(app, "plan")
    if note is None:
        return
    app.type("# Ship the release\nbody\n")
    if not _expect_disk(app, note, "# Ship the release\nbody\n", "a pause writes the note", timeout=8.0):
        return
    app.send("notes-remind", "3s")
    app.wait_until(lambda: _row_detail(app, "plan") == "mark reminder", 2.0, "the clock on plan's row")
    row = _note_row(app, "plan")
    app.expect(_row_detail(app, "plan") == "mark reminder", f"a pending reminder draws a clock ({row})")
    label = app.element(row).get("label", "") if row is not None else ""
    app.expect(label.startswith("plan  ") and ":" in label, f"and its time ({label!r})")
    app.expect(not _notified(app) and not _reminder_toasts(app, "plan"), "nothing fires before it is due")
    step(app, "a pending reminder", 0.2)

    if not app.wait_until(lambda: bool(_reminder_toasts(app, "plan")), 8.0, "the reminder to fire"):
        return
    app.wait_until(lambda: "Reminder: plan" in _notified(app), 5.0, "the desktop notification")
    posted = _notified(app)
    app.expect(posted.count("Reminder: plan") == 1, f"one desktop notification names the note ({posted})")
    app.expect("Ship the release" in posted, f"its body is the note's first line ({posted})")
    app.expect(_reminder_toasts(app, "plan") == ["Reminder: plan"], f"one toast ({_reminder_toasts(app, 'plan')})")
    for button in ("button:notification/Open Note", "button:notification/Snooze 15 min"):
        app.expect(app.wait_for(button, 2.0) is not None, f"the toast offers {button.split('/')[-1]}")
    app.wait_until(lambda: _row_detail(app, "plan") == "mark attention", 2.0, "the attention dot")
    app.expect(_row_detail(app, "plan") == "mark attention", "the row wants attention")
    app.expect(_rail_detail(app) == "badge 1", f"the Notes rail item counts it ({_rail_detail(app)!r})")
    step(app, "the reminder fired", 0.2)

    app.click_named("button:notification/Open Note")
    app.wait_until(lambda: not _reminder_toasts(app, "plan"), 3.0, "Open Note to close the toast")
    step(app, "Open Note", 0.3)
    app.expect(_active_note(app, "plan"), "Open Note opens the note")
    app.expect(not _reminder_toasts(app, "plan"), "the toast is gone")
    app.expect(_rail_detail(app) == "", f"the rail badge is gone ({_rail_detail(app)!r})")
    app.expect(_row_detail(app, "plan") == "", f"the row has no mark left ({_row_detail(app, 'plan')!r})")

    app.send("notes-remind", "2s")
    app.restart(between=lambda: time.sleep(3.5))
    app.wait_until(lambda: bool(_reminder_toasts(app, "plan")), 8.0, "the overdue reminder at launch")
    toasts = _reminder_toasts(app, "plan")
    app.expect(len(toasts) == 1 and toasts[0].startswith("Reminder: plan, was due "),
               f"it fires once at launch, worded as overdue ({toasts})")
    app.wait_until(lambda: any(line.startswith("Reminder: plan, was due ") for line in _notified(app)), 5.0,
                   "the overdue desktop notification")
    posted = _notified(app)
    app.expect(posted.count("Reminder: plan") == 1, f"nothing fired while the app was closing ({posted})")
    app.expect(sum(line.startswith("Reminder: plan, was due ") for line in posted) == 1,
               f"one overdue desktop notification ({posted})")
    step(app, "overdue at launch", 0.3)


def _name_in_prompt(app: q.App, name: str) -> None:
    app.type(name)
    app.key("Return")


def _select(app: q.App, path: str) -> bool:
    row = _row(app, path)
    if not app.expect(row is not None, f"{path} is listed ({_rows(app)})"):
        return False
    app.click_named(row["name"])
    app.settle(0.2)
    return True


def _menu(app: q.App, path: str, item: str) -> bool:
    row = _row(app, path)
    if not app.expect(row is not None, f"{path} is listed ({_rows(app)})"):
        return False
    app.click(*app.center(row), button=3)
    app.settle(0.2)
    return app.click_named(f"menu-item:context/{item}") is not None


def _seed_old_layout(app: q.App) -> Path:
    """The pre-folders layout of a 3.1.0 build: `general/` and a project's
    `projects/<name>-<16 hex>/`, a note with an attachment in it."""
    root = _notes_root(app)
    old = root / "projects" / "taskflow-16cda35a3934521a"
    (old / "attachments").mkdir(parents=True, exist_ok=True)
    (old / "plan.md").write_text("old plan ![d](attachments/d.png)\n")
    (old / "attachments" / "d.png").write_bytes(_png())
    (root / "general").mkdir(parents=True, exist_ok=True)
    (root / "general" / "ideas.md").write_text("old idea\n")
    return old


def flow_notes_folders(app: q.App) -> None:
    """The folder tree end to end, checked on disk at every step: a folder made
    at the root and one nested in it, a note created in the nested folder, the
    outer folder renamed with the note's tab open (the tab follows), the note
    moved with its attachment to another folder, a folder holding notes deleted
    after one question. Then folders of the old layout found at a start are
    left byte for byte as they are and listed as the folders they are."""
    _show_place(app)
    app.send("notes-new-folder")
    if not _prompt_open(app):
        return
    _name_in_prompt(app, "Work")
    app.wait_until(lambda: _row(app, "Work") is not None, 5.0, "the Work folder's row")
    app.expect(_folder(app, "Work").is_dir(), "New Folder with nothing selected makes a root folder")
    if not _select(app, "Work"):
        return
    app.send("notes-new-folder")
    if not _prompt_open(app):
        return
    _name_in_prompt(app, "Clients")
    app.wait_until(lambda: _row(app, "Work/Clients") is not None, 5.0, "Clients inside Work")
    app.expect(_folder(app, "Work/Clients").is_dir(), "New Folder on a folder row nests the folder")
    step(app, "two folders, one nested", 0.2)
    if not _select(app, "Work/Clients"):
        return
    if not _pick_from_plus(app, "New Folder…") or not _prompt_open(app):
        return
    _name_in_prompt(app, "Home")
    app.wait_until(lambda: _row(app, "Home") is not None, 5.0, "the Home folder's row")
    app.expect(_folder(app, "Home").is_dir() and not _folder(app, "Work/Clients/Home").exists(),
               "the + makes a root folder with a nested folder selected")
    last = max(app.elements("row", prefix="row:notes/"), key=lambda e: e["rect"][1])
    x, y, w, h = last["rect"]
    app.click(x + w / 2, y + h * 3, button=3)
    app.wait_until(lambda: _context_labels(app) == ["New Note…", "New Folder…"], 3.0, "the empty area's menu")
    app.expect(_context_labels(app) == ["New Note…", "New Folder…"],
               f"the empty area offers New Note and New Folder ({_context_labels(app)})")
    step(app, "the empty area's menu", 0.2)
    app.key("Escape")
    if not _select(app, "Work/Clients"):
        return
    note = _new_note(app, "acme", "Work/Clients")
    if note is None:
        return
    app.type("Acme call\n")
    _expect_disk(app, note, "Acme call\n", "a pause writes the nested note", timeout=8.0)
    shot = app.work / "shot.png"
    shot.write_bytes(_png())
    x, y, w, h = app.ui()["surfaces"]["editorSurface"]
    app.drop(x + w / 2, y + h / 2, shot)
    app.wait_until(lambda: "attachments/shot.png" in app.text(), 5.0, "the attachment link")
    step(app, "a note with an attachment in Work/Clients", 0.2)

    app.send("sidebar-show", "notes")
    if not _menu(app, "Work", "Rename…"):
        return
    if not _prompt_open(app):
        return
    app.key("ctrl+a")
    _name_in_prompt(app, "Job")
    moved = _folder(app, "Job/Clients") / "acme.md"
    app.wait_until(lambda: moved.is_file() and not _folder(app, "Work").exists(), 5.0, "Work renamed to Job")
    app.expect(app.wait_until(lambda: app.buffer().get("path", "") == str(moved), 5.0, "the tab to follow"),
               f"the open note's tab follows the folder ({app.buffer().get('path')})")
    app.expect(_row(app, "Job/Clients/acme") is not None, f"the tree reads the new name ({_rows(app)})")
    step(app, "rename the outer folder", 0.2)

    target = _folder(app, "General") / "acme.md"
    _folder(app, "General").mkdir(exist_ok=True)
    app.send("notes-move", "General", str(moved))
    app.wait_until(lambda: target.is_file() and not moved.exists(), 5.0, "the note to move to General")
    app.expect((_folder(app, "General") / "attachments" / "shot.png").is_file()
               and not (_folder(app, "Job/Clients") / "attachments" / "shot.png").exists(),
               "the attachment only it used moves with it")
    _expect_disk(app, target, "Acme call\n![shot](attachments/shot.png)", "the moved note keeps its text")
    step(app, "move the note with its attachment", 0.2)

    (_folder(app, "Job") / "a.md").write_text("a\n")
    (_folder(app, "Job") / "b.md").write_text("b\n")
    app.send("set-setting", "editor.autosave.delay_ms", "60000")
    app.send("open", str(_folder(app, "Job") / "a.md"))
    app.wait_until(lambda: _active_note(app, "a"), 5.0, "Job/a to open")
    app.send("focus", "editor")
    app.key("ctrl+End")
    app.type("typed in Job")
    app.settle(0.3)
    app.expect(_disk(_folder(app, "Job") / "a.md") == "a\n", "the typed text is not written yet")
    app.send("sidebar-show", "notes")
    app.wait_until(lambda: _row(app, "Job") is not None, 5.0, "Job's row")
    if not _menu(app, "Job", "Delete"):
        return
    if not app.wait_until(lambda: app.ui().get("modal") == "prompt", 3.0, "the delete question"):
        return
    prompt = app.ui().get("prompt") or {}
    app.expect("2 notes" in str(prompt), f"it asks once, naming how many notes ({prompt})")
    app.expect(_folder(app, "Job").is_dir(), "nothing moves before the answer")
    app.key("Return")
    trashed = app.work / "data" / "Trash" / "files" / "Job"
    app.wait_until(lambda: not _folder(app, "Job").exists() and trashed.is_dir(), 5.0, "Job to move to the trash")
    app.expect((trashed / "a.md").is_file() and (trashed / "Clients").is_dir(),
               "the folder goes to the trash in one piece")
    app.expect(_disk(trashed / "a.md") == "a\ntyped in Job",
               f"with what the open note's tab showed ({_disk(trashed / 'a.md')!r})")
    app.send("set-setting", "editor.autosave.delay_ms", "1000")
    step(app, "delete a folder with notes", 0.3)

    old = _seed_old_layout(app)
    before = {path: path.read_bytes() for path in _notes_root(app).rglob("*")
              if path.is_file() and path.relative_to(_notes_root(app)).parts[0] in ("general", "projects")}
    app.send("sidebar-show", "tree")
    app.restart()
    _show_place(app)
    app.wait_until(lambda: _row(app, "general") is not None and _row(app, "projects") is not None, 5.0,
                   "the general and projects rows")
    app.expect(_row(app, "general") is not None and _row(app, "projects") is not None,
               f"the old folders are listed as folders named general and projects ({_rows(app)})")
    after = {path: path.read_bytes() for path in before if path.is_file()}
    app.expect(after == before and old.is_dir() and not _folder(app, "taskflow").exists(),
               "a start and the shown place move, rename and rewrite none of their files")
    step(app, "folders of the old layout are left as they are", 0.3)

FLOWS: dict[str, Callable[[q.App], None]] = {
    "notes-lifecycle": flow_notes_lifecycle,
    "notes-quick-terminal": flow_notes_quick_from_terminal,
    "notes-drop-image": flow_notes_drop_image,
    "notes-attachments": flow_notes_attachments,
    "notes-delete": flow_notes_delete,
    "notes-reminder": flow_notes_reminder,
    "notes-folders": flow_notes_folders,
}
