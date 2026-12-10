## ADDED Requirements

### Requirement: Persistent states use the banner strip
A state that lasts until something changes SHALL be shown as a banner on the surface it applies to, using the editor banner strip (30 layout units, a sentence and up to four actions, tone by severity), and SHALL NOT be shown as a toast or a panel tab. Banner kinds SHALL include the existing file kinds (external change, reloaded notice, open failed, read-only) plus `HostDisconnected` and `MergeStale`. A banner SHALL leave when its cause clears and SHALL schedule no timed frames.

#### Scenario: A file changes on disk
- **WHEN** a file whose buffer has unsaved edits changes on disk
- **THEN** the editor pane shows the banner with Compare, Reload, Keep mine and Overwrite

#### Scenario: The merge result goes stale
- **WHEN** the merge result file changes on disk after the merge opened
- **THEN** the merge tab shows the `MergeStale` banner through the same strip and paint as the file banners

### Requirement: A disconnected host is one banner across the editor column
When a remote project's link is down, the editor column SHALL show one `HostDisconnected` banner above the editor groups, reading the host and that edits stay in the mirror, with Reconnect and Copy ssh command. The welcome page SHALL NOT repeat the error, no panel tab SHALL open, and no toast SHALL be posted for the same state.

#### Scenario: Connection refused
- **WHEN** a remote project's connection fails with connection refused
- **THEN** exactly one place shows the failure text, the banner, and the status-bar host segment reads `disconnected` in the error tone

### Requirement: Keep means Keep mine everywhere
The action that keeps the buffer and re-baselines against the disk SHALL be labelled `Keep mine` on every banner that offers it.

#### Scenario: External-change banner label
- **WHEN** the external-change banner is shown
- **THEN** its keep action reads `Keep mine`
