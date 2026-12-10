## MODIFIED Requirements

### Requirement: Clickable Status Segments Expose Intent Before Interaction
Any status-bar segment that routes to another panel or mode SHALL expose enough visible content to communicate both current state and click destination without requiring tooltip hover.

#### Scenario: Source-control status segment
- **WHEN** the status bar renders source-control information
- **THEN** the segment SHALL show the branch glyph and branch identity, SHALL show a dirty-dot glyph when the working tree has changes and nothing when it is clean, and its tooltip SHALL state clean or dirty in words and that a click opens Changes

#### Scenario: Tooltip supplements but does not replace discoverability
- **WHEN** a clickable status segment is hovered
- **THEN** the tooltip MAY provide additional detail but SHALL NOT be the only place where the primary interaction purpose is explained

## ADDED Requirements

### Requirement: Empty states are not errors
Copy that reports an empty result or an absent capability (no matches, no problems, not a repository, no tests) SHALL use the default text tone and neutral wording that names what is empty, and SHALL NOT be phrased or coloured as a failure. Copy SHALL report each fact once per surface.

#### Scenario: Not a repository
- **WHEN** a folder that is not a git repository is shown in Changes
- **THEN** the copy reads `Not a git repository.` once, in the default tone, and no `refresh failed` text appears
