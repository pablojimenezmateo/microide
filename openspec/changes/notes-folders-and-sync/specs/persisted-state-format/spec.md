# Spec Delta

## ADDED Requirements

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

## REMOVED Requirements

### Requirement: Note reminders persist in one user-level record
**Reason**: A per-machine table cannot travel with synced notes, and one table rewritten whole makes two machines overwrite each other's reminders. One file per reminder syncs like a note.
**Migration**: None. The record was never in a release; a record left at `<state>/microide/reminders` by a development build is not read.
