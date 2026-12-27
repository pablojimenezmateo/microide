## Purpose

Define grouped Git sidebar presentation, deterministic row-action availability, and predictable
keyboard shortcuts for Git workstation workflows.

## Requirements

### Requirement: Git Sidebar Is Grouped By Workflow State
The Changes panel SHALL present repository state as a header (branch with ahead/behind counts) followed by grouped sections for Conflicts, Staged, Changed, Untracked, and Outgoing entries when those sections contain data, and, for a remote project, Host Conflicts (files the mirror holds in conflict with the host) and Changed on Host when those contain data.

#### Scenario: Repository has conflicts and staged files
- **WHEN** the repository snapshot contains unmerged entries and staged entries
- **THEN** the Changes panel SHALL render separate Conflicts and Staged sections with counts and SHALL NOT flatten both into one changed-files list

#### Scenario: Repository snapshot is stale
- **WHEN** the current repository snapshot is marked stale
- **THEN** the Changes panel SHALL show that refresh is pending or needed while continuing to display the last known rows

#### Scenario: A remote project with host conflicts
- **WHEN** a remote project has one mirror conflict and three files changed on the host
- **THEN** the Changes panel shows a Host Conflicts section with one row and a Changed on Host section with three rows, after the git sections

### Requirement: Git Rows Expose Predictable Actions
Each Git sidebar row SHALL expose a typed action set based on row kind. Keyboard shortcuts SHALL include `Enter` for the best default view, `d` for diff where available, `s` for stage, `u` for unstage, `x` for discard with confirmation, `m` for merge resolver where available, `c` for commit staged changes, `r` for refresh, and `o` for the working-tree file where available.

#### Scenario: Conflict row default action
- **WHEN** a conflict row is selected and the user presses `Enter`
- **THEN** MicroIDE SHALL open the merge resolver for that file rather than a plain editor tab

#### Scenario: Changed row diff action
- **WHEN** a modified unstaged row is selected and the user presses `d`
- **THEN** MicroIDE SHALL open a working-tree diff for that file

#### Scenario: Staged row unstage action
- **WHEN** a staged row is selected and the user presses `u`
- **THEN** MicroIDE SHALL dispatch an unstage operation for that file and refresh repository state after completion

#### Scenario: A row action git refuses says why, once
- **WHEN** stage, unstage or discard of a row, or stage all or discard all, fails
- **THEN** MicroIDE SHALL post one error notice naming the action, the row and the reason: git's own words (the `fatal:` or `error:` line, or its first line), that git did not finish in time, that the project is not a git repository, that the host has not said yet whether it is one, or that the path is outside the repository; no second, generic notice SHALL follow it. A mutation that git refuses because another git process holds `index.lock` SHALL be retried once after 150 ms before it fails

#### Scenario: A row that opens nothing leaves the keyboard in the list
- **WHEN** a click ticks a Host Conflicts row, or presses one of its rows that opens no tab (Select all, Keep Local, Take Remote)
- **THEN** the keyboard SHALL stay in the Changes panel, and a floating panel (`Compact` layout) SHALL stay open, so the next row can be pressed

### Requirement: Row Action Availability Matrix Is Deterministic
MicroIDE SHALL define and enforce a deterministic row-action availability matrix by row kind so the same shortcut always has a predictable enabled/disabled meaning.

#### Scenario: Conflict row availability
- **WHEN** a conflict row is selected
- **THEN** `Enter` and `m` SHALL open merge resolution, `d` SHALL open conflict review when available, and stage or unstage shortcuts SHALL only be enabled when index state supports them

#### Scenario: Untracked row availability
- **WHEN** an untracked row is selected
- **THEN** unstage SHALL be disabled, stage SHALL be enabled, and discard SHALL require confirmation that states whether the operation uses trash or permanent delete policy

### Requirement: Destructive Actions Are Previewed
Git sidebar discard actions SHALL require an explicit preview or summary before data is removed from the worktree or index. Confirmation SHALL identify the target path, operation kind, and whether staged, unstaged, or untracked data will be affected.

#### Scenario: Discard modified file
- **WHEN** the user requests discard for a modified file from the Git sidebar
- **THEN** MicroIDE SHALL show the diff or a clear summary of changes that will be lost before enabling confirmation

#### Scenario: Discard untracked file
- **WHEN** the user requests discard for an untracked file
- **THEN** MicroIDE SHALL identify the file as untracked and require confirmation before moving it to trash or deleting it according to the existing file-operation policy

### Requirement: Git Sidebar Renders From View Models
The Git sidebar render path SHALL consume prebuilt section and row view models. It SHALL NOT parse Git status, assemble row labels from repository internals, or run filesystem/Git queries during paint.

#### Scenario: Sidebar repaints without state change
- **WHEN** the Git sidebar repaints with no repository snapshot, selection, or layout change
- **THEN** render code SHALL reuse prebuilt row text and action flags rather than materializing new Git labels

### Requirement: A Refresh Keeps The Reader's Place Without Hiding New Rows
When the Changes list refreshes, its selection SHALL stay on the same entry (the same path in the same section) when that entry is still listed. A refresh SHALL NOT move what the user is looking at. A list at its top before a refresh SHALL be at its top after it: rows that arrive above the selection push the content down and the selection is not scrolled back into place. A list scrolled away from its top SHALL keep the selected entry on its screen line, or, when the selection is off screen, the line at the top of the view at the top. When the selected entry is no longer listed, the selection SHALL fall back to the first entry row the list shows, without scrolling the list; the next selection key reveals it. The scroll moves only when the list became too short to keep it.

#### Scenario: A change arrives above a selection in a list at its top
- **WHEN** the Changes list is at its top with an Outgoing file selected, and a file in the working tree changes
- **THEN** the list stays at its top, the new Unstaged section and its row are in view above the Outgoing section, and the Outgoing file stays selected

#### Scenario: A change arrives above the row the user scrolled to
- **WHEN** the user has scrolled the Changes list down to a selected row and twelve changes arrive above it
- **THEN** the selected row stays on the screen line it was on

#### Scenario: The user scrolled away from the selection
- **WHEN** the user has scrolled the Changes list so that the selected row is off screen, and changes arrive above it
- **THEN** the line at the top of the view stays at the top, and the view is not pulled back to the selection

#### Scenario: The selected row goes away
- **WHEN** the selected row's change is reverted, staged or discarded, or its Changed on Host row is cleared
- **THEN** the first entry row shown is selected and the view does not move: a list at its top stays at its top, and a scrolled list keeps the line at its top

### Requirement: A Sidebar View Scrolls Only While It Is Shown
The sidebar views share one scroll position. A view's refresh or selection change while another view is shown, or while the sidebar is closed, SHALL NOT move it: diagnostics arriving, a test run, a plugin or outline refresh, a Changes refresh, or the Files tree following the active editor scroll only their own view, and only while it is shown. Switching to another view and back SHALL show what the view showed when it was left, as closing and opening the sidebar does; a Changes refresh that arrives while another view is shown keeps the line that was at the top of the view. Switching to a view for the first time starts it at its top and then reveals its selection (the Files view starts at its top only). Closing the sidebar and opening it again on the same view SHALL show what it showed when it closed; a Changes refresh that arrives while it is closed keeps the line at the top of the view, as it does while the view is shown. The Files tree SHALL show the active file only when a tab becomes active or the user asks to reveal it: saving the active file, reloading it after a change on disk, or its content arriving SHALL NOT scroll the tree.

#### Scenario: Diagnostics arrive while the Files view is shown
- **WHEN** the Files view is scrolled down and a language server publishes diagnostics
- **THEN** the Files view stays where it was

#### Scenario: A file is opened from a scrolled Changes list
- **WHEN** the Changes list is scrolled down and the user opens a file
- **THEN** the Changes list stays where it was, though the Files tree selects the file

#### Scenario: The active file is rewritten while the Files view is scrolled away from it
- **WHEN** the Files view is scrolled so the active file is off screen and the file is saved, or rewritten outside the IDE and reloaded
- **THEN** the Files view stays where it was; switching to that file's tab shows it in the tree

#### Scenario: A file opened in a new tab is shown in the Files tree
- **WHEN** the Files view is shown and a file not yet open is opened from quick open, search results or go to definition
- **THEN** its tab becomes active and the Files view selects the file and scrolls to show it, as switching to its tab does

#### Scenario: The sidebar switches to another view and back
- **WHEN** the Changes list is scrolled with its selection below the view, the sidebar switches to Files, which is scrolled, then to Changes, then to Files again
- **THEN** each view shows what it showed when it was left; and when changes arrive above while Files is shown, Changes shows the same line at its top when it is shown again

#### Scenario: The sidebar closes and opens again
- **WHEN** the Changes list is scrolled with its selection below the view, the sidebar closes, changes arrive above the view, and the sidebar opens again
- **THEN** the list shows the same line at its top as when it closed

### Requirement: Acting On The Selected Row Hands The Selection To The Row In Its Place
When the user stages, unstages or discards the selected Changes row and the row leaves its section, the refresh SHALL select the row that took its place: the next row of that section, else the previous one, else the nearest row of a neighbouring section, as the list showed them. The view SHALL NOT move. A row that leaves by a refresh the user did not cause SHALL keep the fallback of a selection that is no longer listed.

#### Scenario: Staging walks down a section
- **WHEN** the list is scrolled to `z30.txt`, selected in Unstaged, and the user stages it
- **THEN** `z31.txt` is selected and the line at the top of the view stays there

#### Scenario: The last row hands back
- **WHEN** the selected row is the last of its section and the user stages it
- **THEN** the row before it is selected

#### Scenario: A change from outside is not the user's act
- **WHEN** the selected row's file is reverted outside the IDE
- **THEN** the selection falls back to the first entry row shown and the view does not move
