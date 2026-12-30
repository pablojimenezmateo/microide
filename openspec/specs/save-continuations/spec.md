
## Purpose

Define how a save that must wait (format on save, a host write) continues without blocking the shell thread, and how quit and close wait for it.

## Requirements

### Requirement: One queue of work that runs after deferred saves land
Every caller that must act after a save SHALL register a continuation on the tabs it is waiting for and SHALL NOT block the shell thread on a formatter. A continuation SHALL run once every tab it waits on has completed its deferred save, SHALL be cancelled with a notification if any of those saves fails or is refused, and SHALL re-check its preconditions when it runs. Tab close, rename, delete, project close and quit SHALL all use this one mechanism; the separate `close_after_save` flag and parked `deferred_path_mutation` SHALL be replaced by it.

#### Scenario: Closing a dirty tab with a slow formatter
- **WHEN** the user closes a dirty tab, chooses Save, and its formatter takes two seconds
- **THEN** the shell keeps rendering during those two seconds and the tab closes when the write lands

#### Scenario: A failed save cancels the continuation
- **WHEN** a rename waits on a save that the external-change guard refuses
- **THEN** the file is not renamed and a notification says why

### Requirement: Quit waits for saves with progress and a Cancel button
Quitting with dirty buffers the user chose to save SHALL show a sticky progress row ("Saving N files before quitting…") with a Cancel action, keep the shell responsive, and exit when the last write lands. Cancel SHALL abort the quit and leave every buffer open with its contents; saves already written stay written. The application SHALL NOT exit with a save in flight and SHALL NOT exit unformatted on a timeout without the user's choice.

#### Scenario: Quit with two dirty files and a slow formatter
- **WHEN** the user quits, chooses Save All, and each formatter takes a second
- **THEN** a progress row with Cancel is shown, the window keeps repainting, and the application exits after both files are written

#### Scenario: Cancelling the quit
- **WHEN** the user clicks Cancel on the quit progress row while a formatter is running
- **THEN** the application stays open, the buffer whose save had not landed is still open and dirty, and no further continuation runs

### Requirement: A confirmed replace in files is always written
A replace in files the user confirmed SHALL be written in the order of the confirmations, after the saves asked for before it. Another replace, opening or closing a project, or a quit SHALL NOT drop it or cut it short.

#### Scenario: Quit right after a replace in files
- **WHEN** the user confirms a replace in 400 files and quits at once
- **THEN** all 400 files are written before the application exits

#### Scenario: Two replaces in a row
- **WHEN** the user confirms a second replace before the first has started
- **THEN** both are written, the first one first

### Requirement: A quit lets the git work it was asked for finish
A quit SHALL wait for the git operations already asked for (a commit, a stash, a branch, fetch, pull or push, a staged, unstaged or discarded file or hunk), queued or running, for 2 seconds at most. It SHALL NOT wait for reads that only refresh a view.

#### Scenario: Quit right after a stash
- **WHEN** the user stashes the changes and quits before git has started
- **THEN** the changes are stashed when the application has exited

#### Scenario: Quit while a push hangs
- **WHEN** a push to an unreachable remote is running and the user quits
- **THEN** the application exits after 2 seconds

### Requirement: A discard only discards what the user confirmed
A file discard runs behind the git work already queued. It SHALL compare every file it covers with its state on disk at the confirmation, and when one changed since it SHALL discard nothing and name that file. Text typed into an open tab meanwhile SHALL stay in the tab.

#### Scenario: A file is saved while its discard waits for a commit
- **WHEN** the user confirms a discard while a commit hook runs, and saves the file before the hook ends
- **THEN** the saved file is kept and a notification says it changed after the confirmation

### Requirement: Closing a project waits the same way
Closing a project with dirty buffers the user chose to save SHALL defer those saves, show the same progress row with Cancel, and tear down the project only after the last write lands. A continuation SHALL NOT run against a project that was switched away from or closed by another path meanwhile. When every unsaved text of the project, of a tab or of the application being closed is already held by a running save, the close SHALL wait for it without asking, and SHALL ask only if that save fails or the text was edited after it; cancelling such a wait SHALL leave the save itself running.

#### Scenario: Close a project while its formatter runs
- **WHEN** the user closes a project with a dirty buffer whose formatter is slow
- **THEN** the project closes after the write lands, and its state is not torn down before

#### Scenario: Close a project right after a save
- **WHEN** the user saves a file whose formatter is slow and closes the project before the save lands
- **THEN** nothing is asked, and the project closes after the write lands
