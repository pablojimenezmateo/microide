# Spec Delta

## ADDED Requirements

### Requirement: Reminders are stored with the notes and travel with them
A reminder SHALL be stored in the notes folder, in a hidden folder that is never listed as notes, as one file per note that has one (see `persisted-state-format`). While notes are synced (see `notes-sync`) those files SHALL sync as notes do, so a reminder set, changed or removed on one machine SHALL be pending, changed or gone on the others after their next sync, and each running machine SHALL ring it from its own clock without needing the hub at that moment.

#### Scenario: Set at work, rings at home
- **WHEN** the user sets `tomorrow 9:00` on `plan` on machine A, and machine B syncs that evening and is running at 9:00 with A switched off
- **THEN** B rings the reminder at 9:00

#### Scenario: Both machines are running
- **WHEN** a reminder is due while machines A and B both run
- **THEN** each rings it once

#### Scenario: Sync is off
- **WHEN** `notes.sync_host` is empty and the user sets a reminder
- **THEN** it is stored and rings on this machine as before, and no connection is made

### Requirement: Seeing a reminder on one machine sees it on the others
When a reminder that rang is seen, snoozed or removed on one machine, the other machines SHALL, after their next sync, close its toast, clear its attention dot and rail count, and follow the snooze, without ringing it again for the same occurrence. A reminder changed differently on two machines before they synced SHALL end as the one changed last by the wall clock.

#### Scenario: Seen at one desk
- **WHEN** a reminder rang on A and B, and the user opens its note on A
- **THEN** after B's next sync B's toast is closed and its dot and count are gone

#### Scenario: Snoozed elsewhere
- **WHEN** a reminder rang on A and B, and the user presses `Snooze 15 min` on A
- **THEN** after B's next sync B's toast is closed, and both ring once 15 minutes after the snooze

### Requirement: The old reminders record is moved once
On the first start that finds the per-machine reminders record, each of its entries SHALL be written as a reminder file for its note, under the note's migrated path, and the record SHALL then be removed. An entry whose note no longer exists SHALL be dropped. No reminder SHALL ring twice or be lost by the move.

#### Scenario: A pending reminder across the upgrade
- **WHEN** the record holds a reminder for `general/ideas.md` due tomorrow and microide is upgraded
- **THEN** after the start `General/ideas` shows the clock mark with the same due time and the record is gone
