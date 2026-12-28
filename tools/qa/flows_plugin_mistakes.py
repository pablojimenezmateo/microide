"""Plugins that get something wrong, and what a plugin may ask for that no other
flow does: a file that does not load, a provider that answers with the wrong
shape or raises, a capability the plugin does not have, and Lua's own string
patterns, which the host replaces by ones it can stop. The plugins are written
here, beside what each is expected to do, into the instance's own folder."""

from __future__ import annotations

from typing import Callable

import microide_qa as q
from flows_common import active_title, install_plugins, messages, open_file, read_if_there, recent_notifications, step
from flows_lsp_debug import _hover
from flows_plugin_language import _pixels

GOOD = """local ide = require("microide")
return ide.plugin({ id = "qa-good", setup = function(ctx)
  ctx.commands.add("qa.good", function() return "good" end)
end })
"""

# What is wrong with each plugin file, and what the Plugin Errors channel says.
UNLOADABLE = {
    "qa-syntax": ("return {", ("failed to load", "qa-syntax")),
    "qa-raises": ('error("not today")', ("failed to evaluate", "not today")),
    "qa-number": ("return 5", ("must return a table", "qa-number")),
    "qa-nameless": ("return {}", ("plugin id must be a string", "qa-nameless")),
    "qa-spaced": ('return { id = "two words" }', ("invalid plugin id", "two words")),
    "qa-capable": ('return { id = "qa-capable", capabilities = 3 }', ("capabilities must be a table",)),
    "qa-setup": ('return { id = "qa-setup", setup = 3 }', ("expected setup to be a function", "qa-setup")),
    "qa-save-hook": ('return { id = "qa-save-hook", on_buffer_save = "x" }', ("expected on_buffer_save",)),
    "qa-twin-a": ('return { id = "qa-twin" }', ()),
    "qa-twin-b": ('return { id = "qa-twin" }', ("duplicate plugin id 'qa-twin'",)),
}


def _expect_error(app: q.App, *needles: str) -> None:
    """One line of the Plugin Errors channel says every one of `needles`."""
    def told() -> bool:
        return any(all(needle in line for needle in needles) for line in app.output("plugins.error"))
    app.wait_until(told, 5.0, f"Plugin Errors to say {needles}")


def flow_plugin_unloadable(app: q.App) -> None:
    """Every way a plugin's file cannot be loaded is told by its name in Plugin
    Errors, and costs the plugins beside it nothing."""
    summary = install_plugins(app, {"qa-good": GOOD, **{name: source for name, (source, _) in UNLOADABLE.items()}})
    app.expect("Loaded 2 plugins" in summary, f"the two that can be loaded are ({summary!r})")
    for needles in (needles for _, needles in UNLOADABLE.values() if needles):
        _expect_error(app, *needles)
    app.expect(bool(app.send("qa.good").get("ok")), "the good plugin's command runs")
    step(app, "plugins that do not load", 0.3)


RUNTIME = """local ide = require("microide")
local shape = "fine"
local function say(ctx, name, lines)
  ctx.files.write_text(name, table.concat(lines, "\\n") .. "\\n")
end
return ide.plugin({
  id = "qa-wrong",
  setup = function(ctx)
    local lines = {}
    local function attempt(name, fn)
      local ok, err = pcall(fn)
      lines[#lines + 1] = name .. ": " .. (ok and "accepted" or tostring(err))
    end
    local nothing = function() return {} end
    attempt("sidebar id", function() ctx.sidebar.add({ label = "x", snapshot = nothing }) end)
    attempt("sidebar id shape", function() ctx.sidebar.add({ id = "a b", label = "x", snapshot = nothing }) end)
    attempt("sidebar label", function() ctx.sidebar.add({ id = "w1", snapshot = nothing }) end)
    attempt("sidebar snapshot", function() ctx.sidebar.add({ id = "w2", label = "x" }) end)
    attempt("sidebar on_confirm", function()
      ctx.sidebar.add({ id = "w3", label = "x", snapshot = nothing, on_confirm = 1 })
    end)
    attempt("sidebar on_toggle", function()
      ctx.sidebar.add({ id = "w4", label = "x", snapshot = nothing, on_confirm = nothing, on_toggle = 1 })
    end)
    attempt("hover id", function() ctx.hover.add({ provide = nothing }) end)
    attempt("hover id shape", function() ctx.hover.add({ id = "a b", provide = nothing }) end)
    attempt("hover provide", function() ctx.hover.add({ id = "h1" }) end)

    ctx.sidebar.add({
      id = "qa-wrong", label = "QA Wrong",
      snapshot = function()
        if shape == "raises" then error("no rows today") end
        if shape == "number" then return 7 end
        if shape == "strings" then return { "row" } end
        if shape == "unlabelled" then return { { id = "x" } } end
        return { { id = "r", label = "Row", path = "notes/target.txt", line = 2 },
                 { id = "f", label = "Folder", collapsible = true, collapsed = true } }
      end,
      on_toggle = function() error("cannot fold") end,
    })
    attempt("sidebar twice", function() ctx.sidebar.add({ id = "qa-wrong", label = "x", snapshot = nothing }) end)
    ctx.hover.add({ id = "qa-wrong.hover", provide = function(buffer, position)
      if position.line == 1 then return { title = {}, content = "x" } end
      if position.line == 2 then return { title = "x", content = {} } end
      if position.line == 3 then error("no hover today") end
      return { title = "QA", content = "hover on four" }
    end })
    attempt("hover twice", function() ctx.hover.add({ id = "qa-wrong.hover", provide = nothing }) end)
    ctx.commands.add("qa.wrong.shape", function(_, args)
      shape = args[1]
      return shape
    end)
    ctx.commands.add("qa.wrong.show", function() return tostring(ctx.sidebar.show("qa-wrong")) end)
    ctx.commands.add("qa.wrong.late", function()
      local late = {}
      for _, add in ipairs({ { "command", function() ctx.commands.add("qa.late", nothing) end },
                             { "sidebar", function() ctx.sidebar.add({ id = "l", label = "l", snapshot = nothing }) end },
                             { "status", function() ctx.status.add({ id = "l", text = "l" }) end } }) do
        local ok, err = pcall(add[2])
        late[#late + 1] = add[1] .. ": " .. (ok and "accepted" or tostring(err))
      end
      say(ctx, "qa-late.txt", late)
    end)
    ctx.commands.add("qa.wrong.raise", function() error("the command broke") end)
    say(ctx, "qa-refused.txt", lines)
  end,
  on_project_open = function(ctx, project)
    ctx.files.write_text("qa-opened.txt", project.name .. "\\n" .. project.root .. "\\n")
  end,
  on_project_close = function() error("close broke") end,
  on_buffer_open = function(ctx, buffer) if buffer.name == "target.txt" then error("open broke") end end,
  on_buffer_save = function(ctx, buffer) error("save hook broke") end,
  shutdown = function() error("shutdown broke") end,
})
"""

REFUSED = {
    "sidebar id": "sidebar id must be a string",
    "sidebar id shape": "invalid sidebar id: a b",
    "sidebar label": "sidebar label must be a string",
    "sidebar snapshot": "sidebar snapshot must be a function",
    "sidebar on_confirm": "sidebar on_confirm must be a function",
    "sidebar on_toggle": "sidebar on_toggle must be a function",
    "sidebar twice": "duplicate plugin sidebar: qa-wrong",
    "hover id": "hover provider id must be a string",
    "hover id shape": "invalid hover provider id: a b",
    "hover provide": "hover provider provide must be a function",
    "hover twice": "duplicate hover provider: qa-wrong.hover",
}


def _said(app: q.App, name: str) -> dict[str, str]:
    """The `what: answer` lines the plugin wrote to `name` in the project."""
    assert app.project is not None
    path = app.project / name
    app.wait_until(path.is_file, 5.0, f"the plugin to write {name}")
    return dict(line.split(": ", 1) for line in path.read_text().splitlines() if ": " in line)


def _refresh_view(app: q.App) -> None:
    app.send("focus", "sidebar")
    app.key("r")


def flow_plugin_wrong_answers(app: q.App) -> None:
    """A provider that raises or answers with the wrong shape is told in Plugin
    Errors and takes nothing down: the view keeps working, the next answer that is
    right shows, and the hooks that raise stop neither the save nor the reload."""
    assert app.project is not None
    open_file(app, "notes/target.txt", "one\ntwo\nthree\nfour\n")
    install_plugins(app, {"qa-wrong": RUNTIME})
    said = _said(app, "qa-refused.txt")
    for what, why in REFUSED.items():
        app.expect(why in said.get(what, ""), f"{what} is refused, saying why ({said.get(what)!r})")
    opened = app.project / "qa-opened.txt"
    app.wait_until(opened.is_file, 5.0, "on_project_open to run")
    app.expect(opened.read_text().splitlines() == [app.project.name, str(app.project)],
               f"with the project's name and root ({opened.read_text()!r})")

    app.send("qa.wrong.late")
    late = _said(app, "qa-late.txt")
    app.expect(len(late) == 3 and all("only supported during plugin setup" in why for why in late.values()),
               f"nothing is registered after setup ({late})")

    app.send("qa.wrong.show")
    app.wait_for("row:qa-wrong/Row", 5.0)
    step(app, "the plugin's view", 0.3)
    for shape, why in (("raises", "no rows today"), ("number", "must return an array table"),
                       ("strings", "items must be tables"), ("unlabelled", "require a label")):
        app.send("qa.wrong.shape", shape)
        _refresh_view(app)
        app.wait_until(lambda why=why: why in app.ui()["sidebar"].get("emptyText", ""), 5.0,
                       f"the view to say {why!r} in place of its rows")
        step(app, f"a snapshot that {shape}", 0.2)
    app.send("qa.wrong.shape", "fine")
    _refresh_view(app)
    row = app.wait_for("row:qa-wrong/Row", 5.0)
    folder = app.wait_for("row:qa-wrong/Folder", 5.0)
    if row is None or folder is None:
        return
    app.click(folder["rect"][0] + 8, app.center(folder)[1])
    app.wait_until(lambda: any("cannot fold" in m for m in messages(app)), 5.0, "a fold that raises to say why")
    open_file(app, "README.md")
    app.click(*app.center(app.element("row:qa-wrong/Row")), clicks=2)
    app.wait_until(lambda: active_title(app) == "target.txt" and app.cursors()[:1] == [(2, 1)], 5.0,
                   "a row without on_confirm to open its file at its line")
    _expect_error(app, "on_buffer_open failed", "open broke")

    for line in (1, 2, 3):
        app.move(*app.text_point(line, 2))
        app.settle(0.8)
        app.expect(app.ui()["popups"]["hover"] is None, f"no card for the answer about line {line}")
    hover = _hover(app, 4, 2)
    app.expect(hover is not None and "hover on four" in hover.get("text", ""), f"line 4's card shows ({hover})")

    app.click_text(1, 1)
    app.type("x")
    app.key("ctrl+s")
    app.wait_until(lambda: (app.project / "notes/target.txt").read_text().startswith("xone"), 5.0,
                   "the save to land though the hook raises")
    _expect_error(app, "on_buffer_save failed", "save hook broke")
    app.send("qa.wrong.raise")
    app.wait_until(lambda: any("the command broke" in m for m in messages(app)), 5.0, "a command that raises to say so")
    summary = install_plugins(app, {"qa-good": GOOD})
    app.expect("Loaded 2 plugins" in summary, f"a close and a shutdown that raise stop no reload ({summary!r})")
    app.expect(bool(app.send("qa.good").get("ok")), "the plugin beside it runs")
    step(app, "reloaded", 0.3)


# What a drawing or a decoration may not be, and what the plugin is told: `s` is
# a surface's spec, `d` a file's decorations.
DRAWN_WRONG: tuple[tuple[str, str], ...] = (
    ('s({})', "requires a display_list or raster body"),
    ('s({ display_list = {}, raster = {} })', "only one of display_list / raster"),
    ('s({ display_list = {} })', "requires an 'ops' array"),
    ('s({ display_list = { ops = { 1 } } })', "ops must be tables"),
    ('s({ display_list = { ops = { {} } } })', "requires an 'op' string"),
    ('s({ display_list = { ops = { { op = "circle" } } } })', "unknown display_list op: circle"),
    ('s({ display_list = { ops = { { op = "rect", color = "red" } } } })', "color must be #rrggbb"),
    ('s({ display_list = { ops = { { op = "line", color = "red" } } } })', "color must be #rrggbb"),
    ('s({ display_list = { ops = { { op = "text", color = "red" } } } })', "color must be #rrggbb"),
    ('s({ display_list = { ops = { { op = "polyline", color = "red" } } } })', "color must be #rrggbb"),
    ('s({ display_list = { ops = { { op = "polyline" } } } })', "requires a 'points' array"),
    ('s({ display_list = { ops = { { op = "polyline", points = { { x = 1, y = 1 } } } } } })', "point count is out of range"),
    ('s({ display_list = { ops = { { op = "polyline", points = { {}, { x = 1/0, y = 0 } } } } } })', "non-finite polyline point"),
    ('s({ display_list = { ops = { { op = "polyline", points = { {}, { x = 1e9, y = 0 } } } } } })', "beyond the drawable range"),
    ('s({ display_list = { ops = { { op = "line", x1 = 0/0 } } } })', "non-finite rectangle"),
    ('s({ display_list = { ops = { { op = "rect", x = 1e9 } } } })', "beyond the drawable range"),
    ('s({ display_list = { ops = { { op = "clip_push" } } } })', "clip"),
    ('s({ display_list = { ops = { { op = "clip_pop" } } } })', "clip"),
    ('s({ display_list = { width = -1, ops = {} } })', "negative content dimension"),
    ('s({ display_list = { width = 1e9, ops = {} } })', "content dimension beyond"),
    ('s({ display_list = { ops = { { op = "text", text = ("x"):rep(1100000) } } } })', "text exceeds the maximum size"),
    ('local ops = {} for i = 1, 65537 do ops[i] = { op = "clip_pop" } end s({ display_list = { ops = ops } })', "maximum op count"),
    ('s({ raster = { format = "bmp" } })', "raster format must be"),
    ('s({ raster = { format = "rgba8" } })', "requires a 'bytes' string"),
    ('s({ raster = { format = "rgba8", bytes = "" } })', "empty or too large"),
    ('s({ display_list = { ops = {} }, anchor = 1 })', "anchor must be a table"),
    ('s({ display_list = { ops = {} }, anchor = { path = "x" } })', "a non-empty path and a 1-based line"),
    ('s({ display_list = { ops = {} }, hit_regions = 1 })', "hit_regions must be an array"),
    ('s({ display_list = { ops = {} }, hit_regions = { 1 } })', "entries must be tables"),
    ('local all = {} for i = 1, 4097 do all[i] = {} end s({ display_list = { ops = {} }, hit_regions = all })', "maximum count"),
    ('ctx.surface.set({}, {})', "requires a surface id string"),
    ('ctx.surface.set("x")', "requires a spec table"),
    ('ctx.surface.set("", {})', "surface id must not be empty"),
    ('ctx.surface.clear({})', "requires a surface id string"),
    ('ctx.decorations.set({}, {})', "requires a path string"),
    ('ctx.decorations.set("x")', "requires a decoration table"),
    ('d({ text_styles = 1 })', "text_styles must be an array"),
    ('d({ text_styles = { 1 } })', "text_styles entries must be tables"),
    ('d({ text_styles = { {} } })', "line must be a positive integer"),
    ('d({ text_styles = { { line = 1 } } })', "start_col must be a positive integer"),
    ('d({ text_styles = { { line = 1, start_col = 1 } } })', "end_col must be a positive integer"),
    ('d({ text_styles = { { line = 1, start_col = 3, end_col = 2 } } })', "start_col must not exceed end_col"),
    ('d({ text_styles = { { line = 1, whole_line = true, fg = "red" } } })', "fg must be #rrggbb"),
    ('d({ gutter_marks = 1 })', "gutter_marks must be an array"),
    ('d({ gutter_marks = { 1 } })', "gutter_marks entries must be tables"),
    ('d({ gutter_marks = { { line = 0 } } })', "line must be a positive integer"),
    ('d({ gutter_marks = { { line = 1 } } })', "icon must be a string"),
    ('d({ gutter_marks = { { line = 1, icon = "heart" } } })', "unknown gutter icon: heart"),
    ('d({ gutter_marks = { { line = 1, icon = "dot", color = "red" } } })', "color must be #rrggbb"),
    ('d({ inline_text = 1 })', "inline_text must be an array"),
    ('d({ inline_text = { 1 } })', "inline_text entries must be tables"),
    ('d({ inline_text = { { line = -1 } } })', "line must be a positive integer"),
    ('d({ inline_text = { { line = 1, text = "" } } })', "inline_text text must be a non-empty string"),
    ('d({ inline_text = { { line = 1, text = "x", bg = "red" } } })', "bg must be #rrggbb"),
    ('d({ inline_text = { { line = 1, text = "x", eol = false } } })', "col must be a positive integer"),
    ('d({ code_lenses = 1 })', "code_lenses must be an array"),
    ('d({ code_lenses = { 1 } })', "code_lenses entries must be tables"),
    ('d({ code_lenses = { {} } })', "line must be a positive integer"),
    ('d({ code_lenses = { { line = 1 } } })', "code_lenses text must be a non-empty string"),
    ('local many = {} for i = 1, 100001 do many[i] = 1 end d({ code_lenses = many })', "maximum decoration count"),
)

DRAWER = """local ide = require("microide")
return ide.plugin({ id = "qa-drawer", setup = function(ctx)
  local function s(spec) ctx.surface.set("drawn", spec) end
  local function d(what) ctx.decorations.set("notes/drawn.txt", what) end
  ctx.commands.add("qa.draw.wrong", function()
    local said = {}
    for i, attempt in ipairs({ @ATTEMPTS@ }) do
      local ok, err = pcall(attempt)
      said[i] = ok and "accepted" or tostring(err)
    end
    ctx.files.write_text("qa-drawn.txt", table.concat(said, "\\n") .. "\\n")
  end)
  ctx.commands.add("qa.draw.right", function()
    s({ title = "QA drawing", preview = "bottom",
        display_list = { width = 200, height = 60, ops = {
          { op = "clip_push", x = 0, y = 0, w = 200, h = 60 },
          { op = "rect", x = 0, y = 0, w = 200, h = 60, color = "#fe0102" },
          { op = "line", x1 = 0, y1 = 0, x2 = 200, y2 = 60, color = "#02fe01" },
          { op = "text", x = 10, y = 10, w = 100, h = 20, text = "drawn text", color = "#ffffffff" },
          { op = "polyline", points = { { x = 0, y = 50 }, { x = 90, y = 20 }, { x = 200, y = 50 } }, color = "#0102fe" },
          { op = "clip_pop" } } },
        hit_regions = { { x = 0, y = 0, w = 200, h = 60, command = "qa.draw.hit" } } })
    d({ text_styles = { { line = 1, start_col = 1, end_col = 4, fg = "#fe0102", bg = "#003300", bold = true, italic = true } },
        gutter_marks = { { line = 1, icon = "Triangle", priority = 300 }, { line = 1, icon = "square", priority = -1 },
                         { line = 2, icon = "circle", color = "#0102fe" }, { line = 3, icon = "dot" } },
        inline_text = { { line = 1, text = "at the end" }, { line = 2, text = "within", eol = false, col = 3, bg = "#222222" } },
        code_lenses = { { line = 2, text = "QA drawn lens", command = "qa.draw.hit" }, { line = 3, text = "QA idle lens" } } })
  end)
  ctx.commands.add("qa.draw.hit", function()
    ctx.surface.clear("drawn")
    ctx.decorations.clear("notes/drawn.txt")
  end)
end })
"""


def flow_plugin_drawings(app: q.App) -> None:
    """A surface or a decoration a plugin gets wrong is refused with what is wrong
    with it; one with every kind of mark and drawing is shown, a click in the
    drawing runs its command, and clearing takes all of it away."""
    attempts = ", ".join(f"function() {code} end" for code, _ in DRAWN_WRONG)
    install_plugins(app, {"qa-drawer": DRAWER.replace("@ATTEMPTS@", attempts)})
    open_file(app, "notes/drawn.txt", "one line\ntwo lines\nthree\n")
    app.send("qa.draw.wrong")
    app.wait_until(lambda: bool(read_if_there(app, "qa-drawn.txt")), 20.0, "the attempts to be made")
    said = (read_if_there(app, "qa-drawn.txt") or "").splitlines()
    app.expect(len(said) == len(DRAWN_WRONG), "every attempt was answered", f"{len(said)}")
    for (code, why), answer in zip(DRAWN_WRONG, said):
        app.expect(why in answer, f"{code[:90]} is refused: {why}", answer)
    app.expect(not app.elements("button", prefix="button:lens/"), "and nothing of them is shown")
    step(app, "all refused", 0.2)

    app.send("qa.draw.right")
    if not app.wait_until(lambda: bool(app.elements("button", prefix="button:surface/")), 5.0,
                          f"the drawing ({[e['name'] for e in app.elements('button')]})"):
        return
    app.wait_until(lambda: bool(app.elements("button", "button:lens/QA drawn lens")), 5.0, "the lens")
    app.wait_until(lambda: _pixels(app, (254, 1, 2)) > 5000, 5.0, "the drawing's rectangle to be painted")
    app.expect(_pixels(app, (2, 254, 1)) > 50 and _pixels(app, (1, 2, 254)) > 50, "and its line and its polyline")
    step(app, "drawn", 0.4)
    app.click(*app.center(app.elements("button", prefix="button:surface/")[0]))
    app.wait_until(lambda: not app.elements("button", prefix="button:surface/")
                   and not app.elements("button", "button:lens/QA drawn lens"), 5.0, "the click to take it all away")
    step(app, "cleared", 0.3)


FILES_PLUGIN = """local ide = require("microide")
return ide.plugin({ id = "qa-files", capabilities = { fs = { read = "data", write = "data" } }, setup = function(ctx)
  ctx.commands.add("qa.files.try", function()
    local said = {}
    local function say(what, ...)
      local all = {}
      for i = 1, select("#", ...) do all[i] = tostring((select(i, ...))) end
      said[#said + 1] = what .. ": " .. table.concat(all, "|")
    end
    local root = ctx.workspace.project_root()
    say("root", root)
    say("exists", ctx.files.exists("README.md"), ctx.files.exists("no-such.txt"), ctx.files.exists("."))
    say("exists outside", ctx.files.exists("/etc/hostname"), ctx.files.exists("../outside.txt"))
    say("read outside", ctx.files.read_text("/etc/hostname"), ctx.files.read_text("qa-escape.txt"))
    say("read folder", ctx.files.read_text("."))
    say("read huge", ctx.files.read_text("qa-huge.txt"))
    say("write outside", ctx.files.write_text("../qa-outside.txt", "x"), ctx.files.write_text("qa-escape.txt", "x"))
    say("write huge", ctx.files.write_text("qa-too-much.txt", string.rep("x", 16 * 1024 * 1024 + 1)))
    say("write no folder", ctx.files.write_text("README.md/below.txt", "x"))
    local data = ctx.workspace.data_dir()
    say("data dir", ctx.files.write_text(data .. "/kept.txt", "kept"), ctx.files.read_text(data .. "/kept.txt"))
    local buffer = ctx.workspace.active_buffer()
    say("buffer", buffer.name, buffer.relative_path, buffer.line, buffer.column)
    say("edits none", ctx.editor.apply_edits({}))
    say("edits text", ctx.editor.apply_edits("x"))
    say("edits zero", ctx.editor.apply_edits({ edits = { { start_line = 0, start_col = 1, end_line = 1, end_col = 1, text = "x" } } }))
    local many = {}
    for i = 1, 100001 do many[i] = { start_line = 1, start_col = 1, end_line = 1, end_col = 1, text = "" } end
    say("edits many", ctx.editor.apply_edits({ edits = many }))
    say("cursor text", ctx.editor.set_cursor("x"))
    say("cursor zero", ctx.editor.set_cursor({ line = 0, col = 0 }))
    say("selection text", ctx.editor.set_selection("x"))
    say("selection zero", ctx.editor.set_selection({ start_line = 1 }))
    say("ghost text", ctx.editor.set_ghost_text("x"))
    say("ghost none", ctx.editor.set_ghost_text({ line = 1, col = 1 }))
    say("open none", ctx.workspace.open_file("no-such.txt"))
    say("open", ctx.workspace.open_file("notes/opened.txt", 3, 2))
    ctx.files.write_text("qa-files.txt", table.concat(said, "\\n") .. "\\n")
  end)
end })
"""


def flow_plugin_files_and_edits(app: q.App) -> None:
    """What a plugin may read, write and edit ends at the project and its own
    data folder, also through a link that leaves it, and at 16 MB; every edit
    that names no place is refused saying so, and changes nothing."""
    assert app.project is not None
    outside = app.project.parent / "outside.txt"
    outside.write_text("not yours\n")
    (app.project / "qa-escape.txt").symlink_to(outside)
    with (app.project / "qa-huge.txt").open("wb") as huge:
        huge.truncate(17 * 1024 * 1024)
    open_file(app, "notes/opened.txt", "one\ntwo\nthree\nfour\n")
    text = "alpha\nbeta\n"
    open_file(app, "notes/active.txt", text)
    app.click_text(2, 3)
    install_plugins(app, {"qa-files": FILES_PLUGIN})
    app.send("qa.files.try", "control")
    said = _said(app, "qa-files.txt")
    wanted = {
        "root": str(app.project), "exists": "true|false|true", "exists outside": "false|false", "read outside": "nil|nil",
        "read folder": "nil", "read huge": "nil", "write outside": "false|false", "write huge": "false",
        "write no folder": "false", "data dir": "true|kept", "buffer": "active.txt|notes/active.txt|2|3",
        "edits none": "requires edits, cursor, or selection", "edits text": "requires a spec table",
        "edits zero": "needs a 1-based start_line", "edits many": "exceeds the maximum edit count",
        "cursor text": "requires a position table", "cursor zero": "requires a 1-based line",
        "selection text": "requires a range table", "selection zero": "requires a 1-based range",
        "ghost text": "requires a spec table", "ghost none": "false|", "open": "true",
    }
    for what, answer in wanted.items():
        app.expect(answer in said.get(what, "no answer"), f"{what} gives {answer}", said.get(what, "no answer"))
    app.expect(outside.read_text() == "not yours\n" and not (app.project.parent / "qa-outside.txt").exists(),
               "nothing outside the project was written")
    for call in ("read_text", "write_text", "exists"):
        app.expect(any(f"denied files.{call}" in line for line in app.output("plugins.log") + app.output("plugins.error")),
                   f"a refused {call} is told")
    app.wait_until(lambda: app.buffer().get("path", "").endswith("opened.txt") and app.cursors() == [(3, 2)], 3.0,
                   f"open_file to go to its line ({app.buffer().get('path')} {app.cursors()})")
    app.send("open", "notes/active.txt")
    app.wait_until(lambda: app.text() == text, 3.0, "the edited-at buffer to be as it was")
    app.expect(not app.buffer().get("dirty"), "no refused edit made it dirty")
    app.check("plugin files")


KEYS_PLUGIN = """return { id = "qa-keys", setup = function(ctx)
  ctx.commands.add("qa.keys.hit", function() ctx.notify("info", "qa key hit") end)
  local function add(id, key, context)
    local ok, why = pcall(ctx.keybindings.add, { id = id, action = "qa.keys.hit", key = key, context = context })
    if not ok then ctx.log("refused " .. id .. ": " .. tostring(why)) end
  end
  add("taken", "Ctrl+S")
  add("nokey", "Ctrl+Nokey")
  add("where", "Ctrl+Alt+J", "nowhere")
  add("mine", "Ctrl+Alt+Y", "editor")
  add("twice", "Ctrl+Alt+Y")
end }
"""


def flow_plugin_keybindings(app: q.App) -> None:
    """A plugin's chord that is taken, that names no key or a place there is not
    is refused, saying so in the Plugin Log; the one that is free runs its command,
    where it says and nowhere else."""
    open_file(app, "notes/keys.txt", "one\n")
    install_plugins(app, {"qa-keys": KEYS_PLUGIN})
    log = app.output("plugins.log")
    for name, why in (("qa-keys.taken (Ctrl+S)", "save already uses it"), ("qa-keys.nokey (Ctrl+Nokey)", "it names no key"),
                      ("refused where", "context must be"), ("qa-keys.twice (Ctrl+Alt+Y)", "qa-keys.mine already uses it")):
        app.expect(any(name in line and why in line for line in log), f"{name} is refused: {why}", f"{log[-8:]}")

    def hits() -> int:
        return sum("qa key hit" in str(note) for note in recent_notifications(app))

    app.click_text(1, 1)
    app.key("ctrl+alt+y")
    app.wait_until(lambda: hits() == 1, 3.0, "the free chord to run the command")
    app.send("focus", "sidebar")
    app.key("ctrl+alt+y")
    app.settle(0.2)
    app.expect(hits() == 1, "outside its context the chord does nothing", f"{hits()}")


# Lua's string patterns: what each expression gives, its values joined by "|".
PATTERNS: tuple[tuple[str, str], ...] = (
    ('("a.b"):find(".", 1, true)', "2|2"), ('("hello"):find("l", -2)', "4|4"), ('("hello"):find("l", -99)', "3|3"),
    ('("hello"):find("xyz")', "nil"), ('("hello"):find("", 10)', "nil"),
    ('("key = value"):match("^(%w+)%s*=%s*(%w+)$")', "key|value"), ('("THE (quick) fox"):find("%((%a+)%)")', "5|11|quick"),
    ('("abc"):match("()b()")', "2|3"), ('("hello hello"):match("(h%a+) %1")', "hello"), ('("hello help"):match("(h%a+) %1")', "nil"),
    ('("THE cat"):gsub("%f[%a]%a+", string.lower)', "the cat|2"), ('("f(a(b)c)d"):match("%b()")', "(a(b)c)"),
    ('("abc"):gsub("%w", "%0%0")', "aabbcc|3"), ('("abc"):gsub("(a)(b)", "%2%1%%")', "ba%c|1"),
    ('("abc"):gsub("b", { b = "X" })', "aXc|1"), ('("abc"):gsub("b", { b = false })', "abc|1"),
    ('("abc"):gsub("b", function() end)', "abc|1"), ('("abc"):gsub("", "-")', "-a-b-c-|4"),
    ('("abc"):gsub("b", "x", 0)', "abc|0"), ('("x y z"):gsub("%s", "", 1)', "xy z|1"), ('("abab"):gsub("^a", "x")', "xbab|1"),
    ('("ab"):gsub("()b", "%1")', "a2|1"), ('("a\\t\\1"):gsub("%c", "C")', "aCC|2"), ('("aB"):match("%u")', "B"),
    ('("a.b"):match("%p")', "."), ('("zzff0"):match("%x+")', "ff0"), ('("  ab"):match("%g+")', "ab"),
    ('("12ab"):match("%D+")', "ab"), ('("ABcd"):match("%l+")', "cd"), ('(" cd ef"):match("[^%s]+")', "cd"),
    ('("xxabcd"):match("[a-c]+")', "abc"), ('("a]"):match("[]]")', "]"), ('("<a><b>"):match("<.->")', "<a>"),
    ('("color"):match("colou?r")', "color"), ('("aaa"):match("a*")', "aaa"),
    ('("x"):find("[a")', "missing ']'"), ('("x"):find("%")', "ends with '%'"), ('("a"):find("(a")', "unfinished capture"),
    ('("a"):match("a)")', "invalid pattern capture"), ('("a"):find("%1")', "invalid capture index"),
    ('("a"):find("%b")', "'%b'"), ('("a"):find("%f")', "missing '[' after '%f'"),
    ('("a"):gsub("a", "%2")', "invalid capture index"), ('("a"):gsub("a", "%x")', "invalid use of '%'"),
    ('("a"):gsub("a", function() return {} end)', "invalid replacement value (a table)"),
    ('("a"):gsub("a")', "string/function/table expected"), ('("a"):find(("()"):rep(40))', "too many captures"),
)


def flow_plugin_patterns(app: q.App) -> None:
    """Lua's string patterns in a plugin are the host's own, which it can stop:
    each gives what Lua's gives, and a wrong pattern raises what is wrong."""
    cases = ", ".join(f"function() return {code} end" for code, _ in PATTERNS)
    install_plugins(app, {"qa-patterns": f"""local ide = require("microide")
local function joined(ok, ...)
  local all = {{}}
  for i = 1, select("#", ...) do all[i] = tostring((select(i, ...))) end
  return table.concat(all, "|")
end
return ide.plugin({{ id = "qa-patterns", setup = function(ctx)
  local said = {{}}
  for i, case in ipairs({{ {cases} }}) do said[i] = joined(pcall(case)) end
  local each = {{}}
  for word in ("a,b,,c"):gmatch("[^,]+") do each[#each + 1] = word end
  said[#said + 1] = table.concat(each, ";")
  ctx.files.write_text("qa-patterns.txt", table.concat(said, "\\n") .. "\\n")
end }})
"""})
    app.wait_until(lambda: bool(read_if_there(app, "qa-patterns.txt")), 5.0, "the plugin to have tried them")
    said = (read_if_there(app, "qa-patterns.txt") or "").splitlines()
    app.expect(len(said) == len(PATTERNS) + 1 and said[-1] == "a;b;c", "every pattern was tried", f"{len(said)} {said[-1:]}")
    for (code, wanted), answer in zip(PATTERNS, said):
        app.expect(wanted == answer or (" " in wanted or "'" in wanted) and wanted in answer, f"{code} gives {wanted}", answer)


# A syntax file with something wrong in it, and what the reload says of it.
SYNTAX_WRONG: tuple[tuple[str, str], ...] = (
    ("return {", "failed to load syntax definition"), ("return nothing.at_all", "failed to evaluate syntax definition"),
    ("return 5", "must return a table or array of tables"), ("return {}", "must return a table or array of tables"),
    ("return { 5 }", "must contain only tables"), ("return { { filetype = {} } }", "filetype must be a string"),
    ('return { filetype = "" }', "filetype must not be empty"),
    ('return { filetype = "w", files = true }', "files must be a string or array of strings"),
    ('return { filetype = "w", files = { {} } }', "files entries must be strings"),
    ('return { filetype = "w", files = "x" }', "rules must be an array of rule tables"),
    ('return { filetype = "w", files = "x", rules = {} }', "rules must not be empty"),
    ('return { filetype = "w", files = "x", rules = { 5 } }', "rules entries must be rule tables"),
    ('return { filetype = "w", files = "x", rules = { {} } }', "group must be a string"),
    ('return { filetype = "w", files = "x", rules = { { group = "g" } } }', "either pattern or start/end"),
    ('return { filetype = "w", files = "x", rules = { { group = "g", pattern = "x", start = "y" } } }', "either pattern or start/end"),
    ('return { filetype = "w", files = "x", rules = { { group = "g", start = "y" } } }', "both start and end"),
    ('return { filetype = "w", rules = { { group = "g", pattern = "x" } } }', "must declare files or headers"),
    ('local r = { group = "g", pattern = "x" } for i = 1, 200 do r = { group = "g", start = "a", ["end"] = "b", rules = { r } } end '
     'return { filetype = "w", files = "x", rules = { r } }', "nested too deeply"),
    ('return { filetype = "w", files = { "(" }, rules = { { group = "g", pattern = "x" } } }', "invalid syntax filename matcher"),
    ('return { filetype = "w", files = "x", rules = { { group = "g", pattern = "(" } } }', "invalid syntax pattern"),
    ('return { filetype = "w", files = "x", rules = { { group = "g", start = "(", ["end"] = "x" } } }', "invalid syntax region start"),
)

SYNTAX_RIGHT = """return {
  { filetype = "qafirst", files = "\\\\.qafirst$", headers = { "^#!qafirst" }, rules = {
    { group = "keyword", pattern = "\\\\bword\\\\b" },
    { group = "comment", start = "<<", ["end"] = ">>", skip = "!>>", limit_group = "todo", rules = { { group = "todo", pattern = "TODO" } } } } },
  { filetype = "qasecond", files = { "\\\\.qasecond$" }, rules = { { group = "keyword", pattern = "word" } } },
}
"""


def flow_plugin_syntax_files(app: q.App) -> None:
    """A syntax file a plugin gets wrong is named with what is wrong, and costs
    the right one beside it nothing: its two languages claim their files by name
    and by first line."""
    folder = app.work / "config" / "microide" / "plugins" / "qa-colours" / "syntax"
    folder.mkdir(parents=True)
    (folder / "right.lua").write_text(SYNTAX_RIGHT)
    for number, (source, _) in enumerate(SYNTAX_WRONG):
        (folder / f"wrong{number:02}.lua").write_text(source + "\n")
    summary = install_plugins(app, {"qa-colours": 'return { id = "qa-colours" }'})
    app.expect(f"with {len(SYNTAX_WRONG)} syntax errors" in summary, "every wrong file is counted", summary)
    for number, (source, why) in enumerate(SYNTAX_WRONG):
        def told(number: int = number, why: str = why) -> bool:
            return any(why in line for line in app.output("plugins.error"))
        app.wait_until(told, 5.0, f"{source[:70]!r} to be told: {why}")
    for name, text, language in (("a.qafirst", "word <<TODO !>> on>> word\n", "qafirst"), ("a.qasecond", "word\n", "qasecond"),
                                 ("by-header", "#!qafirst\nword\n", "qafirst")):
        open_file(app, f"colours/{name}", text)
        app.wait_until(lambda language=language: app.buffer().get("language") == language, 5.0,
                       f"{name} to be {language} ({app.buffer().get('language')})")
        step(app, name, 0.2)
    for path in folder.glob("wrong*.lua"):
        path.unlink()
    summary = install_plugins(app, {"qa-colours": 'return { id = "qa-colours" }'})
    app.expect("syntax error" not in summary, "the wrong ones gone, nothing is left to say", summary)


FLOWS: dict[str, Callable[[q.App], None]] = {
    "plugin-unloadable": flow_plugin_unloadable,
    "plugin-wrong-answers": flow_plugin_wrong_answers,
    "plugin-drawings": flow_plugin_drawings,
    "plugin-files-edits": flow_plugin_files_and_edits,
    "plugin-keybindings": flow_plugin_keybindings,
    "plugin-patterns": flow_plugin_patterns,
    "plugin-syntax-files": flow_plugin_syntax_files,
}
