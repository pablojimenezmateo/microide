# frame-damage-derivation Specification

## Purpose
Repaint damage is a function of what each surface paints, not of which code remembered to ask for a repaint: a surface lays out its units, each a rect and a key folding everything the unit paints, and the frame damages exactly the units whose key changed. Paint reads only that prepared snapshot, so a change no key sees is a bug the verifier can find on its own frame.

## Requirements

### Requirement: Damage is derived from paint snapshots

For every migrated surface, frame preparation SHALL build the surface's paint
snapshot -- the complete set of values its paint reads -- at the surface's damage
grain (the whole surface, a strip, or one editor row), and SHALL damage every unit
whose snapshot differs from the snapshot of the frame that last painted it, plus the
old and new rect of any unit that moved, appeared or disappeared.

#### Scenario: A change no code path announced is repainted
- **WHEN** state a migrated surface paints changes and no code requests a repaint
  for it (a background thread, a control command, a plugin, a watcher event)
- **THEN** the next prepared frame repaints that unit, and the QA redraw verifier
  finds the partial frame equal to a full render

#### Scenario: Nothing changed paints nothing
- **WHEN** a frame is prepared and no migrated unit's snapshot changed
- **THEN** frame preparation adds no damage for migrated surfaces

### Requirement: A unit repainted for nothing is reported

The QA redraw verifier SHALL log a `QA-OVERDAMAGE` finding for a rect that is
damaged for sixty verified partial frames in a row while no pixel inside it
changes, naming the frame, its reason and the rect, once per such run of frames. A full frame or an unverified paint SHALL end every run.

#### Scenario: A key that changes every frame is a finding
- **WHEN** a unit's fingerprint folds in a value that changes on every prepared
  frame while what the unit paints stays the same
- **THEN** the sixtieth consecutive verified frame that repaints it unchanged logs
  one `QA-OVERDAMAGE` line, and the QA harness files it by the surface and
  element under the rect

#### Scenario: A unit whose pixels change is quiet
- **WHEN** a unit is damaged on every frame and its pixels differ each time (a
  blinking caret, a running clock)
- **THEN** no over-damage finding is logged

### Requirement: A migrated surface paints only its snapshot

A migrated surface's paint SHALL read only its frame's snapshot and immutable
resources (theme, fonts, glyph caches); it SHALL NOT read live workspace state, the
clock, or another thread's state. The architecture lint SHALL reject a migrated
render unit that does.

#### Scenario: Paint reaching past its snapshot fails the build's lint
- **WHEN** a migrated surface's render unit reads project state, a coordinator or a
  service during paint
- **THEN** the architecture invariants test fails, naming the unit and the access

### Requirement: Snapshots fit the performance budget

Building and comparing snapshots SHALL stay within the paint budgets of
`performance-budgets`: a migration stage SHALL NOT regress a paint scenario's p50 by
more than 5% nor add allocations to a steady-state frame, measured base against head
on the same machine and disk.

#### Scenario: A stage that costs too much does not land
- **WHEN** a stage's base-versus-head perf run shows a paint scenario's p50 up by
  more than 5%, or new steady-state allocations
- **THEN** the stage is redesigned (coarser grain, cached inputs, revision keys)
  before it merges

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
