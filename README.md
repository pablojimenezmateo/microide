# microide

A **100% vibecoded**, native, low-footprint C++/SDL3 desktop IDE focused on built-in editor,
diff, merge, git, search, and terminal workflows. Single-window, keyboard-first, and does not
require a GPU (it uses one when available to speed up text, and runs fully on a software renderer
otherwise).

[![microide — native C++/SDL3 IDE](docs/media/hero-poster.png)](https://pablojimenezmateo.github.io/microide/)

> Editor, file tree, syntax highlighting, git blame, debugger pane, and terminal — captured straight
> from the running app. See the full screenshot gallery and hero demo video on the
> [project site](https://pablojimenezmateo.github.io/microide/).

For the authoritative in-scope / non-goal list see `openspec/specs/product-vision/spec.md`.

> **Status: stable.** Tagged `v3.1.0` (see [CHANGELOG](CHANGELOG.md)) and actively developed.
> Release binaries are GPG-signed — verify them per [Verifying releases](#verifying-releases).
> No third-party comparative benchmarks yet. Read [Known Limitations](#known-limitations) and
> [Security & Trust Model](#security--trust-model) before using on a real project.
>
> **Verified, not just written.** 121 test files and 10 fuzz targets back the build, gated by
> ASAN / UBSAN / TSAN sanitizer runs, committed startup/typing/scroll/diff/search performance
> baselines, and architecture-invariant lints enforced on every test run.

## Start Here

- [What microide is](#about)
- [Release status](#release-status)
- [Current UI preview](#current-ui-preview)
- [What works today](#what-works-today)
- [Agent control channel](#agent-control-channel)
- [Build or package locally](#build)
- [Known limitations](#known-limitations)
- [Plugin trust warning](#security--trust-model)
- [Performance methodology summary](#performance--benchmark-methodology)
- [Deeper docs](#companion-docs)
- [Contributing](CONTRIBUTING.md)

## About

microide is **100% vibecoded**: every source file, test, and document in this repository
was written by AI coding agents (a mix of Claude, GPT, and other tools) under human
direction. There is no hand-written code path. The repo is published as a real-world
experiment in agent-driven development — interesting to read, useful to build on. That
describes how the code was *authored*, not how mature it is: the build is stable and
covered by an extensive automated suite (unit, fuzz, sanitizer, and performance gates).
Expect the architecture notes to reflect what the agents settled on rather than a
hand-curated design, and see [Known Limitations](#known-limitations) for the honest edges.

This project does not claim to be the fastest or smallest editor. It claims to be a native,
responsive, single-window IDE with internal regression baselines for startup, typing, scroll,
diff, and search. See [Performance & Benchmark Methodology](#performance--benchmark-methodology)
for what is actually measured, and what is not.

## Highlights

### Editing
- Multi-project tabs, file tabs, an n-way split editor grid (drag a tab onto a pane edge
  to split it, up to eight panes), deferred-commit tab drag with ghost
- Drag and drop from the desktop: a file opens as a tab, a folder opens as the project
- UTF-8 codepoint boundaries, IME preedit, line-ending detection and preservation
- Multi-caret editing with position remap, region-stack highlighting, and copy-with-context
- Column/box selection by mouse (Shift+Alt+drag) and keyboard (Ctrl+Shift+Alt+Arrow): a
  rectangle of visual columns that stays straight across tabs and non-ASCII text, with a
  virtual column that survives short lines
- Soft word wrap with hanging indent; long-method fold resolution
- Syntax highlighting with per-file checkpointed state (fast random jumps in large files)
- Undo/redo storing line-range patches rather than full-buffer snapshots; word-level undo coalescing
- Durable writes with a save-time conflict guard and non-blocking external-change banner
- Git blame shadow text — asynchronous, viewport-scoped, caret-local annotations with hover commit details
- One global colour theme, chosen from the built-in Soft Dark (the default), Dark, Light and
  High Contrast Dark or a user `.theme` file (`dev-docs/design/themes.md`); project-local tab
  size, indent width, and soft-tabs preferences
- `.editorconfig` support: `indent_style`, `indent_size`, `tab_width`, `end_of_line`,
  `trim_trailing_whitespace`, and `insert_final_newline` are honored per file, with nearest-file
  and `root = true` precedence. It overrides both the configured indent and auto-detection, as in
  VSCode. Toggle with `editor.editorconfig.enabled`
- Session restore across restarts

### Notes
- A Notes place on the rail shows one tree of folders you own: the same in every project, nested
  to any depth, with notes at the root too. A collapsed folder is never read; which folders are
  expanded is kept per project. The `+` button, and a right click on the empty area, create a note
  or a folder at the top level; a folder's menu creates inside it. `New Folder…`, rename, delete (asking first when the folder holds
  notes) and `Move to Folder…` work on notes and folders (`notes-new-folder`, `notes-move`). The
  filter matches names and contents in every folder. The place follows changes other programs
  make to the notes folders while it is shown
- A note is a Markdown file stored outside every repository, under
  `~/.local/share/microide/notes/` (`$XDG_DATA_HOME`), at `<folder>/…/<name>.md`. Its tab is
  titled by its name, with its folder added when two open notes share it; the breadcrumb reads
  `Notes › Work › Clients › acme`. Folders an earlier build made, `general/` and
  `projects/<key>/`, are listed as they are and never moved
- A note saves itself shortly after you stop typing, whatever `editor.autosave` says, exactly as
  typed (no formatter, no trim); it is never unsaved work, and only a failed write shows its dot
- `Ctrl+Shift+B` opens the quick note `notes` at the root, with the caret at its end, also from a
  focused terminal
- Paste an image or drop a file onto a note: it is copied into its folder's `attachments/` and a
  relative link goes in at the caret. Moving a note takes the attachments only it links to and
  copies shared ones. Deleting a note moves it, and the attachments only it linked to, to the trash
- Right-click a note for a reminder: `Remind in 15 Minutes`, `Remind in 1 Hour`,
  `Remind Tomorrow at 9:00`, or `Remind Me…` to type a time (`14:30`, `tomorrow 9am`, `2h`,
  `2026-12-24 9:00`, `every weekday 9:00`) with a live preview; also `notes-remind [when]`. A
  pending reminder shows a clock and its time on the row. When it is due you get a desktop
  notification with the note's first line and a toast with `Open Note` and `Snooze 15 min`; the row
  and the Notes rail item stay marked until you open the note. A reminder due while microide was
  closed rings once at the next start. With notes synced, a reminder travels with its note: set on
  one machine, it rings on each running machine at its time; seen, snoozed or removed on one, it is
  on the others after their next sync
- Notes need an open project; no language server or blame runs on a note
- Sync your notes between machines through one of them: set `notes.sync_host` to
  `[user@]host[:port]` and microide keeps its notes folder in step with that host's own notes
  folder over the same ssh connection remote projects use (microide installs its server there). A
  save is pushed 5 seconds after it, at once when the window loses focus; a quit waits at most 2
  seconds and pushes the rest next time. The Notes place shows `Synced with <host> · 14:02` (when the last
  sync settled), `Syncing…` or `Offline · N changes waiting`; click it or run `notes-sync` to sync now, and
  `notes-sync-waiting` to see which changes wait. What needs you (a refused save, a conflict copy,
  removals to confirm) is listed under that line; `notes-sync-problems` opens the list. Edits to different
  lines of a note on two machines merge; an edit to the same line keeps your text as a conflict
  copy (`plan (conflict, laptop, 19 Dec).md`) beside the hub's version and says so. A note
  deleted on one machine goes to the others' trash; when the hub removes 20 or more notes, and
  more than a quarter of them, at once you are asked first. `Note History…` (`notes-history`)
  opens any earlier version of the note, read-only, beside it, with `Restore as a Copy` and `Replace
  With This Version` (which keeps the note's current text as a version first). With or without sync, a
  save keeps the text it replaces when the last version is 10 minutes old
  (`notes.history_interval_minutes`), and sync keeps every text it replaces; versions stay 90 days
  (`notes.history_days`; older ones go at the next start). The hub is no
  backup: back up its notes folder

### Markdown reading view
- `Ctrl+K V` opens a read-only rendered view of a Markdown file (a note, a project file, a remote
  project's file) in the editor group beside it, and closes it again; it is restored with the
  session
- It shows the buffer as typed, unsaved text included, parsed and laid out off the UI thread, and
  follows the source's scroll position one way. Headings, emphasis, strikethrough, inline and
  fenced code (in the editor's syntax colours), bullet, numbered and task lists, block quotes,
  tables, rules, links and images; raw HTML, math, diagrams and footnotes are shown as text
- Local images are drawn inline, fitted to the column and never upscaled, and redrawn when the
  file changes; web images, and the images of a remote project, are shown as links: the view never
  fetches
- Links are live: a web URL opens in the browser, `#heading` scrolls the view, a Markdown or source
  file opens as a tab (`path:line[:col]` or `#L42` at that line; from a note, a path that is not
  beside the note resolves in the open local project), any other file opens in the desktop's default
  program. A link leaving the project, the notes or the document's folder is refused with a
  message. Hovering a link shows its destination in the status bar
- Not supported: selecting or copying text in the view, find in the view, keyboard link
  navigation, scrolling the source from the view, a proportional font, export

### Diff & Merge
- Compare tabs: working-tree vs `HEAD`, arbitrary commits, outgoing base-branch files
- Three-way merge tabs: incoming / result / current panes with per-hunk picks and whole-side apply
- Shared decorated text-grid pipeline across editor, compare, and merge surfaces
- Change-overview lane alongside the scrollbar in both compare and merge tabs
- `[` / `]` hunk navigation; `o` opens the working-tree file at the matched line
- State preservation across rename, delete, and reopen — reopening the same target reuses the tab
- Standalone `microide_diff_bench` for repeatable before/after timing on compare hot paths

### Git
- Sidebar git view: working-tree changes, staged files, merge conflicts, outgoing branch files
- Per-file stage, unstage, discard and open from the row's menu (right-click, `Shift+F10`), bulk
  stage-all, confirmed discard-all
- Sidebar branch row: current branch opens a filterable switch picker; Sync shows ahead/behind counts
- **Working trees**: Git ▸ Switch Worktree… (`git-worktrees`) lists the repository's working
  trees with their branches, how many files each has changed and how far it is ahead of or
  behind its upstream, and opens the chosen one as a project — on the host, for a remote
  project — so each parallel agent's tree is one pick away, and the one with work in it is plain
- **Recent commits**: Git ▸ Review Commit… (`git-commits`) lists the branch's last hundred
  commits; Enter opens a compare tab per file the chosen one changed (`review-commit <hash>`)
- **Review since a checkpoint**: `review-checkpoint-mark` records the working tree as it is —
  untracked files included, nothing staged or moved — and `review-checkpoint` opens a compare
  tab per file that differs from it now, whatever was committed, amended or rebased in between:
  what the agents did since you last looked
- Conflict files open directly in the three-way merge tab
- Branch switch/create, fetch, pull, push, publish, sync, and stash push/pop — each run off the
  shell thread with git's failure classified (auth, no upstream, non-fast-forward, dirty tree, conflict)
- Editable commit message; branch/commit ref picker for compare and review
- Commit picker overlay for compare target selection

### Search
- Parallelized project-search sidebar: literal (default) or regex (Alt+R), case control (Alt+C),
  hidden-file toggle (Alt+H) — the chords work from the results list and from inside the query field
- Scope filters ("..." toggle): comma-separated files-to-include / files-to-exclude globs with `**`,
  character classes, and `{a,b}` alternation; out-of-scope files are rejected on their path and never read
- Count-all totals with match highlighting; replace-in-project in literal and regex modes (regex expands capture groups)
- In-file find & replace with match case (Alt+C), whole word (Alt+W) and regex (Alt+R) — the same
  first two toggles the terminal find bar carries, and all three apply in literal and regex mode —
  plus Find in Selection (Alt+L), which limits the matches and Replace All to the selection the
  widget opened over (the caret's line with none), shaded in the editor and following edits
- File finder overlay with a cached index and quality-ranked fuzzy matching: contiguous runs, word
  starts and camelCase humps rank above scattered matches, filename matches above path-only ones, and
  the shorter, shallower path wins an otherwise-equal match
- Standalone `microide_search_bench` for repeatable timing

### Terminal
- PTY-backed terminal tabs with scrollback and selection
- **Split panes**: a tab holds up to six terminals side by side (`Ctrl+Shift+\` with the
  terminal focused, or Terminal ▸ Split Terminal); `Alt+Left` / `Alt+Right` move between panes,
  the divider drags and double-click resets it, the wheel scrolls whichever pane is under it
- **Immersive (maximized) panel**: `Ctrl+Shift+J`, the header's chevron button, or View ▸ Maximize
  Panel gives the terminal the whole window below the menu bar and project strip; it restores
  itself the moment the editor, sidebar or debug pane takes focus (a file opened from a terminal
  link, Ctrl+P, Ctrl+Tab), so it never traps you
- `` Ctrl+` `` toggles the terminal (show + focus, or hide when it already has the keyboard),
  `` Ctrl+Shift+` `` opens one, `Ctrl+J` hides/shows the panel, `Ctrl+PageUp` / `Ctrl+PageDown`
  walk the terminal tabs while one is focused
- **Tab titles** follow what runs: a name you give (`terminal-rename [name]`), else the
  program's title, else the folder the shell is in
- An **attention dot** on a tab whose terminal printed, rang or needs you while it was not on
  screen (an agent finishing in another tab, or behind a hidden panel); it clears when the tab
  is shown. A tab whose last command failed shows the exit code beside a red prompt glyph, when
  the shell reports it (shell integration, OSC 133)
- **Alerts that reach you in another window**: a bell, or a program's notification (OSC 9 / 777,
  an agent's "needs your input"), that arrives while the window is unfocused flags the window with
  the desktop until you come back, and a notification is also posted as a desktop notification
  naming the project and terminal (`terminal.alert_when_unfocused`, on by default; needs
  `notify-send`)
- **Agents view: who needs you, across every project**: programs that report their state with
  OSC 7501 (an agent waiting for permission or an answer, a build that finished or failed) are
  listed in the sidebar's **Agents** view (the default view), grouped by project tab (local or
  remote, marked as the project tabs are), the ones waiting on you first, with nested sub-tasks
  under them; long titles and messages wrap instead of being cut off. Clicking a
  row brings its project and terminal forward (`agents-focus`); a result you have looked at dims.
  Project and terminal tabs carry the attention dot, and entering blocked, done or error while
  the window is unfocused posts a desktop notification
- **Paste a screenshot**: with an image and no text on the clipboard, paste saves the image and
  types its path, as dropping the file does — on a host terminal the image is sent to the host first
- **Relaunch** an exited terminal in place (`Enter` in the dead pane, or Terminal ▸ Relaunch
  Terminal): same tab, same position, same cwd and command — the dropped-ssh case
- Alternate-screen support, application cursor-key mode, origin mode, autowrap, bracketed paste
- OSC 52 clipboard copy (opt-in, off by default), focus notifications, basic device/cursor query replies
- Terminal text selection, copy, and paste shortcuts
- Tab drag reordering; right-click for "Copy Last Command and Output"
- **Terminals on a remote host**: in a remote project (`Remote: Open Folder on Host…`, below)
  Terminal > New runs the shell on the host over your own ssh configuration — no inbound
  port, no root; `Remote: Open Local Terminal` (Terminal > New Local Terminal) opens one on
  this machine instead, titled `local · `. The host owns the pty, so a closed laptop or a dropped link kills nothing: the
  editor reconnects by itself and every terminal resumes with its scrollback, nothing repeated.
  The first connect installs `microide-server` under `~/.local/share/microide/server`
  (`remote.server_install`); a passphrase prompt is answered in a terminal tab. On a slow link
  typed characters are drawn at once, underlined, and confirmed within a round trip
  (`remote.predict`). A `Remote` status segment and a notification row per host (Reconnect,
  Copy ssh Command, Copy Install Command) show the connection
- **Folders on a remote host**: `Remote: Open Folder on Host…` (`remote-open
  [user@]host[:port]:/path`) opens a host directory as a project. The editor works on a local
  mirror at local speed — opening, searching the tree and typing never wait on the network —
  while git, language servers, debuggers, formatters and terminals run on the host. A save
  lands locally at once and is pushed under compare-and-swap, so it can never overwrite an
  edit an agent made on the host meanwhile: both versions are kept and the file gets a
  conflict row with **Merge** (a three-way merge editor: the version both started
  from, the host's and yours), **Keep Local** and **Take Remote** (`remote-resolve`). Several
  conflicts at once (a branch checked out on the host) are one counted row with **Keep All
  Mine**, **Take All Remote** and **Manage…**, which opens a Conflicts view to tick files and
  settle the ticked ones (`remote-conflicts`, `remote-resolve-all`). Host changes stream into the mirror as they happen; a sync that would delete
  most of the mirror (an unmounted host disk) is held instead of applied. Saves made while
  offline are journaled and replayed on reconnect. The mirror lives under
  `~/.local/share/microide/remote/` and reopens from the recents list as the remote project.
  A host file outside the project that a language server or debugger points at (a system
  header, a generated file in an ignored build directory) opens read-only from the host
- **Working with agents on the host**: `Remote: File History…` lists every version of the
  active file the host replaced (the mirror keeps them, at no extra disk) and opens one against
  the file as it is now; the Host view shows the host's CPU, memory and free disk space as meters;
  and the files open in a project follow you between machines — a machine that connects is
  offered, once, the files another one left open (`remote.roam_session`), and opens them beside
  its own tabs. A review moves with you too: the files and hunks you marked reviewed and the
  notes you took are on the other machine when it connects

### Debugging
- Built-in DAP debugger (validated against gdb 17.2): per-language launch configs, line /
  function / conditional breakpoints and logpoints, gutter breakpoint menu
- Continue, Step Over / In / Out, Pause, Restart; capability-gated reverse execution
  (`reverseContinue` / `stepBack`)
- Dedicated right-side debug pane: Call Stack, Variables / Scopes (lazy tree with inline edit),
  Watch expressions, and Breakpoints — plus hover-to-inspect and exception breakpoints
- Multi-session debugging with a session selector; Debug Console REPL, with program
  stdout/stderr surfaced as an Output channel
- Agent-drivable headless debugging through the control channel (set breakpoints, start/step,
  query variables/threads from stdin/stdout)
- Gated behind `debug.enabled` (default off); enable it before the `debug-*` commands act

### Plugins
- Manual Lua 5.4 plugins from `~/.config/microide/plugins/`, run on a dedicated worker thread
  off the UI thread (host-renders-data: plugins emit data, the host owns drawing)
- Lifecycle hooks, commands, tree sidebars, diagnostics, hover providers, syntax contributions
- Editor rendering: decorations (text styles, gutter marks, end-of-line text, code lenses) and
  content surfaces (charts/previews via display lists or raster images, in a panel or anchored inline)
- Editor integration: ghost-text inline suggestions, host-owned buffer edits, and reactive editor
  events (`on_buffer_change` / `on_cursor_move` / `on_selection_change` / `on_buffer_close`)
- Language providers: definition, references, signature help, document symbols
- Presentation contributions: file-icon themes, rich status items (tone + progress); colour
  themes are files, not plugins
- Host-owned registries: settings, keybindings, status items, menus, formatters, save participants,
  completion providers, code actions, tests, SCM, annotations
- `plugins-reload` command; file-watch–triggered asset reload on Linux
- Repo-owned dogfood examples: `plugins/eslint` (diagnostics), `plugins/eol-annotations`
  (decorations), `plugins/surface-preview` (content surfaces), `plugins/presentation-demo`
  (icons/status), `plugins/language-tools` (language providers), `plugins/todo-highlight`
  (decorations)

## Agent Control Channel

microide can be driven from outside the window. An external process — typically an LLM agent —
gets the same control surface a person has, because the channel routes through the *same command
chokepoint* as the command palette rather than adding a parallel path. It is designed in, not
retrofitted through an extension API.

```bash
# Drive an instance and stream every response and event as JSONL on stdout.
microide --control --control-spec debug.spec.json

# Or talk to an already-running instance, one request at a time.
microide control-send "breakpoint-set src/main.cpp 42"
microide control-send debug-launch --wait stopped
microide control-send review-branch origin/main
```

The window stays open and fully interactive the whole time — an agent and a human can work the
same instance.

**What it can do**

- **Debug.** Set/remove/enable/disable breakpoints, conditions, hit counts, logpoints, and
  function breakpoints by symbol name; launch a named config or an ad-hoc program; step, continue,
  pause; query threads, frames, scopes, and variables.
- **Review.** `review-conflicts` opens one three-way merge tab per conflicted file;
  `review-branch [ref]` opens a compare tab per file differing from a ref; `review-commit [commit]`
  opens the diff of any commit. Each dedupes against open tabs and closes stale clean review tabs
  from the previous run. These are *non-mutating* — they open the tabs, they never run `git merge`.
- **Observe.** Query verbs (`debug-state`, `breakpoints`, `tabs`, `projects`, `status`,
  `launch-configs`, `adapters`) and pushed events (`stopped`, `terminated`, `output`).
- **Start ready.** `--control-spec` opens a project with breakpoints already set, files revealed,
  and a session started *before* the window is interactive.
- **Configure without side effects.** `--set <id> <value>` applies a setting live for the session
  but never writes it to the user's config, so a headless run cannot clobber someone's settings.

**Two details that matter when writing an agent against it**

`stopped` fires **twice** per stop, disambiguated by `framesPending`. The first lands the instant
the adapter halts, so an agent knows it stopped within milliseconds even while a slow adapter is
still indexing DWARF; the second carries the resolved `file`/`line`/`frames`. And `terminated`
fires for *every* end — including an adapter that crashes without sending a DAP event — so an
observer is never stranded waiting on a message that will not come.

Full protocol, spec format, security model, and the headless runbook:
[`dev-docs/control/control-channel.md`](dev-docs/control/control-channel.md).

## Scope

In-scope and non-goals are declared in `openspec/specs/product-vision/spec.md`.

Short version: built-in editor, diff, merge, search, git, terminal, and debugger/DAP workflows stay host-owned.
Out of scope: plugin marketplaces, cloud/collaboration/sync, and out-of-process plugin isolation.

The strongest, most validated workflow today is the **native diff / merge / git workstation**:
compare tabs (working-tree vs HEAD, arbitrary commits, outgoing base-branch files), three-way
merge with whole-side apply, shared decorated-text-grid rendering across editor / compare / merge,
hunk navigation, and a standalone `microide_diff_bench` for repeatable timing. Other surfaces work
but are less proven outside the developer's own machine.

Current validation flow is still intentionally narrow and practical:
`open repo -> inspect changes -> diff files -> resolve merge conflict -> stage/commit`.

## Release Status

- Tagged `v3.1.0`. The published Debian package is GPG-signed; verify the signature and checksum
  before installing — see [Verifying releases](#verifying-releases). You can also build from source
  or create a local Debian package from this repository. See [CHANGELOG](CHANGELOG.md) for what
  shipped.
- A screenshot gallery and a hero demo video ship on the [project site](https://pablojimenezmateo.github.io/microide/).
  They are generated straight from the running app (`tools/capture-media.sh`) and regenerated every
  release, so they never drift from the current UI.
- Every push and pull request runs the full validation set in CI
  ([`.github/workflows/checks.yml`](.github/workflows/checks.yml)): the test suite plus the
  architecture lint, the allocation-gated pass, ASan / UBSan / TSan, and a build-and-smoke run of
  the twelve fuzz targets. Each job drives `tools/run-checks.sh`, so a red run reproduces locally
  with the command named in its log. Perf baselines are *not* re-measured in CI — they are absolute
  timings from one pinned reference machine — but a changed baseline must carry a
  `perf-baseline:` justification, which CI does enforce. Release signing stays local: the
  maintainer key never enters CI.

### Verifying releases

Each GitHub release attaches the Debian package, a detached GPG signature (`.asc`), and a SHA256
checksum. Releases are signed with the maintainer key published as `microide-signing-key.asc` on the
release page (fingerprint `0E32 39B7 1B0F 9598 B71A  FB7B 6D33 9CCB FC51 5D70`).

```sh
# one-time: import the maintainer signing key
gpg --import microide-signing-key.asc

# verify the package signature and checksum
gpg --verify microide_3.1.0_amd64.deb.asc microide_3.1.0_amd64.deb
sha256sum -c microide_3.1.0_amd64.deb.sha256
```

A "Good signature" line plus a matching checksum means the package is authentic and intact.

## Current UI Preview

See the editor, side-by-side diff, three-way merge, debugger, and control channel in the gallery and
hero video on the [project site](https://pablojimenezmateo.github.io/microide/). Those assets are
captured from the running app by `tools/capture-media.sh` and regenerated on every release (see
[`dev-docs/project/media-generation.md`](dev-docs/project/media-generation.md)), so they stay in sync
with the shipped UI. The most honest look is still the running app: build it in two commands (see
[Build](#build)) and open your own project.

## What Works Today

Mature enough to use day-to-day on the maintainer's own work:

- editor: open / save / undo / redo, soft wrap, syntax highlighting with checkpointed state,
  multi-cursor (Alt+click, add-cursor-at-match, Shift+Alt+drag and Ctrl+Shift+Alt+Arrow column/box selection), folding,
  indent guides, bracket match, auto-close / surround driven by a language contract, snippets,
  save normalization
- compare and merge tabs: working-tree vs HEAD, vs arbitrary commit, outgoing-base-branch files,
  three-way merge with per-hunk picks and whole-side apply, `[`/`]` navigation
- git sidebar: working-tree changes, staging / discard, conflicts open into the merge tab,
  outgoing-branch file view, commit-picker overlay
- project search: async, literal and regex, replace-in-project (literal & regex), file finder
- terminal: PTY tabs, scrollback, selection / copy / paste, alternate screen, common ANSI paths
  needed by real interactive programs
- session restore across restarts; per-project config and accent color
- Lua 5.4 plugin runtime with host-owned registries

Shipped but with caveats (see [Known Limitations](#known-limitations)):

- debugger (DAP): breakpoints, stepping, call stack, variables, watch, hover, exception
  breakpoints, multi-session, and a console REPL — validated end-to-end against gdb 17.2. It is
  opt-in (`debug.enabled`, default off), and adapter coverage beyond gdb is still expanding
- LSP transport: implemented and tested against fake servers; real-world server validation is
  ongoing
- Tool downloader / SHA verification: implemented, not exercised against production tool catalogs
- Native file-watch backend: Linux `inotify` is wired into `FileIndex`; project search and file finder consume index snapshots
  instead of rescanning on each refresh. First-load indexing and large watcher bursts can still
  show refresh lag in large repositories.

## Git Workstation Workflow

Current validated flow:

1. Open a local repository (`microide /path/to/repo`) and switch to the **Git** sidebar.
2. Inspect grouped sections: **Conflicts**, **Staged**, **Unstaged**, **Untracked**, **Outgoing**.
3. Open unstaged or staged diffs from sidebar rows (or from compare tabs), then stage/unstage by
   file, hunk, or selected lines where text mapping is available.
4. Use discard actions only after confirmation/preview prompts.
5. Open conflicted files into the merge tab, resolve hunks, then stage resolved files.
6. Open commit workflow from the Git sidebar, verify staged summary, write subject/body, and
   commit.
7. On commit failure, read status/output feedback, fix the issue, and retry without losing draft
   text.

Known workflow boundaries:

- Binary, submodule, and some complex rename/file-directory conflicts are recognized but not
  merged hunk by hunk in the three-way merge UI; a binary one is resolved whole with Accept
  Current / Accept Remote (`git-accept-local` / `git-accept-remote`).
- Patch staging for hunk/selected-lines can fail when the diff is stale; refresh and retry.
- Branch review markers should not be treated as a durable review database.

## Known Limitations

Honest list of what this is not, or what is unfinished. Read this before adopting microide for
serious work.

- **No comparative benchmarks.** Internal baselines compare microide against itself; the project
  has not been measured against VSCode, Zed, Helix, or any other editor. Claims like "fastest" or
  "lower CPU than X" are not supported here and are not made.
- **Piece-tree text model with a 32-bit offset ceiling.** The editor handles UTF-8 at codepoint
  boundaries for cursor movement and IME. Storage is a piece tree over an immutable original buffer
  plus an append-only add buffer: edits are O(log n) splices with no per-line heap allocation
  (see `src/editor/TextBuffer.h`). Buffer offsets are 32-bit, so there is a practical ~4 GiB
  per-file ceiling; behavior on extremely large files and pathological single long lines is still
  under measurement.
- **Capability-sandboxed plugins, not full isolation.** Plugin filesystem/process access is
  enforced per-plugin (default-deny process, project-scoped fs, Linux kernel confinement of
  spawned children), but the Lua state still runs in-process. See
  [Security & Trust Model](#security--trust-model).
- **Recovery-mode startup only.** `--disable-plugins` and `--safe-mode` skip user-scope plugins
  and (for safe mode) workspace/session restore. These are recovery/trust aids, not a sandbox.
  Opening a repository still does not load plugin code from that repository; only user-installed
  plugins under `~/.config/microide/plugins/` run when plugins are enabled.
- **Single-window only.** No detached OS windows. This is deliberate (see
  `openspec/specs/product-vision/spec.md`), not a bug.
- **No native OS menu bar.** The menu bar is rendered by the app.
- **Terminal escape coverage is "what real shells need," not exhaustive.** Programs that depend on
  uncommon DEC/xterm sequences may render incorrectly.
- **Linux-only.** Linux is the only supported host. macOS and Windows are not supported build
  targets; building and running on them is unsupported.
- **Debugger/DAP is opt-in.** A built-in DAP debugger ships (breakpoints, stepping, call stack,
  variable inspection, watch/REPL, multi-session). It is gated behind `debug.enabled`, which
  defaults to **off**; enable it before the `debug-*` commands do anything.
- **No plugin marketplace, remote install, or signed-plugin verification.** Deliberate non-goal.

If you find a bug or a limitation that is not listed, that itself is a bug — please file it.

## Security & Trust Model

microide is a local desktop application that runs with your user privileges. Plugins run in-process
(on a dedicated worker thread, off the UI thread) but under an enforced per-plugin capability
sandbox; that narrows, but does not eliminate, the trust you place in them. Treat it accordingly.

**Plugins are capability-sandboxed local code.** When you open a project, microide loads Lua plugins
only from:

- `~/.config/microide/plugins/<plugin-id>/init.lua` — user-scope plugins

Project-local directories such as `<project-root>/.microide/plugins/` are ignored. That prevents
cloned repositories from executing plugin code just because you opened them.

Plugins declare a `capabilities` table in their `init.lua` descriptor, which the host enforces:

- **Filesystem** (`ctx.files.*`) is contained to the active project root (and, for `"data"` scope,
  the plugin's `ctx.workspace.data_dir()`). Absolute paths and `..` escapes outside those roots are
  refused. Default: project-scoped read+write.
- **Process execution** (`ctx.process.run` / `run_async`, and contributed formatters / language
  servers / tasks) is **default-deny**: a plugin must declare `process.exec`, optionally with an
  `argv[0]` allowlist. On Linux, permitted children are additionally confined in the kernel —
  Landlock restricts *writes* to the project + plugin data dir, and (when network is not granted) a
  seccomp filter denies new IPv4/IPv6 sockets. Scope this honestly: the system stays
  *readable/executable* (so binaries and shared libraries resolve), `/tmp`, `/dev`, `/run`, and
  `/var/tmp` stay writable for scratch space, and the seccomp rule blocks only `AF_INET`/`AF_INET6`
  (local `AF_UNIX`/`AF_NETLINK` sockets are still allowed). Every kernel layer is **best-effort and
  fail-open**: on a kernel without Landlock/seccomp it is skipped, because the in-process capability
  gate — not the kernel layer — is the primary boundary. microide probes this support at startup and
  reports it (see below).
- **The Lua runtime** uses a narrow stdlib (`base`, `table`, `string`, `math`, `utf8`, `package`) —
  no `io`/`os` — with `package.path` pinned to the plugin directory and `package.cpath`/`loadlib`
  disabled, so plugins cannot `require` arbitrary modules or load native libraries.
- **Execution** runs on a dedicated worker thread under a per-call watchdog (a runaway plugin call
  is aborted rather than freezing the editor), and rendering contributions (decorations, content
  surfaces, ghost text) are validated, size-capped *data* that the host draws — plugins never touch
  the renderer directly.

This is real enforcement, not just documentation. On Linux the kernel confinement applies to both
`ctx.process.run` children and contributed language-server processes. Because the kernel layer is
fail-open, microide probes Landlock/seccomp availability once at startup, logs it, and exposes it on
the control channel (`status` query, `sandbox` object) so you can confirm whether kernel confinement
is actually active on your machine rather than silently skipped. What it does **not** do: first-run
capability prompts, signature/marketplace trust, or isolating the Lua state itself out of process. A
plugin you grant `process.exec` can still run tools that read your whole project. Only install
plugins you trust into `~/.config/microide/plugins/`.

**Recommendations:**

- A plugin with `process.exec` is roughly as trusted as the tools it invokes; review its
  `capabilities` and `init.lua` before installing.
- Only copy or symlink plugins into `~/.config/microide/plugins/` when you trust their source.
- The `plugins-reload` command picks up changes; `--disable-plugins` / `--safe-mode` turn plugins
  off entirely.
- Project-local plugin loading remains out of scope. See [SECURITY.md](SECURITY.md) and
  [dev-docs/project/git-workstation.md](dev-docs/project/git-workstation.md) for supported scope.

**Still out of scope.** The capability sandbox above (capability-scoped APIs, narrowed Lua stdlib,
per-plugin allowlists, kernel confinement of children) is implemented and enforced today. What is
*not* planned for the immediate roadmap is the next tier of isolation: running the Lua state
out-of-process, first-run capability prompts, and plugin signing / marketplace trust. If a plugin
marketplace or remote install flow is ever pursued — currently a deliberate non-goal — out-of-process
isolation would need to land first. For fully untrusted code, prefer external isolation (VM /
container) on top of the capability sandbox.

For the full plugin trust documentation see [guidelines/plugin-trust-model.md](guidelines/plugin-trust-model.md).

## Performance & Benchmark Methodology

microide ships a perf harness with committed baselines. The harness is reproducible locally; it
does not currently produce numbers that can be compared to other editors.

What is measured:

- **Startup** — `cold_startup_no_project`, `cold_startup_small_project`, `cold_startup_large_project`
- **Editing throughput** — `typing_small_file`, `typing_large_file`, `scroll_large_file`,
  `multi_tab_cycle`
- **Search / index** — `project_search_literal`, `project_search_regex`, `search_first_result`,
  `file_finder_cold`
- **Shell surfaces** — `compare_tab_open`, `merge_tab_open`, `compare_scroll_large_fixture`,
  `merge_scroll_large_fixture`, `git_sidebar_activate`
- **Repo-open memory** — `repo_open_rss_idle` (asserts a steady-state RSS budget after open)
- **Terminal** — `terminal_scroll_long_output`
- **Idle behavior** — `idle_soak_30s` (asserts near-zero wake events at rest), `long_soak_8h`,
  `switch_and_idle`
- **Diff hot paths** — standalone `microide_diff_bench`
- **Search** — standalone `microide_search_bench`

How it is measured:

- isolated app-root: `XDG_CONFIG_HOME` / `XDG_STATE_HOME` / `XDG_CACHE_HOME` / `XDG_DATA_HOME`
  are redirected into a per-process tempdir so the developer's real config never leaks in
- fixed seed (`MICROIDE_PERF_SEED=1337`)
- software renderer hint (`SDL_HINT_RENDER_DRIVER=software`), fixed window size, dummy audio
- committed fixtures under `tests/perf/fixtures/`
- per-scenario JSON baselines under `tests/perf/baselines/`
- explicit "smoke" vs "gate" split: smoke covers fast regression signal, gate provides the
  reference baseline used by `--reference-runner=perf-runner-v1`
- report metadata records `runner_class`, `provenance`, and resolved SDL drivers; baseline updates
  must come from `provenance: reference` runs

What is **not** measured:

- microide's startup / memory / CPU vs VSCode, Zed, Helix, Sublime, or any other editor. The
  project has no third-party comparative numbers and does not publish any.
- large-file open-to-first-paint is not yet a dedicated gate scenario. Advisory scenario
  `large_file_open_first_paint` exists for explicit local runs, but the gated suite is still
  stronger on typing, scrolling, save normalization, and compare/merge interaction than on the
  initial-paint path for very large files.
- behavior on GPU-accelerated paths. The reference harness pins the software renderer for
  determinism; GPU-accelerated paths (e.g. the batched-text glyph atlas) do run when a GPU is
  present but are validated separately, not by the gated suite.
- multi-host comparison. `perf-runner-v1` is one self-hosted runner class; results from other
  machines are advisory only.
- LTO as a proof that extraction costs are gone. LTO currently helps recover some
  cross-translation-unit optimization loss from editor extractions, but any remaining
  sticky-scroll/render-path regression should be profiled directly. Do not treat LTO as proof
  the extraction is free.

Quick local run:

```bash
cmake --preset microide-perf
cmake --build build/microide-perf-make -j8
xvfb-run -a ./build/microide-perf-make/microide/microide_perf --smoke
```

Full docs: [`dev-docs/performance/perf-harness.md`](dev-docs/performance/perf-harness.md),
[`dev-docs/performance/runtime-profiling.md`](dev-docs/performance/runtime-profiling.md),
[`dev-docs/performance/startup-tracing.md`](dev-docs/performance/startup-tracing.md).

## Companion Docs

- [`CHANGELOG.md`](CHANGELOG.md) — release history
- [Project site](https://pablojimenezmateo.github.io/microide/) (GitHub Pages; `docs/` in the repo)
- [`dev-docs/README.md`](dev-docs/README.md) — developer documentation index
- `dev-docs/project/active-work.md`
- `dev-docs/project/implementation-guide.md`
- `dev-docs/project/known-tech-debt.md`
- `guidelines/plugin-trust-model.md`
- `dev-docs/performance/perf-harness.md`
- `dev-docs/performance/runtime-profiling.md`
- `dev-docs/performance/startup-tracing.md`
- `openspec/specs/product-vision/spec.md`

## Build

Requirements:
- CMake 3.28+ and a C++20 compiler
- `pkg-config`
- SDL3 development package
- PCRE2 (`libpcre2-8`) — **required**; CMake stops with a fatal error if it is missing
- Recommended (each degrades gracefully if absent):
  - SDL3_ttf — the real font backend (without it, the built-in bitmap fallback is used)
  - Lua 5.4 — the plugin runtime (without it, Lua plugin support is disabled)
  - fontconfig — accurate `editor.font_family` matching (without it, a directory scan is used)

On Debian/Ubuntu:

```bash
sudo apt-get install -y cmake ninja-build pkg-config patch \
  libpcre2-dev liblua5.4-dev libfontconfig-dev libfreetype-dev libharfbuzz-dev \
  libx11-dev libxext-dev libxcursor-dev libxi-dev libxfixes-dev libxrandr-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libwayland-dev libegl-dev \
  libdbus-1-dev libibus-1.0-dev libdecor-0-dev libudev-dev
```

SDL3 and SDL3_ttf are not installed: the configure step downloads pinned,
hash-checked releases, applies microide's patches (`cmake/patches`) and links
them statically. The headers above are what SDL builds its X11, Wayland and
input-method support from. The published `.deb` therefore needs nothing beyond
the archive.

On other distributions, install the equivalent `-dev`/`-devel` packages.

Default build:

```bash
cmake -S . -B build
cmake --build build -j8
./build/microide/microide            # opens the current directory as the project
./build/microide/microide notes.txt  # opens the file, its directory as the project
```

With Nix (flakes), no dependencies to install:

```bash
nix build        # optimized binary -> ./result/bin/microide
nix run          # build and launch
nix develop      # drop into a shell with the full toolchain
```

Local Debian package:

```bash
./scripts/package-deb.sh
sudo ./scripts/install-deb.sh
```

The package installs `microide` into `/usr/bin`, shared assets into
`/usr/share/microide/assets`, and desktop-launcher metadata into the standard
XDG application and icon locations.

Because no Debian-family distribution packages SDL3 yet, the `.deb` bundles
`libSDL3.so.0` and `libSDL3_ttf.so.0` into `/usr/lib/<triplet>/microide` and
reaches them through an `$ORIGIN`-relative `RUNPATH`; every other dependency is a
normal `Depends:` entry satisfied from the archive. `scripts/ci/verify-deb-runtime.sh`
proves that by launching the packaged binary with the loader cache inhibited and
the library path restricted to stock system directories, and CI additionally
installs the package into a stock `ubuntu:24.04` container and runs it. Releases
are refused if either check fails.

Platform-specific setup, dependency install, and bring-up notes live in dedicated docs:

- [dev-docs/platform/linux-build.md](dev-docs/platform/linux-build.md) — Ubuntu/Debian, including building SDL3/SDL3_ttf from source
- [dev-docs/platform/host-platform-bringup.md](dev-docs/platform/host-platform-bringup.md) — local build, launch, and focused host-facing regression slice

## Project State

Per-project config and session files live under
`~/.local/state/microide/projects/<project-name>-<hash>/`.

Each project gets a persisted default accent color on first open; override it with
`project-base-color "#rrggbb"` in the per-project `config` file.

## Controls

Shortcuts follow VSCode's defaults where they apply, so most muscle memory carries
over. Compare, merge, and the git sidebar add their own single-key actions.

| Key | Action |
|-----|--------|
| `Ctrl+p` | Open file finder (fuzzy quick-open; `file:line[:col]` opens at a line, a leading `>` switches to commands, `:` to Go to Line) |
| `Ctrl+b` | Toggle sidebar |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Switch to the previously used editor of the focused group (hold Ctrl and press Tab again to step further back; releasing Ctrl opens the selected one) |
| `F6` / `Shift+F6` | Move focus to the next / previous visible part: sidebar → editor panes → bottom panel → debug pane |
| `Ctrl+w` | Close active tab |
| `Ctrl+Shift+t` | Reopen the last closed editor, caret where it was (again for the one before) |
| `Ctrl+Shift+b` | Open the project's quick note, caret at its end (works from a focused terminal) |
| `Ctrl+k v` | Toggle the Markdown reading view of the focused Markdown file, in the group beside it |
| `Ctrl+q` | Quit (a hot exit: no prompt, unsaved edits come back on the next launch) |
| `Ctrl+f` | Buffer search |
| `Ctrl+h` | Replace in buffer |
| `F3` / `Shift+F3` | Next / previous match of the current find term (widget open or not) |
| `Ctrl+Shift+f` | Project-wide search in sidebar |
| `Ctrl+g` | Go to line |
| `Ctrl+Shift+l` | Add cursor at all matches |
| `Ctrl+a` | Select whole buffer |
| `Ctrl+c` / `Ctrl+x` / `Ctrl+v` | Copy / Cut / Paste |
| `Ctrl+z` / `Ctrl+y` | Undo / Redo |
| `Ctrl+s` | Save |
| `Ctrl+Shift+s` | Save As… (starts from the file's path; untitled files ask on Ctrl+s too) |
| `Ctrl+Shift+p` / `F1` | Open command palette |
| `Ctrl+1` … `Ctrl+8` | Focus editor group N (the next one is created by splitting right) |
| `Alt+Left` / `Alt+Right` | Go back / forward through the places the caret jumped to (another file, or more than ten lines away) |
| `Shift+arrows`, `Home`, `End`, `Ctrl+Home`, `Ctrl+End` | Extend selection |
| `Home` / `End` | Start / end of the view line (the wrapped row under word wrap); `Home` toggles between the first non-whitespace character and column 0 |
| `Ctrl+Shift+Alt+arrows` | Column (box) selection |
| `Shift+Alt+Right` / `Shift+Alt+Left` | Expand / shrink the selection (word, string, brackets, line, document) |
| `Ctrl+Left` / `Ctrl+Right` | Move by word (`Shift` extends) |
| `Ctrl+Backspace` / `Ctrl+Delete` | Delete the word before / after the caret |
| `Ctrl+Enter` / `Ctrl+Shift+Enter` | Insert line below / above |
| `Shift+Alt+Down` / `Shift+Alt+Up` | Copy line down / up |
| `Esc` | Collapse a multi-caret set back to one caret; then cancel the selection |
| `PageUp` / `PageDown` | Scroll viewport |
| `Ctrl+Up` / `Ctrl+Down` | Scroll the view one line without moving the caret |
| `Ctrl+L` | Select the current line (each press adds the next line) |
| `Ctrl+]` / `Ctrl+[` | Indent / outdent the caret's line or the selected lines |
| `Alt+z` | Toggle word wrap |
| `Ctrl+K M` (or the status bar's language) | Change Language Mode: set the file's language by hand, Plain Text, or Auto Detect; highlighting, the language contract and the language server follow |
| `Ctrl+T` | Search Workspace Symbols: a pick the language server filters as you type; Enter opens the symbol |
| `Ctrl+Shift+O` (or `@` in Quick Open) | Go to Symbol in Editor: the file's symbols (plugin provider, else the language server), filtered as you type; each previews as it is selected, Escape puts the caret back |
| `Ctrl+K Ctrl+T` | Pick a theme (View > Select Theme…): each previews as the selection moves, Escape puts the old one back |
| `Ctrl+\` | Split the editor right |
| `F9` | Toggle a breakpoint on the caret's line (debugger enabled) |
| `F8` / `Shift+F8` | Next / previous problem across files (opens the file; wraps; the message shows as a toast) |
| `Alt+F8` / `Shift+Alt+F8` | Next / previous problem in the file (wraps; the message shows as a toast) |
| `Ctrl+Shift+e` / `Ctrl+Shift+g` / `Ctrl+Shift+m` | Show the project, source control, or problems sidebar |
| `Shift+PageUp` / `Shift+PageDown` in terminal | Page through the transcript (`Ctrl+Shift+C` copies the selection, `Ctrl+Shift+V` pastes) |
| `` Ctrl+` `` / `` Ctrl+Shift+` `` | Toggle the terminal (show and focus it, or hide it when it has the keyboard) / open a new terminal |
| `Ctrl+J` / `Ctrl+Shift+J` | Toggle the bottom panel / maximize it (immersive terminal: only the menu bar and project strip stay; any editor, sidebar or debug-pane focus restores it) |
| `Ctrl+Shift+\` in terminal | Split the terminal into a pane to the right (up to six per tab) |
| `Alt+Left` / `Alt+Right` in terminal | Focus the pane to the left / right (with one pane the chord reaches the shell) |
| `Ctrl+PageUp` / `Ctrl+PageDown` in terminal | Previous / next terminal tab |
| `Ctrl+Shift+N` | Go to the next terminal that rang or notified unseen, in any open project |
| `Enter` in an exited terminal | Relaunch it in place with the same cwd and command |
| `F2` / `Delete` in the file tree | Rename / delete the selected entry (Delete asks first) |
| Drag a file-tree row | Onto an editor pane: open it there (on a pane's edge, in a new pane carved from it); onto a folder: move it there (`Ctrl` held: copy); onto the terminal: type its quoted path |
| `Ctrl+X` / `Ctrl+C`, then `Ctrl+V` in the file tree | Move / copy the selected entry into the selected folder (also Cut / Copy / Paste on the tree's menu); a copy onto a taken name becomes `name copy.ext`, and a moved file's open tabs follow it, unsaved text included |
| `Alt+[` / `Alt+]` in compare/merge | Previous / next hunk (bare `[` / `]` too while reviewing compare rows; while typing in a diff's working side they are brackets) |
| `Alt+I` `Alt+B` `Alt+C` `Alt+M` in merge | Apply incoming / base / current / both for the selected hunk |
| `Alt+1` / `Alt+2` in merge | Apply both, current first / incoming first |
| `Alt+O` in compare/merge | Open the working-tree file at the corresponding line (bare `o` while reviewing compare rows) |
| `j` `k` / `a` `A` / `c` `C` / `d` `D` reviewing compare rows | Move / stage hunk or lines / unstage hunk or lines / discard hunk or lines (letters are text while typing in the working side) |
| `Ctrl+K Ctrl+Alt+S` / `Ctrl+K Ctrl+N` / `Ctrl+K Ctrl+R` in a diff | Stage / unstage / revert the selected lines, else the change at the caret (VS Code's Selected Ranges; also on the Git menu; revert asks first) |
| `Shift+F10` / the Menu key in a sidebar list | The selected row's context menu: Stage / Unstage / Discard / Open File in the git view, Reveal / Copy Path on a search hit or problem, the file tree's menu |
| Typing in the file tree, git view or search results | Select the next row whose name (or matched line) starts with what was typed |
| `Ctrl+Shift+H` | Replace in Files: the search view, the keyboard in its replace field |
| Click a breadcrumb segment, or `Ctrl+Shift+.` | Browse that folder's entries (the file segment, and the key: the file's own folder) in a pick; subfolders browse on, files open |
| Click the status bar's `LF`/`CRLF` or `Spaces: 4` | Change End of Line Sequence (an undoable edit that dirties the file) / Indentation (spaces or tabs, tab size) |
| `Ctrl+c` in terminal (with selection) | Copy terminal selection |
| `Ctrl+Shift+A` in terminal | Select the whole transcript (also on the terminal's context menu) |
| Double-click / triple-click in terminal, then drag | Select by words / by lines (the clicked one is kept); `Shift`+click extends the selection (with a program that owns the mouse, `Shift`+drag selects instead) |
| `Ctrl+Shift+v` or `Shift+Insert` in terminal | Paste into terminal |
| Click a URL or a `path:line:col` in terminal output | Open the link, or the file at that line in the editor |
| `Ctrl`+click in editor | Go to definition |
| Middle-click tab | Close tab |
| Double-click the tab strip's empty space | New untitled editor in that group |
| Mouse wheel on tab strip | Scroll tab overflow |

Mouse: click to focus/open, drag to reorder tabs within their strip, wheel to scroll editor/sidebar/terminal.

Drag and drop: drop a file onto the window to open it as a tab, or a folder to open
it as the project. Dropping a file when no project is open opens its parent folder
as the project first, so a drop onto the welcome screen works.

Right-click in editor: **Copy with Context** (copies `relative/path:line` + selection),
**Copy Reference** (just `relative/path:line`, or `:first-last` for a selection) and
**Terminal: Insert Reference** (`Ctrl+Alt+K`: types that reference into the running terminal and
moves the keyboard there — pointing an agent at code without pasting it).  
Right-click terminal tab: **Copy Last Command and Output**.

## Commands

Run commands from the command palette (`Ctrl+Shift+p`). Current commands:

- `code-actions`
- `format-document`
- `format-json [path]`
- `rename-symbol [new-name]`
- `command-palette`
- `focus-notifications`
- `notification-action <row-key|row-index> <action-label|action-index>`
- `banner-action <Compare|Reload|Overwrite|Keep|Retry|Save As>`
- `show-output <channel-id>`
- `remote-open [[user@]host[:port]:/path]`
- `remote-resolve <path> <local|remote|compare|merge>`
- `remote-resolve-all [root] <local|remote>`
- `remote-blocked <path|root> <retry|replace>`
- `remote-conflicts [root]`
- `remote-remove-mirror <root> [discard]`
- `remote-show-log [host]`
- `remote-local-terminal`
- `remote-status [host]`
- `remote-stop-server [host]`
- `remote-restart-server [host]`
- `remote-attach-terminals <host> <handle>...`
- `remote-close-terminals <host> <handle>...`
- `remote-end-process <host> <handle>`
- `remote-disconnect [host]`
- `remote-reconnect [host]`
- `remote-sign-in [host]`
- `remote-copy-command <host> <ssh|install|linger>`
- `remote-changes [root]`
- `remote-clear-changes [root]`
- `remote-file-history [version]`
- `remote-open-session [root]`
- `remote-apply-deletes [root]`
- `remote-forward-port <port> [host]`
- `remote-unforward-port <port> [host]`
- `open-url <url>`
- `cancel-save-wait <id>`
- `colorscheme [name|list]`
- `toggle-theme`
- `theme-reload`
- `toggle-fullscreen`
- `completion`
- `insert-snippet`
- `compare [path] [commit-prefix]`
- `compare-files <left> <right>`
- `compare-clipboard`
- `merge <base> <incoming> <current> [output]`
- `review-conflicts`
- `review-branch [ref]`
- `review-commit [commit]`
- `review-checkpoint`
- `review-checkpoint-mark`
- `reveal-in-file-manager [path]`
- `find-in-folder [folder]`
- `terminal-here [folder]`
- `reveal-in-tree`
- `files [query]`
- `find-references`
- `call-hierarchy [incoming|outgoing]`
- `focus <editor|sidebar|panel>`
- `focus-next-part`
- `focus-previous-part`
- `goto-definition`
- `goto-symbol [query]`
- `language-mode [language|auto|plaintext]`
- `next-problem`
- `previous-problem`
- `next-diagnostic`
- `previous-diagnostic`
- `goto-type-definition`
- `goto-implementation`
- `goto-declaration`
- `workspace-symbol [query]`
- `signature-help`
- `goto [line[:col]]`
- `git-refresh`
- `git-stage-all`
- `git-discard-all`
- `git-switch-branch [branch]`
- `git-worktrees`
- `git-commits`
- `git-create-branch <name> [start-point]`
- `git-fetch`
- `git-init`
- `git-add-remote <url> [name]`
- `git-pull`
- `git-push`
- `git-publish-branch`
- `git-sync`
- `git-stash [message]`
- `git-stash-pop`
- `git-commit`
- `git-stage-selected-ranges`
- `git-unstage-selected-ranges`
- `git-revert-selected-ranges`
- `git-accept-local [path]`
- `git-accept-remote [path]`
- `terminal-find [query]`
- `terminal-rename [name]`
- `mark-branch-file-reviewed`
- `unmark-branch-file-reviewed`
- `mark-branch-hunk-reviewed`
- `unmark-branch-hunk-reviewed`
- `clear-branch-review-state`
- `add-review-comment`
- `copy-review-comments [path]`
- `term-insert-review-comments [path]`
- `branch-review-comment <text>`
- `diff-ignore-whitespace`
- `diff-show-whitespace`
- `diff-copy-hunk`
- `diff-copy-patch`
- `diff-copy-path`
- `diff-next-file`
- `diff-previous-file`
- `diff-next-change`
- `diff-previous-change`
- `merge-copy-remote`
- `merge-copy-local`
- `merge-reset-conflict`
- `merge-reload`
- `merge-keep-my-edits`
- `merge-previous-conflict`
- `merge-next-conflict`
- `merge-next-unresolved`
- `merge-toggle-base`
- `merge-mark-resolved`
- `merge-open-result`
- `indent-width [n]`
- `jump <line[:col]>`
- `open [path]`
- `reveal <path> <line[:col]>`
- `tab-to-group <group> [slot]`
- `about`
- `keyboard-shortcuts`
- `markdown-view-toggle`
- `settings`
- `project-close`
- `project-next`
- `project-open [path]`
- `project-prev`
- `project-switch <n>`
- `project-search [query]`
- `project-replace [query]`
- `search-refresh`
- `search-toggle-count-all`
- `search-toggle-details`
- `browse-folder [path]`
- `line-ending [lf|crlf]`
- `indentation`
- `plugins-reload`
- `debug-toggle-enabled`
- `debug-start`
- `debug-stop`
- `debug-continue`
- `debug-start-or-continue`
- `debug-step-over`
- `debug-step-in`
- `debug-step-out`
- `debug-pause`
- `debug-reverse-continue`
- `debug-step-back`
- `debug-restart`
- `debug-switch-session [n]`
- `debug-stop-all`
- `debug-repl`
- `debug-pick-config`
- `debug-pane-toggle`
- `debug-pane-callstack`
- `debug-pane-variables`
- `debug-pane-watch`
- `debug-pane-breakpoints`
- `debug-show-output`
- `breakpoint-toggle`
- `breakpoint-set <file> <line> [condition]`
- `breakpoint-remove <file> <line>`
- `breakpoint-enable <file> <line>`
- `breakpoint-disable <file> <line>`
- `breakpoint-condition <file> <line> [expr]`
- `breakpoint-hit-condition <file> <line> [expr]`
- `breakpoint-logmessage <file> <line> [message]`
- `breakpoint-clear [file]`
- `breakpoint-function-add <name>`
- `breakpoint-function-remove <name>`
- `breakpoint-function-toggle <name>`
- `breakpoint-function-condition <name> [expr]`
- `breakpoint-exception-condition <filterId> [expr]`
- `debug-launch [name]`
- `debug-run [--type <adapter>] <program> [args...]`
- `set-setting <id> <value>`
- `quit`
- `quick-note`
- `notes-new [folder]`
- `notes-new-folder [folder]`
- `notes-rename`
- `notes-delete [folder]`
- `notes-move [folder] [path]`
- `notes-go [query]`
- `notes-remind [when]`
- `notes-remind-clear`
- `notes-sync`
- `notes-sync-waiting`
- `notes-sync-problems`
- `notes-history [version]`
- `notes-history-restore [version]`
- `notes-history-replace [version]`
- `reopen`
- `revert-file`
- `reopen-closed-editor`
- `navigate-back`
- `navigate-forward`
- `save [path]`
- `save-as [path]`
- `save-all`
- `search [query]`
- `find-next`
- `find-previous`
- `sidebar-close`
- `sidebar-hide`
- `sidebar-show [tool]`
- `sidebar-toggle [tool]`
- `dock-toggle`
- `sidebar-back`
- `sidebar-width <n>`
- `soft-tabs [on|off]`
- `wrap [on|off]`
- `tab [path]`
- `tab-size [n]`
- `tabmove <n>`
- `tabswitch <tab|+n|-n>`
- `term [command]`
- `term-close`
- `term-split`
- `term-pane-left`
- `term-pane-right`
- `term-next`
- `term-prev`
- `term-next-alert`
- `agents-focus [terminal-serial]`
- `term-relaunch`
- `term-select-all`
- `term-toggle`
- `panel-toggle`
- `panel-maximize`
- `panel-tab <n>`
- `tests-discover`
- `tests-run [test-id...]`
- `tree [root]`
- `tree-refresh`
- `tree-collapse-all`
- `ui-scale [n|up|down|reset]`
- `layout-mode-toggle`
- `status-bar-toggle`
- `split-right [path]`
- `split-down [path]`
- `focus-other-group`
- `focus-group <n>`
- `focus-group-left`
- `focus-group-right`
- `focus-group-up`
- `focus-group-down`
- `move-group-left`
- `move-group-right`
- `move-group-up`
- `move-group-down`
- `close-group`
- `copy`
- `copy-reference`
- `term-insert-reference`
- `cut`
- `paste`
- `redo`
- `type <text>`
- `key <chord> [count]`
- `show-hover`
- `pointer [mods+]<move|down|up|click|wheel|drop> <x> <y> [button|notches|path] [clicks]`
- `compose <edit <start> <length> <text>|commit <text>|cancel>`
- `select-all`
- `undo`
- `jump-to-matching-bracket`
- `toggle-line-comment`
- `toggle-block-comment`
- `toggle-task`
- `move-line-up`
- `move-line-down`
- `copy-line-down`
- `copy-line-up`
- `insert-line-below`
- `insert-line-above`
- `delete-line`
- `indent-lines`
- `outdent-lines`
- `join-lines`
- `sort-lines-ascending`
- `sort-lines-descending`
- `add-cursor-next-match`
- `add-cursor-all-matches`
- `expand-selection`
- `shrink-selection`
- `add-cursor-above`
- `add-cursor-below`
- `add-cursors-to-line-ends`
- `column-select-up`
- `column-select-down`
- `column-select-left`
- `column-select-right`
- `fold`
- `unfold`
- `fold-all`
- `unfold-all`
- `toggle-fold`
- `toggle-editor-folding`
- `toggle-editor-sticky-scroll`
- `toggle-editor-indent-guides`
- `toggle-editor-render-whitespace`
- `toggle-editor-bracket-match-highlight`
- `toggle-editor-auto-close`
- `toggle-editor-surround`
- `toggle-editor-smart-indent`
- `toggle-editor-toggle-comment`
- `toggle-editor-line-ops`
- `toggle-editor-sort-lines`
- `toggle-editor-add-cursor-at-match`
- `toggle-editor-occurrences-highlight`
- `toggle-editor-search-case-sensitive`
- `toggle-editor-snippets`
- `toggle-editor-save-trim`
- `toggle-editor-save-ensure-newline`
- `toggle-editor-auto-detect-indent`

Merge example:
```
merge /path/to/base.txt /path/to/incoming.txt /path/to/current.txt /path/to/result.txt
```

## Benchmarks & Profiling

**Diff benchmark:**
```bash
./build/microide/microide_diff_bench /path/to/repo path/to/file [--runs=N]
```
Reports diff stage timings, compare syntax timing, row-decoration build/paint timing, warm render timing, and cache hit rates.

**Search benchmark:**
```bash
./build/microide/microide_search_bench /path/to/repo query [--regex] [--case=smart|sensitive|insensitive] [--hidden] [--runs=5]
```

**Runtime profiling:**
```bash
env MICROIDE_PERF_TRACE=1 MICROIDE_PERF_TRACE_MIN_MS=1 MICROIDE_TRACE_REDRAW=1 \
  ./build/microide/microide
```
See `dev-docs/performance/startup-tracing.md` and `dev-docs/performance/runtime-profiling.md` for full workflows.

## Plugin Runtime

- Safe startup: `microide --disable-plugins` or `microide --safe-mode [project-path]` —
  see [SECURITY.md](SECURITY.md) and [dev-docs/project/git-workstation.md](dev-docs/project/git-workstation.md)
- User plugins: `~/.config/microide/plugins/<plugin-id>/init.lua`
- Repo examples: `plugins/` (copy or symlink into the user plugin directory)
- Entry point: `return require("microide").plugin({...})`
- Lifecycle hooks: `setup`, `on_project_open`, `on_project_close`, `on_buffer_open`, `on_buffer_save`, `shutdown`.
  A plugin stays loaded when you switch projects; what it registers in `on_project_open` is removed when that project closes.
  It hears `on_buffer_open` once for a file that stays open, not again each time you return
- Host API: `ctx.log`, `ctx.commands.add`, `ctx.sidebar.add/show`, `ctx.workspace.*`,
  `ctx.files.*`, `ctx.process.run`, `ctx.diagnostics.*`, `ctx.hover.add`,
  `ctx.settings.*`, `ctx.menus.add`, `ctx.keybindings.add`, `ctx.status.*`,
  `ctx.formatters.add`, `ctx.save_participants.add`, `ctx.completion.add`,
  `ctx.code_actions.add`, `ctx.tasks.add`, `ctx.tools.add`, `ctx.tests.add`,
  `ctx.scm.add`, `ctx.annotations.add`
- Syntax: `syntax/*.lua` inside the user plugin directory, loaded at startup and on `plugins-reload`

## License

microide is released under the [MIT License](LICENSE).
Copyright © 2026 Pablo Jiménez Mateo.
