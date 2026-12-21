# Proposal

## Why

Notes exist on one machine only: a note written at work is not there at home, and a
lost disk loses every note. They are also filed under a key derived from the
project's local path, so the same project has a different notes folder on every PC
and a moved project starts with none. Both must be fixed before notes can be relied
on, and the second must be fixed first, because notes cannot be synced between
machines while their paths are machine-specific.

## What Changes

Three phases, each shippable alone, in this order.

**1. Folders replace scopes**

- The notes folder becomes one tree the user owns: folders can be created, renamed,
  nested, moved and deleted, and a note can be moved between them. Notes may also
  sit at the root.
- **BREAKING** `general/` and `projects/<key>/` are migrated once to ordinary
  top-level folders: `General` and one folder per project, named after the project.
- **BREAKING** A project no longer has notes of its own. There is no link of any
  kind between a project and a folder; the Notes place shows the same tree in every
  project.
- **BREAKING** The Quick Note is one note for the user, `notes` at the root of the
  tree, not one per project. The old per-project quick notes become ordinary notes
  named `notes` in their project's folder.
- The Notes place lists the tree instead of two sections; the filter and Go to Note
  search the whole tree, so the `Other projects` section goes away.
- Attachments stay in one `attachments/` folder per notes folder; moving a note
  moves the attachments only it uses.

**2. Sync through one hub**

- A new setting names one ssh host as the notes hub. Every PC keeps all notes as
  plain files and works fully offline; the hub is where the PCs meet.
- Changes are pushed only against the version last agreed with the hub, pulled when
  the hub changed, and merged three ways when both changed.
- Edits that do not overlap, and text added by both sides at the same place, merge
  silently. A true overlap gives the note the hub's text and keeps this PC's
  version beside it as a conflict copy with an attention mark. Nothing asks.
- An edit beats a delete, an edit follows a rename, the first link of a PC only
  adds, and a mass delete is held until approved.
- A note deleted on another PC goes to this PC's desktop trash; a version replaced
  by a pull is kept in this PC's version history.

**3. Reminders travel**

- **BREAKING** A reminder becomes one small file in the notes tree instead of an
  entry in a per-machine record, so it syncs like a note: set on one PC, it rings on
  every PC that is running, and seeing it on one clears it on the others.
- While sync is on, microide connects to the hub at startup to learn of reminders
  set elsewhere.

Not in this change: sharing notes with other people, encryption at rest on the hub,
sync targets other than an ssh host running the microide server, a mobile client,
drag and drop of notes between folders, and any automatic link between a project
and a folder.

## Capabilities

### New Capabilities

- `notes-sync`: the contract of syncing the notes tree between machines through one
  ssh hub: what is pushed and pulled and when, merging, conflict copies, deletes and
  renames, the first link, held mass deletes, offline work, and what the Notes place
  and the control channel report about it.

### Modified Capabilities

- `notes`: storage becomes one user-owned tree; the project key requirement is
  removed; the Quick Note becomes one root note; "always on this machine" becomes
  "never waits for a host"; the zero-cost rule gains the sync and reminder
  exceptions.
- `notes-place`: the two sections become a folder tree; folder actions and Move to
  Folder are added; the filter and Go to Note search the whole tree; the
  `Other projects` requirements are removed.
- `markdown-reading-view`: a note's code link falls back to the open local project's
  root for every note, not only a project note; the outside-the-notes check uses the
  whole notes folder, so links between folders work.
- `note-attachments`: "scope" becomes "folder"; moving a note moves the attachments
  only it uses.
- `note-reminders`: reminders are stored with the notes and travel between
  machines; seeing or snoozing one on one machine applies on the others.
- `persisted-state-format`: the user-level reminders record is removed in favour of
  one record file per reminder in the notes tree.

## Impact

- **Kernel** (`src/project`): `NotesLibrary` (scopes become folder paths, folder
  operations, the migration), `NoteReminders` storage, and the remote mirror engine
  (`src/project/remote`), which gains a notes policy: union on first link, merge
  instead of parking, conflict copies, trash on pulled deletes.
- **Server** (`src/server`): the host's own notes folder served as the named root `notes`, resolved under its data
  directory. Client and server ship together, so the wire may change.
- **Workspace**: `NotesService` (tree rows, folder actions, move), a new sync
  service that owns the hub link, `NoteReminderService` (file-backed store), Quick
  Open's note mode, the settings registry, command, menu and action registries, the
  control `ui` query.
- **Persistence**: the reminders record is retired; per-project state keeps which
  folders are expanded; a one-time migration map re-points restored note tabs.
- **Specs and docs**: the five specs above plus `notes-sync`; README, CHANGELOG,
  `active-work.md`, `implementation-guide.md`, `control-channel.md`, the man page.
- **Tests and QA**: kernel tests for the tree, the migration and the merge; the
  remote fault matrix extended to the notes root; new QA flows for folders and for
  two clients syncing through a loopback hub; a fuzz target for the reminder file.
- **Cost**: with sync off, nothing new runs. With sync on, one hub link exists from
  startup, and a written note costs one push.
