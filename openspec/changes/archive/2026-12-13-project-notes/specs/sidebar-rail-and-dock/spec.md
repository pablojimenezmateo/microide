# Spec Delta

## MODIFIED Requirements

### Requirement: The sidebar is a rail of places and one panel
The sidebar SHALL consist of a 40 logical px icon rail and a panel showing the selected place. The rail SHALL list Files, Search, Changes, Outline, Problems, Tests and Notes; then a divider and each plugin sidebar view, in the order and visibility of the sidebar view policies; then Settings at the bottom. Items that do not fit the rail's height SHALL move into a ⋯ rail item, lowest rank first.

#### Scenario: Place glyphs and plugin tiles
- **WHEN** the rail is drawn with one plugin view registered
- **THEN** each built-in place draws a glyph made of the shared line and dot primitives, and the plugin view draws the first letter of its label as a tile

#### Scenario: Rail item anatomy
- **WHEN** the rail is drawn with Files active
- **THEN** every item has a tooltip with its label and bound shortcut, and Files is marked with a 2 px accent bar on its panel-side edge

#### Scenario: Switching places
- **WHEN** the user clicks the Search item on the rail
- **THEN** the panel shows Search, the Search item carries the accent bar, and no other surface changes size

#### Scenario: A short window
- **WHEN** the window is too short for every rail item
- **THEN** the items that do not fit are reachable from a ⋯ item at the bottom of the list and none is drawn clipped

#### Scenario: The Notes item
- **WHEN** the user clicks the Notes item on the rail
- **THEN** the panel shows the Notes place, the Notes item carries the accent bar, and the item never shows a badge
