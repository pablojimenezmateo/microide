# Plugin Guide

Purpose: define the durable plugin-extension rules for `microide`.

## Quick Scan

- Plugins extend the host through narrow, host-owned registries and services.
- Built-in editor, compare, merge, search, git, and terminal workflows remain host-owned.
- Plugins contribute data, commands, providers, or structured actions; they do not take over frame composition or raw shell internals.
- Add new plugin-facing seams only when a real plugin needs them.
- Prefer simple lifecycle and execution rules over speculative plugin infrastructure.

## What Plugins May Contribute

Plugins may contribute capabilities such as:

- commands (may return a string to surface as host command-prompt feedback)
- sidebar providers (flat lists or **tree views** — see below)
- language providers: go-to-definition (`ctx.definition.add`), find references
  (`ctx.references.add`), signature help (`ctx.signature_help.add`), and document
  symbols / outline (`ctx.document_symbols.add`) — see below
- diagnostics
- editor decorations via `ctx.decorations.set(path, {...})` / `ctx.decorations.clear(path?)`
  (see below)
- host-owned buffer edits via `ctx.editor.apply_edits{ ... }` plus the
  `ctx.editor.set_cursor` / `ctx.editor.set_selection` wrappers (see below)
- reactive editor events (`on_buffer_change`, `on_cursor_move`,
  `on_selection_change`, `on_buffer_close`) — debounced lifecycle callbacks
  (see below)
- content surfaces (charts / previews) via `ctx.surface.set(id, {...})` /
  `ctx.surface.clear(id)` (see below)
- hover providers
- transient notifications via `microide.notify(level, message)` (host-owned toast
  surface; `level` is info/warning/error)
- settings metadata
- status items (rich: `icon`, `tone`, click `command`, `progress` — see below)
- file-icon themes via `ctx.file_icons.add{ id, rules = {...} }` (see below)
- formatters
- save participants
- completions
- code actions
- language servers via `ctx.lsp.add{ id, command, ... }`. Declare the languages
  served with `language_ids = { "c", "c++", "objective-c" }` (a single
  `language_id` string is also accepted and folds into a one-element list). All
  ids in one registration share a **single** subprocess via `LspManager`
  aliasing, so e.g. one clangd serves C/C++/Objective-C. The host sends each
  file's detected filetype as the LSP `languageId`. Optional `initialization_options`
  and `settings` are JSON-string fields forwarded to the server.
  `${workspaceFolder}` in the command is the project the server starts for, as the
  machine that runs it sees it. Where the server may live in several places, give
  `commands = { argv, argv, ... }` instead of `command`, plus an `install_hint`:
  the host starts the first whose program exists **where the server runs and when
  it starts** (a program with a `/` must be executable, a leading `~/` is that
  machine's home, a bare name is looked up on PATH), and with none writes the hint
  to the LSP log and stops. A non-empty `process.allow` must name the program of
  every entry. Resolve nothing in `setup` against the open project
  (`ctx.files.exists`, `ctx.workspace.project_root()`): that is the editor's side,
  not the host's, and a remote project's server runs on the host. Never fall back
  to fetching a server (`npx --yes ...`): say what to install.
- test providers
- syntax data and related assets that the host knows how to load
- **Editor language contract data** via Lua tables merged by
  `WorkspaceLanguageContract` (pairs, comment markers, indent hints, snippet
  definitions). These tables only feed the host contract; they do not register
  commands or render surfaces.

The exact mechanism should remain host-owned and registry-first.

## Menu entries and keybindings (`ctx.menus.add`, `ctx.keybindings.add`)

`ctx.menus.add { id, menu, action, label, accelerator?, separator_before? }` puts a
row at the end of a menu-bar menu. `menu` names one of the menus on the bar, in any
case: File, Edit, View, Go, Git, Terminal, Debug or Help. Any other name is a
registration error (the call raises, naming it) -- there is no Tools menu.

`ctx.keybindings.add { id, action, key, context? }` binds a chord. `context` is
global (the default), editor, sidebar or terminal; any other is a registration
error. A chord a built-in (or an earlier plugin) already holds in an overlapping
context, or one that names no key, is skipped with a line in the Plugin Log, so Help and Settings never advertise a binding that cannot fire: pick a
free chord (the `keybindings` control query lists the taken ones).

## Editor decorations (`ctx.decorations`)

Plugins publish per-file editor decorations that the host renders. Like
diagnostics, a publish **replaces** the owner's full decoration set for that
file, and the host owns all drawing — plugins emit data only. Data flows through
`PluginDecorationStore` (mirrors `DiagnosticsStore`) and is resolved per visible
row by the view-model layer, so thousands of decorations across a file cost only
the visible rows per frame. Lines and columns are **1-based**; `end_col` is
exclusive.

```lua
ctx.decorations.set("src/main.cpp", {
  text_styles = {
    -- recolor / background / underline a byte range on one line
    { line = 10, start_col = 5, end_col = 9, fg = "#c8a26d", underline = true },
    -- whole-line background (e.g. an error-lens band); columns are ignored
    { line = 12, whole_line = true, bg = "#3a1f1f40" },
  },
  gutter_marks = {
    -- icon is one of: dot, circle, diamond, triangle, bookmark, check, dash
    { line = 12, icon = "bookmark", color = "#ffcc00", priority = 5 },
  },
  inline_text = {  -- virtual text: after the line (Error Lens message, blame) or inside it
    { line = 12, text = "  TODO: revisit", color = "#7f8c8d", eol = true },
    { line = 14, text = "count: ", color = "#7f8c8d", eol = false, col = 9 },
  },
  code_lenses = {  -- clickable end-of-line affordance dispatching a command
    { line = 1, text = "2 references", command = "refs.show" },
  },
})
ctx.decorations.clear("src/main.cpp")  -- or clear() to drop all of this plugin's
```

Colors are `#rrggbb` or `#rrggbbaa`. `fg` recolors the syntax runs that intersect
the range (bracket-pair coloring, rainbow, semantic tokens); `bg` is a fill
layered above selection so a translucent author color blends; `underline`/`strike`
draw lines; `bold`/`italic` are reserved style flags. The text-style render path
stays allocation-free and materializes no strings.

The host's own LSP integration reuses this exact recolor path: when a language
server advertises `semanticTokens`, `LspService` requests `textDocument/
semanticTokens/full`, maps each token's server-legend type to the theme's syntax
palette, and publishes the resulting `fg`-recolor text styles into the same
`PluginDecorationStore` under the reserved owner `lsp:semantic` (so plugin and
LSP decorations coexist without a parallel mechanism). Tokens it has no distinct
theme color for (variables, functions, parameters) are left to lexical
highlighting. Colors refresh on document open and bulk edits; a debounced
per-keystroke refresh is a follow-up.

`inline_text` paints virtual text past a line's last glyph (`eol = true`, the
default: Error Lens messages, blame) or before the character at `col`
(`eol = false`: parameter and type hints). Text inside a line takes whole cells
and moves what follows it, and with word wrap on the rows wrap around it. Its
optional `bg` draws a band behind the text, and `color` defaults to the
disabled-text tone. Suggestions at the caret have their own seam,
`ctx.editor.set_ghost_text` (see "Ghost-text inline suggestions" below).
`code_lenses` paint a
clickable affordance at end of line in the accent color; clicking one dispatches
its `command` through the normal command path (`ctx.commands.add` handlers and
built-in actions alike), so a lens can re-publish to update its own label. With the
`plugins.code_lens_above` setting on (Phase E2), code lenses instead render as an
inert inset strip **above** their line (reusing the `EditorRowYLayout` gap
machinery, so the row is pushed down and the caret/selection skip the strip); the
end-of-line affordance is suppressed and a click in the strip dispatches the same
`command` (resolved gap-aware via `editor::ResolveInsetClick`). Both
kinds render once per logical line on its first visual row; the painted rect and
the click hit-test share one geometry helper (`editor::BuildEolDecorationSegments`)
so a click always lands where the affordance was drawn. See the
`plugins/eol-annotations` dogfood plugin for a worked example of both.

## Host-owned buffer edits (`ctx.editor`)

Plugins do not touch editor buffers directly. Instead they submit a structured
edit request that the host validates, clamps, and applies through the real
viewport edit/undo primitives — so a plugin edit is bounds-checked, grouped into a
single undo step, and redraws like any other edit. Lines and columns are
**1-based**; `end_col` is exclusive (the same convention as decorations).

```lua
-- All edits apply atomically as ONE undo step. Returns true, or (false, reason).
local ok, err = ctx.editor.apply_edits({
  path = "src/main.cpp",        -- optional; omit/"" => the active editable buffer
  edits = {
    { start_line = 10, start_col = 5, end_line = 10, end_col = 9, text = "const" },
    { start_line = 12, start_col = 1, end_line = 12, end_col = 1, text = "// " },
  },
  cursor = { line = 12, col = 4 },                       -- optional, applied after edits
  selection = { start_line = 10, start_col = 5, end_line = 10, end_col = 10 }, -- optional
})
ctx.editor.set_cursor({ line = 3, col = 1 })             -- sugar for an empty-edit move
ctx.editor.set_selection({ start_line = 3, start_col = 1, end_line = 3, end_col = 8 })
```

The host applies edits highest-position-first so earlier offsets stay valid, then
moves the caret / sets the selection. A named `path` must be an already-open
editor buffer (v1 never edits files on disk, so undo stays coherent); an unopened
path returns `(false, …)`. The list applies whole or not at all: an entry that is
not a table, or lacks one of the four positions, returns `(false, …)` and changes
nothing. From an async hook the edit is checked again when it reaches the host,
and dropped, with a line in the Plugin Log, if anything but the hook's own earlier
edits changed the buffer it names after the hook was called. This is the primitive a code-action command handler
calls to apply a fix (ESLint `--fix`, a spell-check correction): the action's
`command` runs, and its handler issues `ctx.editor.apply_edits`. Prefer this over
`save_participants` for **ranged, undoable** edits — `save_participants` is a
whole-document transform applied at save time and records no undo entry.

### Ghost-text inline suggestions (`ctx.editor.set_ghost_text`)

A plugin can paint a transient, dimmed suggestion **at the caret** — the
inline-completion affordance a Copilot/Codeium/Tabnine bridge needs. This is a
host-owned *rendering* seam, not an AI feature: the host ships no provider, model,
or chat; the plugin computes the suggestion text however it likes (typically
`ctx.process.run` to a CLI or a network call) and hands the host a string to render.

```lua
ctx.editor.set_ghost_text({
  anchor = { line = 5, col = 10 },  -- 1-based caret position; 0/omitted => live caret
  text = "completion tail\nand a second line",  -- '\n'-separated, multi-line
  path = "src/main.cpp",            -- optional; omit/"" => the active editable buffer
})
ctx.editor.clear_ghost_text()
```

The first line renders mid-line at the caret in `theme.text_muted` — no
phantom-column-shift, because it begins exactly where the caret is; continuation
lines occupy a single below-row gap (the same `EditorRowYLayout` gap machinery code
lenses use, so real rows push down and caret/selection/click geometry stay in sync).
Ghost text is **single-owner / last-writer-wins** and only ever decorates the
focused editable buffer (an empty `path` targets it; a named `path` must match it).
The host owns the lifecycle: **Tab** accepts (inserting the suggestion as one
grouped-undo edit), **Esc** dismisses, and the host auto-invalidates a stale
suggestion on caret move, buffer edit, or focus change. The whole path is gated by
the `plugins.ghost_text` setting (**default off**) and is **zero-cost when unused** —
no state is allocated until a plugin publishes while the setting is on.

## Reactive editor events

In addition to the load-time `on_buffer_open` / `on_buffer_save` hooks, a plugin
table may declare debounced reactive callbacks. The host samples the active
editable buffer once per input batch and coalesces a burst of activity into a
single trailing-debounced callback (≈150 ms after it settles), so typing never
stalls. These are **zero-cost when unused**: a project with no subscribing plugin
never arms the sampler.

```lua
return ide.plugin({
  id = "reactor",
  on_buffer_change = function(ctx, buffer, change)
    -- change.start_line / change.end_line are a 1-based changed-line hint.
  end,
  on_cursor_move = function(ctx, buffer, pos)       -- pos = { line, col } (1-based)
  end,
  on_selection_change = function(ctx, buffer, sel)  -- sel = {start_line,start_col,end_line,end_col} or nil
  end,
  on_buffer_close = function(ctx, buffer) end,      -- fires immediately, not debounced
})
```

These pair naturally with `ctx.decorations` and `ctx.editor`: an Error-Lens-style
plugin re-publishes decorations from `on_buffer_change`; a paired-edit plugin
issues `ctx.editor.apply_edits` from one.

## Tree sidebars (`ctx.sidebar.add`)

A sidebar `snapshot` may return a **flattened tree** instead of a flat list. Each
returned row is still a `{ label, detail, path, line, column }` item and may add:

- `id` — stable node id (string), passed back to `on_toggle`/`on_confirm`
- `depth` — indentation depth (integer ≥ 0; 0 = root)
- `collapsible` — `true` to draw a host-owned disclosure twisty
- `collapsed` — current state of a collapsible row

The host owns all drawing (indentation + twisty) and routing. The **plugin owns
the expand/collapse state**: clicking a twisty (or pressing Right/Left/Space on a
collapsible row) calls the provider's optional `on_toggle(item)` callback, after
which the host re-runs `snapshot` to pull the reshaped visible rows. Plain lists
(no `depth`/`collapsible`) render exactly as before. Confirming a row
(Enter/click on the label) still routes through `on_confirm` / opens `path`.

```lua
ctx.sidebar.add({
  id = "symbols", label = "Symbols",
  snapshot = function() return {
    { id = "g1", label = "Types", depth = 0, collapsible = true, collapsed = false },
    { label = "Widget", detail = "class", depth = 1, path = "src/widget.lua", line = 4 },
  } end,
  on_toggle = function(item) --[[ flip your own state for item.id ]] end,
  on_confirm = function(item) ctx.workspace.open_file(item.path, item.line) end,
})
```

## Language providers (`ctx.definition`, `ctx.references`, `ctx.signature_help`, `ctx.document_symbols`)

Plugin-native language intelligence that the host wires into existing surfaces.
Each registration requires `id`, `language_id`, and a `provide` function; the host
queries every provider matching the active buffer's detected filetype. A non-empty
plugin result short-circuits the built-in LSP path (mirroring completions / code
actions). All line/column values are **1-based**.

**The buffer a provider receives is the live buffer.** Every provider query —
these four, `ctx.hover`, `ctx.completion` and `ctx.code_actions` — hands its
`provide` a buffer table (`path`, `relative_path`, and for hover `name`) with the
buffer's text as of the query, unsaved edits included (VS Code's `TextDocument`):
`buffer:text()` is the whole text, the lines joined with the document's line
ending; `buffer:line(n)` is line `n` without its ending (nil past the end);
`buffer:line_count()` is the number of lines. Read these, not
`ctx.files.read_text(buffer.path)`, which reads the saved file and so describes
other lines once the buffer has been edited. The host copies the text once per
edit, and only for a language some provider of the query's kind serves.
`trigger_characters` (completion, signature help) is a string (`".>"`) or a list
(`{ ".", ">" }`). A completion `provide` gets the character that asked as its
third argument, or `""` when none did. A `provide` that raises is reported once
in Plugin Errors.

- `ctx.definition.add{ id, language_id, provide = function(buffer, position) }` →
  returns an array of `{ path, line, column }`; the host opens the first target.
- `ctx.references.add{ id, language_id, provide = function(buffer, position, include_declaration) }`
  → returns an array of `{ path, line, column }`; rendered into the References
  output channel with file:line context.
- `ctx.signature_help.add{ id, language_id, provide = function(buffer, position) }`
  → returns `{ active_signature, signatures = { { label, documentation,
  active_parameter, parameters = { { label, documentation }, ... } } } }`. The
  `signature-help` command (default `Ctrl+Shift+Space`) renders the active
  signature in a caret-anchored popup; the active parameter and docs form the
  supporting block. Typing one of the provider's `trigger_characters` (a string,
  default `"(,"`) opens the popup too (`editor.parameterHints`); while it is up
  every keystroke re-asks the provider, and `)` closes it. It also closes on
  Escape or a caret move that is not typing.
- `ctx.document_symbols.add{ id, language_id, provide = function(buffer) }` →
  returns a nested array of `{ name, detail, kind, line, column, children = {...} }`.
  The built-in **Outline** sidebar view (`sidebar-show outline`, default
  `Ctrl+Alt+O`) flattens the tree into an indented, host-drawn list; confirming a
  row navigates the active editor to the symbol (host-bounded depth/count).

All plugin-supplied tables are bounded before allocation; oversize input is
truncated, never trusted. These providers emit data only — the host owns
navigation, the output channel, the signature popup, and the outline surface.

## Editor language contract tables (`ctx.brackets`, `ctx.comments`, `ctx.indents`, `ctx.snippets`)

Plugins register these from `init.lua` using the same `ctx.<surface>.add(...)`
pattern as other contribution modules (`PluginLuaContextInterop.cpp`).
Registration is parsed in `PluginRegistrationParsers.cpp` and stored on
`PluginHost` until teardown on reload.

### `ctx.brackets.add { … }`

Required: `language_id` (string).

Arrays of UTF-8 string pairs `{ open, close }` (each pair is a two-element Lua
array):

- `pairs` → language bracket pairs (matching / folding consumption as implemented)
- `auto_close` → auto-close / skip-over-close pairs
- `surround` → surround-selection pairs

Omitting an array means “no contribution” for that sub-field.

### `ctx.comments.add { … }`

Required: `language_id`.

Optional string fields — any mixture may be present:

- `line` — line-comment leader (e.g. `//`)
- `block_open` / `block_close` — block comment delimiters

### `ctx.indents.add { … }`

Required: `language_id`.

Optional arrays of strings:

- `indent_after_open` — suffix tokens on the **previous** logical line that trigger
  an extra indent unit on newline (host matches trimmed line endings)
- `dedent_on_close` — typed characters that trigger dedent-on-close on
  indent-only lines (see smart-indent implementation)

### `ctx.snippets.add { … }`

Required: `id`, `language_id`, `prefix`, `body` (all strings). Optional `label`.

The host forms the stable snippet id as `<plugin_id>.<id>` for merges and
`editor.snippets.user_disabled` filtering. Snippet **bodies** are stored in the
resolved `LanguageContract` and fully expandable: they surface in the completion
list (`is_snippet`) and in the Insert-Snippet overlay, and pressing **Tab** after
typing a snippet's `prefix` (with no active snippet session) expands it in place
via `SnippetAssist::TryPrefixExpansion` — an ambiguous or non-matching
prefix falls through to a literal tab. Tabstop / placeholder / choice navigation
(`$1`, `${1:default}`, `${1|a,b|}`) is handled by `editor::SnippetEngine`.

After changes to these tables, the workspace refreshes `WorkspaceLanguageContract`
and reapplies `LanguageContractView` to open editor tabs (same revision path as
plugin reload).

## Presentation contributions (`ctx.themes`, `ctx.file_icons`, rich status items)

These Phase D surfaces are **data-only**: the plugin emits values, the host owns
all drawing. They are parsed in `PluginPresentationRegistrationParsers` and synced
into host-owned registries by `WorkspaceShell::RebuildPresentationRegistries()` on
plugin load/reload (parallel to `RebuildPhase4Registries`).

### Colour themes are not a plugin surface

A plugin does not ship colour themes. A theme is a complete `.theme` file in the
user's themes folder (`$XDG_CONFIG_HOME/microide/themes/`, see
`dev-docs/design/themes.md`); the host reads it, refuses an incomplete one, and
owns every colour it paints. `ctx.themes.add` was removed: a plugin that still
calls it gets a load error that says so.

### `ctx.file_icons.add { id, rules = { … } }`

Maps files to a built-in gutter-icon shape + colour, drawn in the file-tree
leading slot. Each rule is `{ ext = "csv", icon = "diamond", color = "#80c080" }`
(extension match) or `{ name = "Makefile", icon = "square", color = "#888" }`
(exact filename match). `icon` is a name from the built-in vocabulary
(`dot`/`circle`/`diamond`/`triangle`/`bookmark`/`check`/`dash`/`square`);
unknown names are dropped. Filename rules win over extension rules, and plugin
rules win over the host's built-in extension defaults. No raster icons yet — those
arrive with the Phase E texture cache.

### Rich status items (`ctx.status.add` / `ctx.status.update`)

Status items (rendered in the breadcrumb) accept, in addition to `text`/`tooltip`/
`alignment`/`priority`: `icon` (a gutter-icon name drawn leading), `tone`
(`default`/`info`/`warning`/`error`, tints the background), `command` (a command
run on click via the normal command path), and `progress` (`< 0` = no bar, else a
`[0, 1]` sub-bar). `ctx.status.update(id, { … })` mutates any of `text`, `tooltip`,
`icon`, `tone`, `progress` live.

## Tools and leaving a project (`ctx.process`)

A call may wait up to two minutes for its tools. Leaving the project or quitting ends
the tool that runs and the call that waits for it: `ctx.process.run` raises, and starts
nothing more. The hooks that run on the way out (`on_project_close`, `shutdown`) have two
seconds for their tools. What a plugin published stays with a project while another one
is in front, and goes once the plugin is no longer loaded.

## Content surfaces (`ctx.surface.set` / `ctx.surface.clear`)

Phase E lets a plugin emit a whole **rendered content surface** — a chart, a REST
response view, a markdown/mermaid preview — that the host draws. As everywhere
else, the plugin emits **data only**; the host owns all drawing, caching, clipping,
and hit-testing. The core never opens a socket or fetches a URL: a markdown/mermaid
plugin runs its CLI in its own sandboxed subprocess (`ctx.process.run_async`, the
`network` capability) and hands the host the resulting **local** bytes.

`ctx.surface.set(id, spec)` is a single atomic publish (it replaces the whole
surface for that id). `spec` carries exactly one body:

- `display_list = { width, height, ops = { … } }` — a flat op buffer the host
  replays. Ops: `{op="rect", x,y,w,h, color}`, `{op="line", x1,y1,x2,y2, color}`,
  `{op="polyline", points={{x,y},…}, color}`, `{op="text", x,y, text, color}`,
  `{op="clip_push", x,y,w,h}` / `{op="clip_pop"}`. Coordinates are content-local.
- `raster = { format = "png"|"rgba8", bytes, width, height }` — encoded image
  (PNG/JPEG, decoded off-thread) or raw RGBA8. Pixels live in the host's
  `SurfaceTextureCache`, keyed by content hash, LRU-evicted by a VRAM budget.

Optional fields: `title`, `preview = "bottom"|"side"` (open it as a panel preview),
`hit_regions = { { x,y,w,h, command } … }` (a click runs `command` through the
normal command path — no bespoke callback), and `anchor = { path, line }` (render
it as an inline inset; see below). `ctx.surface.clear(id)` removes it.

The bottom-panel preview is host-scrolled: an overflowing surface gets wheel
scrolling and a scrollbar, and clicks/cursor map through the scroll offset into
content-local coordinates before hit-region resolution (overlapping regions:
last-published wins). Hit regions are content-local and only dispatch in the
panel preview; inline anchored insets stay inert by design.

A published picture stays usable: the host keeps its bytes (up to 64 MiB for all pictures, those shown
last first) and loads it again when its texture was evicted or the render device was lost.

All inputs are bounded before allocation (op/point/text/raster caps); oversize or
malformed input is rejected, never clamped. The display-list op-buffer and the
PNG decoder each have a libFuzzer target (`PluginDisplayListParseFuzz`,
`SurfaceRasterDecodeFuzz`).

**Inline insets are experimental and off by default.** With `plugins.inline_surfaces`
enabled, an anchored surface renders as an inert vertical gap below its anchor
line; with `plugins.code_lens_above` enabled, code lenses render as an inert strip
above their line. Both gap kinds are inert (the caret skips them, a selection
cannot enter them) and every row→y lookup — render, caret, selection, **and the
click/hit-test input paths** (`editor::ResolveInsetClick`) — goes through the single
`editor::EditorRowYLayout` mapping, so a click below an inset lands on the correct
logical line and with both settings off the editor geometry is byte-for-byte
unchanged. The one remaining follow-up for this gated path is the gutter
comment-marker and inline-blame overlays, which still paint at the legacy row y
(visually offset only when an inset gap sits above them with the flag on); the
core caret/selection/click geometry is fully gap-aware.

## What Must Remain Host-Owned

- frame composition and render order
- window chrome, menus, prompts, overlays, and panel presentation
- core editor model behavior
- built-in compare and merge flows
- built-in search, git, and terminal workflows
- redraw invalidation and performance policy
- workspace persistence and top-level project state ownership (routed through `PersistenceService` and the typed record format only)
- Lua runtime lifecycle (`lua_State*` create/suspend/destroy and protected-call error capture); this lives in `plugin/LuaRuntime` and no extension-surface module holds a raw `lua_State*`

Do not expose `WorkspaceShell` wholesale to plugins.

## API Design Principles

- Prefer stable contribution records over callback soup.
- Model the capability directly. If a plugin needs a sidebar provider, expose sidebar registration; do not hand out a large shell object.
- Keep plugin APIs explicit about ownership, sync or async behavior, and failure cases.
- Favor host validation and host rendering so plugins cannot silently corrupt shell behavior.

## Lifecycle And Reload

- Plugin discovery, runtime ownership, and reload behavior belong to the host.
- Plugins load only from `~/.config/microide/plugins/<plugin-id>/init.lua`. Project-local
  `.microide/plugins/` directories and in-tree repo `plugins/` directories are not scanned
  automatically; copy or symlink dogfood examples into the user config directory instead.
- The host should own asset watching and reload bookkeeping.
- Plugin lifecycle hooks should stay simple and predictable.
- If reload is supported, define what state is preserved, what state is rebuilt, and what side effects are replayed.
- Per-plugin enable/disable is host-owned: disabled plugin ids persist in user config
  (`PersistedUserConfigState::disabled_plugin_ids`) and are applied via
  `PluginHost::SetDisabledPlugins` before each reload. Disabled plugins load only far
  enough to learn their id (so the Settings "Plugins" pane can list and re-enable them),
  then skip setup and lifecycle entirely.

## Sync And Async Policy

- Default to synchronous plugin APIs when the work is short and deterministic.
- Add async execution only for real workloads that would otherwise block typing, redraw, or startup.
- When async work exists, the host should own task lifetime, wakeup, and result delivery.
- Avoid speculative background APIs that widen the contract without current need.

## Stability Expectations

- Narrow contracts are easier to preserve than broad object access.
- If a plugin requirement reveals a bad host boundary, fix the host boundary rather than layering a compatibility escape hatch around it.
- Dogfood new seams with repo-owned plugins before widening them further.
- Keep plugin translation units modular and focused. The 2026-04-29 cleanup decomposed `PluginHost` into a runtime core plus per-surface modules (`PluginCommandRegistry`, `PluginSidebarRegistry`, `PluginSyntaxRegistry`, `PluginDiagnosticsRegistry`, `PluginHoverRegistry`, `PluginProviderRegistry`, `PluginLifecycle`); do not re-merge those concerns or grow any single `src/plugin/*.cpp` translation unit beyond 800 lines.
