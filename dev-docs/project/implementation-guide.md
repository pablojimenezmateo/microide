# MicroIDE Product Guide

Reviewed on 2026-06-17.

This file captures the durable product direction for the current C++/SDL3 codebase.
Keep it shorter than `dev-docs/project/active-work.md`.

## Scope

MicroIDE is a compact single-window desktop editor/IDE shell built in C++ with SDL3.
It preserves the IDE-oriented workflows from the older Micro fork without carrying over the TUI
rendering model.

When tradeoffs conflict after correctness, prefer this order:

1. speed
2. low CPU usage
3. low memory footprint

After that, optimize for low input latency, simple architecture, and dense keyboard-first
workflows.

## Product Shape

The shell is intentionally compact:

- a custom in-window menu bar
- project tabs above file tabs
- a persistent left sidebar with tree, search, problems, tests, and source-control modes
- a central editor workspace with split editor groups
- a docked terminal-and-command pane
- centered overlays for file finding and commit picking

This is an editor-first product. Built-in tools should support editing rather than compete with
the editor for space.

The strongest validated workflow today is still the native diff/merge/git path:
open repo -> inspect changes -> diff files -> resolve merge conflict -> stage/commit.

## Current Capability Baseline

The current SDL shell already includes:

- multi-project tabs with app-level workspace restore
- normal editor tabs, compare tabs, and merge tabs
- first-class editor groups laid out by an n-ary split TREE (`EditorSplitTree`, whose leaves ARE
  `editor_groups` in order), with split-right/split-down and drag-a-tab-onto-a-pane-edge, on any
  pane including one that is already half of a split; a pane emptied by a drag collapses and its
  room goes back to its siblings. Capped at `kMaxEditorGroups` (8) so every layout container
  stays heap-free
- a minimum editor pane size (`kWorkspaceMinEditorPaneWidth` x `kWorkspaceMinEditorPaneHeight`,
  120 x 96 layout units), held in one place each: `ComputeEditorGroupRects` gives every pane its
  minimum before the weights share the rest; a split, a tab dropped on a pane edge and a path
  dropped from the tree are offered only where another pane fits (`EditorSplitRoomAt`, which the
  menus' availability, the drop zones and the tab coordinator all ask); a divider stops at its
  neighbours' minimums (`EditorSplitDividerShare`); and the sidebar, the right pane and the bottom
  panel leave the editor area what its panes need (`EditorAreaMinimumSize`). The one way under
  the minimum is a window too small for the panes it already has (shrunk, or a session restored
  into a smaller one): the panes then share what there is by their weights
- a shared decorated text-grid render path across editor, compare, and merge surfaces, so row
  fills, syntax runs, and underline semantics do not degrade just because a file or diff is large
- checkpointed syntax-highlight state in `TextViewport`, so random jumps in large files reuse
  coarse line-state checkpoints instead of replaying highlight state from file start
- shared UTF-8 and line-ending utilities across editor, renderer, terminal, and workspace text
  helpers, so text decoding, serialization, and boundary handling follow one host contract
- a filesystem tree with `.gitignore` support, git markers, and create/rename/delete flows
- host-owned platform services for app directories (XDG), trash, external URL or reveal-path
  actions, and bundled runtime asset discovery
- tree mutations preserve affected editor, compare, and merge state across rename/delete workflows
- a file finder overlay and an async project-search sidebar
- notes: Markdown files in one user-owned folder tree under `$XDG_DATA_HOME/microide/notes/`,
  the same in every project. A folder is a string relative to the root (`""` is the root); every
  visible folder but `attachments` is a notes folder. The kernel `project/NotesLibrary` owns paths
  (`FolderPath`, `NotePath`, the allocation-free `NoteFolderOf`), names (`ValidateNoteName`,
  `ValidateFolderName`), one-level listings (`ListFolder`), exclusive create and rename, and a
  note's move with the attachments only it uses (shared ones copied, a clash renamed, the link
  rewrite reported to the caller); `NotesService` lists, creates, opens, renames, deletes and attaches on the
  serial write queue, so a note's rename or delete is ordered with its autosaves, and no file
  call outside it is allowed (`CheckNotesFileOperationsGoThroughNotesService`). The toast of a
  delete offers Undo (`workspace/notes/NoteDeleteUndo`): the delete remembers what the trash
  returned for that one operation and the reminders it removed, and Undo moves them back on the
  write queue (`notes::RestoreTrashed`, over `platform::RestoreFromTrash`) and reports ordinary
  writes to sync. Only the toast's action reaches it and the next delete replaces it; there is
  no list of deleted notes on the desktop. A tab is a note by
  its path (`TabIsNote`): it autosaves whatever `editor.autosave` says, is written as typed, and
  counts as unsaved (`TabCountsAsUnsaved`) only after a failed write; the raw
  `TabEntryIsDirty` still drives autosave and reload-if-clean. The language server and blame skip
  notes. The Notes place is a host-owned item view built from the
  root and the expanded folders only (`NotesTreeState::expanded`, kept in each project's session);
  a collapsed folder is never read. A stale folder keeps its rows while it reloads. Its filter
  field (`TextInputSurface::NotesFilter`) matches names on the shell thread; contents (open notes
  from their buffers) and the folders not listed are scanned by one job under a generation
  counter. A watcher covers the listed folders only while the place is showing. Notes need an
  open project because a tab needs one
- no notes layout migration: `general/` and `projects/<key>/` from a development build are
  ordinary folders; nothing moves or rewrites them (the migration was removed on 2026-12-20)
- note reminders: the kernel `project/NoteReminders` reads a typed time (`ParseReminderWhen`, local
  time through `mktime`, a time a DST change skips refused by round trip), computes a weekly
  repeat's next occurrence and words every label; `platform/WallClockAlarm` is one thread blocked
  on a `CLOCK_REALTIME` timerfd armed `TFD_TIMER_ABSTIME` (so a suspend is caught up on resume)
  plus an eventfd to stop, created on the first arm with a due time. `NoteReminderService`
  (`ShellGlueCache::note_reminders`, wired by `Bootstrapper::WireNoteReminders`) owns the table,
  keyed by the note's path under the notes root, and stores each changed reminder as one file,
  `.reminders/<note path>` in the notes folder (kernel `project/NoteReminderFiles`: a structured
  record of due, repeat, unseen and the wall-clock change time; a ring's change time is the time it
  was due, so two machines that ring write the same bytes), written or deleted on the write queue
  through the routed notes gate so sync carries it. A ring is claimed before it is shown
  (`ClaimReminderRings`, on the write queue): under a `flock` on `.sync/reminders.lock` held for
  the swap alone, the due record on disk is replaced by the rung one, and a window that finds
  another record there takes it and stays silent, so several windows on one notes folder ring
  once. `FileWriteService::Flush` finishes the writes its continuations begin. Start-up reads the folder on the write queue
  (at most 256 files, each untrusted on its own) and converts the old user-level `reminders` record
  once. A pulled reminder file reaches `NoteReminderService::Pulled` from the sync's `pulled` hook,
  which re-arms, rings a ring that came first from elsewhere, or closes the toast. A reminder file
  whose note is gone is removed at start, or at the first sync when sync is on. With
  `notes.sync_host` set, what is overdue at start waits for the link's first outcome
  (`NotesSyncService::FirstOutcomePending`, read from the setting until the link applies it):
  once it has synced, the folder is read again and what is still overdue and unseen rings;
  once it is offline or stopped, it rings as without sync. A reminder due after the start
  rings on time meanwhile. The alarm's wake hops to the shell thread through the write queue's
  continuation, and `~WorkspaceShell` joins the alarm first. A wake that fires nothing re-arms the
  earliest due, since the timer that woke it is spent. A rung reminder is a sticky toast keyed
  `note.reminder:<key>` whose `on_dismiss` acknowledges it (`NotificationService::DismissByUser`,
  the only path that runs it), a desktop notification posted from the background executor (the
  note's first line read there), `SidebarItem::Mark::Attention` on the row and the rail's
  `notes_due` badge. The open, rename and delete hooks of `NotesService` call `MarkSeen`,
  `FollowRename` and `Forget`
- note reminders on the phone: `mobile/PhoneNotes` works on the same files with the same kernel (the
  records' transitions, claims and moves of `project/NoteReminderFiles`), and `RingDue` answers the
  unseen reminders and the next due time. The app's `reminders/` carries that out: one alarm, one
  notification per note, one receiver that is disabled while no note has a reminder
  (`openspec/changes/android-client/design.md` § D8)
- notes sync: a host's server serves its own notes folder as the named root `notes` (protocol 8's
  `named_root` in the hello, `WorkspaceTree`'s notes hub). The kernel `project/remote/NotesSyncLink`
  owns one `RemoteHostSession`, `RemoteWorkspace`, `MirrorStore` (a `UserTree`: the notes folder,
  with its state in `.sync/`) and `MirrorSyncEngine` with the notes policy (`project/NotesSyncPolicy`:
  line merge, conflict copies, trash, host renames followed, a mass removal of 20 held) on a worker
  thread of its own; the shell thread only queues saves (a 5 s trailing debounce) and reads its
  status. It refuses a hub that is this machine (machine id and path), records
  the hub it linked with in `.sync/hub` and sets the old state aside for another, and stops on a
  listing with a path outside the folder. `NotesSyncService` (`ShellGlueCache::notes_sync`, wired by
  `Bootstrapper::WireNotesSync`) is dormant until `notes.sync_host` is set; then the notes root's
  writes route through the link's gate (`RemoteHostService::RouteWrites`), `NotesService` reports
  tree operations, pulls reach tabs through `ApplyProjectChangeBatch`, and the status line is a row
  of the Notes place (`notes:sync`), whose waiting count is the size of the list
  `notes-sync-waiting` shows (`NotesSyncLink::WaitingChanges`). `NotesSyncProblems` turns the link's status and the unopened
  conflict copies into one list, which the rows under that line, the one notice (`NotesSyncNotice`)
  and the `ui` query read. Quit pushes what waits within 2 s. A pull or merge that
  replaces a note keeps the old text (`project/NoteHistory`, `.sync/history`, 16 per note), which
  `notes-history` opens read-only in a comparison. The service reaches the hub only through its
  link (`CheckNotesSyncServiceReachesSyncOnlyThroughItsLink`), and the link holds its mutex over no
  blocking call (`CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork`)
- the Markdown reading view (`src/workspace/markdown/`): a `TabEntry::Kind::MarkdownView` tab
  bound to its source document's path (`ToolTab.h`'s `MarkdownSourceGroup`), toggled by
  `markdown-view-toggle` (`Ctrl+K V`) and persisted as the `markdown-view` tab kind.
  `MarkdownViewService` is built on first use and owns each view's parse, layout, scroll, hover and
  image residency; at frame preparation a shown view whose document's `content_revision` moved
  takes one `SnapshotText()` and posts one job (parse with the hand-written `MarkdownBlockParser`,
  scan images, `LayOutMarkdown` at the pane's width) to the file-read queue, the latest request
  replacing a waiting one; results come back through a mailbox. `PrepareMarkdownViewFrame` lays out
  the visible rows as derived units (`DerivedSurface::MarkdownView`) whose fingerprint covers
  their spans, the hovered link and the image textures, and the paint reads only that snapshot.
  Images decode off the shell thread into `SurfaceTextureCache`; a missing texture is re-read once
  per residency generation. Links classify in `MarkdownLinks` and resolve inside a
  `MarkdownScope` (the notes folder, the project or the document's folder), lexically and on disk
  through symlinks, on the executor; the destination goes to the status bar with `HoldMessage`. A
  hidden view parses, lays out and decodes nothing, and no service exists until one is opened (perf
  scenarios `markdown_view_*`); the control `ui` query reports a shown view's rows and links
- parallelized literal-by-default project search with regex, case-mode, hidden-file controls, count-all totals, and match highlighting
- replace-in-project in both literal and regex search modes (regex expands $1/$2 capture groups)
- a standalone project-search benchmark utility for repeatable larger-repo timing runs
- a git sidebar for working-tree changes, conflicts, outgoing branch files, bulk stage-all, and confirmed discard-all flows, with an editable commit message and a branch/commit ref picker
- editor copy-with-context via the Edit menu and right-click editor popup, formatting clipboard text as `relative/path:line` or `relative/path:start-end` plus the selected text
- editor git blame shadow text for tracked on-disk files, including saved but uncommitted content, kept asynchronous and viewport-scoped behind a dedicated project service with caret-local inline annotations and hover commit details
- deferred-commit drag reordering with a ghost preview for project tabs, file tabs, and terminal tabs, constrained to reinsert within the existing strip instead of spawning detached windows
- multi-caret editing with caret position remap across edits and region-stack highlighting
- soft word wrap with wrap-aware caret motion, hit-testing, and hanging indent
- durable document writes with a save-time conflict guard and a non-blocking external-change banner (Compare / Reload / Keep my edits); a lost remote link is one host banner across the editor column (Reconnect / Copy ssh command), not a toast
- terminal copy-with-context from the terminal-tab context menu, formatting clipboard text as the last submitted command plus its rendered output and falling back to the invoked command while an alternate-screen app owns the terminal
- compare flows against `HEAD`, arbitrary commits, and base-branch outgoing files
- a PTY-backed terminal panel with tabs, scrollback, selection, clipboard paste shortcuts, alternate-screen support, application cursor-key mode, origin mode, autowrap control, bracketed paste mode, basic device/cursor query replies, and common ANSI scroll-region handling
- OSC 7501 program status: the kernel's `terminal/ProgramStatus` parses reports into a per-terminal record table (`ProgramStatusChannel` publishes an atomic generation, so a pane with nothing new costs one load per drain); host terminals send the whole table to each client only when it changed for that client (`TerminalHostFrameBuilder`); the workspace caches a pane's records with a never-reused pane serial and a seen mark, and `AgentStatusService` derives the Agents sidebar view, `agents-focus`, the needs-you tab marks and the desktop alerts from the pure needs-you functions in `state/WorkspaceAgentState.h`
- project-local editor preferences, one global colour theme (`dev-docs/design/themes.md`), and session restore
- runtime syntax highlighting from an in-tree generated snapshot of the old syntax assets plus runtime-loaded plugin syntax contributions
- a host-owned plugin runtime service for plugin lifecycle, syntax-asset reload bookkeeping,
  asset watching, and plugin output logging; all `lua_State` access runs on a dedicated plugin
  worker thread behind a UI-owned snapshot/mailbox boundary, and plugins contribute editor and
  presentation content through a host-renders-data surface (plugins emit validated, size-capped
  data; the host owns all drawing, input, and lifecycle), zero-cost when unused
- repo-owned Lua dogfood plugins for ESLint diagnostics, formatting, and language-server workflows, exercising the same narrow host APIs exposed to user plugins
- shared shell render primitives for cards, tooltips, text fields, buttons, list rows, strip tabs,
  and common chrome glyphs across prompts, overlays, sidebar, panel, and editor-empty states
- shell chrome from one design system (`guidelines/ui-shell.md` § Design system): size tokens in
  `UiMetrics.h`, tones through `render/TonePaint.h`, marks drawn as glyph primitives, and a component
  gallery test that paints every component and glyph at 1.0, 1.5 and 2.0
- a rail of places (Files, Search, Changes, Outline, Problems, Tests, then plugin views as letter
  tiles, Settings at the foot) with badges read from kept counts, one panel beside it, and a live
  dock of program and host activity (`LiveDockService`) folded or expanded per project; the bottom
  panel always spans the editor column only
- every header's actions laid out by the pure `ToolbarLayout` (items keyed by `ActionId`, ranked;
  what does not fit goes into a ⋯ menu): the Files and Changes panel headers (`PanelHeader`), and
  the merge and compare/review headers, which share `TabHeader`; a click, a tooltip, the pointer
  cursor and the control channel's `ui` query read the same rects
- review marks on one header row ("Change N of M · K reviewed", previous/next glyphs, a Reviewed
  toggle) and per-hunk check and comment glyphs over the line-number gutter, never over code
- the debug pane as stacked collapsible sections, with the step toolbar in its header while open
- one picker for every quick-open mode (`PickerLayout`: a header row with the input and the count,
  up to 12 rows, `clamp(560, 0.5w, 760)` wide, anchored to the window so the panels never move
  it); the mode is the query's prefix (`>` commands, none files, `@` symbols in the file, `#`
  workspace symbols, `:` line), Backspace on an empty prefixed query returns to files, an empty
  query leads with recents, and only the visible rows build their match spans, in a reused buffer
- Settings and Keyboard Shortcuts as editor tabs (`SettingsViewService`): one scope at a time
  (User | Project), a neutral dot and reset glyph on a modified row, category counts and Modified
  only; shortcuts filter by label, chord and when-context; About sits on the prompt surface with
  Copy version info; an empty editor group shows the welcome page, text links only (START with
  each command's chord, RECENT projects or files)
- feedback said once and in one place: a toast never opens a panel (a service offers Details and
  the user opens the output channel), an info toast without actions expires after 4 s, a short
  result goes to the status bar's transient slot (2 s), an empty answer from completion, code
  actions or references posts that message and opens nothing, and a condition about the editor
  column is a banner across it (a changed file: Compare / Reload / Keep my edits; a lost host:
  Reconnect / Copy ssh command), at most three actions, painted only through the banner strip
- a status bar that shows only what is not the default: the host for a remote project, the branch
  (with a dirty dot) only in a repository, problem counts as glyphs and absent at zero, indent,
  encoding and line ending only when they differ, the LSP state only while the server is not
  ready. The left group names the project (host, branch, worktree count, startup mode); the right
  group names the file, left to right: the transient message, problems, Ln/Col, language, indent,
  encoding, line ending, LSP state. A segment's tooltip says its full text and where a click goes
  (the branch: `main, uncommitted changes · Open Changes`). When the row does not fit, one placement (`ForEachStatusBarSegmentRect`, shared by paint,
  hit testing and the `ui` query) drops the file facts, then the transient facts, then the host's
  text (its glyph stays), then a shown LSP state; branch, problems and Ln/Col always stay. In
  compact mode the menu bar is a ⋯ button at its left and the title is centred without the dirty
  marker
- menus that show what applies: a row whose context does not hold is hidden, a disabled row is
  dimmed and says why on hover, the palette lists every command and refuses one that cannot run
  with its reason, and the Debug menu is only Enable Debugger while the debugger is off
- an optional `SDL3_ttf` backend with a debug-text fallback

Current implementation status and active priorities are tracked in `dev-docs/project/active-work.md`.

## Durable Product Decisions

The authoritative product thesis — including in-scope capabilities, priority order, and non-goals — lives in `openspec/specs/product-vision/spec.md`. The decisions below are the operational corollaries that govern day-to-day implementation choices.

- startup uses the launch working directory as the initial project root
- automatic project-root detection is out of scope
- the menu bar stays custom and in-window; native OS menu integration is out of scope
- the tree stays simple and technical: chevrons and text cues, not pictorial file icons
- project tabs own the full workspace state below them
- delete actions must use the OS trash or recycle-bin flow and fail clearly if unsupported
- the sidebar stays persistent across tab switches
- a terminal tab should be open by default for loaded projects
- the colour theme is a user setting, global to every project; editor preferences remain project-local
- compare, merge, search, git, and terminal workflows are built-in product features, not plugins
- manual Lua plugins may extend the shell through narrow host-owned APIs such as commands, tree sidebars, file/process helpers, diagnostics publication, hover providers, host-loaded syntax data, editor decorations, content surfaces, ghost text, host-owned buffer edits, reactive editor events, language providers (definition/references/signature help/document symbols), and presentation contributions (file-icon themes, status items; colour themes are files, not plugin contributions) — but plugins emit data only (the host draws and owns input), and they do not replace built-in editing, search, git, compare, merge, or terminal workflows
- plugin dogfooding should continue to favor small repo-owned examples over widening the host API speculatively; add new plugin-facing seams only when a real plugin needs them

## Explicit Non-Goals

Debugger/DAP support was previously listed here; it was **promoted to an active,
dedicated phase on 2026-06-17**. See `dev-docs/debugger/dap-integration.md` for the
architecture, status, and roadmap.

These are out of scope unless deliberately added as a separate phase:

- plugin marketplaces, remote install flows, and Micro-plugin compatibility
- broad plugin security-system hardening (sandboxing, capability prompts, signing, marketplace
  trust); Git Workstation adds `--disable-plugins` / `--safe-mode` only
- cloud or collaboration features
- account systems and sync
- native GitHub-style review dashboards
- recent-project and recent-file surfaces
- native OS menu bar integration

AI, chat, inline-completion, and provider-bridge workflows are retired as **host-owned**
features — the host ships no provider, model picker, or chat. (Distinct: `ctx.editor.set_ghost_text`
is a generic plugin-driven ghost-text *render* seam with no host AI; a plugin may use it to draw
inline suggestions it computes itself. See `guidelines/plugins.md`.)

Broad LSP coverage is not an implicit requirement of the current shell; only validated workflows
should stay in scope.

## Architecture Map

The codebase is organized by responsibility:

- `src/app`: SDL bootstrap, app lifetime, event loop, and startup tracing
- `src/platform`: app directories, runtime asset paths, host integration, file watching, and
  subprocess-facing OS seams
- `src/workspace`: shell facade, workspace state models, actions, menus, prompts, persistence,
  and UI routing
- `src/project`: file indexing, ignore handling, project search, git services, and file operations
- `src/editor`: text viewport, layout, syntax state, and editor rendering support
- `src/compare`: side-by-side diff and merge models. Compare is two layers: the line
  diff decides the hunks (what git sees, stages and applies), and a difftastic-style
  structural diff refines each hunk -- a lexer + bracket syntax forest per side
  (`DiffSyntax`, rules from the language contract plus per-language raw strings;
  each hunk lexed from the state `ScanDiffLexState` finds above it), an A* match
  over the two forests (`StructuralDiff`, `StructuralSearch`) with difftastic's
  slider correction after it (`StructuralSliders`), and novel-token spans plus a
  token-anchored row layout (`HunkRefinement`). A changed line with no novel token
  changed only in layout and is shown without emphasis; whole lines moved between
  hunks are marked moved (`CompareMoves`). In a split, a compare or merge tab lives
  in its group's pane (`WorkspaceShell::ActiveTabSurface`)
- `src/terminal`: PTY session and terminal screen state; also the host-terminal wire model
  (`TerminalHostWire`, `TerminalHostFrameBuilder`), the session's *host mode* and the echo
  `TerminalPredictionOverlay`
- `src/project/remote`: the remote client — frame codec and transport, `RemotePeer`,
  `RemoteServerClient`, `RemoteConnection` (the current client; a reconnect replaces it and
  carries terminals and kept processes over), `RemoteProcessLauncher` (a `ProcessLauncher`, git
  metadata source and host-terminal source), `RemoteTerminalChannel`, and `RemoteHostSession`
  (ssh ControlMaster, NeedsAuth, attach-or-install, reconnect)
- `src/server`: `microide-server`, the host daemon; links `microide_kernel` only
  (`CheckServerIncludesOnlyTheKernel`). `ProcessTable` (`proc/*`) and `TerminalTable` (`term/*`)
- `src/render`: themes and text-renderer backends

`WorkspaceShell` is still the app-facing facade, but its core workspace state now lives under a
dedicated `WorkspaceContext`, and project, tab, prompt, menu, interaction, and text-input models
live in dedicated workspace headers instead of being defined inline on the shell. The shell no
longer keeps the old active-project reference-alias member block. Project catalog, persistence,
lifecycle, dirty-prompt, menu, command-prompt, diff-tab, compare-interaction, path-mutation,
action-context, action dispatch, tab, key-input, text-input, and mouse coordination now bind
through explicit context-or-state plus callback dependencies rather than taking `WorkspaceShell&`,
and both production and test-only friend access on the shell are gone. Top-level action
enablement now runs through `WorkspaceActionAvailability`, top-level SDL event routing runs
through `WorkspaceEventDispatcher`, scheduled wake handling runs through `WorkspaceWakeController`,
and a dedicated `WorkspaceShell::Bootstrapper` owns the shell's action, render, and event
composition. The shell's `Render` or `RenderPrepared` entry points now delegate the ordered frame
composition path to `WorkspaceRootView`, which composes dedicated active-surface, chrome, sidebar,
overlay, panel, menu, and prompt views. Shell tests use the `MICROIDE_TESTING`-gated public
`WorkspaceShell::TestAccess` API from `workspace/shell/WorkspaceShellTestAccess.h`. The 2026-04-29
`comprehensive-tech-debt-cleanup` change locked the workspace into a service-oriented model:
coordinators consume narrow service interfaces (`EditorTabService`, `ProjectCatalogService`,
`PromptSurfaceService`, `SidebarService`, `CompareMergeService`, `TerminalPanelService`,
`PluginRuntimeService`, `PersistenceService`) instead of `WorkspaceShell&`, render functions
consume view-model structs built by `RenderViewModelBuilder`, and the architectural-lint test in
`tests/ArchitectureInvariantsTests.cpp` enforces the shell-size, no-friend, no-shell-in-coordinator,
no-throwing-numeric-parse, and render-view-model-only invariants on every `ctest` run. New plugin
runtime, project, terminal, compare, and rendering work should continue to move into narrower
subsystems and services rather than accrete more logic on the shell or in one file.

Remote hosts follow the same rule: `workspace/services/RemoteHostService` (built on first use in
`ShellGlueCache`) owns one `RemoteHostSession` per host, the `Remote` status segment and the
notification rows, and receives the sessions' reports through a mailbox drained at the
project-file wake. A host terminal is NOT a separate view: `TerminalSession` picks *host mode*
when its launcher implements `terminal::HostTerminalSource` (the `GitMetadataFor` pattern),
mirrors the host's buffer from frames and turns input into semantic events, so the panel draws,
selects and searches it with the local code. A terminal pane records its own launcher and title
prefix, so a split or relaunch of a host terminal stays on the host. The design and what was
built are in `dev-docs/design/remote-projects.md` ("Phase 2a as built").

Within `src/editor`, `TextViewport` still owns viewport behavior, but the document's line storage
lives behind `editor::TextBuffer` (`src/editor/TextBuffer.h`), and as of the large-file overhaul
(Phase 3) `TextBuffer` is backed by a **piece tree** (`src/editor/PieceTree.{h,cpp}`): an implicit
treap (rope) over an immutable `original` buffer plus an append-only `add` buffer, with per-buffer
newline-offset indices for O(log n) line lookup. Edits are O(log n) offset-range splices with no
per-line heap allocation and no line-pointer reshuffle. The data structure is pinned to a naive
`vector<std::string>` oracle by a unit test (`tests/PieceTreeTests.cpp`) and a libFuzzer target
(`tests/fuzz/PieceTreeEquivalenceFuzz.cpp`, ASAN-clean over 200k+ runs); it must never diverge.

**All** mutation funnels through `ReplaceLineRange(start, removed, inserted)` (plus the thin
`SetLine`/`InsertLine`/`EraseLine`/`PushBackLine` wrappers); the undo history applies entries through
`ApplyEntryToBuffer` and reads through the buffer. Reads come in two shapes. The zero-copy `LineView`
(returns a `std::string_view`, materializing into a small per-revision cache only when a line spans a
piece boundary) is what **hot/per-line code must use** — the editor exposes it to layout, syntax,
indent-guide, bracket-match, encoding-detect, and folding paths through `editor::LineSpan`
(`src/editor/LineSpan.h`), a non-owning, allocation-free adapter that unifies a `TextBuffer` and a
plain `std::vector<std::string>` (compare/merge models, undo deltas) behind `size()` + `operator[]`.
The compatibility accessors — `operator[]`/`front`/`back` (per-line materialization cache) and
`Snapshot()`/iterators (whole-document `vector` rebuilt lazily on first touch after a mutation) —
exist for inherently O(n) cold paths (serialize, persist) and must never be called per-frame or
per-keystroke; doing so reintroduces an O(n) rebuild per edit. Two related rules keep the piece tree
winning: layout/highlight/fold/render consume `LineSpan`, never `.Snapshot()`, and encoding
detection on the edit path is incremental (`UpgradeEncodingForInsertedLines` scans only inserted
lines, upgrade-only) instead of re-detecting the whole document on every keystroke. File I/O still
routes through the shared text-file helper, and undo/redo stores changed line ranges plus view state
instead of whole-buffer snapshots.

The load path (Phase 4) takes a direct-load fast path for the common case: when a
file's bytes contain no `'\r'` they are already the document's canonical
representation (lines joined by `'\n'`), so `OpenFile`/`LoadContent` move the
bytes straight into the piece tree's original buffer via
`ResetStateFromText` → `TextBuffer::ResetFromText` → `PieceTree::ResetFromText`,
scanning newlines once. This skips the `DecodeLines` split into a
`vector<std::string>` and the rejoin into the original buffer — two full copies of
the file plus one heap allocation per line — and is measured at roughly **−58%
load-time allocations** on a 50k-line file (gated by
`large_file_open_lf_first_paint`). Files containing `'\r'` (CRLF/CR/mixed) still
take the normalizing `DecodeLines` path, which strips the carriage returns the
canonical model does not store. The original buffer is a heap `std::string`, not
an `mmap`: memory-mapping it would cut steady-state RSS for never-fully-read files
but risks `SIGBUS` if the file is truncated externally while mapped, which the
project's correctness-over-memory priority does not accept.

Buffer-local find (Phase 5) is incremental. `WorkspaceShell::RefreshBufferSearch`
scans the document through the piece tree's zero-copy `LineView`
(`FindLiteralSearchMatches`'s `TextBuffer` overload) rather than materializing a
whole-document snapshot. When a keystroke only extends the previously searched
query over the same unchanged buffer (guarded by `QueryExtendsCaseInsensitive` plus
viewport identity and `content_revision`), the new match set is a subset of the
cached one, so `RefineLiteralSearchMatches` filters it in O(prior matches) instead
of rescanning the file. Refined matches are re-validated against the buffer, so a
stale cache can only drop matches, never invent them; any non-extending query or
buffer mutation falls back to a full `LineView` scan. Gated by
`editor_buffer_find_incremental`. The Ctrl-D multi-caret match scans
(`AddCursorAtNextMatch` / `AddCursorAtAllMatches`) likewise dropped their
whole-document `Snapshot()` for `LineView` (via a `TextBuffer` overload of
`FindNextLiteralMatchAfterSeedWrapOnce`); gated by `editor_add_cursor_next_match`.

The next `TextViewport` refactor should reduce ownership (document buffer, edit engine, undo
history, layout cache seams), not just split more `TextViewport*.cpp` files.

## External Tool Boundary

Two current implementation details matter for future work:

- project search now uses a built-in PCRE2-backed engine
- git integration currently shells out to the system `git`

Those dependencies should stay behind `src/project/*` service boundaries so the UI does not care
whether the backend is external or built in.

## Documentation Map

- `openspec/specs/product-vision/spec.md`: authoritative product thesis, in-scope capabilities, priority order, and non-goals
- `openspec/specs/diff-merge-editor/spec.md`: durable behavioral contract for compare and merge tabs
- `openspec/specs/performance-budgets/spec.md`: durable latency, CPU, and measurement policy
- `openspec/specs/host-platform-support/spec.md`: durable supported-host contract for the Linux
  host and its host services
- `dev-docs/project/active-work.md`: shipped baseline, active priorities, and accepted scope cuts
- `AGENTS.md`: repo-level engineering policy, best practices, and iteration loop
- `dev-docs/platform/host-platform-bringup.md`: local build, launch, and focused validation flow for the Linux host
- `dev-docs/plugins/plugin-runtime-research.md`: plugin architecture notes and external references
- `dev-docs/project/known-tech-debt.md`: concrete open debt that still matters after recent refactors
- `dev-docs/project/diff-editor-merge-rewrite-plan.md`: compare/merge pipeline unification plan
- `dev-docs/performance/README.md`: performance doc index (harness vs investigations)
- `dev-docs/performance/performance-findings.md`: shipped performance work worth preserving
- `dev-docs/performance/startup-tracing.md`: how to measure startup work
- `dev-docs/performance/runtime-profiling.md`: runtime and redraw profiling workflow
