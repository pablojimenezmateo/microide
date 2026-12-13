# Proposal

## Why

Work on a project produces notes that belong to it but not in it: a plan, a
list of things to check, a screenshot of a failure, the command that finally
worked. Today they go into a file that must be kept out of commits, or into a
separate application that does not know which project is open. microide has no
place for them, and no place for notes that belong to no project at all.

## What Changes

- Notes are plain Markdown files in one folder microide owns, outside every
  repository: `~/.local/share/microide/notes/`, with `general/` for notes that
  belong to no project and `projects/<key>/` for each project. The key is the
  one the project's state directory already uses. Notes are always on this
  machine, for remote projects too; a host is never involved.
- Each scope is a flat list of `<name>.md` files and one `attachments/` folder.
  The file name is the note's name; microide writes nothing of its own into a
  note.
- A Notes place on the sidebar rail lists this project's notes and General as
  two sections, newest first, with a filter that matches names and contents.
  While filtering, an `Other projects` section lists matches from every other
  project's notes.
  Notes need an open project: with none open, the place says so.
- A note opens as an ordinary editor tab. A General note is a tab of whichever
  project is current.
- Notes always save themselves shortly after the last edit, whatever
  `editor.autosave` says. A note is never shown or treated as unsaved.
- One chord, `Ctrl+Shift+B`, opens the scope's default note `notes` with the
  caret at its end, creating it on first use. It works from a focused terminal.
- Pasting a clipboard image into a note, or dropping a file onto one, copies it
  into the scope's `attachments/` and inserts a relative Markdown link at the
  caret.
- Deleting a note moves it to the desktop trash together with the attachments
  no other note of its scope links to.
- Nothing is read, watched or allocated for notes until the Notes place or a
  note is first opened.

Not in this change: folders, moving a note between scopes, browsing another
project's notes, links between notes that follow a rename, tags, pins, daily
notes, and rendering. The rendered view is the `markdown-reading-view` change.

## Capabilities

### New Capabilities

- `notes`: where notes live, the two scopes, naming, how a note opens and saves
  itself, the quick note, deletion, and the rule that notes cost nothing until
  used.
- `notes-place`: what the Notes place on the sidebar shows: its two sections,
  ordering, the filter, creation, rename and delete from a row, and its empty
  states.
- `note-attachments`: attaching by paste and by drop, where attachments are
  stored and how they are named, the link that is inserted, and when an
  attachment is removed.

### Modified Capabilities

- `sidebar-rail-and-dock`: the rail's list of places gains Notes.
- `tab-strips`: a note's tab, and the tab of the project it is open in, never
  show the dirty dot for a note.
- `product-vision`: notes join the built-in, host-owned workflows.

## Impact

- New host-owned service for the notes library (listing, create, rename,
  delete, attach, filter) behind `ProjectBackgroundExecutor`; no file I/O on
  the shell thread.
- `SidebarMode`, `WorkspaceSidebarRegistry`, the rail glyphs, and the
  host-owned item view path gain a Notes place; `sidebar-show notes` resolves.
- Autosave arming and the dirty accounting (`DirtyGroupTabs`, the tab strip's
  close slot, the project tab's dot, the dirty prompts, quit and project close)
  learn that a note is not unsaved work.
- The editor's paste path and the file-drop path gain an attach branch for
  note tabs.
- New commands, one keybinding, menu items, and control-channel coverage; no
  new setting, no new dependency, no persisted-format change beyond the Notes
  place's section state in the existing per-project record.
- `README.md`, `CHANGELOG.md`, `dev-docs/project/implementation-guide.md`,
  `guidelines/ui-shell.md` (the rail and the catalog), and the showcase media.
