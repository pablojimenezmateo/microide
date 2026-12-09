# Spec Delta

## ADDED Requirements

### Requirement: The Agents view follows the user into the agent's project

When the Agents view is showing and the user activates a row of another project, the
project brought forward SHALL show the Agents view at the width it had in the project
the user came from, even when that project's sidebar was hidden or on another view.
That sidebar state SHALL stay with the project brought forward. The panel's maximized
state SHALL NOT follow. `agents-focus` run while the Agents view is not showing SHALL
leave the target project's sidebar as it was.

#### Scenario: An agent in a project with a hidden sidebar and a maximized panel
- **WHEN** the Agents view is showing in project A and the user clicks a row of project B, whose sidebar is hidden and whose panel is maximized
- **THEN** B comes forward with the Agents view shown at A's sidebar width beside its maximized panel, and the row's terminal pane holds the keyboard

#### Scenario: The command without the roster
- **WHEN** the sidebar is hidden in project A and the user runs `agents-focus` for a terminal of project B, whose sidebar is hidden
- **THEN** B comes forward with that terminal focused and its sidebar still hidden
