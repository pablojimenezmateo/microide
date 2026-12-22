# note-reminders Specification

## Purpose
A note can remind the user about itself at a time they choose, once or on a
weekly schedule. This spec fixes how a reminder is set, which times are read,
what happens when one is due, while the app runs and when it was closed, how a
reminder is seen, snoozed and removed, and that reminders cost nothing until
one exists.

## Requirements

### Requirement: A note has at most one reminder
Each note SHALL have zero or one reminder. Setting a reminder on a note that has one SHALL replace it. A reminder SHALL be set from a note row's menu (`Remind in 15 Minutes`, `Remind in 1 Hour`, `Remind Tomorrow at 9:00`, `Remind Me…`), from the `notes-remind [when]` command, or from the `Remind Me` prompt, and removed by `Remove Reminder` or `notes-remind-clear`. The commands SHALL act on the note the notes commands act on (`notes-place`), and SHALL be unavailable when there is none. `Remove Reminder` SHALL be unavailable, and say `this note has no reminder`, when the note has no pending reminder. At most 256 notes SHALL hold a reminder; setting one more SHALL be refused with a sentence.

#### Scenario: A preset from the row's menu
- **WHEN** the user right-clicks the note `plan` and chooses `Remind in 1 Hour`
- **THEN** `plan` has one reminder due one hour from now, and choosing `Remind in 15 Minutes` afterwards replaces it

#### Scenario: The keyboard is in one note while another is selected
- **WHEN** `plan` is open in the editor and has the keyboard, the Notes place still has `own` selected, and the user runs `notes-remind 2h`
- **THEN** `plan` has the reminder and `own` has none

#### Scenario: The table is full
- **WHEN** 256 notes hold a reminder and the user sets one on another note
- **THEN** nothing is set and the command or prompt says that too many reminders are set

### Requirement: A typed time is read in local time and previewed
The `Remind Me` prompt SHALL show, while the user types, either the schedule the text means (`Reminds about plan on Thu 24 Dec, 09:00`, or with a repeat `Reminds about plan every weekday 09:00, next on …`) or the examples. The text SHALL be read as one of: a duration (`15m`, `1h30m`, `in 2 hours`, `45 min`); a clock time and/or a day (`14:30`, `9am`, `2:30pm`, `today`, `tomorrow`, a weekday name, `YYYY-MM-DD`), in either order; or a weekly repeat (`daily`, `weekdays`, `every day`, `every weekday`, `every mon wed fri`) with an optional time that defaults to 9:00. A bare time or weekday that has passed SHALL mean its next occurrence; `today` and an explicit date SHALL NOT roll forward. Times SHALL be local wall-clock times. A time that is not read, that has passed, or that does not exist on that day (skipped by a daylight-saving change) SHALL be refused with a sentence that says which, and the prompt SHALL stay open.

#### Scenario: A time skipped by daylight saving
- **WHEN** in a zone that moves from 02:00 to 03:00 on 29 March the user types `2026-03-29 2:30`
- **THEN** the prompt says that date or time does not exist and stays open

#### Scenario: A weekly repeat
- **WHEN** the user types `every weekday 9:00` on a Friday afternoon
- **THEN** the preview names the coming Monday at 09:00, and after it fires the reminder is due on Tuesday at 09:00

### Requirement: A pending reminder is visible on its row
A note with a pending reminder SHALL show a drawn clock mark and the due time on its row (`14:30` today, `Fri 09:00` within a week, `24 Dec 09:00` this year, with the year otherwise, or the repeat such as `every weekday 09:00`). The row's time SHALL give way to the filter's matching line while the filter has text. With nothing changing, a frame SHALL derive no damage from a pending reminder.

#### Scenario: A settled row with a reminder
- **WHEN** `plan` has a reminder due at 14:30 today and nothing changes
- **THEN** its row shows the clock and `14:30`, and a settled frame derives no damage

### Requirement: The note's name is never hidden by its reminder
A note row SHALL lay out the name first: the name SHALL keep its full width, or half of the row's text width when it is longer. The reminder's time SHALL get what is left, cut with an ellipsis, and SHALL be dropped when not even its first word fits. A row whose name or time is cut SHALL report both in full to the hover tooltip. Rows whose trailing text is the value (a host meter, a Problems count) keep the value first.

#### Scenario: A long name with a three-day reminder in a narrow sidebar
- **WHEN** the note `a-very-long-note-name-that-needs-truncation` has `every Mon Wed Fri 18:30` and the sidebar is 240 px wide
- **THEN** the row draws the start of the name and `every M…`, and the hover tooltip shows the whole name and the whole time

#### Scenario: Too narrow for the time
- **WHEN** the same row is 150 px wide
- **THEN** the row draws the start of the name and no time

### Requirement: A due reminder rings once, in and out of the app
When a reminder is due while the app runs, microide SHALL post exactly one desktop notification whose summary is `Reminder: <note name>` and whose body is the note's first non-blank line without its heading markers, and one sticky toast with `Snooze 15 min` and `Open Note`. The note's row SHALL show an accent attention dot in place of the clock, and the Notes rail item SHALL show the number of reminders not yet seen. The alarm SHALL follow the wall clock, so a reminder due while the machine was suspended rings once on resume. A reminder found due when the app starts, or fired more than 60 s late, SHALL ring once worded `Reminder: <name>, was due <date>`. A one-shot reminder SHALL be spent when it rings; a repeating one SHALL move to its next occurrence after now, skipping the ones it missed.

#### Scenario: Due while the app runs
- **WHEN** a reminder on `plan`, whose first line is `# Ship the release`, becomes due
- **THEN** one desktop notification `Reminder: plan` / `Ship the release` is posted, a sticky toast offers `Snooze 15 min` and `Open Note`, the row shows the attention dot and the Notes rail item shows `1`

#### Scenario: Due while the app was closed
- **WHEN** a reminder became due while microide was not running and microide starts
- **THEN** it rings once, worded `was due` with its date, and the toast is on screen in the first frame

### Requirement: A rung reminder stays until it is seen
A reminder that rang SHALL stay unseen until the user opens its note (from the toast, the row or anywhere else), presses `Snooze 15 min`, or closes the toast by hand. Seeing it SHALL remove the toast, the attention dot and its count on the rail, and SHALL forget a spent one-shot. An unseen reminder SHALL survive a restart as the dot and the count without ringing again. `Snooze 15 min` SHALL delay only the occurrence that rang: the reminder rings again in 15 minutes, and a repeating one then resumes its schedule. A toast that expires, is trimmed or is replaced SHALL NOT count as seen.

#### Scenario: Open Note
- **WHEN** the user presses `Open Note` on the toast of `plan`
- **THEN** `plan` opens, and the toast, the dot and the rail count are gone

#### Scenario: Snooze a weekday reminder
- **WHEN** the Monday 09:00 occurrence of `every weekday 09:00` is snoozed
- **THEN** it rings again at 09:15 and next on Tuesday at 09:00

### Requirement: A reminder follows its note
Renaming or moving a note SHALL move its reminder with it, replacing any reminder the destination had. Deleting a note SHALL remove its reminder and close its toast.

#### Scenario: Rename
- **WHEN** `plan`, with a reminder, is renamed to `release`
- **THEN** `release` has the reminder and `plan` has none

### Requirement: Reminders cost nothing until one exists
With no reminder stored, microide SHALL NOT start a thread, open a timer or event descriptor, or wake for reminders. While reminders are pending there SHALL be one alarm thread blocked on one wall-clock timer armed for the earliest due time, and nothing SHALL poll. The alarm thread SHALL be joined before the shell's write queue is destroyed.

#### Scenario: No reminders
- **WHEN** microide runs with an empty reminders table
- **THEN** no alarm thread or timer descriptor exists

#### Scenario: The last reminder is removed
- **WHEN** the only pending reminder is removed
- **THEN** the timer is disarmed and nothing wakes for reminders
