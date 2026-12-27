"""What a plugin contributes without a language server or a bundled plugin that
does the same: a language's typing rules, a virtual document, decorations and an
image, and processes with an environment (the QA-only `qa-language` plugin)."""

from __future__ import annotations

from typing import Callable

import microide_qa as q
from flows_common import expect_text, indent_unit, open_file, step


def _pixels(app: q.App, color: tuple[int, int, int]) -> int:
    """How many of the window's pixels are `color`, to within a rounding."""
    image = app.grab().convert("RGB")
    near = lambda pixel: all(abs(a - b) <= 2 for a, b in zip(pixel, color))  # noqa: E731
    return sum(count for count, pixel in image.getcolors(image.width * image.height) if near(pixel))


def _drawn(app: q.App, color: tuple[int, int, int], opacity: float = 1.0) -> bool:
    """Whether `color` is on screen, at `opacity` over one of the backgrounds
    (the window's commonest colours)."""
    image = app.grab().convert("RGB")
    counts = sorted(image.getcolors(image.width * image.height), reverse=True)
    wanted = [tuple(opacity * c + (1 - opacity) * under for c, under in zip(color, background))
              for _, background in counts[:12]]
    return any(all(abs(a - b) <= 2 for a, b in zip(pixel, want)) for _, pixel in counts for want in wanted)


def flow_plugin_language(app: q.App) -> None:
    """A language a plugin describes behaves as it says: its bracket closes
    itself and surrounds a selection, its markers comment a line and a block,
    its opener indents the next line; a virtual document of the plugin opens
    with its text, once."""
    open_file(app, "notes/rules.qalang", "")
    app.type("<")
    expect_text(app, "<>", "the plugin's bracket closes itself")
    app.type("x>")
    expect_text(app, "<x>", "typing the closer steps over it")
    app.key("ctrl+a")
    app.type("<")
    expect_text(app, "<<x>>", "a selection is surrounded")
    app.key("ctrl+a")
    app.type("one")
    app.key("ctrl+slash")
    expect_text(app, "%% one", "the plugin's line comment")
    app.key("ctrl+slash")
    expect_text(app, "one", "and off again")
    app.key("ctrl+a")
    app.key("shift+alt+a")
    app.wait_until(lambda: app.text().replace(" ", "") == "%[one]%", 3.0, "the plugin's block comment")
    app.key("ctrl+a")
    app.type("begin\n")
    expect_text(app, "begin\n" + indent_unit(app), "the plugin's opener indents the next line")
    step(app, "typing rules", 0.2)

    for _ in range(2):
        app.expect(bool(app.send("qa.lang.manual").get("ok")), "the plugin opens its virtual document")
        app.wait_until(lambda: app.text() == "%% the manual\nbegin\n", 5.0, "the virtual document's text")
        app.expect(app.cursors()[:1] == [(2, 1)], "at the line it asked for", f"{app.cursors()}")
        open_file(app, "notes/rules.qalang")
    app.expect(sum("manual" in t.get("path", "") for t in app.query("tabs")) == 1, "opened twice it is one tab")
    step(app, "virtual document", 0.2)


def flow_plugin_paint(app: q.App) -> None:
    """A plugin's underline, strikethrough and gutter icons are on screen in the
    colours it gave and gone once it clears them; its image shows in the panel,
    and a click on it runs the command it named."""
    line_opacity = 0.55
    marks = {"underline": ((255, 0, 255), line_opacity), "strikethrough": ((0, 255, 255), line_opacity),
             "check": ((254, 1, 2), 1.0), "bookmark": ((2, 254, 1), 1.0), "diamond": ((1, 2, 254), 1.0),
             "dash": ((254, 254, 3), 1.0)}
    open_file(app, "qa-plugins/paint.qalang", "first line\nsecond line\nthird\nfourth\n")
    app.expect(not any(_drawn(app, *mark) for mark in marks.values()), "none of the colours is on screen before")
    app.send("qa.lang.decorate")
    for name, mark in marks.items():
        app.wait_until(lambda mark=mark: _drawn(app, *mark), 5.0, f"the {name} in its colour")
    step(app, "decorated", 0.2)
    app.click_text(1, 1)
    app.type("x")
    step(app, "type on a decorated line", 0.2)
    app.key("ctrl+z")
    app.send("qa.lang.undecorate")
    app.wait_until(lambda: not any(_drawn(app, *mark) for mark in marks.values()), 5.0, "the decorations to go")

    app.send("qa.lang.image")
    app.wait_until(lambda: _pixels(app, (17, 201, 94)) >= 1600, 5.0, "the plugin's image, every pixel of it")
    step(app, "image shown", 0.2)
    app.click_named("button:surface/qa.lang.image.hide")
    app.wait_until(lambda: _pixels(app, (17, 201, 94)) == 0, 5.0, "a click on it to run its command, which hides it")
    step(app, "image hidden", 0.2)


def flow_plugin_process_env(app: q.App) -> None:
    """`env` of a plugin's process: a name is added, `false` takes one of the
    app's away and the rest is inherited, for run and run_async alike; a name or
    a value that cannot be one is refused with an error the plugin can catch."""
    assert app.project is not None
    app.send("qa.lang.env")
    log = app.project / "qa-language-env.txt"
    if not app.wait_until(log.is_file, 5.0, "both processes to end"):
        return
    lines = log.read_text().splitlines()
    app.expect(lines[:2] == ["inherited |from the app|path", "run two words|unset|path"]
               and lines[-1] == "async two words|unset|path", "each process has the environment it was given", f"{lines}")
    app.expect(len(lines) == 6 and all(line.startswith("refused true process env") for line in lines[2:5]),
               "what cannot be an environment is refused", f"{lines}")
    step(app, "plugin process environment", 0.2)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "plugin-language": flow_plugin_language,
    "plugin-paint": flow_plugin_paint,
    "plugin-process-env": flow_plugin_process_env,
}
PLUGINS: dict[str, tuple[str, ...]] = {name: ("qa-language",) for name in FLOWS}
ENV: dict[str, dict[str, str]] = {"plugin-process-env": {"QA_FROM_THE_APP": "from the app"}}
