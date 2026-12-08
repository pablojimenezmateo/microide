# Spec Delta

## ADDED Requirements

### Requirement: Row surfaces draw from row records

The editor, compare and merge row surfaces SHALL draw each row from a row record
holding every input of that row's draw calls, and the row draw SHALL read nothing
else but immutable resources. The architecture lint SHALL reject a row draw that
reaches the viewport or other live state.

#### Scenario: A row draw reaching the viewport fails the lint
- **WHEN** a row draw function reads `TextViewport` or project state
- **THEN** the architecture invariants test fails, naming the function and the access

### Requirement: In verify mode the record checks the key

With verification on, frame preparation SHALL build the record of every visible
row, and SHALL report a row whose record changed while its key did not
(`QA-STALE-KEY`, naming surface, row and the field that differs), and SHALL count
a unit whose key changed while its record did not as over-damage from the first frame.

#### Scenario: A key missing an input is reported without pixels
- **WHEN** a value a row draws changes and the row's key does not fold it
- **THEN** the next prepared frame reports that row, before anything is painted

#### Scenario: Release builds pay nothing
- **WHEN** verification is off
- **THEN** records are built only for rows a clip reaches, and no record is fingerprinted

### Requirement: A unit's key folds what the unit paints

A unit's fingerprint SHALL be folded from the values its paint reads. A revision
counter MAY stand in for them only if it does not change on frames where those
values did not.

#### Scenario: A keystroke damages its row
- **WHEN** one character is typed on one line and no other painted value changes
- **THEN** the derived damage is that row and the status segments that changed,
  and the clips cover less than five percent of the window
