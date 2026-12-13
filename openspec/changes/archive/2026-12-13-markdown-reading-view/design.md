# Design

## Context

See `proposal.md` for the motivation. What exists and what constrains the
approach:

- **One Markdown renderer, for hovers.** `MarkdownRenderer`
  (`workspace/lsp/MarkdownRuns.{h,cpp}`, about 700 lines) turns server Markdown
  into `MarkdownText`: one text buffer, styled runs and lines. It handles
  headings, emphasis, code spans, fences coloured by the editor tokenizer,
  hard breaks and backslash escapes. A list item only starts a new line, links
  are plain text, and there are no quotes, tables or images.
  `render/MarkdownHoverCard` lays its output out for the hover popup.
- **Non-document tabs.** `TabEntry::Kind` is `Editor`, `Compare`, `Merge`,
  `Settings`, `Shortcuts`. Settings and Shortcuts are host-owned tab surfaces
  laid out in the focused pane and recorded in the session.
- **Document snapshots.** `TextViewport::SnapshotText()` hands out a
  `DocumentSnapshot` of the piece tree, and `content_revision` says when the
  text changed.
- **Images.** `render/RasterDecode` decodes through the vendored `stb_image`
  with caps of 8192 px and 64 MiB encoded. `render::SurfaceTextureCache`
  decodes off-thread on `ProjectBackgroundExecutor`, uploads at frame time,
  holds textures under a VRAM budget, and reports decoded sizes back; plugin
  surfaces use it today.
- **Opening things.** Terminal links already open URLs through
  `platform::OpenUrl` and the external-URL prompt. The editor opens a path at a
  line.
- **Render rules.** A new surface must be a derived-damage surface whose paint
  reads only its prepared snapshot, draws through the recording primitives
  inside `PaintElement`s, and materializes no strings in a paint TU. The app
  loads monospace faces only.
- **Remote projects.** A remote project's files are a local mirror whose
  content may be absent until fetched.

## Goals / Non-Goals

**Goals:**

- Typing in the source costs the same with a reading view open as without.
- One Markdown parser in the tree, shared by hovers and the reading view.
- The view's paint is a pure function of a prepared snapshot.

**Non-Goals:**

- CommonMark conformance beyond the constructs the spec names.
- Editing through the view, text selection in it, or find in it.
- Reading images that are not already local files.

## Decisions

### D1. One parser, two outputs, in a `markdown/` subsystem

`MarkdownRuns` moves to `src/workspace/markdown/` and its inline pass
(`MatchDelimiters`, `RenderInline`) gains strikethrough, bare-URL detection
and link runs that carry a destination index. A new block pass,
`MarkdownBlocks`, produces a `MarkdownDocument`: a flat array of blocks (kind,
nesting depth, list ordinal or task state, fence language, table cell ranges,
image destination, source line range) over the same single text buffer and
run array. The hover path keeps calling the inline renderer and ignores link
destinations, so `editor-popups` behaviour does not change.

*Alternative:* vendor md4c, as micronotes does. Rejected in the design round:
a new dependency for constructs this view shows as text anyway.
*Alternative:* a second parser beside the hover one. Rejected as duplicate
code with two sets of inline rules to keep in step.

`markdown/` is a new subsystem bucket of `src/workspace`; the directory table
in `CLAUDE.md` gains it, and every architecture rule that names
`lsp/MarkdownRuns` by path is repointed (`RequireRuleTarget` fails the run
otherwise).

### D2. Parse and layout run off the shell thread, latest wins

Because every face is monospace, layout is a pure function of the document,
the pane's width in cells, and the known image sizes: no glyph measurement is
needed. A cell is the editor's grid cell (`util::GridCellWidth`): a wide
character takes two, a combining mark none, a tab four. So one executor job does both: `MarkdownDocument` from a
`DocumentSnapshot`, then `MarkdownLayout` (rows with y, height, kind and run
spans in cell coordinates; a block-to-row and a source-line-to-row map; the
link hit boxes; the image slots).

Per view there is at most one job running and one request pending. The shell
thread's work per frame in which the text changed is: notice `content_revision`
moved, take a snapshot, replace the pending request. Task 2.1 measured a snapshot
at about 130 us in an unoptimized build for a 1 MB document after 200 edits, flat
in the document's size (`dev-docs/performance/performance-findings.md`); the
request is taken at frame preparation, so a burst of keystrokes in one frame
takes one snapshot. A finished job laid out for another width is dropped; one at the
wanted width whose text is a revision behind is dropped too, unless the layout
on screen is at another width, so a resize lands while typing goes on. A width
change or a newly known image size re-runs layout only, reusing the parsed
document.

*Alternative:* incremental reparse on the shell thread. Rejected: block
structure is not local (a fence or a list reaches to the end of the document),
and the view is not the typing surface, so a frame of lag costs nothing while
any shell-thread parse costs typing latency.

### D3. A tab kind and a derived surface

`TabEntry::Kind::MarkdownView` holds the document's path, the view's scroll
offset, the last source line it followed, and a handle to its
`MarkdownViewState` (the current layout and job bookkeeping) owned by a new
`workspace/markdown/MarkdownViewService`. The surface lays out in the focused
pane as Settings and Shortcuts do (`ActiveTabSurface`).

`PrepareMarkdownViewFrame` selects the visible rows of the current layout and
emits one damage unit per row (its rect and a fingerprint of layout
generation, row index, scroll offset, hovered link, theme revision and image
readiness) for `DerivedDamage::Commit`. `render/MarkdownViewPaint.cpp` draws
from that snapshot only: runs are `string_view`s into the layout's buffer,
which the snapshot keeps alive; rules, checkboxes, quote bars and table lines
are drawn primitives; each unit is a `PaintElement`. Every draw in a row is
fitted to the content's right edge (text cut with an ellipsis, fills and
lines clamped, an image cropped): a pane that narrowed shows its previous
layout that way until the reflow lands, and a table whose columns at their
least width are wider than the pane is cut at its edge. The surface commits every
frame, shown or not, like every derived surface.

### D4. Staying current and following the source

The service watches, at frame preparation, only views whose tab is the visible
tab of its group: the bound document's `content_revision`, the pane width, and
the source viewport's first visible line. A background view records nothing
and is marked stale; becoming visible requests one job.

Follow: when the source's first visible line changes, the view's scroll offset
is set from the layout's source-line-to-row map. The view's own wheel and
keyboard scrolling change only its offset. The binding is by document
identity, so every source tab of the document feeds the same view.

Closing the last source tab of a document closes its view through the tab
close path; the view never keeps a document alive.

### D5. Images

For each image block the layout job resolves the destination against the
document's folder and checks it lexically against the document's tree (D7). A
local candidate is read off-thread (capped at `kRasterMaxEncodedBytes`) and
handed to `SurfaceTextureCache::Request`, keyed by a hash of path, size and
modification time. Until the cache reports its decoded size, the slot is a
one-row placeholder with the alternative text; the reported size triggers one
layout-only job. Paint looks the texture up at draw time and draws it scaled
to `min(content width, natural width)`.

Web URLs, anything in a remote project (decided by the project's locality, so
an absent mirror file is never fetched and a present one is treated the same),
undecodable or over-cap files, and missing files are laid out as link rows.
The cache's existing LRU and VRAM budget bound memory; nothing is pinned.

Implementation note: the job reads a new image's PNG header (IHDR) along with
its bytes, so its natural size is known in the first layout and its box is
final from the start; there is no reflow when the decode lands, and nothing
below it moves. The placeholder is the image row itself: it carries the first
line of the alternative text, which the paint draws in the box until the
texture is resident. The shell keeps the keys it has requested and their
sizes (an immutable table each job reads), so a known image is stat'ed but not
read again. Prep re-reads a visible image whose texture is neither resident
nor requested (evicted under the VRAM budget, or dropped by the in-flight byte
budget), at most once per cache residency generation. A project change batch
that names a shown image's file re-scans that view's images, so an edited
image's new key is read and drawn. Only PNG is supported, because that is what
the cache decodes; anything else is a link row.

### D6. Faces

Prose uses the UI face and code the code face at their current sizes. Heading
levels 1 and 2 use two larger sizes of the UI face through `TextRenderer`
instances the service creates with the first view and destroys with the last;
levels 3 to 6 use weight only. Layout treats a heading row's cell width as the
scaled face's cell width, so wrapping stays arithmetic.

Monospace holds within one weight, not across weights: a synthetic bold
(`TTF_STYLE_BOLD`), and some real bold files, advance wider than the regular
face, and each weight draws on its own cell grid. So the metrics carry each
face's regular, bold, italic and bold-italic cell widths, the layout resolves
every span's weight (strong or emphasis, and every run of a heading row is bold)
and measures it by that weight's cell, and the paint draws the span with the
weight the layout chose. Measuring by the regular cell ran bold text into the
character after it (`MarkdownLayout/EachWeightIsMeasuredByItsOwnCell`).

### D7. Links

`MarkdownLayout` carries, per link run, its hit boxes and a destination.
Hover changes the row's fingerprint (underline, pointing hand, destination in
the status bar's transient slot); click resolves:

1. `http`, `https`, `mailto` → the path terminal links use.
2. `#fragment` → the heading whose slug matches (lower-cased, spaces to
   dashes, punctuation dropped, as GitHub does); set the scroll offset.
3. Otherwise a path with an optional `:line`, `:line:column` or `#Lline`
   suffix: resolve against the document's folder; for a project note
   (`NotesLibrary::ScopeOf`) that names nothing there, against the project
   root. The resolved path must sit lexically and after symlink resolution
   inside the document's tree: the notes scope folder, or the project root.
   Text files open as editor tabs in the source's group, at the line when one
   was given; other files go to the desktop's default program through the
   same host-integration seam `OpenUrl` uses. The stat and the symlink
   resolution run on the executor; the open happens in its completion.

Anything else produces a transient status message with the reason.

Implementation notes. The destination shows in the status bar's message slot
as a held message (`StatusBarModelService::HoldMessage`): it stays while the
link is hovered, wakes nothing, and is released when the pointer leaves, the
view is hidden or closed; a posted message replaces it. Heading slugs fold case
with `util::Utf8CaseFold` and number repeats `-1`, `-2` as GitHub does. A
`:line` suffix is taken before the scheme test, so `Parse.cpp:42` is a file and
`javascript:x` is refused. The text test is a 64 KiB head sniff
(`util::SniffTextFile`), the same NUL rule the editor's reader applies. In a
remote project a file link is resolved by name only and opened in the editor,
which reads it from the host; nothing there goes to the desktop. The default
program is started through the shell's `OpenWithDesktop`, the seam the file
manager's reveal already used, now named for both. A note's tree is its notes
scope folder, and only a note of the open project falls back to the project
root, since the root of another project's note is not known.

A link is in a document anyone may have written, a cloned repository's README
included, so it never starts a program: a file that is not text goes to the
desktop only when no execute bit is set and its extension is not a launcher's
(`.desktop`, `.AppImage`, `.exe`, `.msi`, `.jar`, packages and the like); it
is refused with a message otherwise. A text file, a script included, opens in
the editor, where nothing runs it. The on-disk check fails closed: a path or
tree whose symlinks cannot be resolved (a loop, a dangling component) is not
inside. A remote project's links are checked lexically only, as the spec asks:
checking on disk there would cost a round trip to the host per click, and the
file is opened in the editor, never handed to a program.

### D8. The cap

A document larger than 8 MiB (`MarkdownViewService::kMaxDocumentBytes`) is not
snapshotted for the view; the view shows the one-line empty state. The editor
turned out to have no single large-file threshold to share, so the view
declares its own, the size the editor already stops at for whole-content disk
checks (`TextViewport::kMaxConfirmBytes`). The value is documented in
`guidelines/performance.md` beside the reading view's scenarios.

### D9. Command, persistence, control channel

- `ActionId::ToggleMarkdownView`, command `markdown-view-toggle`, label
  "Toggle Reading View", chord `Ctrl+K V`, enabled when the active tab's
  `TextViewport::language_id()` is Markdown. It opens the view in the next
  editor group through the split tree's structural method, or in the existing
  neighbouring group when the tree is at `kMaxEditorGroups`.
- The session record uses a new record tag (path, group, position), which
  older builds skip under the format's unknown-record rule.
- The control `ui` query reports the view's visible rows as text, which is
  what the QA scenarios assert against.

## Risks / Trade-offs

- [A snapshot per keystroke allocates] → Measure it first (task 2.1); the
  request is replaced, not queued, so at most one snapshot is alive beyond the
  running job's. If the snapshot is not O(1), coalesce requests to one per
  frame.
- [Layout jumps when an image's size arrives] → One reflow per image, on a
  prepared frame; the follow rule re-anchors the view on the source's first
  visible line, so the block the reader is on does not move away.
- [The parser grows past what a hand-written one should be] → The spec names a
  closed set of constructs and "everything else is text"; the block pass is
  fuzzed, and one fixture document holding every named construct is checked
  for losing no character.
- [Two more glyph caches for headings] → Created with the first view,
  destroyed with the last, and counted in the idle-memory scenario.
- [Shared VRAM budget with plugin surfaces] → The cache evicts by LRU; a view
  full of large screenshots can evict plugin rasters, which re-request. Record
  the budget use in the image scenario and revisit only if it is seen.
- [Symlinks out of the tree] → Lexical check for layout (no I/O), real-path
  check on the executor before anything is opened or decoded.

## Migration Plan

`lsp/MarkdownRuns` moves in the first commit with no behaviour change (the
hover tests pin it). The session gains one record tag older builds skip.
Removing the feature removes the tab kind; a session that names a view then
restores without it.
