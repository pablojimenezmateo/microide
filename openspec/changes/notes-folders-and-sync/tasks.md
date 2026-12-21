# Tasks

Three phases that each land alone: groups 2-4 (folders), 5-8 (sync), 9 (reminders).
Group 1 is a spike that decides how group 5 is built.

## 1. Spike: can the mirror engine carry the notes policy

- [x] 1.1 In a scratch test, point `MirrorSyncEngine` at a non-git host folder through the loopback server with a local tree that already holds files; record what its first sync pushes, pulls and deletes. Done when the result is written into `design.md` D2
- [x] 1.2 Check whether `MirrorStore`'s metadata folder can be placed inside the mirrored tree (`<notes>/.sync`) without being listed or pushed, and whether the server's traversal filter lists `.reminders`. Done when both answers are in `design.md` D4 and D9
- [x] 1.3 Decide: policy on the existing engine, or a notes reconciliation over the same transport and store. Done when `design.md` D2 states the choice and the reasons, and groups 5-6 below are adjusted to it

## 2. Folders in the kernel

- [x] 2.1 Replace `notes::Scope` with a folder path relative to the notes root; one-level folder listing (folders by name, notes newest first; `attachments`, hidden and non-Markdown entries left out). Verify with `microide_kernel_tests Notes`
- [x] 2.2 Folder operations: create, rename, move, trash; note move; name validation extended to folders (`attachments`, leading dot, clash with a note or folder). Verify with kernel tests for each refusal and each operation
- [x] 2.3 Moving a note carries the attachments only it uses, copies shared ones, renames on a clash and reports the link rewrite. Verify with kernel tests for the three `note-attachments` scenarios
- [x] 2.4 The one-time migration of `general/` and `projects/<key>/`, with the old-to-new map record and crash-safe steps. Verify with kernel tests: the three migration scenarios, a run interrupted after each step, and a user folder named `projects` that is left alone
- [x] 2.5 Run the migration on a synthetic legacy tree built with the base commit's own code (real project keys from the recents, two keys with the same name part, a project-scope note named `notes`, attachments with spaces and parentheses, a shared attachment, non-UTF-8 bytes, a hidden file, a symlink, a nested folder), with a reminders record pointing at notes in both scopes and a session holding a tab of a project note; diff every file's bytes before and after. Done when the diff is empty apart from paths, the reminders and the tab follow their notes

## 3. Folders in the Notes place

- [x] 3.1 `NotesService` builds tree rows from the expanded folders only; expanded folders persist per project in place of the collapsed-section flags. Verify with `microide_tests Notes` and a test that a collapsed folder is never read
- [x] 3.2 New Folder, folder rename, folder delete (confirm when it holds notes), and their menu, command and availability entries. Verify with shell tests for the three `notes-place` folder scenarios
- [x] 3.3 `Move to Folder…` and `notes-move [folder]` with the folder pick. Verify with shell tests for a move, a refused clash and a folder moved into itself
- [x] 3.4 Filter and Go to Note search the whole tree; remove the `Other projects` section and its code. Verify with the filter tests rewritten for folders and `rg "Other projects" src` returning nothing
- [x] 3.5 The Quick Note is the root note `notes`; tab disambiguation and the breadcrumb use the folder path; restored note tabs go through the migration map. Verify with shell tests for the `notes` spec's quick-note, tab and breadcrumb scenarios
- [x] 3.6 Row damage and draw-recorder coverage for tree rows (indent, expander, reminder mark). Verify with the `*RowDamageFollowsEveryStateTransition` property test extended to folder rows and `ASettledFrameDerivesNoDamage`

## 4. Folders: QA, docs, landing

- [x] 4.1 Rewrite the notes QA flows in `tools/qa/flows_notes.py` for folders and add a `notes-folders` flow (create, nest, rename, move with an attachment, delete, migration from a seeded old layout). Verify with `tools/qa/run.py suite 'notes-*'` clean under the redraw verifier
- [ ] 4.2 Update README, CHANGELOG, `active-work.md`, `implementation-guide.md`, `control-channel.md`, the man page and the showcase media. Verify with `ControlProtocol/ManPageMatchesGenerator` and `openspec validate --specs`
- [ ] 4.3 Full build, full `ctest`, clang `-Werror` build, then a lane turn (`tests`, `qa`, `asan`, `ubsan`, `perf-tests`). Done when all are green on the phase's commit

## 5. Sync engine policy

- [ ] 5.1 Serve the host's notes folder as the named root `notes`: resolved under the server's data directory and created on first use; a client request to open it by name; its own traversal (every regular file except `.sync`, no default rules, no `.gitignore`, never git mode, symlinks not followed); the folder's identity (machine id and canonical path) and whether it is still in the old layout reported with it. Verify with a server test and the protocol's version bump test
- [ ] 5.1c Programs on the hub write notes: a plain file write, rename and removal on the host side of the loopback server reach a linked engine (pulled, and a removal as a pulled delete). Verify with engine tests through the loopback server
- [ ] 5.1d `notes.sync_host` naming this machine is refused with "this machine is the hub" (identity match), and a hub folder in the old layout is refused with the start-microide-on-the-host status. Verify with service tests for both refusals, nothing written on either side
- [ ] 5.1a A note in each default-ignored folder name (`build`, `builds`, `bin`, `obj`, `out`, `dist`, `target`, `cmake-build-x`, `node_modules`, `.cache`, `.venv`, `.vs`, `__pycache__`) and a hub holding a `.gitignore` and a `.git` folder all sync both ways as plain files. Verify with an engine test over the `notes` root
- [ ] 5.1b `MirrorStore` takes the tree and the metadata folder as two paths; the sweep skips the metadata folder. Verify with a test that nothing under `<notes>/.sync` is recorded or pushed
- [ ] 5.2 First-link union: local-only pushed, hub-only pulled, equal agreed (already the engine's behaviour), different kept twice through the conflict seam; a missing or damaged `.sync` means first link, a damaged table set aside under a dated name and reported once. Verify with engine tests for the `notes-sync` first-link scenario and a truncated table
- [ ] 5.3 Three-way merge on a two-sided change with `MergeModel`: one-sided regions, both-inserted regions, overlap to a conflict copy, non-text and missing-base as overlap; the merged text pushed against the hub's hash. Verify with kernel tests for each case and a property test that no line of either side is lost
- [ ] 5.4 Edit beats delete in both directions; pulled deletes go to the desktop trash; trash failure keeps the file. Verify with engine tests for the three scenarios
- [ ] 5.5 Renames as journaled operations and rename recognition in a hub delta, carrying an unpushed edit to the new path, for notes and for folders. Verify with engine tests for both `notes-sync` rename scenarios
- [ ] 5.6 Mass-delete hold for pulled removals only, at 20 rows and 25 %, with `Delete Them` / `Keep Them` (`Keep Them` keeps this machine's notes and puts them back on the hub); no hold in the local direction. Verify with engine tests for approve and for keep
- [ ] 5.6a A note, attachment or folder removed outside microide is restored from the hub and never deleted there; a rename made outside while microide was closed is carried as a rename at start; a note created or edited outside is synced at start, on the Notes place's watch report and on `notes-sync`, with no watch kept for sync alone. Verify with engine tests from the spike's vanished-file and edited-outside cases, the `gone_by_base` rename at load, and a shell test that no watch exists for sync while the Notes place is hidden
- [ ] 5.7 Refuse hub paths that are absolute, escape the root or name `.sync`; add a fuzz target for any new decoder and seeds named `seed_*`. Verify with tests for each refusal and a 2-minute fuzz run without a crash
- [ ] 5.8 Extend the remote fault matrix (`tools/qa/remote.py`) to the notes root: kill client and server at every step of push, pull, merge, rename and first link. Done when the matrix is green three times in a row

## 6. Sync service and surfaces

- [ ] 6.1 `notes.sync_host` in the settings registry; `NotesSyncService` constructed only when it is set, owning session, workspace, store, engine and gate for the notes root, with its callbacks on the write-continuation queue. Verify with a shell test that nothing is constructed and no thread or descriptor exists while the setting is empty
- [ ] 6.2 `NotesService` reports writes and tree operations to the sync service; pushes debounce 5 s, flush on focus loss and on quit within 2 s. Verify with shell tests using a fake clock and a fake hub
- [ ] 6.3 A pulled change reaches open tabs through the editor's external-change path and the Notes place's rows; a pulled delete closes the tab. Verify with shell tests for a pull under a clean tab, under a dirty tab, and a pulled delete
- [ ] 6.4 The status line in the Notes place, `notes-sync`, the conflict-copy notification and attention mark, the held-delete notification, and the `ui` query fields. Verify with shell tests for each state of the `notes-sync` status scenario
- [ ] 6.5 `Note History…` listing the kept versions of the active note. Verify with a shell test that a merged-away version opens read-only beside the note
- [ ] 6.6 Architecture rules: sync work never on the shell thread, the service takes interfaces and not the shell, the engine holds its mutex over no blocking call for the notes root too. Verify with fixtures both ways in `ArchitectureRuleFixtures.cpp`

## 7. Sync: cost

- [ ] 7.1 Measure with `tools/qa/remote.py` W/X: idle wakeups with sync on and nothing changing, bytes and round trips for one note write, and a first link of 2 000 notes. Done when the figures are in `dev-docs/performance` and within the remote budgets
- [ ] 7.2 A perf scenario for typing in a synced note (no sync work on the shell thread, no allocation in the frame path). Verify with `tools/run-checks.sh perf-tests`

## 8. Sync: QA, docs, landing

- [ ] 8.1 A QA flow with two clients and a loopback hub covering: edit on one appears on the other, both append to the quick note offline, an overlap yields a conflict copy, a delete lands in the other's trash, a rename carries an edit, a machine links with its own notes, a program on the host writes a note and both clients get it. Verify with the flow clean three times under the redraw verifier
- [ ] 8.2 Docs: a notes-sync section in the user docs with setup, what a conflict copy is, and backup advice; README, CHANGELOG, `active-work.md`, `implementation-guide.md`, `control-channel.md`, the man page. Verify with `openspec validate --specs` and the man page test
- [ ] 8.3 Full build, full `ctest`, clang `-Werror`, then a lane turn (`tests`, `qa`, `qa-remote`, `asan`, `ubsan`, `tsan`, `perf-tests`). Done when all are green on the phase's commit

## 9. Reminders travel

- [ ] 9.1 The reminder file record (due, repeat, unseen, change time) with its untrusted reader, the 256 cap, and removal of files whose note is gone; a fuzz target replacing the table's. Verify with `PersistedState` tests and a 2-minute fuzz run
- [ ] 9.2 `NoteReminderService` stores through reminder files; one-time conversion of the old record under the migrated paths; rename, move and delete of a note carry its file. Verify with the existing `NoteReminder*` tests passing unchanged in behaviour plus a test for the conversion
- [ ] 9.3 A pulled reminder file re-arms the alarm, opens or closes the toast and updates the dot and rail count; the later-change-wins rule for a two-sided change. Verify with service tests for set-elsewhere, seen-elsewhere, snoozed-elsewhere and a two-sided change
- [ ] 9.4 Extend the two-client QA flow: set on one and ring on the other with the first stopped; seen on one clears the other. Verify with the flow clean three times
- [ ] 9.5 Update `note-reminders` docs, CHANGELOG and `active-work.md` (drop the "two processes each ring" follow-up), then full build, full `ctest`, clang `-Werror` and a lane turn (`tests`, `qa`, `asan`, `tsan`). Done when all are green on the phase's commit

## Workflow follow-up

- No version bump: 3.1.0 is unreleased and ships this work. When phase 1 lands, the orchestrating session moves this change's CHANGELOG entries from § Unreleased into the 3.1.0 section.
- Before the first run on a machine with real notes, the user backs up the notes folder; the orchestrating session asks for a copy to verify the migration on.
- Archive the change after phase 3 lands and `openspec validate --specs` passes.
- Remove the migration map record in a later release, once sessions older than the migration no longer matter.
