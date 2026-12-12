# toolbar-action-pattern Specification

## Purpose
Every tab and panel header places its actions the same way. This spec fixes the
pattern (one filled primary at most, glyph buttons, plain text actions and
toggles), how a row that does not fit overflows by rank into a menu, that the
layout, the hit test and the `ui` query read the same rects by command, and
that a review's or a merge's actions are never painted over code.

## Requirements

### Requirement: Header actions follow one pattern
The headers of the Files panel, the Changes panel, the compare review and the merge view SHALL:
- show at most one filled primary text button;
- show every other action as a glyph button, a plain text action or a toggle, never as a bordered box (`ui-design-system`);
- show per-row actions only on the hovered or selected row;
- put a destructive action (discard) behind a confirmation or the ⋯ menu, never as one click in a header.

#### Scenario: Glyph button tooltip
- **WHEN** the pointer rests on a glyph button
- **THEN** its tooltip is the command's label plus its bound shortcut, joined with the shared hint separator and taken from the command and keybinding registries

#### Scenario: Source Control header
- **WHEN** the Changes panel is shown for a repository with unstaged changes
- **THEN** its header shows a branch chip with ahead/behind counts, a Sync glyph, a ⋯ glyph, a commit message input and one filled Commit button, and Stage all / Discard all appear on the Changes section header only when it is hovered or selected

### Requirement: Toolbars overflow by rank, never by cutting a label
Each toolbar SHALL rank its items. When they do not fit the available width, the lowest-ranked items SHALL move into ⋯ in rank order. No label SHALL be truncated to make an item fit.

#### Scenario: A narrow Changes panel
- **WHEN** the Changes panel is narrowed until its header cannot hold every item
- **THEN** items move into ⋯ lowest rank first and no header text ends in an ellipsis

### Requirement: Toolbars are laid out and hit-tested by command
A toolbar's layout SHALL be computed by one pure function from the available rect and its items (`ActionId`, glyph, label, rank, kind, enabled, toggled). It SHALL return placed rects, the overflow list and a hit test that answers an `ActionId`. It SHALL not allocate and SHALL run only when its inputs change. No surface SHALL hit-test toolbar buttons by comparing label strings.

#### Scenario: Same inputs, same layout
- **WHEN** the layout function runs twice with identical inputs
- **THEN** it returns identical rects and overflow, and the allocation counter does not move

#### Scenario: A click on a merge button
- **WHEN** the user clicks the Resolved toggle in the merge header
- **THEN** the click resolves to the mark-resolved `ActionId` through the layout's hit test

### Requirement: Nothing is painted over code
Hunk actions in compare and review (mark reviewed, comment) SHALL be drawn as glyph buttons over the line-number gutter of the first row of the hovered or caret hunk, in place of that row's line numbers, not over the code text. No column SHALL be reserved for them: the code area's position and width SHALL be the same whether or not a hunk shows its actions.

#### Scenario: Hovering a hunk
- **WHEN** the pointer is over an added hunk in a review
- **THEN** the mark-reviewed and comment glyphs appear in the gutter at the hunk's first line, no code character is covered, and the code does not shift
