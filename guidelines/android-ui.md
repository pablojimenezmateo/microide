# Android UI

The phone app reads as microide, not as stock Material. It follows the desktop's
design system (`guidelines/ui-shell.md` § Design system) with sizes for a finger.
Everything below lives in `android/app/src/main/kotlin/dev/pjimenez/microide/ui/theme/`;
a screen composes these pieces and names no colour, text style or size of its own.

## Vocabulary

### Colours

Colours are the desktop's theme roles. The Gradle task `generate<Variant>Palette`
(`GeneratePalette` in `android/app/build.gradle.kts`) reads
`assets/themes/dark-soft.theme` and `assets/themes/light.theme` and generates
`ThemePalettes.kt` (`darkPalette`, `lightPalette`) and the window background
resource, so a theme edit on the desktop reaches the app at its next build. The app
follows the system's dark or light setting. A screen reads `LocalPalette.current`.

| role | used for |
| --- | --- |
| `windowBackground` | the page |
| `chromeBackground`, `chromeText` | the header; `chromeBackground` is also the ink on the accent fill |
| `surfaceBackground`, `surfaceRaised` | a field and `CodeBlock`; code in a note and a disabled primary action |
| `border` | hairlines: a field's frame, a row's divider, a rule, a table |
| `accent` | actions, the chosen segment's bar, a focused field, a link, a ticked box |
| `textPrimary`, `textSecondary`, `textMuted`, `textDisabled` | ink, in falling weight |
| `rowHighlight` | a pressed row or action, a toggle that is on |
| `diagnosticError`, `diagnosticWarning`, `diagnosticInfo`, `diagnosticHint` | tones only |

`chromeTextSecondary` and `selectionFill` are generated too; no control reads them
yet. `MicroideTheme` maps the roles onto Material's colour scheme for the stock
pieces left (text selection, the keyboard's cursor).

### Tones

A state colour is a `Tone` through `Palette.tone`: `Default` (`textPrimary`),
`Muted`, `Accent`, `Info`, `Warning`, `Error`, `Ready` (`diagnosticHint`). `Line`
takes a tone; nothing else colours a state.

### Type

One font, JetBrains Mono Regular (`UI_FONT_ASSET`, from `assets/fonts`), one weight.
Hierarchy is size and colour only. `Type.kt` owns five roles:

| role | size / line (sp) | letter spacing (sp) | used for |
| --- | --- | --- | --- |
| `Type.Heading1` | 24 / 32 | 0 | a note's level-1 heading |
| `Type.Heading2` | 20 / 28 | 0 | a note's level-2 heading, a screen's main title |
| `Type.Body` | 16 / 24 | 0.5 | note text, fields, action labels, row titles, the header's title, a note's level-3 heading |
| `Type.Caption` | 14 / 20 | 0.25 | `Line`, `SectionTitle`, a field's label, code in a note |
| `Type.Small` | 12 / 16 | 0.4 | a small `Line`, `CodeBlock` |

`TypeScale.asTypography` maps every Material slot onto these five, so a stock piece
cannot bring a sixth size. A `Text` with no style is `Type.Body`. No source outside
`ui/theme` names a font family: the app's font is a monospace, so code in a note is
told apart by its fill, not by its font. A code block and front matter are
`Type.Caption` on `surfaceRaised`, unwrapped; an inline code run is the surrounding
text on `surfaceRaised`. Strong and emphasised runs inside a note's text are the
note's own markup, not chrome.

### Sizes

Tokens are in `Controls.kt`. A screen reads a token or writes an expression of
tokens (`GapM + GapS`, `GapL * depth`).

| token | value | used for |
| --- | --- | --- |
| `TouchHeight` | 48 dp | the least height of anything tapped |
| `GapS` / `GapM` / `GapL` | 4 / 8 / 16 dp | every gap, padding and inset; `GapL` is the page's inset |
| `AccentBar` | 2 dp | the bar under the chosen segment |
| `Hairline` | 1 dp | a border, a rule, a row's divider |
| `MarkSize` | 18 dp | a task's check box |
| `GlyphSize` | 22 x 16 dp | a drawn glyph of the key row |
| `GlyphStroke` | 1.5 dp | its stroke |

The desktop's sizes are for a pointer and are not reused.

## Components

Every control a screen may use. The stock Material buttons, switches, check boxes,
radio buttons and text fields are not used.

| control | for | not for | states |
| --- | --- | --- | --- |
| `Header` | a screen's top row: Back, the title, its actions | a title inside the page (`SectionTitle`, or a `Text` in `Type.Heading2`) | with or without Back |
| `PrimaryAction` | the one action a surface exists for | a second action on the same surface; a destructive action | enabled (accent fill), pressed (`primaryPressed`), disabled (`surfaceRaised`, muted ink) |
| `TextAction` | every other action | a setting that is on or off | enabled (accent ink), pressed (`rowHighlight`), disabled |
| `TextToggle` | a setting that is on or off | a choice among several (`PickOne`) | on (neutral fill, primary ink), off (muted ink), pressed |
| `PickOne` | one of a few named choices | more choices than fit a row; on/off | chosen (accent bar, primary ink), not chosen (secondary ink), pressed |
| `Field` | text the user types, with its label above | text that is only shown | idle (`border` frame), focused (`accent` frame); one line or up to eight |
| `Line` | a sentence of status or explanation, in a tone | a heading; an action | regular (`Type.Caption`) or small (`Type.Small`) |
| `SectionTitle` | the name of a group of rows or lines | the screen's title | one |
| `CodeBlock` | text to read or copy exactly (a key, a command) | code inside a note, which the note draws | one; its text can be selected |
| `ListRow` | a row that opens something, with a divider under it; at least `TouchHeight` high, its content centred | a row that only shows | idle, pressed |
| `Page` | a scrolling column with the page's inset and gaps | a lazy list, which sets `GapL` itself | one |
| `CopyAction` | Copy beside a `CodeBlock` | anything else | as `TextAction` |
| `Question` | a question that is already open, asked by the app's state: the question, an optional problem line in the error tone, the confirm answer and Keep | a question a screen builds from a `Line` and two actions | the question; with a problem |
| `AskFirst` | a destructive action: its label ends in "…", and it asks before acting | an action that can be undone by doing it again | the action; its `Question` |

## Rules

- One filled primary action per surface. Everything else is a plain text action in
  the accent.
- A toggle shows "on" as a neutral fill under primary ink, never as an accent.
- The accent bar marks the chosen one of a set and nothing else.
- Corners are square. Nothing is a bordered button; only a field keeps a frame.
- A destructive action is a plain action whose label ends in "…" and that asks first
  (`AskFirst`). There is no destructive colour.
- A mark is a drawn glyph, never a typed character: draw it on a `Canvas` of
  `GlyphSize` with `GlyphStroke`, as the key row draws its arrows and its keyboard.
  The "…" of a label is text.
- A touch target is at least `TouchHeight` high and wide: whatever is tapped
  declares `sizeIn(minWidth = TouchHeight, minHeight = TouchHeight)`, in
  `Controls.kt` or on a screen (a note's task row). Two things are narrower by
  design and keep only what they can: a key of the key row is `TouchHeight` high
  and as wide as its label, as the adjacent keys of a keyboard row are, and a link
  inside a note's text is as large as the words it is made of.
- A control says what it is to a screen reader. One with a text label says it by
  that text. A text field takes its label as its `contentDescription` (`Field`
  does, and keeps the label's own text out of the reading so it is said once), a
  key of the key row its name, and the terminal's view "Terminal".

## Open points

Known places where the app does not follow the rules above, left as they are until
decided:

- A note's Delete acts without a question: the Undo that follows covers it.
- The key row's armed and locked modifiers are told apart by two fills of its own,
  not by `TextToggle`'s one neutral fill.
- The key row's Shift, together with the soft keyboard, makes capitals of `a` to
  `z` and changes nothing else. The keyboard hands over finished text and Android
  does not say on which layout it was typed, so what Shift would make of `1` or
  `ö` cannot be known, and the app does not guess. The keyboard's own Shift gives
  those characters, and so does a hardware keyboard, whose layout is known.
- The key row's keys are narrower than a touch target (a one-letter key is about
  24 dp wide): widening each to `TouchHeight` would leave about seven keys on a
  phone's width, the rest behind the row's scroll. A link inside a note's text has
  the height of its line. Both are the exceptions the touch target rule names, and
  `ControlsAreTouchTargetsTest` lists them.
- A bullet in a note is the typed character "•", not a drawn mark.
- A table's header row in a note is bold, a weight no type role has.
- The roles carry the stock letter spacing (0.5, 0.25 and 0.4 sp) on a monospace
  font.
- Three pairs are under 4.5:1 in the theme files: in the light theme `text_muted` on
  `window_background` (4.17) and on `row_highlight` (4.20), and `text_disabled` on
  `window_background` in both themes (2.75 light, 3.92 dark).

## Checks

Unit tests in `android/app/src/test/kotlin/dev/pjimenez/microide/`, run by
`./gradlew testDebugUnitTest`:

- `ScreensUseThePaletteTest`: no screen names a colour or a stock Material control.
- `ScreensUseTheTypeScaleTest`: outside `ui/theme` nothing names
  `MaterialTheme.typography`, a `TextStyle` of its own, a font family or an `.sp` size; the scale is
  the five sizes above in one font and weight; every Material slot is one of the five.
- `ScreensUseTheSizeTokensTest`: sizes written as numbers outside `ui/theme` are
  counted against `rawSizesAllowed`, which only goes down. It is 0.
- `CodeInANoteIsToldApartByItsFillTest`: an inline code run sits on `surfaceRaised`
  and no run of a note brings a font.
- `QuestionsAreAskedByOneControlTest`: no source outside `ui/theme` gives a Keep
  answer of its own; a question is `Question` or `AskFirst`.
- `ControlsAreTouchTargetsTest`: whatever a `ui` source makes clicked, toggled or
  selected, or takes presses for itself (`pointerInput`, as the key row does),
  declares the `TouchHeight` minimum for its height and its width; the key row's
  keys declare the height alone and are the one narrow target it lists, and a link
  inside text stands only in a note.
- `ScreensAskTheBridgeOffTheMainThreadTest`: a screen, the activity and the
  background sync read or write the phone's files (a `bridge` or `keys` call) only
  inside `offScreen { }`, `loadedOffScreen { }` or another block that runs off the
  main thread, never while they compose, handle a tap or answer a callback of
  Android. A `bridge` or `keys` handed to a function counts as such a call unless
  the function suspends.
- `ControlsSayWhatTheyAreTest`: a text field, whatever takes presses through
  `pointerInput`, and a `View` of the app's own set a `contentDescription`.
- `MarksAreDrawnNotTypedTest`: none of the desktop's mark characters
  (`CheckMarksAreDrawnNotTyped`) stands in a source of the `ui` package.
