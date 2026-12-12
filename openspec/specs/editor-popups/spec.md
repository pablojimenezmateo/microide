# editor-popups Specification

## Purpose
What appears at the caret: hover, completion, signature help, the code-action
bolt in the gutter and rename in place. This spec fixes what each shows, where
it is placed against its target and the pane's edges, that markdown is rendered
and never printed raw, and that an empty answer is a status message, not a
popup or a tab.

## Requirements

### Requirement: Editor popups share one frame
Hover, completion, signature help and code actions SHALL use one popup frame: a 1 px border, no title row, a maximum width of 60 columns, anchored on the popup's preferred side of its target and flipped to the other side when there is no room there. Completion and code actions SHALL prefer below the caret; hover SHALL prefer above the hovered line and signature help above the caret line, so neither covers the lines below the pointer or the caret.

#### Scenario: Completion flips at the bottom edge
- **WHEN** completion opens on the last visible line of the editor
- **THEN** the popup sits above the caret line, inside the editor

#### Scenario: A popup shifts left at the right edge
- **WHEN** a popup's target is near the editor's right edge
- **THEN** the popup's right side meets the editor's margin and it keeps its width

#### Scenario: Code actions have no title row
- **WHEN** the code-action list opens with two actions
- **THEN** the popup shows exactly two rows and no `Code Actions` heading

### Requirement: Server markdown is rendered, never printed raw
Markdown from a language server SHALL be rendered once per response into styled runs: code spans, fenced code highlighted with the editor tokenizer for the fence language, emphasis, plain-text links, and unescaped characters. Backslash escapes SHALL NOT be displayed.

#### Scenario: Escaped underscores render plainly
- **WHEN** a signature-help document contains `\_\_THROW`
- **THEN** the popup shows `__THROW`

### Requirement: Hover leads with the signature
A hover SHALL show the declaration as a highlighted code line, then the documentation in the UI font, then a dim footer with the source file and the next key.

#### Scenario: Hover over a type
- **WHEN** the user hovers `Task`, declared in `scheduler.hpp` with a doc comment
- **THEN** the header line is `struct Task {}` highlighted, the doc sentence follows, and the footer reads `scheduler.hpp · F12 definition`

### Requirement: Completion shows kind, label, detail
Each completion row SHALL show a one-letter kind (m method, f function, v variable or field, t type, k keyword, s snippet, `·` otherwise), the label without its parameter list with matched characters in the accent colour, and the detail right-aligned. A footer line SHALL show the selected item's signature and the first sentence of its documentation. The popup SHALL anchor at the start of the word being completed and SHALL NOT move while the user types within that word.

#### Scenario: Popup holds still while typing
- **WHEN** completion is open after `queue_.` and the user types `si`
- **THEN** the popup's left edge stays at the column after the dot

### Requirement: Signature help sits above the call
Signature help SHALL anchor to the opening parenthesis of the call, above the caret line, and SHALL NOT cover the caret line. The active parameter SHALL be bold and underlined, "i of N" SHALL show when there are several signatures, and the documentation SHALL be clamped to two lines.

#### Scenario: Active parameter is marked
- **WHEN** the caret is inside the first argument of `std::printf(`
- **THEN** `const char *format` is bold and underlined in the signature line above the caret line

### Requirement: Lines with a fix show a gutter glyph
A gutter bolt glyph SHALL mark each line that holds a diagnostic carrying a fix: the code actions the server attached to the diagnostic when it published it (the client asks for them with `codeActionsInline`). It SHALL be derived from the diagnostics already held for the file and SHALL NOT issue a request; a server that attaches no code actions to its diagnostics shows no bolt.

#### Scenario: A fix-it marks its line
- **WHEN** clangd reports `use of undeclared identifier 'prinf'; did you mean 'printf'?` with a fix on line 23
- **THEN** line 23 shows the bolt glyph in the gutter, and no extra code-action request was sent for that

### Requirement: Rename edits in place
Rename Symbol SHALL open a single-line input over the symbol, prefilled and selected. Enter SHALL apply and Escape SHALL cancel. When prepareRename returns ranges, a dim line SHALL show how many references in how many files will change.

#### Scenario: Inline rename
- **WHEN** the user presses F2 on `Task`
- **THEN** an input covering `Task` holds the selected text `Task`, and no centred dialog opens

### Requirement: Empty answers are status messages
An empty completion, code-action or references answer SHALL produce a transient status-bar message for 2 s, in the default tone, and SHALL NOT open a popup or a panel tab. A results surface SHALL open only for a non-empty answer. Timeouts and server failures SHALL remain warning notifications, keyed per server.

#### Scenario: No references
- **WHEN** Find References returns an empty list
- **THEN** the status bar shows `No references to Task` for 2 s and no `LSP References` tab is created

#### Scenario: No completions
- **WHEN** completion returns no items
- **THEN** no popup opens and the status bar shows `No completions` in the default tone
