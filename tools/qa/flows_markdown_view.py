"""The reading view: a rendered, read-only tab of a Markdown document beside
its source (Ctrl+K V). Each step is read back through the `ui` query's
`row:markdown/<group>/<index>` and `link:markdown/<group>/<text>` elements, the
view's text as drawn, and what a link opened through what the app did: the
tab it made active, what `tools/qa/fakebin/xdg-open` was handed, the status
bar's message. `desktopbin/xdg-open` records what reached the desktop.
"""

from __future__ import annotations

import struct
import zlib
from typing import Callable

import microide_qa as q
from flows_common import open_file, step, write

VIEW_GROUP = 1


def _rows(app: q.App) -> list[dict]:
    return app.elements("row", prefix=f"row:markdown/{VIEW_GROUP}/")


def _row_texts(app: q.App) -> list[str]:
    return [row.get("label", "") for row in _rows(app)]


def _shows(app: q.App, text: str) -> bool:
    return any(text in label for label in _row_texts(app))


def _toggle(app: q.App) -> None:
    app.key("ctrl+k")
    app.key("v")


def _open_view(app: q.App, relative: str, content: str, first_row: str) -> bool:
    open_file(app, relative, content)
    _toggle(app)
    if not app.wait_until(lambda: _shows(app, first_row), 5.0, f"the reading view of {relative}"):
        return app.expect(False, f"Ctrl+K V shows {relative} rendered ({_row_texts(app)})")
    step(app, f"open the reading view of {relative}", 0.2)
    return True


def _opened(app: q.App) -> list[str]:
    path = app.work / "run" / "xdg-open-args"
    return path.read_text().splitlines() if path.exists() else []


def _message(app: q.App) -> str:
    found = app.elements("status", prefix="status:message")
    return found[0].get("label", "") if found else ""


def _png(width: int, height: int) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    rows = b"".join(b"\x00" + bytes([40, 120, 200]) * width for _ in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def flow_markdown_view_toggle_and_type(app: q.App) -> None:
    """Ctrl+K V opens the view beside the source with the keyboard left in the
    source; typing there shows in the view without a save; Ctrl+K V again closes
    it."""
    if not _open_view(app, "docs/plan.md", "# Plan\n\n- [ ] write it\n- [x] read it\n", "Plan"):
        return
    app.expect((app.active_tab() or {}).get("title") == "plan.md", "the keyboard stays in the source")
    app.key("ctrl+End")
    app.type("\nA *new* paragraph.\n")
    app.wait_until(lambda: _shows(app, "A new paragraph."), 5.0, "the typed paragraph in the view")
    app.expect(_shows(app, "A new paragraph."), f"the view shows unsaved text ({_row_texts(app)})")
    step(app, "type in the source", 0.2)
    _toggle(app)
    app.wait_until(lambda: not _rows(app), 5.0, "the view to close")
    app.expect(not _rows(app), "Ctrl+K V on the source closes its view")


def flow_markdown_view_follows(app: q.App) -> None:
    """Moving through the source scrolls the view to the same place; the view
    never moves the source."""
    text = "# Top\n\n" + "".join(f"## Section {i}\n\nText of section {i}.\n\n" for i in range(80))
    if not _open_view(app, "docs/long.md", text, "Top"):
        return
    app.key("ctrl+End")
    app.wait_until(lambda: _shows(app, "Section 79"), 5.0, "the view to follow the source to its end")
    app.expect(_shows(app, "Section 79") and not _shows(app, "Top"),
               f"the view shows the end of the document ({_row_texts(app)[:3]})")
    step(app, "follow the source down", 0.2)
    caret = app.buffer().get("cursors", [{}])[0]
    x, y, w, h = _rows(app)[0]["rect"]
    app.wheel(x + w / 2, y + h / 2, 5)
    step(app, "wheel the view", 0.2)
    app.expect(app.buffer().get("cursors", [{}])[0] == caret, "scrolling the view leaves the source's caret")


def flow_markdown_view_image(app: q.App) -> None:
    """A local PNG is drawn in the view; a web image is a link row."""
    assert app.project is not None
    (app.project / "docs").mkdir(exist_ok=True)
    (app.project / "docs" / "diagram.png").write_bytes(_png(320, 120))
    text = "# Pictures\n\n![the diagram](diagram.png)\n\n![badge](https://example.com/badge.svg)\n"
    if not _open_view(app, "docs/pictures.md", text, "Pictures"):
        return

    def drawn() -> bool:
        return any(row.get("detail") == "image" and row.get("active") for row in _rows(app))
    app.wait_until(drawn, 5.0, "the image to be drawn")
    app.expect(drawn(), f"the local PNG is drawn, not its placeholder ({_rows(app)})")
    app.expect(any(link["name"].endswith("/badge") for link in app.elements("link", prefix="link:markdown/")),
               "a web image is a link")
    step(app, "show an image", 0.2)


def flow_markdown_view_links(app: q.App) -> None:
    """Each kind of link does what it says: a web link goes to the desktop's
    browser, a heading link scrolls the view, a file link opens a tab at its
    line, another file goes to the desktop's program, and a link out of the
    project only says so."""
    assert app.project is not None
    write(app, "docs/guide.md", "# Guide\n")
    write(app, "docs/code.txt", "one\ntwo\nthree\nfour\n")
    (app.project / "docs" / "spec.pdf").write_bytes(b"%PDF-1.7\n\x00\x01")
    text = ("# Links\n\n[web](https://example.com/qa) [jump](#far-away) [guide](guide.md) "
            "[code](code.txt:3) [spec](spec.pdf) [out](../../outside.txt)\n\n"
            + "".join(f"Filler {i}.\n\n" for i in range(80)) + "## Far away\n\nThe end.\n")
    if not _open_view(app, "docs/links.md", text, "Links"):
        return
    prefix = f"link:markdown/{VIEW_GROUP}/"

    app.hover_named(prefix + "guide")
    app.wait_until(lambda: _message(app) == "guide.md", 3.0, "the destination in the status bar")
    app.expect(_message(app) == "guide.md", f"hovering a link shows where it goes ({_message(app)!r})")
    app.expect(not _opened(app), "hovering starts nothing")

    app.click_named(prefix + "web")
    app.wait_until(lambda: "https://example.com/qa" in _opened(app), 3.0, "the browser to get the URL")
    app.expect("https://example.com/qa" in _opened(app), f"a web link goes to the desktop ({_opened(app)})")

    app.click_named(prefix + "jump")
    app.wait_until(lambda: _shows(app, "Far away"), 3.0, "the heading")
    app.expect(_shows(app, "Far away") and not _shows(app, "Links"), "a heading link scrolls to the heading")
    step(app, "follow a heading link", 0.2)
    app.key("Home")
    app.wait_until(lambda: _shows(app, "Links"), 5.0, "the view back at the top")
    app.expect(_shows(app, "Links"), "Home in the focused view goes back to its top")

    app.click_named(prefix + "spec")
    app.wait_until(lambda: any(arg.endswith("docs/spec.pdf") for arg in _opened(app)), 3.0, "the PDF to the desktop")
    app.expect(any(arg.endswith("docs/spec.pdf") for arg in _opened(app)),
               f"a binary file goes to the desktop's program ({_opened(app)})")

    app.click_named(prefix + "out")
    app.wait_until(lambda: "outside the project" in _message(app), 3.0, "the refusal")
    app.expect("outside the project" in _message(app), f"a link out of the project is refused ({_message(app)!r})")

    app.click_named(prefix + "code")
    app.wait_until(lambda: (app.active_tab() or {}).get("title") == "code.txt", 5.0, "code.txt to open")
    app.expect(app.buffer().get("cursors", [{}])[0].get("line") == 3, f"the file opens at its line ({app.buffer()})")
    step(app, "follow a file link", 0.2)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "markdown-view-toggle-type": flow_markdown_view_toggle_and_type,
    "markdown-view-follows": flow_markdown_view_follows,
    "markdown-view-image": flow_markdown_view_image,
    "markdown-view-links": flow_markdown_view_links,
}
