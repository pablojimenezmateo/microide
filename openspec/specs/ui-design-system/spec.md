# ui-design-system Specification

## Purpose
One vocabulary for every host-drawn surface: size tokens, theme roles and tones,
drawn marks, the meaning of the accent bar and of a dot, the two text action
styles, toggles and pick-one controls, "N of M" positions, and the catalog and
gallery every component is listed and painted in. This spec holds those rules
and the architecture checks that keep a surface from inventing its own.

## Requirements

### Requirement: UI sizes come from one token header
Every size used by workspace chrome SHALL be a named token in `src/workspace/UiMetrics.h`, in layout units scaled by the UI scale. Render, layout and view-model code SHALL NOT declare its own constant for a size a token names.

#### Scenario: The token table
- **WHEN** `UiMetrics.h` is read
- **THEN** it defines these tokens and no other height for a horizontal strip or spacing step:

| token | value | used by |
| --- | --- | --- |
| `kRowHeight` | 20 | every list row |
| `kControlHeight` | 22 | inputs, text actions, glyph buttons, the status bar |
| `kHeaderHeight` | 28 | the menu bar, panel headers, the breadcrumb, the find row, banners, the folded dock line |
| `kTabStripHeight` | 32 | the editor tab strip and the project tab strip |
| `kGlyphButtonWidth` × `kGlyphButtonHeight` | 24 × 22 | glyph buttons |
| `kRailWidth` / `kRailItemHeight` | 40 / 38 | the sidebar rail |
| `kGapXs` / `kGapS` / `kGapM` / `kGapL` | 2 / 4 / 6 / 10 | every gap, padding and inset |
| `kAccentBar` | 2 | the selected mark |

#### Scenario: A new surface needs a row height
- **WHEN** a new sidebar list is added
- **THEN** it uses `kRowHeight` and declares no row-height constant of its own

### Requirement: Strips have four heights and spacing has four steps
Every horizontal strip in workspace chrome SHALL be `kRowHeight`, `kControlHeight`, `kHeaderHeight` or `kTabStripHeight` tall. Every gap, padding and inset SHALL be one of the four gap tokens. `kGapL` SHALL be the one content inset: the x at which text starts in every panel.

#### Scenario: Every bar is one height
- **WHEN** the menu bar, a panel header, the breadcrumb, the find row, a banner and the folded dock line are laid out at scale 1.0
- **THEN** each is 28 px tall, both tab strips are 32 px tall, and the status bar is 22 px tall

#### Scenario: Text starts at one inset
- **WHEN** the Files, Changes and debug panels are shown
- **THEN** the first text column of each starts `kGapL` from its panel's left edge

### Requirement: Size constants ratchet down
An architecture rule SHALL count the float declarations in `src/workspace` outside `UiMetrics.h` whose name ends in a size word and whose value is a numeric literal. The count SHALL be at or below the cap recorded in the rule, and the cap SHALL only be lowered.

#### Scenario: A new literal size in a render unit
- **WHEN** a change adds `constexpr float kFooHeight = 23.0f;` to a render unit
- **THEN** the architecture test fails, naming the file and the cap

#### Scenario: The size words
- **WHEN** the rule scans a declaration
- **THEN** it counts a name ending in `Height`, `Width`, `Size`, `Inset`, `Padding`, `Gap`, `Margin`, `Thickness` or `Slot`, and does not count `kPi` or a ratio

#### Scenario: An alias of a token is free
- **WHEN** a layout unit declares `constexpr float kBandHeight = ui::kRowHeight + ui::kGapM;`
- **THEN** the count does not change

#### Scenario: The rule can fail
- **WHEN** the rule's fixtures and guard run
- **THEN** one fixture fails it, one passes it, and a missing target fails loudly

### Requirement: Colours come from theme roles
Workspace chrome SHALL take every colour from a `render::Theme` role. Tones (info, warning, error, accent, muted) SHALL map to existing roles, and banner and toast backgrounds SHALL be derived from those roles in one helper, not chosen per surface. `SDL_Color` literals in `src/workspace` SHALL NOT increase beyond the recorded cap.

#### Scenario: A warning banner's colours
- **WHEN** a warning banner is painted
- **THEN** its background and text come from the one tone helper applied to `diagnostic_warning`, under every colour scheme

### Requirement: A terminal's sixteen colours are the theme's
The theme SHALL hold the terminal's sixteen palette colours (`terminal_ansi`). A cell a program colours with SGR 30–37, 40–47, 90–97, 100–107 or a 256-colour index below 16 SHALL keep the palette entry, not its colour, so that the screen and the scrollback take the current theme's colours at paint and a theme switch recolours text already written without rewriting a cell. Indices 16–255 SHALL keep the xterm cube and grey ramp, and a direct (truecolor) colour SHALL stay as the program sent it. OSC 4, 10 and 11 queries SHALL be answered from the theme.

#### Scenario: Text written before a theme switch
- **WHEN** a program prints red text under the dark theme and the user switches to the light theme
- **THEN** that text, on screen and in the scrollback, paints with the light theme's red, and no cell is rewritten

#### Scenario: The tone roles
- **WHEN** the tone helper resolves accent, info, warning, error and muted
- **THEN** it reads `accent`, `diagnostic_info`, `diagnostic_warning`, `diagnostic_error` and `text_muted`

### Requirement: A colour theme is one complete file
A colour theme SHALL be one text file: a header line naming its polarity (`dark`, `light`, `dark-contrast` or `light-contrast`) and its display name, then one `key #rrggbb` or `key #rrggbbaa` line for every theme role, the terminal's foreground, background, cursor, selection and sixteen palette colours, and the ten project colours. Nothing SHALL be derived from another theme and nothing SHALL be optional: a file with a missing, unknown or repeated key, or a colour that does not parse, SHALL be refused whole, and the refusal SHALL name the file, the line and the key. The built-in themes SHALL be such files, embedded at build time. A user file in the user's themes folder SHALL be offered after the built-ins, by display name, and one named like a built-in SHALL replace it. The built-ins SHALL be offered in the order Soft Dark, Dark, Light, High Contrast Dark. The theme SHALL be a user setting, global to every project, whose default SHALL be Soft Dark: with nothing saved, with the old name `default`, with an old dark scheme's name, and when the saved theme has no file. A theme saved by its id, `dark` included, SHALL stay that theme. Plugins SHALL NOT contribute colour themes.

#### Scenario: A refused file
- **WHEN** a user theme file repeats a key and the user picks it or runs `theme-reload`
- **THEN** the current theme stays, and one toast names the file, the line and the key

#### Scenario: A refused file at startup
- **WHEN** the saved theme's file is refused at startup
- **THEN** the built-in of the file's polarity paints, and the same toast says why; a refused file that is not the saved theme says nothing at startup

#### Scenario: A refused high-contrast file at startup
- **WHEN** the saved theme is a `dark-contrast` user file and it is refused at startup
- **THEN** High Contrast Dark paints, not Dark

#### Scenario: The theme in use breaks on reload
- **WHEN** the theme in use is a user file, a line of it is broken, and the user runs `theme-reload`
- **THEN** nothing on screen changes, the toast names the file alone, the line and the key, and the next `theme-reload` after the fix applies the file

#### Scenario: A saved theme with no file
- **WHEN** the saved theme has no file at startup
- **THEN** Soft Dark paints, one toast says the theme was not found and Soft Dark is used, the setting, the Settings row and the picker name Soft Dark, and `theme-reload` paints the saved theme once its file is back

#### Scenario: Nothing saved
- **WHEN** the user's config has no theme and no project saved one
- **THEN** Soft Dark paints, and `toggle-theme` from Light goes to Soft Dark when no dark theme was used in the session

#### Scenario: Dark saved by its id
- **WHEN** the user's config saved `dark`
- **THEN** Dark paints, not Soft Dark

#### Scenario: A project keeps its colour
- **WHEN** a project's root picks one of the ten project colours
- **THEN** it picks the same index as before themes held the colours

### Requirement: A colour theme passes the contrast gate
Every theme SHALL keep each pair of the contrast gate (`render::CheckThemeGate`) at or above its minimum ratio: text on the surfaces it is drawn on, the accent as text and as a fill, the gutter, syntax on the editor and its washes, text on the selection, current-row and find washes, each tone on its wash, borders, raised surfaces and the terminal palette, with a stricter column for the `*-contrast` polarities. With a folder open, the project's colour SHALL tint the accent and SHALL replace the chrome-active, current-row, selection, find and terminal-selection colours, and the gate SHALL check the pairs that read those roles once for each of the ten project colours as well as for the file as written. Every built-in theme SHALL pass. A user theme file that parses but fails SHALL still load and be offered, with a warning naming the file, the number of failing pairs and the first one: the project colour it fails under if any, its ratio and its minimum. The warning SHALL be shown on `theme-reload`, once per such file (one toast for all of them when there are more than three), and when the user chooses the theme, never on a preview and never at startup; its Details SHALL list every failing pair. Each built-in theme file SHALL say in a comment which of its roles apply only with no folder open.

#### Scenario: A user theme too faint to read
- **WHEN** a user theme file's `text_muted` is 1.82:1 on its editor background and the user runs `theme-reload`
- **THEN** the file is offered, and one toast names the file, its number of contrast warnings and the first: no project open, `text_muted` on `editor_background`, 1.82 against 4.50

#### Scenario: Choosing a theme with contrast warnings
- **WHEN** the user chooses a user theme that fails one pair of the gate
- **THEN** it paints, one toast warns about that pair, and its Details lists it; a restart with that theme saved paints it and warns about nothing

#### Scenario: A project colour too dark for the accent
- **WHEN** a theme's `project.4` blends into an accent that reads 3.49:1 on the editor background
- **THEN** the gate fails naming project 4, the accent on `editor_background`, 3.49 against 4.50

#### Scenario: A high-contrast theme
- **WHEN** a theme declares the `dark-contrast` polarity
- **THEN** a body-text pair needs 10:1, not 7:1

### Requirement: Marks are drawn, not typed
Every mark that is not part of a sentence (a state, a severity, a disclosure, a close, a direction of sync, an overflow) SHALL be a glyph primitive from `WorkspaceShellRenderPrimitives.h`, never an image and never a font character. Font characters SHALL appear only in running text: letters, digits, `·`, `›`, `→` and `…`.

#### Scenario: Ahead and behind
- **WHEN** the Changes header shows a branch three commits ahead
- **THEN** the count is the digit `3` beside the up-chevron glyph, and no `↑` character is drawn

#### Scenario: A banner's dismiss control
- **WHEN** a banner with a dismiss control is painted
- **THEN** the control is the close glyph, not the letter `x`

### Requirement: A typed mark fails a rule
An architecture rule SHALL fail on a string literal in `src/workspace` that holds a mark character. It SHALL exempt `control/` protocol text, the operating-system window title, tests and fixtures.

#### Scenario: A typed mark
- **WHEN** a change adds `label += "✓ ";` to a workspace presentation file
- **THEN** the architecture test fails naming the file and line

#### Scenario: The mark characters
- **WHEN** the rule scans a literal
- **THEN** it rejects any of `◆ ◐ ● ○ ◌ ✓ ✕ × ■ ▸ ▾ ⌄ ⌃ ‹ ↑ ↓ ⋯ ⇅`

### Requirement: Letters stand in for a glyph in three ways
A letter SHALL be used in place of a glyph only as: one dim, unboxed letter for the kind of a symbol; a boxed letter tile for a thing the user named; and the find options `Aa`, `ab` and `.*`, which show what they match.

#### Scenario: Kind and identity never look alike
- **WHEN** the Outline shows a method and the rail shows a plugin view
- **THEN** the method's kind is a plain dim `m` with no box, and the plugin view is a boxed tile with the first letter of its label

### Requirement: The bar and the dot each mean one thing
The 2 px accent bar SHALL mark the selected one of a set and nothing else: the active rail item, the active tab, the chosen segment of a pick-one control. A neutral dot SHALL mean unsaved or modified. An accent dot SHALL mean that something wants the user's attention. No surface SHALL use the bar for a modified state or a dot for a selection.

#### Scenario: Selected and unsaved at once
- **WHEN** the active editor tab holds an unsaved document and the pointer is elsewhere
- **THEN** the tab carries the accent bar because it is selected and the neutral dot because it is unsaved

#### Scenario: A program needs the user
- **WHEN** a terminal reports `blocked` while the dock is folded
- **THEN** the mark beside the count is the accent dot

### Requirement: Two text action styles
Workspace chrome SHALL draw text actions in exactly two styles: a filled primary button, at most one per surface and only in its header or prompt, and a plain text action for everything else. No text action SHALL be drawn as a bordered box. Banners and toasts SHALL NOT hold a filled button.

#### Scenario: A banner's actions
- **WHEN** the external-change banner is painted
- **THEN** its actions are plain text actions and nothing in the banner is filled or boxed

#### Scenario: A destructive action
- **WHEN** a surface offers Discard
- **THEN** it is a plain text action or glyph whose label ends in `…`, it asks before it acts, and it has no style of its own

### Requirement: Toggles and pick-one controls
An on/off toggle, text or glyph, SHALL show its on state as a neutral filled background under primary ink, and a glyph toggle SHALL draw its off state in muted ink, apart from a glyph action's secondary ink. A pick-one control SHALL mark its chosen segment with the accent bar.

#### Scenario: An on/off toggle and a pick-one control
- **WHEN** the merge header's Base toggle is on, and the settings scope is User
- **THEN** Base has a neutral filled background, and User carries the accent bar

#### Scenario: A hunk's mark that is off
- **WHEN** a hunk of a review is not marked reviewed
- **THEN** its mark control's check is drawn muted on no fill, and once marked it is drawn primary on the neutral fill

### Requirement: No bordered buttons
Workspace chrome SHALL draw no bordered text button. The bordered style is deleted, and an architecture rule SHALL fail any unit under `src/workspace` that draws one, the primitives header included.

#### Scenario: A new bordered button
- **WHEN** a change adds a bordered text button to a header
- **THEN** the architecture test fails and names the site

#### Scenario: The style defined again
- **WHEN** a change defines the bordered button paint again in the primitives header
- **THEN** the architecture test fails, because no unit is exempt

#### Scenario: Actions over code
- **WHEN** a merge conflict's actions or a compare row's actions are shown over the text
- **THEN** each is a plain text action on a neutral fill, with no border

### Requirement: Positions read "N of M"
A position within a counted set SHALL be written `N of M` in every user-visible string (conflicts, changes, find matches, signatures, picker results). The form `N/M` SHALL NOT be used for a position.

#### Scenario: Review and merge headers
- **WHEN** the second of five changes is selected in a review and the first of three conflicts in a merge
- **THEN** the headers read `Change 2 of 5` and `Conflict 1 of 3`

### Requirement: A count is a dim number without parentheses
A count SHALL be drawn as a number in the muted text colour and SHALL NOT be wrapped in parentheses. In a section header it SHALL follow the label, and it SHALL stay whole while the label truncates. In a row that has no actions it SHALL be right-aligned. A count of filtered items SHALL name what it counts (`1 of 159 shortcuts`). When its header is too narrow, it SHALL drop the noun and keep the numbers whole.

#### Scenario: A Changes section header
- **WHEN** three files are unstaged
- **THEN** the section header reads `Unstaged` followed by a muted `3`, and no `(3)` is drawn

#### Scenario: A filter count in a narrow header
- **WHEN** the Keyboard Shortcuts filter shows one of 159 bindings and the header has room for the noun
- **THEN** the count reads `1 of 159 shortcuts`; in a header too narrow for the noun it reads `1 of 159`

### Requirement: A prompt that refuses its input says why under the field
A prompt that cannot accept what was typed SHALL stay open with the text kept, SHALL say why on its own line under the field in the error tone, and SHALL draw the field's border in the error tone. Both SHALL clear as soon as the text changes. A refusal SHALL NOT be a toast and SHALL NOT be silent. This holds for every prompt that refuses input: a path's name (new file, new folder, rename), a note's name, Save As and the outgoing base ref.

#### Scenario: Renaming onto an existing file
- **WHEN** the user renames `a.txt` to `b.txt` and `b.txt` exists
- **THEN** the prompt stays open with `b.txt` in the field, an error-tone line under the field says the rename could not be done, and typing another character removes the line and the error border

#### Scenario: An empty name
- **WHEN** the user confirms a new-file prompt with nothing typed
- **THEN** the prompt stays open and the line under the field reads `Type a name`

### Requirement: Chrome is built from catalogued components
Workspace chrome SHALL be composed from catalogued components, each with one owner and one paint. A surface that needs something the catalog lacks SHALL add a component, not a one-off. `guidelines/ui-shell.md` SHALL document the vocabulary above and each component with its states and tokens.

#### Scenario: The catalog
- **WHEN** `guidelines/ui-shell.md` is read
- **THEN** it documents at least these components:

| component | owner |
| --- | --- |
| text actions (primary, plain) and toggles | `ToolbarLayout` |
| glyph button | `ToolbarLayout` |
| list row (glyph, label, detail, right side, kind letter) | the sidebar list paint |
| section header | the sidebar list paint |
| rail item and badge | the rail paint |
| banner | the editor banner strip |
| prompt | the existing prompt surface |
| glyph | `WorkspaceShellRenderPrimitives.h` |

#### Scenario: A header action
- **WHEN** a view adds a header action
- **THEN** it is a `ToolbarLayout` item, and `CheckHeaderActionsUseToolbarLayout` fails a hand-drawn button in a header

### Requirement: A test gallery renders every component in every state
The test binary SHALL hold a component gallery that renders each catalogued component and every glyph primitive in each of its states at scales 1.0, 1.5 and 2.0 under the draw recorder, from fixed fixture data. It SHALL fail on a draw outside the component's element, and SHALL write one contact sheet per scale into the lane's log directory.

#### Scenario: A glyph draws outside its rect at 2.0
- **WHEN** the gallery runs and a glyph draws outside its element at scale 2.0
- **THEN** the gallery test fails naming the glyph and the scale

#### Scenario: The contact sheets
- **WHEN** `tools/run-checks.sh tests` finishes
- **THEN** the log directory holds one gallery contact sheet for each of the three scales

#### Scenario: The states
- **WHEN** the gallery renders a component
- **THEN** it renders default, hover, focused, disabled, toggled, error and dirty, where each applies

### Requirement: The gallery is not a product feature, and glyphs are approved
The product binary SHALL NOT contain a gallery command or tab. A surface SHALL NOT replace a text label with a glyph until the user has approved that glyph on the gallery's contact sheet.

#### Scenario: No gallery command
- **WHEN** the command palette is searched for `gallery`
- **THEN** nothing is listed

#### Scenario: A glyph the user rejected
- **WHEN** the user rejects a glyph on the contact sheet
- **THEN** the surfaces that would show it keep their text label until the glyph is redrawn and approved
