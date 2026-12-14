# surface-banners Specification

## Purpose
Every lasting state of a tab or of the project is said in one place, the editor
banner strip. This spec fixes the banner kinds, their sentences and actions (at
most three plain text actions, never a filled or boxed one), and which states
use a banner instead of a toast.

## Requirements

### Requirement: Persistent states use the banner strip
A state that lasts until something changes SHALL be shown as a banner on the surface it applies to, using the editor banner strip, and SHALL NOT be shown as a toast or a panel tab. Banner kinds SHALL include the file kinds (external change, open failed, read-only) plus `HostDisconnected` and `MergeStale`. An event that changes nothing lasting SHALL NOT be a banner: a clean file reloaded from disk SHALL say "Reloaded <name> from disk" (or "Reloaded N files from disk") in the status bar's transient message, which shifts nothing and needs no dismissing. A banner SHALL leave when its cause clears and SHALL schedule no timed frames.

#### Scenario: A file changes on disk
- **WHEN** a file whose buffer has unsaved edits changes on disk
- **THEN** the editor pane shows the banner with Compare, Reload and Keep my edits, and no Overwrite action

#### Scenario: A clean file is rewritten on disk
- **WHEN** a file with no unsaved edits is rewritten on disk and reloads
- **THEN** the status bar's transient message reads "Reloaded <name> from disk", and no banner is shown

#### Scenario: The merge result goes stale
- **WHEN** the merge result file changes on disk after the merge opened
- **THEN** the merge tab shows the `MergeStale` banner through the same strip and paint as the file banners

### Requirement: A banner is a bar with at most three text actions
The banner strip SHALL be one bar of `kHeaderHeight` holding a sentence and at most three plain text actions, with its tone by severity. It SHALL NOT hold a filled or boxed button.

#### Scenario: The external-change banner's actions
- **WHEN** the external-change banner is painted
- **THEN** it holds exactly Compare, Reload and Keep my edits as plain text actions

### Requirement: A disconnected host is one banner across the editor column
When a remote project's link is down, the editor column SHALL show one `HostDisconnected` banner above the editor groups, reading the host and that edits stay in the mirror, with Reconnect and Copy ssh command. The welcome page SHALL NOT repeat the error, no panel tab SHALL open, and no toast SHALL be posted for the same state.

#### Scenario: Connection refused
- **WHEN** a remote project's connection fails with connection refused
- **THEN** exactly one place shows the failure text, the banner, and the status-bar host segment reads `disconnected` in the error tone

### Requirement: Keep means Keep my edits everywhere
The action that keeps the buffer and re-baselines against the disk SHALL be labelled `Keep my edits` on every banner that offers it, so that the next save writes the buffer over the file. No banner SHALL label it `Keep mine`, which names a side in a merge.

#### Scenario: External-change banner label
- **WHEN** the external-change banner is shown
- **THEN** its keep action reads `Keep my edits`

#### Scenario: Keep, then save
- **WHEN** the user activates Keep my edits and then saves
- **THEN** the buffer is written over the changed file without a further prompt
