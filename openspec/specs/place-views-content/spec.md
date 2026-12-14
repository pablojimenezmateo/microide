# place-views-content Specification

## Purpose
What the sidebar's places and the welcome page show. This spec fixes Problems
(grouped by file, severity, two-line messages, `line:col`), Outline (a tree that
follows the caret), the one-line empty state every view uses, and the welcome
page's links, folder line and recents.

## Requirements

### Requirement: Empty is one line, never an error
A view with nothing to show SHALL render one `EmptyStateRow`: a sentence in the normal text tone naming what is empty, plus at most one plain text action. It SHALL NOT use the error tone and SHALL NOT repeat itself. A view SHALL hide toolbar actions that cannot work in its current state. Plugin views whose provider returns no rows SHALL get the same row with the provider's wording.

#### Scenario: A folder that is not a repository
- **WHEN** the Changes place opens in a folder that is not a git repository
- **THEN** it shows `Not a git repository.` with an `Initialize Repository` action, no error-tone text, and no Stage All, Discard All or Sync controls

#### Scenario: A search with no match
- **WHEN** a project search for `zzznomatch` finds nothing
- **THEN** exactly one empty row reads `No matches for "zzznomatch".`

### Requirement: Problems are grouped by file with severity and position
The Problems place SHALL group diagnostics under a file row (name, dim directory, count). Each diagnostic row SHALL show a severity glyph, the message wrapped to at most two lines, and `line:col` right-aligned.

#### Scenario: Two diagnostics in one file
- **WHEN** `src/scheduler.cpp` has an error at 23:43 and a warning at 23:5
- **THEN** one `scheduler.cpp` group row with count 2 is followed by the error row and the warning row, each with its glyph and position

### Requirement: Outline is a tree that follows the caret
The Outline place SHALL show the document symbol hierarchy as a tree, with the dim, unboxed one-letter kind column used by completion, and SHALL select the symbol that contains the caret. The selection SHALL be recomputed only when the caret line changes.

#### Scenario: Caret inside a method
- **WHEN** the caret is inside `Scheduler::run`
- **THEN** the `run()` row under `Scheduler` is selected

#### Scenario: Another tab becomes active
- **WHEN** the Outline is shown and another file's tab becomes active
- **THEN** the Outline lists that file's symbols without being reopened, and asks for them once

#### Scenario: The listed file is saved or reloaded
- **WHEN** the listed file is saved, or reloaded after a change on disk
- **THEN** the Outline asks for its symbols again; typing alone asks for nothing

### Requirement: The welcome page teaches by its links
The welcome page SHALL show the folder name, a dim line with path · branch (and · host for a remote project), a START list of action links each with its key chord, and a RECENT list only when recent files exist. It SHALL NOT use filled action buttons or a separate shortcut list, and SHALL NOT show connection errors.

#### Scenario: A fresh project
- **WHEN** a project with no recent files opens to the welcome page
- **THEN** the page shows the START links and no RECENT heading or empty sentence
