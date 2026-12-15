# quick-open-picker Specification

## Purpose
One picker opens commands, files, symbols and lines. This spec fixes its prefix
modes, its one-row header, its anchoring to the window, the anatomy of a row
(matched characters, location, key), recents on an empty query, and the bounded
cost of typing in it.

## Requirements

### Requirement: One picker serves every quick-open mode
The command palette, Go to File, Go to Symbol in Editor, Go to Workspace Symbol, Go to Line and Go to Note SHALL be one picker surface with one layout and one paint. The first character of the query SHALL select the mode: `>` commands, no prefix files, `@` symbols in the active file, `#` workspace symbols, `:` line, `!` notes (`notes-place`). Backspace on an empty query in a prefixed mode SHALL return to file mode. Each mode SHALL keep its existing data source, matcher and worker.

#### Scenario: Typing a prefix switches mode
- **WHEN** Go to File is open and the user types `>`
- **THEN** the picker shows commands, and the query text after the prefix filters the command list

#### Scenario: Backspace leaves a mode
- **WHEN** the picker is in symbol mode with the query `@` and the user presses Backspace
- **THEN** the picker returns to file mode with an empty query

### Requirement: The picker header is one row
The picker SHALL show a single header row containing the query input and the result count. It SHALL NOT show a title row, a key-hint row or a mode chip: the prefix character shows the mode, and the placeholder of an empty query SHALL name the mode and its key hints. The file finder SHALL NOT print a `>` before the query.

#### Scenario: Palette header
- **WHEN** the command palette opens
- **THEN** exactly one row sits above the results, holding the input with `>` and a placeholder that names the command mode, and the command count

### Requirement: The picker anchors to the window and fits its rows
The picker SHALL anchor below the menu bar, centred in the window content rect, independent of the editor area and of the bottom panel. Its width SHALL be `clamp(560, 0.5 × window width, 760)` layout units, and its height SHALL fit its rows up to 12, scrolling beyond that.

#### Scenario: An open terminal does not squeeze the picker
- **WHEN** the bottom panel takes half the window height and Go to File opens with 40 matches
- **THEN** the picker shows 12 rows at the same position and size as with the panel closed

### Requirement: Picker rows show match, location and key
A row SHALL show an optional glyph, the label with matched characters in the accent colour, a dim location or detail, and a right-aligned shortcut, kind or position. While the query is empty, recent items SHALL be listed first. Highlight spans SHALL be computed only for the visible rows, when the picker's view model is built, into a reused buffer; they SHALL NOT be computed for a row that is not shown.

#### Scenario: Matched characters are highlighted
- **WHEN** the file query is `sch`
- **THEN** the row for `src/scheduler.cpp` shows `scheduler.cpp` with `sch` in the accent colour and `src` dim after it

#### Scenario: Highlighting does not allocate per frame
- **WHEN** the picker is open and settled
- **THEN** a frame performs no allocation for the picker rows
