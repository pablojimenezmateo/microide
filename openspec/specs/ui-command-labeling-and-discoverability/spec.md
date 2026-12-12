# ui-command-labeling-and-discoverability Specification

## Purpose
Define the shell copy and discoverability rules for host-owned commands and status surfaces. Labels
must communicate persistent state, click intent, and message semantics accurately, while comparable
sidebar headers use cohesive structure so commands remain predictable across panels.

## Requirements

### Requirement: Persistent Shell Controls Use State-Oriented Labels
Host-owned persistent controls in menus, status surfaces, and settings entry points SHALL use state-oriented labels that communicate current mode or condition, not only an action verb.

#### Scenario: Menu item represents persisted layout mode
- **WHEN** a menu item controls a persisted shell state such as compact mode
- **THEN** the visible label SHALL be state-oriented (for example `Compact mode`) and the menu SHALL present selection via checkmark semantics rather than a `Toggle ...` verb label

#### Scenario: Action item remains action-oriented
- **WHEN** a menu item triggers an immediate one-shot operation without persistent state
- **THEN** the item SHALL keep an action verb label and SHALL NOT be converted to a state label

### Requirement: Clickable Status Segments Expose Intent Before Interaction
Any status-bar segment that routes to another panel or mode SHALL expose enough visible content to communicate both current state and click destination without requiring tooltip hover.

#### Scenario: Source-control status segment
- **WHEN** the status bar renders source-control information
- **THEN** the segment SHALL show the branch glyph and branch identity, SHALL show a dirty-dot glyph when the working tree has changes and nothing when it is clean, and its tooltip SHALL state clean or dirty in words and that a click opens Changes

#### Scenario: Tooltip supplements but does not replace discoverability
- **WHEN** a clickable status segment is hovered
- **THEN** the tooltip MAY provide additional detail but SHALL NOT be the only place where the primary interaction purpose is explained

### Requirement: UX Copy Taxonomy Matches Message Intent
Shell copy labels such as `Tip`, `Note`, and `Warning` SHALL be reserved for messages that match their semantic intent; descriptive behavior text SHALL be presented as neutral description rather than mislabeled advice.

#### Scenario: Behavior explanation in settings overlay
- **WHEN** a settings row includes explanatory text that describes default behavior
- **THEN** the text SHALL render as neutral description or `Note`, and SHALL NOT be labeled `Tip` unless it provides optional optimization guidance

#### Scenario: True tip is labeled as tip
- **WHEN** explanatory text recommends an optional workflow improvement that is not required for normal operation
- **THEN** the UI SHALL label that text as `Tip`

### Requirement: Comparable Sidebar Headers Use Cohesive Row Structure
Host-owned sidebar panels SHALL use one header composition: the panel's title on the left of a single header row and its actions as glyph buttons on the right of that row, following the toolbar action pattern (`toolbar-action-pattern`), with ranked overflow into ⋯.

#### Scenario: Project and Source Control header alignment
- **WHEN** the Files and Changes panels are rendered in the same layout mode
- **THEN** each places its title and its glyph actions on one header row with the same height, spacing and glyph size

#### Scenario: Actions remain discoverable after row split
- **WHEN** a panel's header cannot fit all its actions
- **THEN** the actions that do not fit are listed in ⋯ in a stable order and every action stays reachable with one more click

### Requirement: Empty states are not errors
Copy that reports an empty result or an absent capability (no matches, no problems, not a repository, no tests) SHALL use the default text tone and neutral wording that names what is empty, and SHALL NOT be phrased or coloured as a failure. Copy SHALL report each fact once per surface.

#### Scenario: Not a repository
- **WHEN** a folder that is not a git repository is shown in Changes
- **THEN** the copy reads `Not a git repository.` once, in the default tone, and no `refresh failed` text appears
