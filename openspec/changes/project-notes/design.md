# Design

## Context

See `proposal.md` for the motivation. What the tree already has, and what
constrains the approach:

- **A per-project key.** `ProjectStateDirectoryName(project_root)`
  (`workspace/WorkspaceProjectPresentation.cpp`) names a project's state
  directory `<sanitized name>-<hash of the normalized root>`. A remote
  project's root is its mirror tree, which is derived from host and host root,
  so the key is stable across `Remote: Remove Mirror`.
  `platform::ResolveAppDirectory(UserDirectoryKind::Data, "microide")` gives
  the data directory.
- **A list surface for host-owned places.** `IsHostOwnedItemView(mode)` places
  (Host, Changed on Host, Conflicts) feed `plugin::PluginHost::SidebarItem`
  rows through `host_view_rows(mode)`; the row carries `label`, `detail`,
  `depth`, `collapsible`, `collapsed`, `dimmed`. Selection, scrolling, keyboard,
  pointer, the control `ui` query and derived damage already exist for it.
- **Autosave.** `MaybeArmAutosaveTimer` / `MaybeAutosaveDirtyTabs`
  (`coordinators/WorkspaceTabCoordinatorShellBridge.cpp`) are gated on the
  `editor.autosave` setting and save with `SaveMode::Autosave`, which skips
  formatting and save-time fixes.
- **Clipboard image and drop.** `SystemClipboard::ReadPng()` exists and is used
  only by terminal paste. `SDL_EVENT_DROP_FILE` reaches
  `ResolveFileDrop` / `ApplyFileDrop` (`workspace/WorkspaceFileDrop.h`) with the
  drop point.
- **Trash, watching, naming.** `platform::MovePathToTrash` implements the XDG
  trash natively. `platform::FileTreeWatcher` watches roots with a native
  backend and a polling fallback. The Files place names a new or renamed path
  through the prompt surface (`RenamePath`).
- **The shell is at its caps.** `WorkspaceShellMembers.inc`, the companion TU
  count and the factory-hook count ratchet down, so nothing here lands on
  `WorkspaceShell`.
- **Chords.** `Ctrl+Shift+B` is unbound. A focused terminal passes only the
  reserved chords (`IsTerminalReservedChord`: `Ctrl+Shift+<key>` among them).

## Goals / Non-Goals

**Goals:**

- Notes that are ordinary files and ordinary editor tabs: no new document
  type, no new tab kind, no index, no format.
- No cost before first use, and no cost at rest after it.
- One service owns notes; the shell, the coordinators and the render path gain
  only calls into it.

**Non-Goals:**

- Rendering Markdown (the `markdown-reading-view` change).
- Any host or wire involvement for remote projects.
- Recovering the notes of a project whose folder moved.

## Decisions

### D1. A kernel library plus one workspace service

`project/NotesLibrary` (SDL-free, in `microide_kernel`) holds everything
deterministic: the notes root and scope folders, the scope-of-path test, name
validation, directory listing, attachment naming, link formatting, and the
scan for `attachments/…` link destinations. `workspace/services/NotesService`
owns the in-memory listing of the two shown scopes, dispatches every file
operation as a job on the editor's write queue (`FileWriteService`, the one the
note's own saves use), applies results on the shell thread when that queue's
completions drain, drops a result whose project is no longer current, and
produces the Notes place's rows. The write queue is serial, so a rename or a
delete runs after any write of the same note already queued; while one is in
flight `MutationInFlight(path)` holds the note's autosave back, so no write
lands at a name that has just been moved or trashed.

*Alternative:* put listing and operations in `SidebarCoordinator`. Rejected:
coordinators translate input, they do not own state, and quick note, paste and
drop need the same operations with the sidebar hidden. *Alternative:* a plugin.
Rejected: plugins contribute data, and notes need autosave, dirty accounting
and drop routing, which are host internals.

### D2. A note is recognised by its path

`NotesLibrary::ScopeOf(path)` answers `General`, `Project(key)` or nothing by a
lexical prefix test against the notes root, resolved once per process. Every
site that treats a note differently (autosave, dirty accounting, the language
server and git gates, paste, drop) asks this one question.

*Alternative:* a flag on `TabEntry`. Rejected: it would be a persisted-format
change, and a flag can disagree with where the file is. The path cannot.

### D3. The Notes place is a host-owned item view

`SidebarMode::Notes`, view id `notes`, joins `IsHostOwnedItemView`. Each
section header is a collapsible depth-0 row; a note is a depth-1 row whose `id`
is its path; a content match's line is the row's `detail`. Activation, rename,
delete and the context menu go through the item view's existing row hooks to
`NotesService`.

*Alternative:* a dedicated list surface with its own layout, paint and damage.
Rejected as duplicate code: the item surface already is a derived-damage
surface with a property test over its row transitions.

The rail glyph is drawn in `render/SidebarRailPaint` from the shared line and
dot primitives. Notes has the lowest overflow rank of the built-in places.

### D4. The listing exists only while it is needed

The listing of a scope (names and modification times, one non-recursive
directory read off-thread) is loaded when the Notes place is first shown, or
when a filter or delete needs it. A `FileTreeWatcher` over the two shown scope
folders is installed while the place is showing and cleared when it is hidden;
the listing is then marked stale and re-read on the next show. microide's own
create, write, rename and delete update the listing directly, so its own
actions never wait on the watcher.

When the native watch backend is unavailable the watcher is **not** left to
poll: the listing is refreshed on show and on window focus gain instead. This
keeps the "no timer on behalf of notes" requirement true on every filesystem.

### D5. Autosave and dirty accounting share one question

Two helpers in one place, used everywhere:

- `AutosavesRegardlessOfSetting(tab)`: true for a note.
  `MaybeArmAutosaveTimer` arms when the active viewport is a note even with the
  setting off, and `MaybeAutosaveDirtyTabs` saves the notes when the setting's
  mode does not trigger a save of everything.
- `CountsAsUnsaved(tab)`: `dirty` for any document, except a note whose last
  write did not fail. The tab strip's close slot, the project tab's dot, the
  `ui` query's `dirty`, the dirty prompts, project close and quit all read it.

Closing a note's tab, switching or closing its project, and quitting first
save dirty notes with `SaveMode::Autosave` and wait for the write through the
existing save-continuation queue, without the progress prompt's question. A
failed write sets a per-document `write_failed` mark that `CountsAsUnsaved`
honours and a successful write clears.

*Alternative:* force `editor.autosave` to `after_delay` for note tabs inside
the settings read. Rejected: the setting is per application, and reading it
with a tab argument would touch every caller.

### D6. Quick note

`ActionId::QuickNote`, command `quick-note`, keybinding `Ctrl+Shift+B` in the
`Global` context without `skips_terminal`, so it is a reserved chord. The
service creates `notes.md` with an exclusive create off-thread when missing,
then opens it through the asynchronous open and, when the buffer is ready,
moves the caret to the end and focuses the editor. It does not show the
sidebar.

### D7. Attachments are stored off-thread and linked on completion

`NotesService::Attach(scope, source, note document identity)` runs one
executor job, `notes::StoreAttachment`: write the whole file to a staging file
beside the target and `fsync` it, then take the free name by a no-replace
rename (`util::RenameNoReplace`) over `AttachmentCandidate` n = 1, 2, …. The
name is claimed only by a complete file, so a crash can leave a swept staging
file but never an empty or partial attachment. The completion, on the shell thread, finds the note's tab by document
identity and inserts the link at its caret as one edit transaction; if the
note is no longer open it removes the stored file. A failure removes the
staging file and the reserved name and posts one notification.

- **Paste.** The editor's paste action, for a note tab, attaches when
  `SystemClipboard::Read()` yields no text and `ReadPng()` yields an image.
- **Drop.** `ResolveFileDrop` gains the pane under the drop point: over the
  editor pane of a note tab a regular file resolves to a new
  `FileDropAction::AttachToNote`, and a directory to `None`.
- **Links.** `NotesLibrary::FormatAttachmentLink` writes
  `![stem](attachments/name)` for an image extension and
  `[name](attachments/name)` otherwise, and wraps the destination in `<…>` when
  the name contains a space or a parenthesis.

*Alternative:* insert the link at the drop and copy afterwards. Rejected: a
failed copy would leave a link to nothing in a note that has already saved
itself.

### D8. Delete and rename

Delete runs one job that reads the scope's notes (the open ones from
`TextViewport::SnapshotText()`, so unwritten text counts), collects the
`attachments/…` destinations, and moves the note and the attachments only it
links to to the trash (`notes::TrashNote`, in the kernel library, so no
workspace file trashes a path itself). Only when the trash succeeds are the
note's tabs closed, without a prompt; when it fails the file and its tab both
stay and one notification gives the reason.

Rename renames with no-replace semantics off-thread, behind any queued write
of the note, then re-points open tabs through the existing external-rename
reconciliation. Unwritten edits stay in the buffer and are written under the
new name.

### D9. The filter

Name matching runs on the shell thread over the in-memory listing. Content
matching is one executor job per query text with a generation counter: a
case-insensitive literal scan of each note's bytes, open notes from their
snapshots, returning the first matching line per note. A completion whose
generation is not the current one is dropped. The filter field is a
`SingleLineEditor` with `SingleLineKeyHandler`.

While the filter holds text, the same job also lists and scans the other
projects' folders under `projects/` and fills an `Other projects` section,
each row labelled by the recent project with that key or the key's name part.
Nothing outside the shown scopes is read while the filter is empty, so unused
notes still cost nothing. A note opened from it is a tab of the current
project, as a General note is; `ScopeOf` names its own project, so it writes
to its own folder. This also reaches a moved project's old notes.

*Alternative:* run `ProjectSearchService` with the scope folder as its root.
Rejected: it brings the gitignore catalog, regex modes and the remote wire for
a job that is a literal scan of a flat folder.

### D10. Notes stay out of the project's machinery

The Files tree, Quick Open and project search are rooted at the project root,
so a note is outside all three by construction; a test pins it. Two gates are
added with `ScopeOf`: the language server client does not send `didOpen` for a
note, and the tab's git mark lookup returns nothing for it without calling
git. A note's external-change reload is the existing open-file path.

### D11. Commands, menu, control channel, persistence

- Commands: `quick-note`, `notes-new`, `notes-rename`, `notes-delete`, and
  `sidebar-show notes`. View menu: Notes. File menu: Quick Note. Each declares
  its context and enabled predicates.
- The Notes place's rows are served by the `ui` query through the item
  surface's existing source.
- The collapsed state of the two sections lives in the project's sidebar
  state (`SidebarState::notes`) and is one optional field of the project
  session record (`ProjectSessionTag::NotesCollapsedSections`, a bit per
  section), written through `PersistenceService` with the rest of the
  session; a record without it reads as both sections open.

## Risks / Trade-offs

- [A General note open in two projects is two buffers] → Each writes within
  the autosave delay and the other reloads through the existing
  changed-on-disk path while it is clean. If both are edited inside the same
  delay, the existing "changed on disk" handling of a dirty buffer applies;
  nothing is overwritten silently.
- [A moved or renamed project loses sight of its notes] → Accepted in the
  design round. The folder name starts with the project's name, so the notes
  are easy to find and move by hand; the user-facing docs say so.
- [A service member on the shell pushes a ratcheting cap] → Read the caps from
  `tests/ArchitectureInvariantsTests.cpp` first; `NotesService` is owned by the
  existing service bundle and reached through a `Services` reference, not a new
  forwarding hook.
- [Forced autosave writes a note the user is still typing] → It is the
  existing after-delay path with the existing delay, and `SaveMode::Autosave`
  applies no transform, so the caret and text never move under the user.
- [A content filter over a very large scope is slow] → It is off-thread and
  latest-wins, so it costs a wait for content rows, never typing latency. A
  perf scenario records it at 2 000 notes.
- [Trash is on another filesystem than the notes] → `MovePathToTrash` already
  reports failure; the note then stays, per the spec.
- [The rail grows to seven places] → The overflow rule already exists, and
  Notes overflows first.

## Migration Plan

Nothing to migrate: the notes folder does not exist until a note is created,
and no persisted record changes shape (one optional field is added). Removing
the feature leaves the notes as plain files in the data directory.
