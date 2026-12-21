# Spec Delta

## ADDED Requirements

### Requirement: Attachments are files beside the notes of their folder
Each notes folder, the root included, SHALL keep its attachments in one `attachments/` folder inside it, shared by the notes directly in that folder. A note SHALL refer to an attachment by a Markdown link whose destination is the relative path `attachments/<file>`, written so that it resolves when the file's name contains spaces or parentheses.

#### Scenario: Where a dropped file goes
- **WHEN** `diagram.png` is attached to the note `Work/Clients/acme`
- **THEN** the file is `Work/Clients/attachments/diagram.png` and the note links to `attachments/diagram.png`

#### Scenario: A name with spaces
- **WHEN** `error log (1).txt` is attached
- **THEN** the inserted link's destination resolves to that file in any Markdown reader

### Requirement: Moving a note takes the attachments only it uses
When a note is moved to another folder, each attachment it links to that no other note of the folder it leaves links to SHALL move to the new folder's `attachments/`; an attachment another note there still links to SHALL be copied instead. A name already taken in the destination by a different file SHALL be stored under the next free name and the note's link rewritten to it, as one edit. Renaming or moving a whole folder SHALL carry its `attachments/` with it unchanged.

#### Scenario: An attachment only this note uses
- **WHEN** `General/acme` is the only note linking `attachments/diagram.png` and is moved to `Work`
- **THEN** `Work/attachments/diagram.png` exists, `General/attachments/diagram.png` does not, and the note's image still resolves

#### Scenario: A shared attachment
- **WHEN** `General/acme` and `General/review` both link `attachments/diagram.png` and `acme` is moved to `Work`
- **THEN** both folders hold `attachments/diagram.png` and both notes' images resolve

#### Scenario: The name is taken in the destination
- **WHEN** `Work/attachments/diagram.png` is a different file and `General/acme`, linking its own `diagram.png`, is moved to `Work`
- **THEN** the moved file is `Work/attachments/diagram-2.png` and the note links to `attachments/diagram-2.png`

## MODIFIED Requirements

### Requirement: An attachment keeps its name
An attached file SHALL be stored under its original file name. When a file of that name already exists in the folder's `attachments/`, the new one SHALL be stored as `<stem>-<n><extension>` with the smallest `n` from 2 that is free, and no existing attachment SHALL be replaced. A pasted image SHALL be named `pasted-<date>-<time>.png` from the moment of the paste.

#### Scenario: A name clash
- **WHEN** `diagram.png` is attached to a note in a folder that already holds a different `diagram.png`
- **THEN** the new file is stored as `diagram-2.png`, the first is unchanged, and the new link points at `diagram-2.png`

#### Scenario: A pasted screenshot
- **WHEN** an image is pasted at 14:03:27 on 12 December 2026
- **THEN** it is stored as `pasted-20261212-140327.png`

### Requirement: Dropping a file onto a note attaches it
A file dropped onto the editor pane of a note's tab SHALL be copied into the `attachments/` of the note's folder and linked at the note's caret: an image as an image link with the file's stem as its text, any other file as a link with the file's name as its text. A file dropped anywhere else SHALL open as it does today. A folder dropped onto a note SHALL do nothing.

#### Scenario: An image dropped on a note
- **WHEN** `diagram.png` is dropped onto an open note
- **THEN** the note gains `![diagram](attachments/diagram.png)` at its caret and the original file is untouched

#### Scenario: A PDF dropped on a note
- **WHEN** `spec.pdf` is dropped onto an open note
- **THEN** the note gains `[spec.pdf](attachments/spec.pdf)` at its caret

#### Scenario: A file dropped on a source file's tab
- **WHEN** `diagram.png` is dropped onto the editor pane of a project source file
- **THEN** it opens as a tab, as before, and nothing is attached

#### Scenario: A folder dropped on a note
- **WHEN** a folder is dropped onto an open note
- **THEN** the note is unchanged, no project is opened and nothing is copied

### Requirement: Deleting a note takes its orphaned attachments
When a note is deleted, each attachment that the note links to and that no other note of the same folder links to SHALL be moved to the desktop trash with it. An attachment another note still links to SHALL stay. Attachments SHALL NOT be removed at any other time, except with a deleted folder and by a move (see "Moving a note takes the attachments only it uses").

#### Scenario: An attachment only this note uses
- **WHEN** the note `plan`, the only note linking `attachments/diagram.png`, is deleted
- **THEN** `plan.md` and `diagram.png` are both in the desktop trash

#### Scenario: A shared attachment
- **WHEN** `plan` and `review` both link `attachments/diagram.png` and `plan` is deleted
- **THEN** `diagram.png` stays in `attachments/`

#### Scenario: A link removed from a note
- **WHEN** the user deletes the link to `diagram.png` from the only note that had it and keeps the note
- **THEN** `diagram.png` stays in `attachments/`

## REMOVED Requirements

### Requirement: Attachments are files beside the notes of their scope
**Reason**: Scopes became folders.
**Migration**: See "Attachments are files beside the notes of their folder". The migration of the old layout renames each scope's folder with its `attachments/` inside, so every link keeps resolving.
