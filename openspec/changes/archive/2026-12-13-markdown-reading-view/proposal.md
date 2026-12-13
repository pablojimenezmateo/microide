# Proposal

## Why

Notes (`project-notes`) and every README, changelog and design document in a
project are Markdown, and microide shows Markdown only as source. A table, a
task list or an attached screenshot has to be imagined, or opened in another
program. The one Markdown renderer in the tree serves language-server hovers
and draws neither lists, tables nor images.

## What Changes

- A read-only **reading view** of a Markdown document, opened on demand in an
  editor group beside its source with `Ctrl+K V`, for any Markdown file: a
  note, a project file, a file of a remote project.
- It draws headings, paragraphs, emphasis, strong, strikethrough, inline code,
  fenced code with the editor's syntax colours, bullet, numbered and task
  lists, block quotes, links, images, tables and rules. Everything else (raw
  HTML, math, diagrams, footnotes) is shown as text or code.
- It is live: it shows the buffer as typed, unsaved text included, and follows
  the source's scroll position, one way. Typing in the source never waits for
  it.
- It uses the faces the app already loads, with headings set apart by weight
  and two size steps. Text wraps to the pane; nothing scrolls sideways.
- Local images are drawn inline, fitted to the column and never upscaled. The
  view never fetches: web images, and the images of a remote project's files,
  are shown as links.
- Links are live: a web URL opens in the browser, a heading link scrolls the
  view, a Markdown file opens as a tab, an attachment opens in the desktop's
  default program, and in a project note a link such as
  `[parser](src/Parse.cpp:42)` opens that project file at that line.
- The view never edits: task checkboxes are display-only.
- A reading view tab is restored with its project's session.
- Nothing is parsed, laid out or decoded for a view that is not on screen.

Not in this change: selecting or copying text in the view, find in the view,
keyboard link navigation, two-way scroll sync, a proportional prose font,
export, and any new dependency.

## Capabilities

### New Capabilities

- `markdown-reading-view`: the read-only rendered view of a Markdown document:
  how it opens and what it is bound to, what it draws, how it stays current
  and follows its source, images, links, its declared size cap and its cost
  when unseen.

### Modified Capabilities

- `persisted-state-format`: a project session records an open reading view tab.

## Impact

- The Markdown renderer moves out of `src/workspace/lsp/` into a
  `src/workspace/markdown/` subsystem and gains a block model (lists, quotes,
  tables, images, link targets); language-server hovers keep using its inline
  pass unchanged.
- A new tab kind beside Settings and Keyboard Shortcuts, a derived-damage
  surface with its own prepare, paint and hit-test units, and a row in the
  session record.
- Image files are read and decoded off-thread through the existing
  `SurfaceTextureCache`, within its existing budgets.
- One command, one chord (`Ctrl+K V`), menu items, control-channel coverage,
  perf scenarios and baselines, QA and soak coverage.
- `CLAUDE.md` (the `src/workspace` directory table), `README.md`,
  `CHANGELOG.md`, `guidelines/ui-shell.md`, `dev-docs/project/implementation-guide.md`
  and the showcase media.
- Depends on `project-notes` being archived for the note-specific link rules;
  everything else is independent of it.
