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
When a reminder that rang is seen, snoozed or removed on one machine, the other machines SHALL, after their next sync, close its toast, clear its attention dot and rail count, and follow the snooze, without ringing it again for the same occurrence. A reminder changed differently on two machines before they synced SHALL end as the user's change where the other machine only rang it, and otherwise as the one changed last by the wall clock.

#### Scenario: Seen at one desk
- **WHEN** a reminder rang on A and B, and the user opens its note on A
- **THEN** after B's next sync B's toast is closed and its dot and count are gone

#### Scenario: Moved on one machine while another slept
- **WHEN** the user moves a reminder past its old time on A, and B wakes after the old time and rings it before it has synced
- **THEN** after both have synced the reminder is pending at the new time on both, with no toast and no attention mark

#### Scenario: Seen elsewhere while this machine was off
- **WHEN** a reminder came due while B was off, it rang on A and was seen there, and B starts with sync on
- **THEN** B does not ring it at launch: what is overdue at start waits for B's first sync, which removes it

#### Scenario: The hub cannot be reached at launch
- **WHEN** B starts with sync on, a reminder is overdue, and the hub cannot be reached
- **THEN** B rings it once the link reports that it is offline

#### Scenario: Snoozed elsewhere
- **WHEN** a reminder rang on A and B, and the user presses `Snooze 15 min` on A
- **THEN** after B's next sync B's toast is closed, and both ring once 15 minutes after the snooze

