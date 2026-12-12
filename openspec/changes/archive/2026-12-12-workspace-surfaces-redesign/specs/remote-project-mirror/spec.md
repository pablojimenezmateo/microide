## MODIFIED Requirements

### Requirement: A host change under an open tab follows the editor's external-change contract
When the mirror pulls a new version of a file that is open and CLEAN, the buffer SHALL reload silently and the change SHALL be counted into the aggregated "N files changed on host" notification. When the file is open and DIRTY, the buffer SHALL be kept, a `save` SHALL be refused naming the banner, and the editor's changed-on-disk banner SHALL offer Compare (the host's version beside the unsaved buffer in a compare tab), Reload (take the host's) and Keep my edits (keep the buffer, so the next save pushes it). Only a file that is open and dirty notifies individually; everything else is aggregated.

#### Scenario: Host edit under a clean tab
- **WHEN** the host prepends a line to a file open in a clean tab
- **THEN** the buffer shows the line without a prompt, "1 file changed on <host>" is posted, and a later save keeps both the host's line and the user's

#### Scenario: Host edit under a dirty tab, user keeps theirs
- **WHEN** the host changes a file the user has unsaved edits in and the user saves
- **THEN** the save is refused with a message naming the banner, Compare opens `<file> (on disk) ↔ <file> (your changes)`, and Keep my edits followed by a save pushes the buffer so the host holds the user's version and the tab is clean

#### Scenario: Host edit under a dirty tab, user takes the host's
- **WHEN** the same conflict is answered with Reload
- **THEN** the buffer holds the host's version, the tab is clean, and the next save pushes normally
