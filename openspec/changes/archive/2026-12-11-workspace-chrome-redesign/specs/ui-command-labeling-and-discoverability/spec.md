## MODIFIED Requirements

### Requirement: Comparable Sidebar Headers Use Cohesive Row Structure
Host-owned sidebar panels SHALL use one header composition: the panel's title on the left of a single header row and its actions as glyph buttons on the right of that row, following the toolbar action pattern (`toolbar-action-pattern`), with ranked overflow into ⋯.

#### Scenario: Project and Source Control header alignment
- **WHEN** the Files and Changes panels are rendered in the same layout mode
- **THEN** each places its title and its glyph actions on one header row with the same height, spacing and glyph size

#### Scenario: Actions remain discoverable after row split
- **WHEN** a panel's header cannot fit all its actions
- **THEN** the actions that do not fit are listed in ⋯ in a stable order and every action stays reachable with one more click
