# menu-availability Specification

## Purpose
A menu shows what can be done here. This spec fixes when an item is hidden (it
can never apply in this context) and when it is greyed (it does not apply right
now, with the reason in its tooltip), the one-item Debug menu while the debugger
is off, and what a context menu leads with for the thing under the pointer.

## Requirements

### Requirement: Items that never apply are hidden, items not ready are greyed
Every menu-bar and context-menu item SHALL declare a context predicate (whether it can ever apply in the current context) separately from its enabled predicate (whether it can run now). An item whose context predicate is false SHALL be hidden; an item whose enabled predicate is false SHALL be greyed, with its reason as the tooltip and not appended to the label. A menu SHALL be built when it opens and SHALL do no per-frame work.

#### Scenario: Context inputs and separators
- **WHEN** a menu is built
- **THEN** its context predicates read only project kind, host link state, debug session presence, git availability and the selection under the pointer, and a separator whose group has no visible item is not shown

#### Scenario: Remote menu in a local project
- **WHEN** the Remote menu opens in a local project with no host connected
- **THEN** it lists Open Folder on Host…, Open Recent Host… and Remove Mirror… (greyed when no closed remote project has a mirror), and no item carries a parenthesised reason

#### Scenario: A greyed item explains itself on hover
- **WHEN** the pointer rests on a greyed Save All with nothing unsaved
- **THEN** the tooltip says why it cannot run, and the label reads only `Save All`

#### Scenario: A language action waits for its server
- **WHEN** the Go menu opens over a C++ file whose language server has not started
- **THEN** Show Call Hierarchy is greyed, its label reads only `Show Call Hierarchy`, and its tooltip says the language server has not started

### Requirement: A checked row names a state, a verb row carries no check
A menu row that shows a check SHALL be named for the state it shows (Sidebar, Panel, Word Wrap, Reading View, Full Screen, Debug Pane) and its check SHALL follow that state. A row named with a verb SHALL carry no check; when the verb flips with the state, its label SHALL flip with it (Maximize Panel and Restore Panel, Enable Debugger and Disable Debugger). A row's accelerator SHALL be the primary chord the keybinding registry binds to its action, the same chord the Welcome page shows for it, and an action SHALL carry one name wherever it is offered (New Text File on Welcome and in the File menu).

#### Scenario: The View menu shows what is on
- **WHEN** the View menu opens with the sidebar shown, the panel hidden and a Markdown file open beside its reading view
- **THEN** Sidebar and Reading View are checked, Panel is not, and none of the state rows is named with Toggle

#### Scenario: Maximizing flips the row instead of checking it
- **WHEN** the panel is maximized and the View menu opens
- **THEN** the row reads Restore Panel and shows no check

### Requirement: The Debug menu follows the switch and the session
While `debug.enabled` is false, the Debug menu SHALL show exactly one item, Enable Debugger, and no other command SHALL turn the switch on. With the debugger enabled and no session, the menu SHALL list Start Debugging, Select Launch Configuration…, Toggle Breakpoint, New Function Breakpoint… and Debug Pane. With a session, the menu SHALL list the step commands in the order of the debug pane toolbar.

#### Scenario: The debugger is switched off
- **WHEN** `debug.enabled` is false and the Debug menu opens
- **THEN** it shows Enable Debugger and nothing else

#### Scenario: Start Debugging does not flip the switch
- **WHEN** `debug.enabled` is false and the user runs Start Debugging from the palette
- **THEN** it refuses with its reason and `debug.enabled` stays false

### Requirement: The palette keeps every command
The command palette SHALL list every command regardless of context. A command that cannot run SHALL show its reason as dim detail; choosing it SHALL do nothing, as a disabled menu item does: the palette stays open on it with its reason showing, nothing else is said, and the keyboard stays where it was.

#### Scenario: A hidden remote command in the palette
- **WHEN** the user searches the palette for `Disconnect` in a local project
- **THEN** `Remote: Disconnect` is listed with the dim reason `connect to a host first`, and Enter on it leaves the palette open on it without acting; Escape then closes the palette and gives the keyboard back to the terminal that had it

### Requirement: Context menus lead with what the target can do
A context menu SHALL list first the actions that apply to the thing under the pointer, and SHALL show an item that depends on a prior selection or neighbour only when that exists.

#### Scenario: Editor context menu order
- **WHEN** the editor context menu opens
- **THEN** it lists, in order: language actions (Go to Definition, Find References, Rename Symbol…, Quick Fix…) when a server is ready for the file, then Cut, Copy and Paste, then Copy Reference, Send Reference to Terminal and Copy with Context, then Format Document

#### Scenario: Tree folder menu
- **WHEN** the context menu opens on a folder in Files
- **THEN** it offers New File…, New Folder…, Find in Folder…, Open Terminal Here, Rename…, Delete…, Copy Path, Copy Relative Path and, in a local project only, Reveal in File Manager

#### Scenario: Tab menu
- **WHEN** the context menu opens on a tab
- **THEN** Close is first, Compare with Selected shows only once a file is selected for compare, and Close Tabs to the Left only when tabs exist to the left

#### Scenario: Right-click on a symbol with a server ready
- **WHEN** clangd is ready and the user right-clicks a symbol
- **THEN** Go to Definition is the first item

#### Scenario: Opening a terminal in a folder
- **WHEN** the user chooses Open Terminal Here on `src`
- **THEN** a new terminal starts with `src` as its working directory
