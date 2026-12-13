# Tasks

## 1. Notes library (kernel)

- [x] 1.1 Read the current caps (`WorkspaceShellMembers.inc`, companion TU count, factory hooks, workspace git calls) from `tests/ArchitectureInvariantsTests.cpp` and the scope of `CheckPersistenceFileIoBoundary`; verify by noting in the change's commit message where `NotesLibrary` file I/O may live without tripping either
- [x] 1.2 Add `project/NotesLibrary`: notes root from the data directory, `general/` and `projects/<key>/` folders, and `ScopeOf(path)` as a lexical prefix test; verify with kernel tests for a note path, an attachment path, a project file, and a path that only shares a prefix with the notes root
- [x] 1.3 Add note name validation (empty, leading dot, `/`, control characters, duplicate in scope) returning a reason; verify with kernel tests for each refusal and for `../outside`
- [x] 1.4 Add the non-recursive scope listing (Markdown files only, name and modification time, newest first then by name); verify with kernel tests over a fixture folder holding notes, `attachments/` and a nested folder
- [x] 1.5 Add attachment naming (`<stem>-<n><ext>` on a clash, `pasted-<date>-<time>.png`) and `FormatAttachmentLink` (image vs other, `<…>` destinations for spaces and parentheses); verify with kernel tests including a name with spaces and parentheses
- [x] 1.6 Add the scan that collects `attachments/…` link destinations from note text, both destination forms; verify with kernel tests and add the scanner to the existing fuzz target set with a seed corpus

## 2. Notes service: create, open, rename, delete

- [x] 2.1 Add `workspace/services/NotesService` with the in-memory listing of the shown scopes, loaded through `ProjectBackgroundExecutor` and applied by guarded completion; verify with a test that the shell thread performs no file call (fake executor) and that a completion for a switched-away project is dropped
- [x] 2.2 Implement create (exclusive create, folder made on first note) and open as an editor tab in the focused group; verify with `microide_tests` cases for a project note, a General note inside a project, and session restore of a note tab
- [x] 2.3 Implement rename (pending edits written first, no-replace rename, tabs re-pointed); verify with a test that renames straight after typing and checks the file's bytes and the tab title
- [x] 2.4 Implement delete to the trash with tabs closed without a prompt, and the failure path that keeps file and tab; verify with a test using a faked trash that succeeds and one that fails
- [x] 2.5 Gate the language server `didOpen` and the tab git mark on `ScopeOf`; verify with tests that opening a note sends no LSP message and makes no git call, and that Files, Quick Open and project search do not list a project note
- [x] 2.6 Add the architecture rule that notes file operations are reached only through `NotesService` (fixtures both ways, `RequireRuleTarget`); verify the negative fixture fails and `tools/check-invariants-bite.sh` records it

## 3. Notes save themselves

- [x] 3.1 Add `AutosavesRegardlessOfSetting` and `CountsAsUnsaved` and route autosave arming, `MaybeAutosaveDirtyTabs`, the tab close slot, the project tab dot, the `ui` query's `dirty`, the dirty prompts, project close and quit through them; verify with a test per site that a dirty note is not unsaved work and a dirty project file still is
- [x] 3.2 Write dirty notes with `SaveMode::Autosave` before tab close, project switch, project close and quit, waiting through the save-continuation queue without a prompt; verify with tests for each of the four with `editor.autosave` set to `off`
- [x] 3.3 Add the per-document failed-write mark and its one notification; verify with a test where the write gate fails: one toast, dirty dot shown, close asks, and a later successful write clears all three
- [x] 3.4 Extend the tab strip property test and the redraw comparison so a note's close slot follows every transition (typed, written, write failed, written again); verify `ASettledFrameDerivesNoDamage` and the row-damage property tests pass

## 4. Notes place

- [x] 4.1 Add `SidebarMode::Notes`, the `notes` view spec, the rail item with its drawn glyph, tooltip and lowest overflow rank; verify with the rail layout tests and `CheckMarksAreDrawnNotTyped`, and add the glyph to the gallery sheet and the catalog in `guidelines/ui-shell.md`
- [x] 4.2 Produce the place's rows from `NotesService` as a host-owned item view: two collapsible section headers, notes at depth 1, General alone with no project; verify with view-model tests for both states and for a collapsed section
- [x] 4.3 Persist the collapsed state per project through `PersistenceService` as an optional field; verify with a round-trip test and a test that a record written without the field reads as both sections open
- [x] 4.4 Wire activation, New Note, rename and delete (keyboard, header toolbar item, context menu with context and enabled predicates) through the name prompt; verify with tests for the three target-section cases, cancel, and each refusal reason shown in the prompt
- [x] 4.5 Add the empty-state rows for an empty section and for a filter with no match; verify against `place-views-content`'s one-line rule in the view-model tests
- [x] 4.6 Install the watcher over the shown scopes only while the place is showing, refresh on show and on focus gain when the native backend is unavailable; verify with tests that a file written by another program appears, that hiding the place clears the watcher, and that no poll delay is reported on behalf of notes
- [x] 4.7 Add `sidebar-show notes` and the place's rows to the control channel and document them in `dev-docs/control/control-channel.md`; verify with a control test that reads the rows through the `ui` query

## 5. Filter

- [x] 5.1 Add the filter field (`SingleLineEditor`, `SingleLineKeyHandler`) with name matching over the listing on the shell thread and Escape to clear; verify with view-model tests for a name match in each section
- [ ] 5.2 Add the off-thread content scan with a generation counter, open notes read from their snapshots, first matching line as the row's detail trimmed around the match; verify with tests for a content match, an unwritten-text match, and a stale completion that is dropped
- [ ] 5.3 While the filter holds text, add the `Other projects` section: the other projects' folders listed and scanned off-thread with the same generation counter, rows labelled by the recent project's name or the key's name part, opened as tabs of the current project; verify with tests for a name match and a content match in a project that is not open, no folder read with an empty filter, a stale completion dropped, and a note opened from it writing to its own folder
- [ ] 5.4 Add the perf scenario `notes_filter_typing` (2 000 notes across the current project, General and other projects, inputs built outside the measured window) with its baseline; verify with `tools/run-checks.sh perf-tests`

## 6. Quick note

- [x] 6.1 Add `ActionId::QuickNote`, the `quick-note` command, the `Ctrl+Shift+B` binding as a reserved chord and the File menu item; verify with tests for first use, an already-open quick note, no project open (unavailable, no file created), and the keybinding-overlap lint
- [x] 6.2 Verify from a focused terminal: a test that the terminal program receives no key and the editor gains focus with the caret at the end of the note
- [x] 6.3 With no project open, make Quick Note unavailable and creating nothing, and have the Notes place say to open a project (an editor tab needs one); verify with a test on the welcome state and that the shortcuts view lists the chord

## 7. Attachments

- [x] 7.1 Implement `NotesService::Attach` (exclusive reserved name, staging file, `fsync`, rename, link inserted as one edit on completion, stored file removed when the note is gone, cleanup and one notification on failure); verify with tests for success, a name clash, a closed tab, a failing copy leaving no partial file, and undo removing the link in one step
- [x] 7.2 Add the paste branch for note tabs (image and no text on the clipboard); verify with tests for image only, text and image, and an image pasted into a project file
- [x] 7.3 Add `FileDropAction::AttachToNote` from the pane under the drop point, with a directory resolving to nothing; verify with `ResolveFileDrop` tests for an image, a PDF, a folder, and a drop on a source file's pane
- [x] 7.4 Extend delete to trash the attachments only the deleted note links to; verify with tests for an orphan, a shared attachment, and a link that exists only in another note's unwritten text
- [x] 7.5 Run `tools/run-checks.sh asan` and `tsan` over the attach and delete tests; verify both lanes are clean

## 8. Cost, QA and release notes

- [x] 8.1 Add perf scenarios `notes_unused_costs_nothing` (a scope of 500 notes never shown: no directory read, no allocation) and `notes_place_idle` (place showing, settled frame: no damage, no allocation, no wake); verify with `tools/run-checks.sh perf-tests`
- [ ] 8.2 Add GUI QA scenarios (create, type, close and reopen with exact disk receipts; quick note from a terminal; drop an image; delete) and add the Notes place to the soak's surface list; verify with `tools/run-checks.sh qa` and `tools/soak/soak.py health`
- [ ] 8.3 Update `README.md`, `CHANGELOG.md` § Unreleased, `dev-docs/project/implementation-guide.md` and `dev-docs/project/active-work.md`, stating where notes are stored and that a moved project's notes are moved by hand; verify the documented paths against a real run
- [ ] 8.4 Run `tools/run-checks.sh tests`, `clang-build`, `hardened` and `tidy` from a pinned worktree; verify all four logs end green
- [ ] 8.5 Regenerate the showcase media with `tools/capture-media.sh` so the rail shows Notes; verify the new screenshots are committed
- [ ] 8.6 Run `openspec validate project-notes --strict`; verify it passes

## Workflow follow-up

- Archive the change after review, then run `openspec validate --specs`.
- Start `markdown-reading-view` only after this change is archived, so its spec can refer to notes as shipped.
