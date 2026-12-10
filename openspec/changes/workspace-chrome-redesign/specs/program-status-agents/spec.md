## MODIFIED Requirements

### Requirement: The Agents view lists who needs the user across projects

The sidebar's live dock (`sidebar-rail-and-dock`) SHALL hold an Agents roster listing every terminal pane with a record in every open project, grouped by project and marked local or remote as the project tab is. Groups holding a pane that needs the user SHALL sort first; rows SHALL sort blocked, unseen error, unseen done, working, idle, seen error, seen done. A row's title SHALL wrap at word boundaries to the sidebar's width, with its description wrapped below it, so no part of either is cut off. Activating a row SHALL bring its project forward, show its terminal tab and focus its pane. The folded dock SHALL show how many records need the user.

#### Scenario: A long report stays readable in a narrow sidebar
- **WHEN** an agent reports a message longer than the sidebar is wide and the dock is expanded
- **THEN** its row shows the title, then every word of the message on the lines below it, and clicking any of those lines activates the row

#### Scenario: A blocked agent in a background project
- **WHEN** a terminal in a project that is not in front reports `blocked`
- **THEN** the roster lists it first, the folded dock line counts it, the project tab and the terminal tab show the needs-you mark, and clicking the row brings that project forward with that terminal focused

### Requirement: The Agents view follows the user into the agent's project

When the dock is expanded and the user activates a row of another project, the project brought forward SHALL show its sidebar with the dock expanded, at the width the sidebar had in the project the user came from, even when that project's sidebar was hidden. That sidebar state SHALL stay with the project brought forward. The panel's maximized state SHALL NOT follow. `agents-focus` run while the dock is folded or the sidebar hidden SHALL leave the target project's sidebar as it was.

#### Scenario: An agent in a project with a hidden sidebar and a maximized panel
- **WHEN** the dock is expanded in project A and the user clicks a row of project B, whose sidebar is hidden and whose panel is maximized
- **THEN** B comes forward with its sidebar shown at A's width and its dock expanded beside its maximized panel, and the row's terminal pane holds the keyboard

#### Scenario: The command without the roster
- **WHEN** the sidebar is hidden in project A and the user runs `agents-focus` for a terminal of project B, whose sidebar is hidden
- **THEN** B comes forward with that terminal focused and its sidebar still hidden
