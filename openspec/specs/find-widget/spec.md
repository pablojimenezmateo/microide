# find-widget Specification

## Purpose
One find and replace widget serves the editor and the terminal. This spec fixes
its layout (the disclosure, the field with its toggles inside, the count and
the navigation glyphs, the replace row), the "N of M" count, and the no-results
state.

## Requirements

### Requirement: One find widget for the editor and the terminal
Buffer find, buffer replace and terminal find SHALL use one widget laid out through `ToolbarLayout`. It SHALL have: a replace disclosure chevron; a query field with match case, whole word, regular expression and in selection toggles inside the field's right edge; a count; Previous, Next and Close. Terminal find SHALL hide the replace disclosure and the in-selection toggle. Each toggle's tooltip SHALL name it and its key.

#### Scenario: Terminal find is the same widget
- **WHEN** terminal find opens
- **THEN** it shows the same field, toggles, count and navigation as buffer find, without the replace chevron or the in-selection toggle

### Requirement: Find options keep their letters
Match case, whole word and regular expression SHALL be drawn as the letters `Aa`, `ab` and `.*`, which show what they match. In selection SHALL be a glyph. Each SHALL show its on state as a neutral filled background.

#### Scenario: Regex on
- **WHEN** the regular expression option is on
- **THEN** `.*` is drawn inside the field with a neutral fill, and the other three options have none

### Requirement: The count states the result
The count SHALL read `i of N`. With no match for a non-empty query, the count SHALL read `No results` and the field border and count SHALL use the error tone.

#### Scenario: No match
- **WHEN** the query `zzz` matches nothing
- **THEN** the count reads `No results` in the error tone and the field border is error-tone

### Requirement: Replace is a disclosure
Ctrl+H SHALL open the widget with the replace row disclosed. The replace row SHALL hold the replacement field and Replace and Replace all glyph buttons. Toggling the disclosure SHALL NOT clear either field.

#### Scenario: Collapsing replace keeps the text
- **WHEN** the replace row holds `job` and the user collapses and reopens it
- **THEN** the replacement field still holds `job`
