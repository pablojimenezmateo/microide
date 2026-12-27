# persisted-state-format Specification

## Purpose
Define the structured persistence contract for workspace state, project state, user configuration,
and session restore data. Persisted artifacts must use one typed record format, atomic writes,
explicit compatibility rules, non-throwing parsing, debug inspection, and bounded behavior under
corrupt or adversarial input.

## Requirements

### Requirement: Single Structured Format For Workspace State

Project workspace state, user configuration, and workspace session restore data SHALL be persisted using one shared structured format with a typed record stream and an explicit schema-version field. There SHALL be exactly one reader implementation and one writer implementation in the source tree.

#### Scenario: Single reader/writer
- **WHEN** the source tree is built
- **THEN** all persisted artifacts SHALL be produced and consumed by `PersistedRecordReader` and `PersistedRecordWriter`, and no other parser SHALL exist for these artifacts

#### Scenario: Schema version is explicit
- **WHEN** any persisted file is opened for reading
- **THEN** the reader SHALL read a 4-byte format-version field as the first decoded value after the magic header, and SHALL reject the file with a structured error if the major version is unknown

### Requirement: Atomic Write With Integrity Check

Persisted files SHALL be written atomically and SHALL include an integrity check that the reader verifies before exposing parsed data to the rest of the application.

#### Scenario: Atomic write
- **WHEN** any persisted artifact is saved
- **THEN** the writer SHALL write to a sibling temporary file, call `fsync` (or platform equivalent), rename it over the destination, `fsync` the destination's directory so the rename itself survives a power cut, and SHALL NOT leave the destination in a partially-written state on crash

### Requirement: A stored record that was not read is never replaced

The user config, project config, project session, workspace session, debug state and recents records SHALL all follow one rule when they load. A record that is missing, with no backup, is a new user's: nothing is said and saves are accepted. A record that could not be read, or whose format version is unknown, SHALL stay as it is until a later load reads it whole, in the same run (a project closed and opened again) or at a later start: until then no save and no delete SHALL touch it or its backup. A record that is damaged (its header, its checksum or its body does not decode) SHALL be renamed beside itself to `<file>.damaged-<date>-<time>`, never over an existing file, and its backup SHALL be used when that one is whole; a damaged backup is set aside the same way. Unsaved text that a session's backup holds for a file written since the backup recorded that file SHALL NOT be restored: the file on disk is the newer of the two, and the user is told which files this left out. When a damaged file cannot be set aside, it SHALL be treated as one that could not be read. For a record behind a symbolic link this applies to the file the link leads to.

The user SHALL be told once, in one message that names every such record of a start, with the path and either the reason or the place of the damaged file. While the user config or project config is kept unread, changing a setting stored in it SHALL say that the change cannot be saved. While a project session is kept unread, the message SHALL say that unsaved edits are not protected against a crash, a quit that would lose unsaved text SHALL ask first, and the project SHALL stay in the list of open projects.

#### Scenario: A user config that cannot be read
- **WHEN** the user config cannot be read at one start, a setting is changed, and the editor quits
- **THEN** the change SHALL be reported as not saved, and the next start that can read the file SHALL have every stored setting

#### Scenario: A record of a newer format
- **WHEN** a record carries an unknown format version
- **THEN** the record and its backup SHALL be byte for byte the same after the run, and the backup SHALL NOT stand in for the record

#### Scenario: A damaged record with a good backup
- **WHEN** a record fails its checksum and its backup is whole
- **THEN** the damaged file SHALL be kept under a dated name, the backup's content SHALL be used, and the next save SHALL write a new record

#### Scenario: A session's backup holds edits older than their file
- **WHEN** a project's session is damaged, its backup holds unsaved text of a file, and that file was written after the backup recorded it (it exists where the backup saw none, or its modification time is later than the one the backup holds)
- **THEN** the tab SHALL be restored showing the file as it is on disk and not marked unsaved, the message about the damaged session SHALL name the file whose older unsaved edits were left out, and a file not written since SHALL have its unsaved text restored as usual

#### Scenario: A damaged record without a good backup
- **WHEN** neither the record nor its backup decodes
- **THEN** both SHALL be kept under dated names, and the editor SHALL start with defaults and save as usual

#### Scenario: A damaged session
- **WHEN** a project's session is damaged and its debug state is whole
- **THEN** the project's breakpoints and watches SHALL be restored and kept

#### Scenario: A project opened again in the same run
- **WHEN** a project's session could not be read, the project is closed, and it reads whole when the project is opened again
- **THEN** the session SHALL be restored and saved as usual from then on

### Requirement: The writer refuses what the reader would refuse

A record larger than the reader accepts SHALL NOT be written: the file already stored SHALL stay, and the save SHALL be reported as failed.

#### Scenario: A session too large to read back
- **WHEN** the encoded session is larger than the reader's limit
- **THEN** the write SHALL fail before it touches the stored session, and the user SHALL be told that unsaved edits are not protected against a crash

### Requirement: A session's unsaved text has one budget

The unsaved texts a session carries SHALL fit one budget, three quarters of the reader's record limit, counted as each text's bytes plus the record overhead of its lines, so that no number of unsaved buffers makes the session a record the writer refuses. A text over the reader's limits for one buffer (64 MB, 4,000,000 lines) SHALL be left out. Of the others the save SHALL keep the smallest first and leave out those that no longer fit; a buffer shown by several tabs counts once. A record whose text is left out SHALL be written as a record of a saved file. The user SHALL be told, in one notification that names the tabs, which texts are left out, again when that set changes, and the notification SHALL end when every text is kept. A quit SHALL ask about unsaved text while any is left out.

#### Scenario: More unsaved text than the session holds
- **WHEN** several unsaved buffers each fit the limit for one buffer and together exceed the session's budget
- **THEN** the session SHALL be written with the smaller texts, the largest SHALL be left out and named to the user, and the write SHALL NOT fail

#### Scenario: The text is saved
- **WHEN** a left-out text is saved to its file
- **THEN** the notification SHALL be dismissed

### Requirement: Every unsaved file buffer is staged in the session

A project session SHALL carry the unsaved text of every loaded file buffer, whichever kind of tab holds it: an editor tab's record, and a compare tab's record for its editable side. The crash-safety flush SHALL arm for an edit to any such buffer.

#### Scenario: A compare record that carries a buffer
- **WHEN** a compare tab's editable side is unsaved at a session save
- **THEN** its record SHALL name the buffer's file in the record's path field and SHALL use the snapshot fields an editor record uses (buffer lines, line ending, byte-order mark, disk baseline), with no record tag specific to the kind of tab

#### Scenario: Text typed only into a diff
- **WHEN** the user types into the editable side of a working-tree diff, no editor tab is open on that file, and the editor is killed after the crash-safety flush
- **THEN** the relaunch SHALL restore the diff with the unsaved text in its editable side, marked unsaved

#### Scenario: One file in a diff and in an editor tab
- **WHEN** the session holds the same unsaved file in an editor record and in a compare record
- **THEN** the restore SHALL give both tabs one shared buffer

#### Scenario: One buffer in several records
- **WHEN** several editor or compare records of a session name the same unsaved buffer (the same path, or the same untitled number)
- **THEN** every such record SHALL be marked as an unsaved snapshot, only the first in record order SHALL carry the buffer lines, and the restore SHALL give all of them the buffer the first one carries

### Requirement: Unsaved text comes back whether or not the session is restored

`session.restore_on_launch` SHALL decide only whether a launch reopens the last run's projects, tabs and layout. With it off, a launch SHALL still restore the session of every project of the last run that holds unsaved text, and of the window with no project when that holds unsaved text; a project opened without restoring its session SHALL still restore it when it holds unsaved text, and SHALL apply its stored project settings. Safe mode restores nothing, and SHALL NOT write a record it did not read: the workspace session, the session of the window with no project, and the settings, session and debug state of a project it opened without restoring. A project whose session the user restores during a safe-mode run is saved as in any other run. A quit that would lose unsaved text because its project's session is not written SHALL ask first.

#### Scenario: A crash with session restore off
- **WHEN** `session.restore_on_launch` is off, a buffer of a project is unsaved, and the editor is killed after the crash-safety flush and started again in another folder
- **THEN** the launch SHALL open that project with the buffer's unsaved text, marked unsaved, and SHALL not reopen a project of the last run that holds none

#### Scenario: A project named on the command line
- **WHEN** `session.restore_on_launch` is off and the editor is started on a project whose session holds unsaved text
- **THEN** the project SHALL open with that text, marked unsaved

#### Scenario: Nothing unsaved
- **WHEN** `session.restore_on_launch` is off and no session of the last run holds unsaved text
- **THEN** the launch SHALL open its folder with none of the tabs it had, and with the project settings stored for it

#### Scenario: A diff that cannot be rebuilt
- **WHEN** a compare record carries an unsaved buffer and the compare tab cannot be rebuilt
- **THEN** the restore SHALL open an editor tab on the buffer's file holding the unsaved text, and SHALL NOT drop it

#### Scenario: A diff the session does not keep
- **WHEN** a compare tab the session does not persist (a compare of two files) holds unsaved text in its editable side
- **THEN** the session SHALL carry that text in an editor record for the file -- the record of an editor tab already open on it, or one written in the compare tab's place -- and the restore SHALL bring it back in exactly one editor tab

#### Scenario: A window with no project open
- **WHEN** no project is open and a tab the window holds (a compare of two files) has unsaved text
- **THEN** that text SHALL be staged as in a project, in a session record of the window's own (`no-project-session`, beside `workspace-session`)
- **AND** the record SHALL be written before a project opens over the window, and restored whenever the window is left with no project: at a launch that opens none, and when the last project closes

#### Scenario: Safe mode leaves the stored work alone
- **GIVEN** a stored project with unsaved text
- **WHEN** it is opened with `--safe-mode`, edited, and the window quits
- **THEN** the next normal launch brings back the stored projects and that unsaved text

### Requirement: A merge's typed result is staged with its conflicts

A project session SHALL carry the unsaved text of a merge tab's result, and the crash-safety flush SHALL arm for an edit to it. The record SHALL carry the text with the same snapshot fields an editor record uses, and one conflict-span record per tracked conflict (hunk index, first and end line in that text, last choice, valid, resolved), because a line typed above a conflict moves it.

#### Scenario: A typed result after a crash
- **WHEN** the user types into a merge result and the editor is killed after the crash-safety flush
- **THEN** the relaunch SHALL restore the merge with the typed text, unsaved, and each conflict at the lines the tab tracked it on, so a later side choice replaces that conflict's lines and no typed ones

#### Scenario: Spans that no longer fit
- **WHEN** a merge's inputs changed while the editor was down and the recorded spans do not match the conflicts the rebuilt merge has
- **THEN** the restore SHALL keep the typed text and SHALL place the conflicts by matching the rebuilt merge against that text

#### Scenario: A merge the session does not keep
- **WHEN** a merge the session does not persist (a git conflict's) holds typed text in its result
- **THEN** the session SHALL carry that text in an editor record for the conflicted file, and the restore SHALL bring it back in an editor tab

#### Scenario: A merge result beside the file's own unsaved buffer
- **WHEN** a merge the session does not persist holds typed text in its result, and the conflicted file's own buffer (an editor tab's, or a diff's editable side) holds other unsaved text
- **THEN** the session SHALL keep the file's buffer on the file and SHALL carry the result in an untitled editor record, so the restore brings back both texts: the file's on the file, the result in an Untitled tab

#### Scenario: The result file changed while the editor was down
- **WHEN** the result file changed after the merge last read or saved it, and the user saves the restored typed result
- **THEN** the save SHALL be refused and the file's content SHALL stay on disk

### Requirement: A restored unsaved buffer keeps its disk baseline

A session's snapshot of a dirty buffer (an editor tab's, or a compare tab's editable side) SHALL record the file's stat (existence, modification time, size) as the buffer last saw it, and restoring the snapshot SHALL restore that baseline, so that the save-time check that refuses to overwrite a file changed on disk applies across a crash or restart exactly as within one run.

#### Scenario: A file changed while the editor was down
- **WHEN** the editor crashed with unsaved edits to a file, the file was changed by another program before the relaunch, and the user saves the restored buffer
- **THEN** the save SHALL be refused with the changed-on-disk banner, the other program's content SHALL remain on disk, and the restored text SHALL stay in the buffer, unsaved

#### Scenario: A file nobody touched
- **WHEN** the restored buffer's file did not change while the editor was down
- **THEN** the save SHALL write it as usual

#### Scenario: CRC verification on read
- **WHEN** a persisted file is read
- **THEN** the reader SHALL verify a CRC32C of the body against the value in the header, and on mismatch SHALL fall back to the most recent valid `<file>.bak` backup or report a structured error if no valid backup exists

### Requirement: Forward And Backward Compatibility Rules

The format SHALL support adding new typed records without breaking older readers, and SHALL support reading older files written by previous versions of the application.

#### Scenario: Unknown record tag is skipped
- **WHEN** a reader encounters a record tag it does not know
- **THEN** it SHALL skip exactly the bytes indicated by the record's length field and continue reading subsequent records, optionally logging a warning, but SHALL NOT abort

#### Scenario: Older minor version is accepted
- **WHEN** a reader opens a file written by an older minor version of the same major
- **THEN** it SHALL parse all known tags and SHALL fill missing fields with documented defaults

### Requirement: Legacy Text Format Is Fully Retired

The application SHALL NOT parse, import, or retain any runtime fallback to the legacy command-style format, and the source tree SHALL NOT contain a legacy command-style parser or importer; the one-shot legacy-text-format importer has been removed. This supersedes the earlier one-shot-migration requirement, which has been satisfied and retired.

#### Scenario: No legacy parser or importer exists
- **WHEN** the architectural-lint test runs over `src/`, `tests/`, and `tools/`
- **THEN** it SHALL fail the build if any legacy persistence symbol
  (`WorkspacePersistenceLegacyFormat`, `EncodeSessionNodePath`,
  `DecodeSessionNodePath`, `ParseUserConfigText`, `ParseProjectConfigText`,
  `ParseProjectSessionText`, `ParseWorkspaceSessionText`) or a one-shot importer
  path reappears

### Requirement: Non-Throwing Typed Token Parser

All numeric and string-token parsing across the source tree SHALL use a single non-throwing parser layer based on `std::from_chars`. There SHALL be no `try`/`catch` blocks wrapping `std::stoi`, `std::stoll`, `std::stoull`, `std::stof`, or `std::stod` in workspace, persistence, or related code.

#### Scenario: Parse helpers exist and are used
- **WHEN** a caller needs to parse a numeric token
- **THEN** it SHALL call into `util/Parse.*` (`ParseInt`, `ParseInt64`, `ParseSize`, `ParseFloat`) and SHALL handle the returned `std::optional` directly

#### Scenario: Lint rejects throwing numeric parsing
- **WHEN** the architectural-lint test runs
- **THEN** it SHALL fail the build if any `try` block in `src/` contains a call to `std::sto*`

### Requirement: Debug Inspection Of Persisted State

A debug tooling path SHALL exist to dump the contents of any persisted file in human-readable form so developers can inspect state without external tooling.

#### Scenario: Dump subcommand
- **WHEN** a developer runs the `microide` binary (or test tool) with the documented dump subcommand against a persisted file
- **THEN** the tool SHALL print each record's tag, length, and decoded payload in a stable text form suitable for diff

### Requirement: Reader Survives Adversarial Input

`PersistedRecordReader` SHALL survive truncated input, swapped or unknown record tags, length fields that exceed the available buffer, and CRC-mismatched bodies, without aborting, without out-of-bounds reads, and without unbounded allocation. It SHALL also reject a non-regular path (directory, FIFO, device) before opening it. A libFuzzer harness SHALL exercise the reader in CI.

#### Scenario: Truncated input is rejected cleanly
- **WHEN** the reader is given fewer bytes than the header or record framing requires
- **THEN** it SHALL return a structured decode error, SHALL NOT abort, SHALL NOT read past the buffer end, and SHALL release any partially-allocated records

#### Scenario: Length field exceeds remaining buffer
- **WHEN** a record's length field claims more bytes than remain in the buffer
- **THEN** the reader SHALL return a structured decode error and SHALL NOT attempt the read

#### Scenario: CRC mismatch falls back or fails closed
- **WHEN** the body CRC does not match the header value
- **THEN** the reader SHALL fall back to the most recent valid `<file>.bak` if present, or SHALL fail closed with a structured error if no valid backup exists, and in neither case SHALL it expose partially-decoded data to the rest of the application

#### Scenario: Fuzz CI runs on every merge candidate
- **WHEN** CI builds with `MICROIDE_FUZZ=ON`
- **THEN** the `PersistedRecordReaderFuzz` target SHALL run for at least 60 seconds against the committed corpus, and SHALL fail the merge on any crash or sanitizer error

### Requirement: One-Shot Legacy Importer Removal Is Complete

The one-shot legacy importer added in `comprehensive-tech-debt-cleanup` and its `LegacyImporterFuzz` target have been removed and SHALL NOT return; the architectural-lint ban on legacy persistence symbols is what enforces that. No further end-of-life work is pending.

#### Scenario: End-of-life cleanup is complete
- **WHEN** the source tree is inspected
- **THEN** `WorkspacePersistenceLegacyFormat.{h,cpp}`, every importer call site, and the `LegacyImporterFuzz` target SHALL be absent, and the architectural-lint ban on legacy persistence symbols SHALL keep them from returning

### Requirement: User-Config Records New Polish Setting Keys

The user-config persisted artifact SHALL accept and round-trip the following new typed records, with `PersistedRecordReader` and `PersistedRecordWriter` as the only implementations: `editor.font_family`, `editor.font_size`, `editor.line_endings`, `editor.save.trim_trailing_whitespace`, `editor.save.ensure_final_newline`, `editor.format_on_save`, `editor.autosave`, `editor.hover_delay_ms`, `ui.layout_mode`, `ui.layout_compact_breakpoint_px`, `ui.scrollbar_size`, `ui.resize_handle_size`, `ui.show_status_bar`, `terminal.shell`, `terminal.font_size`, `diagnostics.min_severity`.

#### Scenario: New keys round-trip
- **WHEN** any new key listed above is written to the user-config artifact and then read back
- **THEN** the value SHALL parse back to the same `SettingValue` variant, and `PersistedRecordReader` SHALL emit no warning

#### Scenario: Missing key falls back to default
- **WHEN** a user-config artifact written by a prior version of MicroIDE is read on first launch after this change
- **THEN** every new key SHALL be treated as absent, the corresponding `SettingSpec` default SHALL be used, and `PersistedRecordReader` SHALL NOT abort or warn for the missing keys

### Requirement: Legacy AI Records Are Tolerated But Not Rewritten

The persisted-state reader SHALL tolerate legacy AI-related records that may exist in historical workspace/session files, and the writer SHALL NOT emit new AI conversation/provider records.

#### Scenario: Workspace with legacy AI records is opened and saved
- **WHEN** a persisted workspace/session payload contains historical AI conversation or provider fields
- **THEN** load SHALL complete without failure, and the next successful save SHALL omit AI-only records

### Requirement: The colour theme is not project state
A project config SHALL NOT record a colour scheme or a project colour. The reader SHALL read the colour scheme name older versions wrote (tag 5) only for a one-time migration and SHALL skip the project colour they wrote (tag 6). On the first start with no user-level `editor.colorscheme`, the front project's saved name, mapped to a theme id, SHALL become the user-level value; with no saved name the value SHALL be the default theme, `dark-soft`. A user-level value already present SHALL win, and the project record SHALL be ignored.

#### Scenario: An old light scheme in the front project
- **WHEN** the front project's config holds `dukelight-tc` and the user config has no colour scheme
- **THEN** the user config records `light`, and the next save of the project config omits tags 5 and 6

#### Scenario: An old dark scheme in the front project
- **WHEN** the front project's config holds `monokai` and the user config has no colour scheme
- **THEN** the user config records `dark-soft`, the default, not `dark`

#### Scenario: A user value wins
- **WHEN** the user config holds `light` and the front project's config holds `one-dark`
- **THEN** the theme is `light`

### Requirement: Reader Survives Unknown Setting Keys

The reader SHALL apply the existing forward-compatibility rule (skip unknown record tags) to every new setting key. Older builds reading user-config files written by newer builds SHALL skip the new keys without warning to the user.

#### Scenario: Older build reads newer config
- **WHEN** a user-config artifact written by a build that supports the new setting keys is opened by an older build
- **THEN** the older build SHALL skip the unknown keys per the existing `Forward And Backward Compatibility Rules` requirement and SHALL load the rest of the artifact normally

### Requirement: Project State Persists Branch Review Records
The project-scoped persisted artifact SHALL accept and round-trip typed branch review records for review target identity, reviewed file entries, reviewed hunk entries, optional note text, hunk content identity, and each reviewed file's diff fingerprint. These records SHALL be read and written only through `PersistedRecordReader`, `PersistedRecordWriter`, and `PersistenceService`.

#### Scenario: Review state round-trips
- **WHEN** a project saves reviewed file, reviewed hunk, and note records and then reloads the project
- **THEN** the same review state SHALL be restored without invoking a bespoke parser

#### Scenario: Older build skips review records
- **WHEN** an older reader encounters branch review records it does not understand
- **THEN** it SHALL skip them using the existing unknown-record compatibility rule and SHALL load the rest of the project state normally

#### Scenario: A review target saved with a merge base still loads
- **WHEN** a project's state holds review targets written while the target identity still carried a merge base (target record tag 4), including two targets of one review that differ only by it
- **THEN** the reader SHALL skip tag 4 as a retired field, and the targets that are now one review SHALL load as one, its most recently changed copy kept, as a roaming merge decides

#### Scenario: Each debug adapter keeps its own exception filters
- **WHEN** a project's debug state is saved after the user chose exception filters under two adapter types that name a filter the same
- **THEN** the record SHALL hold one choice per adapter type (debug state tag 10: the adapter type, the enabled filter ids in order, whether the adapter's defaults were taken, and the condition of each filter), and a reload SHALL restore each adapter's choice apart from the other's

#### Scenario: A debug state written with one shared choice still loads
- **WHEN** a project's debug state holds the records every adapter shared (debug state tags 6, 7 and 9: an enabled filter id, the seeded flag, a filter's condition)
- **THEN** the reader SHALL skip them as retired fields and load the rest, and each adapter SHALL take its own defaults when it next announces its filters

#### Scenario: A note keeps when it was sent
- **WHEN** a project saves a review note that was sent and one that was not, and reloads
- **THEN** the sent note SHALL keep its sent time (note record tag 6, written only when the note was sent) and the other SHALL load as unsent; a reader without tag 6 SHALL skip it and read every note as unsent

#### Scenario: A line comment keeps its lines
- **WHEN** a project saves a review comment on lines of a change and reloads
- **THEN** the note SHALL load with scope `line`, its change's identity and its lines (note record tag 7: side, first offset, line count and lines hash); a line note without its change or its lines SHALL be dropped, and a reader without tag 7 SHALL skip it

#### Scenario: Corrupt review record is rejected safely
- **WHEN** a branch review record has an invalid length or malformed hunk identity
- **THEN** the persisted-state reader SHALL fail the record or artifact according to structured error rules and SHALL NOT expose partially decoded review state

### Requirement: Project lists persist project identities
The workspace session's open projects and the MRU recent projects SHALL be written as project-identity records (`Local` with its path, or `Remote` with its host and host root). For one release window the writer SHALL also write each entry's filesystem root under the legacy path tag, so that an older build of the same major version restores the session. A reader SHALL prefer the identity record. When an entry has only the legacy path, the reader SHALL resolve it as the editor resolves a typed path: `Remote` when the path is the default tree of the mirror whose record names it, `Local` otherwise.

#### Scenario: A file written before this change
- **WHEN** a session file listing a local project and a remote project's mirror tree by path alone is read
- **THEN** the first restores as `Local(path)` and the second as `Remote(host, host_root)`, with no loss

#### Scenario: An older build reads a new file
- **WHEN** a build without identity records reads a session written by this one
- **THEN** it skips the identity records as unknown tags and restores the same projects from the legacy paths

### Requirement: The Settings tab persists in the session

A project session SHALL record an open Settings tab in its group and position as an editor tab record of kind `settings` with no path and no buffer fields. Restore SHALL rebuild it as the Settings tab, keep the active tab it was, and keep at most one Settings tab per project however many records name one.

#### Scenario: Settings comes back where it was
- **WHEN** a session is saved with a file tab and then the active Settings tab in one group, and the project reopens
- **THEN** the group SHALL hold the file's tab followed by the Settings tab, and the Settings tab SHALL be the active one

#### Scenario: A second Settings record is dropped
- **WHEN** a saved session names a Settings tab in two records
- **THEN** restore SHALL rebuild the first and skip the second

### Requirement: The Keyboard Shortcuts tab persists in the session

A project session SHALL record an open Keyboard Shortcuts tab in its group and position as an editor tab record of kind `shortcuts` with no path and no buffer fields. Restore SHALL rebuild it as the Keyboard Shortcuts tab and keep at most one per project however many records name one.

#### Scenario: Shortcuts comes back where it was
- **WHEN** a session is saved with a file tab and then the Keyboard Shortcuts tab in one group, and the project reopens
- **THEN** the group SHALL hold the file's tab followed by the Keyboard Shortcuts tab

#### Scenario: A second Shortcuts record is dropped
- **WHEN** a saved session names a Keyboard Shortcuts tab in two records
- **THEN** restore SHALL rebuild the first and skip the second

### Requirement: An editor tab's scroll row says whether it counts its collapsed folds
An editor tab's record, and a recently closed editor's, SHALL carry the scroll row together with the folds to collapse again. A row taken while those folds were still open (a view reloaded from disk whose folds have not been collapsed again yet) SHALL be marked with a `ScrollWithFoldsOpen` record; a record without the mark holds a row that counts the folds as collapsed. On restore, a marked row SHALL keep the line it shows on top when the folds collapse, and an unmarked row SHALL be kept as the row.

#### Scenario: A view reloaded with folds pending is saved and restored
- **WHEN** a view with collapsed folds above its top line is reloaded from disk, the session is saved before its folds are collapsed again, and the session is restored
- **THEN** the folds SHALL come back collapsed and the view SHALL show the same line on top as before the save

### Requirement: A reading view tab persists in the session
A project session SHALL record an open reading view tab, with its group, its position and the path of its document, under a record tag of its own and with no buffer fields. Restore SHALL rebuild it as the reading view of that document, SHALL keep at most one per document, and SHALL drop a record whose document has no source tab in the restored session.

#### Scenario: The view comes back beside its source
- **WHEN** a session is saved with `README.md` in one group and its reading view in a second, and the project reopens
- **THEN** the first group SHALL hold `README.md` and the second its reading view

#### Scenario: A view without its source
- **WHEN** a saved session names a reading view of `plan.md` and no source tab of `plan.md`
- **THEN** the record SHALL be dropped and no tab SHALL be created for it

#### Scenario: A session read by a build without the reading view
- **WHEN** a build that does not know the reading view's record tag reads a session that holds one
- **THEN** it SHALL skip the record under the existing `Forward And Backward Compatibility Rules` and SHALL restore every other tab

### Requirement: A review's diff tab persists the review that opened it
A compare tab's session record SHALL carry, under a tag of its own, the kind of review that opened the tab (`branch`, `commit`, `checkpoint`, or empty for a diff no review opened). Restore SHALL give the tab that kind back; the review's file list is not recorded and SHALL be collected again when the tab loads.

#### Scenario: A record from a build without the tag
- **WHEN** a session saved by a build that does not write the review kind is restored
- **THEN** its compare tabs SHALL restore as diffs no review opened, and every other field SHALL restore as before

### Requirement: A note reminder is one record file in the notes folder
A note's reminder SHALL be one record of the structured format, stored at `.reminders/<the note's path relative to the notes folder>` under the notes folder. It SHALL carry the due time in seconds since the epoch (0 once a one-shot has rung), the weekly repeat (a weekday mask and a minute of the day) when there is one, whether it rang unseen, and the wall-clock time it was last changed.

#### Scenario: A rung reminder across a restart
- **WHEN** a one-shot reminder rang and the app quits before it is seen
- **THEN** its file holds due time 0 and unseen, and the next start shows its dot without ringing again

### Requirement: Reminder files are read one by one as untrusted
The reader SHALL ignore, file by file, a reminder record that is truncated or malformed, that lacks its due time or its change time, whose due time is negative, or whose repeat is invalid, without affecting any other. It SHALL read at most 256 reminder files, and SHALL remove a reminder file whose note does not exist: at start, or, while notes are synced, at that start's first completed sync, so that a reminder pulled before its note is not removed.

#### Scenario: A damaged reminder file
- **WHEN** `.reminders/General/ideas.md` is valid and `.reminders/General/todo.md` is truncated
- **THEN** the reminder of `ideas` is restored, `todo` has none, and no other reminder is affected

#### Scenario: A reminder whose note is gone
- **WHEN** a reminder file names a note another program deleted
- **THEN** the file is removed at the next start (with sync on, once that start has synced) and nothing rings
