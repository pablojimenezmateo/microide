# Spec Delta

## MODIFIED Requirements

### Requirement: Relative links resolve against the document, and a project note's against the project too
A relative destination SHALL resolve against the folder of the document. In a note, a destination that names no file in the notes folder SHALL resolve against the root of the project open in the window when that project is local, so a note can point at project code; nothing links a note or a folder to a project. A destination that resolves outside the document's own tree (the whole notes folder for a note, the project root for a project file) SHALL NOT be opened or drawn, and clicking it SHALL say so.

#### Scenario: A code link in a project note
- **WHEN** the migrated folder `taskflow` holds a note with `[parser](src/Parse.cpp:42)`, the local project taskflow is open, and the user clicks the link
- **THEN** taskflow's `src/Parse.cpp` is open in the editor with the caret on line 42

#### Scenario: A code link in a General note
- **WHEN** the same note's link is clicked while another project, without `src/Parse.cpp`, is open
- **THEN** nothing opens and a status message says the file was not found

#### Scenario: A link between folders
- **WHEN** a note in `Work` holds `[ideas](../General/ideas.md)` and the user clicks it
- **THEN** `General/ideas` opens

#### Scenario: A link that climbs out
- **WHEN** a note holds `[keys](../../../../.ssh/id_ed25519)` and the user clicks it
- **THEN** nothing is opened and a status message says the link points outside the notes
