# debug-pane-sections Specification

## Purpose
The debug pane shows a paused program at a glance. This spec fixes how its
sections (Call Stack, Variables, Watch, Breakpoints) stack and collapse, where
the step toolbar sits while the pane is open, and which glyphs the debugger
draws so that no two of its actions look alike.

## Requirements

### Requirement: The debug pane stacks its sections
The debug pane SHALL show Call Stack, Variables, Watch and Breakpoints as collapsible sections in one column, each with a header carrying its name and, when collapsed, its item count:
- Call Stack SHALL take its rows' height up to 30 % of the pane.
- Variables SHALL take the remaining height.
- Watch and Breakpoints SHALL start collapsed.

Section collapse state SHALL persist per project. Selecting a frame in Call Stack SHALL show that frame's variables in Variables.

#### Scenario: Paused at a breakpoint
- **WHEN** a debug session stops at a breakpoint with the debug pane open
- **THEN** the call stack and the selected frame's variables are visible at the same time without switching tabs

#### Scenario: Selecting another frame
- **WHEN** the user selects the second frame in Call Stack
- **THEN** Variables shows that frame's scopes and the header names that frame

### Requirement: The step toolbar lives in the debug pane header
While the debug pane is open, the step toolbar (continue or pause, step over, step into, step out, restart, stop) SHALL be drawn in the pane's header with the existing step glyphs, and the reason the session stopped SHALL be shown on the line under it (for example "Paused · breakpoint · main.cpp:9"). While the debug pane is closed and a session is active, the toolbar SHALL float over the focused editor pane as before.

#### Scenario: Pane open
- **WHEN** a session is paused and the debug pane is open
- **THEN** no toolbar floats over the editor and the pane header shows the step buttons and the paused reason

#### Scenario: Pane closed
- **WHEN** the user closes the debug pane during a paused session
- **THEN** the step toolbar floats over the focused editor pane

### Requirement: Debug glyphs are distinct
Watch SHALL be drawn as an eye and Breakpoints as a filled octagon, built from the shared primitives, so that no debug glyph repeats a sidebar glyph.

#### Scenario: Watch beside Search
- **WHEN** the Watch section header and the Search rail item are both visible
- **THEN** they show different glyphs
