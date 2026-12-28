## ADDED Requirements

### Requirement: The phone holds every note as a file
The app SHALL keep a full copy of the notes tree in its private storage as the same plain files and folders a PC has, readable and editable with no connection.

#### Scenario: Offline
- **WHEN** the phone has no network
- **THEN** every note can be opened, edited and created, and the changes sync when a connection returns

### Requirement: The phone syncs by the desktop's rules
The phone SHALL sync its notes with the hub through the same engine and policy as a PC (see `notes-sync`): its first link only adds, edits to different parts merge silently, an overlap keeps the hub's text and saves the phone's as a conflict copy named with the device's name, an edit beats a delete, and a large pulled deletion is held for the user's answer.

#### Scenario: The same note edited on a PC and on the phone
- **WHEN** a PC changes one paragraph and the phone, offline, changes another, and both sync
- **THEN** both machines hold one note with both changes and no conflict copy

#### Scenario: The phone cannot keep the text a sync would replace
- **WHEN** the hub changed a note and the phone cannot write the version that keeps the note's text
- **THEN** the note keeps its text on the phone, the sync status says `1 note was not updated from the hub` with the reason, and once the version can be written the next sync updates the note and the line goes

### Requirement: Notes sync when it matters and about hourly while closed
Sync SHALL run when the app opens, after an edit settles, on the user's request, and live while the app is open. With periodic sync on it SHALL also run about hourly while the app is closed, on any network; in the background an attachment over 5 MB SHALL wait for Wi-Fi.

#### Scenario: The morning briefing
- **WHEN** a program on the hub wrote a note overnight and periodic sync is on
- **THEN** the note is on the phone when the user opens the app, before any sync starts

### Requirement: A note opens rendered and is edited as text
A note SHALL open as formatted markdown with its images. A task checkbox SHALL be tickable in that view. Edit SHALL show the note's text with a toolbar for headings, emphasis, lists, checkboxes and links, and SHALL save when typing pauses and when the editor is left.

#### Scenario: Ticking a task
- **WHEN** the user taps an unticked checkbox in the rendered view
- **THEN** the note's text changes `[ ]` to `[x]` on that line and nothing else, and the change syncs

### Requirement: Folders work as on the desktop
The Notes place SHALL show the tree with folders by name and then notes newest first, filter over the whole tree, and create, rename, move and delete notes and folders under the desktop's name rules (see `notes`, `notes-place`).

#### Scenario: A name the desktop refuses
- **WHEN** the user names a folder `attachments`
- **THEN** the phone refuses it with the desktop's reason

### Requirement: Deleted notes stay restorable for 30 days
A note or folder deleted on the phone, or whose deletion arrives from the hub, SHALL move to a Recently deleted list with its original path and date, restorable from there, and SHALL be removed for good after 30 days.

#### Scenario: A note deleted on a PC
- **WHEN** a PC deletes a note and the phone syncs
- **THEN** the note leaves the tree and appears in Recently deleted, and Restore puts it back at its path

### Requirement: Other apps can share into a note
The app SHALL be a share target for text, links and images, appending what is shared to the quick note or to a note the user picks. A picture from the camera or gallery SHALL be stored as an attachment of the note, as on the desktop (see `note-attachments`).

#### Scenario: Sharing a link
- **WHEN** the user shares a page from a browser to the app and picks the quick note
- **THEN** the link is appended to the quick note and syncs

### Requirement: Reminders ring on the phone and can be set there
A note's reminder SHALL ring on the phone as a notification with Snooze 15 min and Open Note, with the app closed and with no connection. The phone SHALL set, change and remove reminders with the desktop's choices and typed forms (see `note-reminders`), and a change made on either machine SHALL reach the other at its next sync.

#### Scenario: A reminder set on a PC
- **WHEN** a PC sets a reminder, the phone has synced since, and the time comes with the app closed
- **THEN** the phone shows the reminder's notification

#### Scenario: Exact alarms not allowed
- **WHEN** a reminder is pending and exact alarms are not allowed for the app
- **THEN** the app says once that reminders may ring late, and still schedules them

#### Scenario: Notifications not allowed
- **WHEN** the user sets a reminder for the first time
- **THEN** the app asks for the notification permission, and if it is refused keeps the reminder and says that reminders cannot be shown

#### Scenario: The phone was off when a reminder was due
- **WHEN** the phone starts after a reminder's due time
- **THEN** the reminder rings once and says when it was due

#### Scenario: Acknowledged on a PC
- **WHEN** a reminder rang on both machines and is seen or snoozed on the PC
- **THEN** the phone's notification goes when the next sync brings the change

#### Scenario: No reminders
- **WHEN** no note has a reminder
- **THEN** no alarm is set, and neither a reboot nor a clock change starts the app

#### Scenario: A note with a reminder is renamed, moved or deleted on the phone
- **WHEN** the note changes its place or is deleted
- **THEN** its reminder follows it, goes with it, and comes back when the note is restored
