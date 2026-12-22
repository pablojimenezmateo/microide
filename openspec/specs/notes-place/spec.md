# notes-place Specification

## Purpose
The Notes place is the sidebar panel that lists the notes of the current
project and the General notes. This spec fixes its two sections, their order,
the filter, how notes are created, renamed and deleted from it, and what it
shows when there is nothing to list.

## Requirements

### Requirement: The Notes place lists two sections
The Notes place SHALL show two sections in this order: the current project's notes, headed by the project's name, then General. Each section SHALL be collapsible, and which sections are collapsed SHALL persist per project. With no project open the place SHALL show no section and SHALL say that notes need an open project, because an editor tab needs one.

#### Scenario: A project with notes and General with notes
- **WHEN** the Notes place is shown for project `microide` with two project notes and three General notes
- **THEN** a section headed `microide` lists the two and a section headed `General` under it lists the three

#### Scenario: No project is open
- **WHEN** the Notes place is shown with no project open
- **THEN** no section is shown and the place says to open a project

#### Scenario: A collapsed section stays collapsed
- **WHEN** the user collapses General, closes the project and opens it again
- **THEN** General is collapsed when the Notes place is shown

### Requirement: Notes are listed flat, newest first
Each section SHALL list its scope's notes as one flat list of note names, ordered by last modification with the most recent first, and by name where two are equal. Attachments and any other non-Markdown file SHALL NOT be listed. A note's row SHALL show its name without the `.md` suffix.

#### Scenario: Editing a note moves it up
- **WHEN** the section lists `a`, `b`, `c` and the user edits `c` and the note is written
- **THEN** the section lists `c`, `a`, `b`

#### Scenario: A folder inside a scope
- **WHEN** a scope's folder holds `plan.md`, `attachments/` and a folder `old/` with `x.md` in it
- **THEN** the section lists `plan` only

### Requirement: Activating a row opens the note
Clicking a note's row, or pressing Enter on the selected row, SHALL open that note. A click SHALL leave the keyboard in the Notes place, as a click in the Files place does; Enter SHALL give the editor the keyboard. The rows SHALL be reachable and movable through with the keyboard as the other sidebar lists are.

#### Scenario: Enter on a row
- **WHEN** the row of the General note `ideas` is selected and the user presses Enter
- **THEN** `ideas` is open in the focused editor group and the editor has the keyboard

#### Scenario: A click on a row
- **WHEN** the user clicks the row of the note `plan` and presses F2
- **THEN** `plan` is open, and the rename prompt asks for `plan`'s new name

### Requirement: The list follows the open note
While the Notes place is showing, the row of the active tab's note SHALL be the selected row: after a note is created, opened or renamed, after a switch to its tab, when the place is shown, and when the filter changes or is cleared. A row the user moves to SHALL stay selected until one of those happens. While the place is hidden no work SHALL be done on its behalf.

#### Scenario: New Note from an open note
- **WHEN** the project's note `notes` is the active tab, the General note `todo` was selected earlier, and the user runs New Note
- **THEN** the row of `notes` is selected and the prompt says the note is created in the project

#### Scenario: The filter is cleared
- **WHEN** `roadmap` is the active tab, the user filters for `todo` and presses Escape in the field
- **THEN** the row of `roadmap` is selected

#### Scenario: The place is shown again
- **WHEN** the user switches the sidebar to Files, opens the General note `ideas` and shows the Notes place
- **THEN** the row of `ideas` is selected

### Requirement: A note is created by naming it
The New Note action SHALL ask for the note's name in the same name prompt the Files place uses for a new file. Enter SHALL create the note and open it; Escape SHALL create nothing. The note SHALL be created in the section that holds the selected row, or in the project's section when no row is selected, and the prompt SHALL say which. With no project open New Note SHALL be unavailable.

#### Scenario: New note in the project
- **WHEN** no row is selected, the user runs New Note, types `plan` and presses Enter
- **THEN** the note `plan` exists in the project's scope, is listed first in its section and is open

#### Scenario: New note in General from a project
- **WHEN** a General row is selected and the user runs New Note, types `ideas2` and presses Enter
- **THEN** `ideas2` is created in General

#### Scenario: Cancelled
- **WHEN** the user runs New Note and presses Escape
- **THEN** the prompt closes and no file is created

### Requirement: A note is renamed and deleted from its row
The selected note SHALL be renamed through the name prompt, with its current name prefilled and selected, and deleted, from the keyboard and from the row's context menu. Delete SHALL act at once without a confirmation, because the note goes to the trash. After a delete from the list the keyboard SHALL stay in the list on the next row, also when the deleted note's tab was the active one.

#### Scenario: Rename
- **WHEN** the user starts a rename on `plan`, types `roadmap` and presses Enter
- **THEN** the row reads `roadmap` and stays selected

#### Scenario: Delete from the keyboard
- **WHEN** the row `plan` is selected and the user presses Delete
- **THEN** the row is removed, the next row is selected, and `plan.md` is in the desktop trash

#### Scenario: Delete the open note
- **WHEN** `plan` is the active tab, its row is selected with the keyboard in the list, and the user presses Delete
- **THEN** the tab closes, the keyboard stays in the list, and a second Delete deletes the next note

### Requirement: One filter searches names and contents of both scopes
The place SHALL have one filter field. While it holds text, each section SHALL list only the notes whose name contains the text, ignoring case, and the notes whose content contains it. A note matched by content SHALL show the first matching line under its name, trimmed around the match and wrapped to the sidebar's width, as part of the note's row and not as a row of its own. Escape in the field SHALL clear it and restore the full lists.

#### Scenario: A name match
- **WHEN** the user types `road` and the project holds the note `roadmap`
- **THEN** the project's section lists `roadmap`

#### Scenario: A content match
- **WHEN** the user types `invoice` and only the text of the General note `todo` contains it
- **THEN** General lists `todo` with the line that contains `invoice` under it

#### Scenario: Unwritten text is searched
- **WHEN** the user types a word into an open note and filters for it before the note is written
- **THEN** that note is listed

### Requirement: A section with no match is not listed under a filter
While the filter holds text and its search has finished, a section with no matching note SHALL NOT be listed, header included. While the search runs the headers SHALL stay, so the list does not jump. When nothing matches anywhere the one no-match row SHALL be shown. Clearing the filter SHALL list every section again, each folded as it was before.

#### Scenario: One section matches
- **WHEN** only General holds a note whose name contains `ide` and the user types `ide`
- **THEN** the list shows General and `ideas`, and no project header

#### Scenario: The filter is cleared
- **WHEN** General was folded, the user filters for `road` and then clears the field
- **THEN** both sections are listed again and General is folded

### Requirement: Enter in the filter opens the first match
While the filter field holds text, Enter SHALL open the first note listed at that moment, in the order of the sections, and give the editor the keyboard; it SHALL NOT wait for a content search to finish. With no note listed Enter SHALL do nothing. In an empty field Enter SHALL move into the list.

#### Scenario: Enter opens the first match
- **WHEN** the user types `road` into the filter, the project's section lists `roadmap` first, and the user presses Enter
- **THEN** `roadmap` is open and the editor has the keyboard

#### Scenario: Nothing matches
- **WHEN** the filter matches no note and the user presses Enter
- **THEN** nothing opens and the field keeps the keyboard

### Requirement: The filter also searches the other projects' notes
While the filter holds text, the place SHALL show a third section, `Other projects`, under General, listing the notes of every other project's folder that match by name or content. Each SHALL be labelled with the name of the recent project with that key, or else the name part of the folder's key. While the filter is empty the section SHALL NOT be shown and no other project's folder SHALL be read.

#### Scenario: A match in a project that is not open
- **WHEN** project `microide` is open, the project `server` holds the note `deploy`, and the user types `deploy`
- **THEN** `Other projects` lists `deploy` labelled `server`

#### Scenario: Nothing is read without a filter
- **WHEN** the Notes place is shown with an empty filter
- **THEN** no `Other projects` section is shown and no other project's notes folder is listed

### Requirement: Go to Note finds what the filter finds
Quick Open's `!` mode, also opened by the `Go to Note…` command (`notes-go [query]`), SHALL find notes with the same search the place's filter runs: by name and content, this project's notes first, then General's, then the other projects', in the order the place lists them. Each row SHALL show the note's name and, dimmed, its place and the matching line. Its query and the filter's SHALL be two independent values: typing in either SHALL never change the other's text or matches. With an empty query it SHALL list this project's notes and General's, and no other project's. Enter SHALL open the note as a click on its row does.

#### Scenario: A note found from Quick Open
- **WHEN** the Notes filter holds `plan` and the user types `!road` in Quick Open
- **THEN** the picker lists `roadmap` under `project`, and the filter still holds `plan` with its rows unchanged

#### Scenario: The filter does not seed the picker
- **WHEN** the Notes filter holds `plan` and the user types `!` in Quick Open
- **THEN** the picker's query is `!` and it lists this project's notes and General's, and none of another project

### Requirement: Another project's note opens in the current project
A note opened from `Other projects` SHALL open as a tab of the current project and SHALL be written to its own project's notes folder.

#### Scenario: Opening another project's note
- **WHEN** the user opens `deploy` from `Other projects` and types into it
- **THEN** it is a tab of `microide`, and the text is written to `server`'s notes folder

### Requirement: The filter never blocks typing
Typing in the filter field SHALL never wait for a search: name matches SHALL appear with the keystroke, content matches SHALL arrive afterwards, and a search for text that has since changed SHALL be abandoned and SHALL NOT replace newer results.

#### Scenario: Typing faster than the search
- **WHEN** the user types five characters quickly over a scope of 2 000 notes
- **THEN** every character appears without delay and the list ends showing the matches of the five-character text only

### Requirement: The list follows the folder while it is shown
While the Notes place is showing, a note created, renamed, modified or removed in a listed scope's folder by any program SHALL be reflected in the list without a user action. While the place is not showing, microide SHALL NOT watch the notes folder on its behalf.

#### Scenario: A note written by another program
- **WHEN** the Notes place is showing and another program writes `imported.md` into the project's scope
- **THEN** `imported` appears in the project's section

#### Scenario: The place is hidden
- **WHEN** the user switches the sidebar to Files
- **THEN** no watch on the notes folder remains on behalf of the Notes place

### Requirement: An empty section says so in one line
A section with no notes SHALL show one empty-state row naming what is empty with the New Note action. With a filter that matches nothing in either section, the place SHALL show one row saying that no notes match, and no action.

#### Scenario: A project with no notes
- **WHEN** the Notes place is shown for a project with no notes
- **THEN** the project's section shows one line that says the project has no notes yet, with a New Note action

#### Scenario: No match
- **WHEN** the filter text matches no name and no content
- **THEN** one line says that no notes match, in the normal text tone

### Requirement: One + button creates notes and folders at the root
The Notes place's header SHALL have one button, a +, that opens a menu with New Note and New Folder, and SHALL have no ⋯ button. Both items SHALL create at the root of the notes, whichever row is selected, and the name prompt SHALL say so. A right click on the empty area below the rows SHALL open the same two items. A folder's own menu SHALL create inside that folder. The commands `notes-new` and `notes-new-folder` SHALL take a folder, `/` for the root, and use the selected row's folder without one.

#### Scenario: A folder at the root with only folders listed
- **WHEN** the place lists only folders, one of them is selected, and the user picks New Folder from the + menu and names it `Home`
- **THEN** `Home` is made at the root, not in the selected folder

#### Scenario: The empty area
- **WHEN** the user right-clicks below the last row and picks New Folder
- **THEN** the prompt says that the folder is made in Notes
