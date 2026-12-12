# ui-text-separators Specification

## Purpose
User-visible text joins its parts with three separators, each with one meaning:
" · " between facts, "›" between the levels of a path, and "→" for a direction.
This spec fixes those meanings, forbids reading a joined label back apart, and
names the lint that fails a literal join.

## Requirements

### Requirement: Each separator has one meaning
User-visible workspace text SHALL separate items with exactly three characters, each used for one meaning:
- `·` (with a space each side) between separate facts;
- `›` between levels of a path or hierarchy;
- `→` from one side to another.

The strings ` | ` and `->` SHALL NOT appear in user-visible workspace text.

#### Scenario: Merge status line
- **WHEN** a merge tab with one conflict in one file is shown
- **THEN** its status reads "Conflict 1 of 1 · 1 unresolved · 1 file"

#### Scenario: Compare breadcrumb
- **WHEN** a working-tree review of `src/scheduler.cpp` against `main` is shown
- **THEN** its breadcrumb shows `src › scheduler.cpp` and the sides as `main → Working tree`

### Requirement: Labels are not parsed back
No code SHALL recover data by searching a user-visible label for a separator. A label built from parts (a breadcrumb's path and sides) SHALL carry those parts as fields.

#### Scenario: Clicking a compare breadcrumb
- **WHEN** the user clicks the path in a compare breadcrumb
- **THEN** the path is taken from the breadcrumb's path field, and changing the separator does not change the result

### Requirement: A lint enforces the separators
The architecture checks SHALL fail on a `" | "`, `"  |  "` or `" -> "` string literal in `src/workspace` outside protocol text in `control/`, tests and fixtures. They SHALL have a fixture that fails and one that passes, and a guard that fails loudly if the scanned tree is missing.

#### Scenario: A new pipe separator
- **WHEN** a change adds `label += " | ";` to a workspace presentation file
- **THEN** the architecture test fails naming the file and line
