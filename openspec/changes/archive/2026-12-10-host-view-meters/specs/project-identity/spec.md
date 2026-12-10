# Spec Delta

## ADDED Requirements

### Requirement: A remote project tab's tooltip says how its connection is
The tooltip of a remote project's tab SHALL carry, on a line under the project's `host:/abs/path`, the state of its connection: the stages the project's home page shows, in order, or `not connected yet` before any; and on a further line the reason when the connection has one. The tooltip SHALL follow the connection while it is shown, also for a project that is not the active one. A local project's tooltip SHALL carry no such line.

#### Scenario: A connected background project
- **WHEN** `worky:/home/me/repo` is open and synced in a background tab and the pointer rests on that tab
- **THEN** the tooltip reads `worky:/home/me/repo` and under it `connected · server 3.0.1 · synced 5125 files`

#### Scenario: The connection drops under the pointer
- **WHEN** the tooltip of a remote project's tab is shown and its connection fails
- **THEN** the tooltip changes to `not connected` with ssh's reason on the next line, without the pointer moving

#### Scenario: A local project
- **WHEN** the pointer rests on a local project's tab
- **THEN** the tooltip is the project's path and nothing about a connection

### Requirement: A tooltip shows each line of its text
A tooltip whose text has several lines SHALL be drawn as that many rows, each truncated on its own, in a card as wide as its widest row.

#### Scenario: Two lines
- **WHEN** a tooltip's text is a location and, on a second line, a status
- **THEN** the card shows two rows, and a status too wide for the window ends in an ellipsis without shortening the location

## MODIFIED Requirements

### Requirement: Presentation renders the identity
Every user-visible name of a project SHALL be derived from its id: the project tab's title and badge, its tooltip, the window title, the welcome and Quick Open recents, and the prompts that name the project. A remote project's short label SHALL be its host root's basename, and its full location SHALL be `host:/abs/path`. No user-visible text SHALL show a remote project's mirror path, except messages about the mirror itself (for example a failure to create it).

#### Scenario: A remote project's tab and window title
- **WHEN** `worky:/home/me/repo` is open with `src/main.cpp` active
- **THEN** the project tab reads `repo`, its tooltip's first line reads `worky:/home/me/repo`, and the window title is `main.cpp — repo — microide`

#### Scenario: A prompt that names the project
- **WHEN** Discard All is asked in that project
- **THEN** the prompt names `repo`, not `tree`
