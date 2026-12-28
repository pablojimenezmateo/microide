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


def flow_markdown_source_links(app: q.App) -> None:
    """Ctrl+click in the source follows the link under the pointer, whichever way
    it is written, to its end and not past it; what only looks like a link does
    nothing; a heading is found by its slug, the second of a name by its number."""
    assert app.project is not None
    write(app, "docs/code.txt", "one\ntwo\nthree\nfour\n")
    write(app, "docs/run.sh", "#!/bin/sh\n")
    (app.project / "docs" / "tool").write_bytes(b"\x7fELF\x00\x01")
    (app.project / "docs" / "tool").chmod(0o755)
    urls = ("See https://a.example/x(y), and (https://b.example/z).",
            "<https://c.example/auto> or <qa@example.com>",
            '[t]( https://d.example/(p)?q "title" ) end',
            "[sp](<https://e.example/a b>) end",
            "[ref]: https://f.example/ref 'title'",
            "[ang]: <https://g.example/ref>",
            "`` a ` https://no.example/code `` and `https://no.example/two`",
            "\\[no](https://h.example/bare) [open](https://i.example/open",
            "[![img](https://no.example/i.png)](https://j.example/outer)")
    places = ("[line](code.txt#L3)", "[both](code.txt:2:3)", "[top](#dup)", "[second](#dup-1)", "[gone](#nowhere)",
              "[missing](nothing.txt)", "[prog](tool)", "[root](/etc/hostname)", "[out](../../outside.txt)", "[empty]()", "[scheme](foo:bar)")
    text = "\n".join((*urls, *places, "", "# Dup", "", "text", "", "# Dup")) + "\n"
    open_file(app, "docs/source.md", text)
    lines = text.split("\n")

    def follow(at: str, into: int = 2) -> None:
        line = next(n for n, row in enumerate(lines, 1) if at in row)
        app.click_text(line, lines[line - 1].index(at) + into, modifiers=("ctrl",))
    for at, url in (("https://a.", "https://a.example/x(y)"), ("https://b.", "https://b.example/z"),
                    ("https://c.", "https://c.example/auto"), ("qa@", "mailto:qa@example.com"),
                    ("[t]", "https://d.example/(p)?q"), ("[sp]", "https://e.example/a b"),
                    ("[ref]", "https://f.example/ref"), ("[ang]", "https://g.example/ref"),
                    ("https://h.", "https://h.example/bare"), ("https://i.", "https://i.example/open"),
                    ("](https://j.", "https://j.example/outer")):
        before = len(_opened(app))
        follow(at)
        app.wait_until(lambda before=before: len(_opened(app)) > before, 3.0, f"{at} to go to the desktop")
        app.expect(_opened(app)[before:] == [url], f"{at} is {url}", f"{_opened(app)[before:]}")
    step(app, "web links from the source", 0.2)
    before = len(_opened(app))
    for at in ("https://no.example/code", "https://no.example/two", ", and (", " end", "[empty]", "[scheme]"):
        follow(at)
        app.settle(0.1)
    app.expect(len(_opened(app)) == before, "code, text and links to nothing go nowhere", f"{_opened(app)[before:]}")

    for at, caret in (("[line]", (3, 1)), ("[both]", (2, 3))):
        follow(at)
        app.wait_until(lambda caret=caret: (app.active_tab() or {}).get("title") == "code.txt"
                       and app.cursors()[:1] == [caret], 5.0, f"{at} to open the file at {caret}")
        open_file(app, "docs/source.md")
    first = lines.index("# Dup") + 1
    for at, line in (("[top]", first), ("[second]", first + 4)):
        follow(at)
        app.wait_until(lambda line=line: app.cursors()[:1] == [(line, 1)], 5.0, f"{at} to reach line {line}")
    for at, why in (("[gone]", "nowhere"), ("[missing]", "File not found: nothing.txt"),
                    ("[prog]", "A link does not start programs: tool"), ("[root]", "File not found: /etc/hostname"), ("[out]", "The link points outside")):
        follow(at)
        app.wait_until(lambda why=why: why in _message(app), 3.0, f"{at} to say {why!r}")
        app.click_text(1, 1)
    app.expect(len(_opened(app)) == before and (app.active_tab() or {}).get("title") == "source.md",
               "and nothing was opened for them")
    step(app, "places from the source", 0.2)


UNUSUAL = """---
title: front
---

Setext &amp; entity
===

Second
---

\ttabbed code

- one\n-\n- three
\t- nested by a tab

  1) first
  2) second

- [ ]no task
- [X] done

| a | b |
| :- | -: |
| one | two | three |
| only |

| not | a table |
| - |

> quote
lazy line

````text
``` inside
````

```
```

```unclosed

"""


def flow_markdown_view_unusual(app: q.App) -> None:
    """What a document seldom has is shown all the same: front matter, setext
    titles, entities as written, a list with an empty item, a table with too many
    and too few cells, a fence in a fence, one that never closes; a word wider
    than the view is broken; an image that is missing, no image or too large is
    its text; and a document past the size limit says so and comes back."""
    assert app.project is not None
    write(app, "docs/fake.png", "not a picture\n")
    (app.project / "docs" / "huge.png").write_bytes(_png(1, 1).replace(struct.pack(">II", 1, 1), struct.pack(">II", 90000, 9)))
    text = (UNUSUAL + "```\n\n" + "w" * 400 + "\n\n" + "**" * 40 + "deep" + "**" * 40
            + "\n\n![gone](gone.png) ![fake](fake.png) ![huge](huge.png) ![out](../../../x.png)\n\nLast words\\\n\n#\n\n## Closed ##\n")
    if not _open_view(app, "docs/unusual.md", text, "Setext"):
        return
    seen: list[str] = []
    for _ in range(12):
        seen += [label for label in _row_texts(app) if label not in seen]
        if any("Closed" in label for label in seen):
            break
        x, y, w, h = _rows(app)[0]["rect"]
        app.wheel(x + w / 2, y + h / 2, 5)
        app.settle(0.15)
    for wanted in ("title: front", "Setext &amp; entity", "Second", "tabbed code", "three", "nested by a tab", "second",
                   "[ ]no task", "done", "only", "not | a table", "lazy line", "``` inside", "wwww", "gone", "fake",
                   "huge", "Last words", "Closed"):
        app.expect(any(wanted in label for label in seen), f"the view shows {wanted!r}", f"{seen}")
    app.expect(sum("wwww" in label for label in seen) > 1, "a word wider than the view goes on in the next row")
    app.expect(not any("Closed ##" in label for label in seen), "a heading's closing marks are not its text")
    step(app, "an unusual document", 0.2)

    huge = "# Too large\n\n" + ("x" * 99 + "\n") * 90_000
    (app.project / "docs" / "unusual.md").write_text(huge)
    app.wait_until(lambda: app.buffer().get("lineCount", 0) > 80_000 or app.text().startswith("# Too large"), 20.0,
                   "the source to take the large text from disk")
    app.wait_until(lambda: len(_rows(app)) == 1 and not _shows(app, "Too large"), 10.0,
                   f"the view to say it is too large ({_row_texts(app)[:3]})")
    step(app, "too large", 0.3)
    (app.project / "docs" / "unusual.md").write_text("# Small again\n")
    app.wait_until(lambda: _shows(app, "Small again"), 20.0, "the view to come back")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "markdown-view-toggle-type": flow_markdown_view_toggle_and_type,
    "markdown-view-follows": flow_markdown_view_follows,
    "markdown-view-image": flow_markdown_view_image,
    "markdown-view-links": flow_markdown_view_links,
    "markdown-source-links": flow_markdown_source_links,
    "markdown-view-unusual": flow_markdown_view_unusual,
}
