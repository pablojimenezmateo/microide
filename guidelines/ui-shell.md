# UI Shell Guide

Purpose: define the durable rules for shell composition, event routing, redraw, and host-owned presentation in `microide`.

## Quick Scan

- The shell is host-owned and desktop-native.
- State changes, action routing, and render code should be separable and testable.
- Coordinators should stay thin and explicit about which state they mutate.
- Paint code should render already-decided state; it should not become the place where product logic lives.
- Input latency, redraw cost, and resize behavior are core product qualities.

## Shell Ownership

The shell owns:

- window-level composition
- menu, sidebar, overlay, prompt, and panel layout
- redraw invalidation and retained repaint behavior
- host-owned rendering primitives and visual semantics
- routing from SDL events into explicit coordinators and state updates

Plugins may request contributions, but they do not own frame composition, paint order, or raw surface internals.

## Structure Guidelines

- Keep state models in focused headers or modules instead of growing one giant shell type.
- Keep coordinators responsible for translating user intent into state changes and service calls.
- Keep root views and render helpers responsible for drawing current state, not inventing new behavior.
- If a feature needs new shell behavior, prefer adding a focused state model or coordinator instead of widening unrelated ones.

## Design system

One set of sizes, one meaning per mark, two text action styles. The contract is
`openspec` spec `ui-design-system`; the reasons are in
`dev-docs/project/architecture-invariants.md`. Four architecture rules hold it, and
each only ratchets down.

### Tokens

`src/workspace/UiMetrics.h` (`workspace::ui`) is the one home for UI sizes, in layout
units. A layout or render unit reads a token, or writes a size as an expression of
tokens.

| token | value | used by |
| --- | --- | --- |
| `kRowHeight` | 20 | every list row |
| `kControlHeight` | 22 | inputs, text actions, glyph buttons, the status bar |
| `kHeaderHeight` | 28 | the menu bar, panel headers, the breadcrumb, the find row, banners, the folded dock line |
| `kTabStripHeight` | 32 | the editor and project tab strips |
| `kGlyphButtonWidth` x `kGlyphButtonHeight` | 24 x 22 | glyph buttons |
| `kRailWidth` / `kRailItemHeight` | 40 / 38 | the rail |
| `kGapXs` / `kGapS` / `kGapM` / `kGapL` | 2 / 4 / 6 / 10 | every gap, padding and inset |
| `kAccentBar` | 2 | the selected mark |

- `kGapL` is the content inset: text starts 10 from the left edge of every panel
  (`WorkspaceShell/PanelTextStartsAtTheContentInset`). A sidebar row is inset `kGapS`
  with its label `kGapM` inside it (`SidebarMetrics.h`), which puts the first column
  at the same 10.
- A size with one owner that no token names (a meter's height, the scrollbar's
  thickness) stays a named constant in its layout unit and counts against
  `CheckChromeSizeConstantsRatchetDown`. Adding one fails the rule: use a token, an
  expression of tokens, or remove another.
- A spacing written inline in an expression is a gap token or a sum of them, and an
  inset on both sides is twice its token (`w - 2.0f * ui::kGapS`). A text field's
  text is inset `kTextFieldTextInset` and as wide as `TextFieldTextWidth`
  (`workspace/TextFieldMetrics.h`). The inline `8`, `12`, `14`, `16` and `18` that
  are left count against `CheckInlineSpacingRatchetsDown` (TD-2026-12-11-464 lists
  them).

### Colours and tones

Colours come from `render::Theme` roles. A state colour comes from a tone
(`StatusTone`: info, warning, error, accent, muted) through
`workspace/render/TonePaint.h`: `ToneForeground` gives the role, `ToneOn` adds the
surface tinted toward it. The status bar, the rail badges, the dock's attention line
and the banner strip use it. `CheckChromeColorLiteralsRatchetDown` caps the
`SDL_Color` literals left in `src/workspace` (the project badge palette and the file
icon colours are most of them).

### Marks, letters, bar and dot

- A mark that is not part of a sentence is a glyph primitive from
  `render/WorkspaceShellRenderPrimitives.h`, never a font character: a typed mark
  depends on the user's editor font and never matches the drawn strokes. Running text
  holds letters, digits, `·` (`kFactSeparator`), `›` (`kHierarchySeparator`), `→`
  (`kDirectionArrow`) and `…` only. `CheckMarksAreDrawnNotTyped` rejects the mark
  characters in any `src/workspace` string literal; `control/` protocol text and the
  window title (`WindowTitleText.h`) are exempt.
- A key in a hint is a word: `Up/Down select · Enter choose · Esc cancel`.
- A letter stands in for a glyph in three ways only: one dim, unboxed letter for a
  symbol's kind (completion, Outline); a boxed tile for a thing the user named (a
  project, a plugin view); and `Aa`, `ab`, `.*` in find, which show what they match.
- The 2 px accent bar (`kAccentBar`) means "the selected one" and nothing else: the
  active rail item, the active tab, the chosen segment of a pick-one control. It is
  not a tone and not a modified mark, which is why the banner has none.
- A neutral dot means unsaved or modified. An accent dot means something wants the
  user: unseen output, a program waiting for input.
- A position reads "N of M" ("Conflict 1 of 3", "Change 2 of 5"), never "1/3".
- A count is a number in `text_muted`, never in parentheses: after the label in a section header
  ("Unstaged 3", `DrawSectionHeaderText`, the count kept whole while the label truncates),
  right-aligned in a row that has no actions (a Settings category). A count that filters names
  what it counts ("1 of 159 shortcuts") and drops the noun, never the numbers, when its header is
  narrow (`FitCountText`).

### Display scale: strokes and hairlines

A glyph draws through `render::GlyphPen` (`src/render/GlyphPen.h`), which maps every
layout coordinate to a device pixel (`DevicePixelOf`) and paints device-exact rects.
A stroke is `max(1, round(scale))` device pixels (`StrokeDevicePixels`), so 1.5 and
1.75 draw 2 px strokes instead of SDL's 1 px, and a dot is twice a stroke. A filled
area (the play triangle, the breakpoint, the error square) scales as an area.

A border or separator is one device pixel at every scale: `render::OutlineRect`
draws a one-device-pixel ring, and a separator is `render::FillHairline` on its
1-unit slot. A border-coloured `FillRect` of one unit would turn into a 2 px bar at
2.0, which reads as a different element. A drag handle (the 6-unit split and terminal
dividers) is not a hairline. `GlyphPrimitives/*ScaleDevicePixels`,
`*NoGapsAtFractionalScales` and `BordersAndHairlinesStayOneDevicePixel` count the
device pixels at 1.0, 1.25, 1.5, 1.75 and 2.0.

### Text actions

Two styles, and no bordered box:

- **Primary** (`DrawPrimaryAction`): filled with the accent. At most one per surface,
  in its header or prompt. A banner or a toast never holds one.
- **Plain** (`DrawTextAction`): the label in the accent, a neutral fill only under
  the pointer. Everything else is this: banners, toasts, empty states, prompts.
- An on/off **toggle** (`DrawTextToggle`, or a glyph button of kind `Toggle`) shows
  "on" as a neutral fill under primary ink and "off" in muted ink, so off reads as
  off and not as a plain action's secondary ink. A pick-one control marks its chosen
  segment with the accent bar instead.
- There is no destructive style. A destructive action is a plain action whose label
  ends in "…" and that asks before it acts.
- A value a row sets is a **stepper** (`DrawStepper`: a left and a right chevron glyph
  button around the value) or a **choice** (`DrawChoice`: the value as a plain text
  action and a down chevron, as wide as its label, `ChoiceWidth`). Neither has a border;
  only a field the user types into keeps a frame. Under the pointer each part fills one
  step above the row it sits on (`InRowControlHoverFill`), so the fill shows on a hovered
  or selected row too.

The bordered button is deleted: `CheckNoBorderedButtons` fails any unit under
`src/workspace` that draws one. An action shown over text (a merge conflict's Accept
and Base / Remote / Local / Both, a compare row's Show all) is a plain text action on
a neutral fill, and the debug toolbar's buttons are glyphs with a hover fill in the
pane header and in the floating toolbar alike.

### Catalog

Chrome is composed from these components. A surface that needs something the catalog
lacks adds a component here, with one owner and one paint, not a one-off.

| component | owner | tokens | states |
| --- | --- | --- | --- |
| text action: primary, plain, toggle | `ToolbarLayout` (`ToolbarItemKind::{Primary, Text, Toggle}`), painted by `render/ToolbarPaint` | `kControlHeight`; width is the label plus `2 * kGapL` | default, hover, disabled; a toggle also on |
| pick-one segment | `DrawPickOneSegment` (`render/WorkspaceShellRenderPrimitives.h`); the Settings header's User / Project | `kControlHeight`; width is the label plus `2 * kGapL`; `kAccentBar` under the chosen segment | default, hover, chosen; the chosen label in `text_primary`, the others in `text_secondary` |
| glyph button | `ToolbarLayout` (`ToolbarItemKind::Glyph`, or `Toggle` for an on/off glyph such as a hunk's mark reviewed), painted by `render/ToolbarPaint` | `kGlyphButtonWidth` x `kGlyphButtonHeight` | default, hover, disabled; a toggle also off (muted) and on |
| list row (chevron or status mark, label, detail, meter) | `render/SidebarListPaint` (`SidebarListRow`); the tree and Changes rows share its offsets (`SidebarMetrics.h`) | `kRowHeight`; `kSidebarRowInset`, `kSidebarRowLabelInset` | default, hover, selected, selected with focus, dimmed, a status colour |
| section header | the list's paint (a collapsible `SidebarListRow`; Changes sections in `render/GitSidebarPaint`); its text through `DrawSectionHeaderText` | `kRowHeight`; `kGapS` before the count, `kGapL` before a detail | collapsed, expanded, hover; the label in `text_secondary`, a count after it and a detail (the Outgoing base) in `text_muted`; glyph actions at its right while hovered |
| rail item and badge | `render/SidebarRailPaint` | `kRailWidth`, `kRailItemHeight`, `kAccentBar` | default, hover, active; a badge with a tone, in the item's top right corner, ending a pixel above the glyph's first inked row (each glyph declares its empty top rows in `RailGlyphEmptyTopRows`), its count centred on the fill by `TextRenderer::DrawCountInBand`; the places are Files, Search, Changes, Outline, Problems, Tests and Notes (`DrawNoteGlyph`), and Notes ranks lowest and carries no badge |
| banner | the editor banner strip (`EditorBannerState`, `ComputeEditorBannerButtonRects`, `render/EditorBannerPaint`) | `kHeaderHeight`, `kControlHeight`, `kGapL` | a tone by kind (info, warning, error); up to `kMaxEditorBannerButtons` plain actions; a close glyph |
| empty state row | `EmptyStateRow` (`LayOutEmptyStateRow`, `EmptyStateActionAt`), painted by `render/EmptyStateRowPaint`; the only way a sidebar or panel view says it is empty (`CheckEmptyRowsGoThroughEmptyStateRow` ratchets the old wrapped placeholders down) | `kControlHeight`; the action is a plain text action, its label plus `2 * kGapL`, `kGapS` after the sentence | a sentence in `text_secondary`, never an error tone; at most one action, dropped before the sentence when the row is too narrow; hover |
| editor popup | `PopupFrame` (`PlacePopup`, `CaretListPopupRect`) places hover, signature help, completion and code actions; the card frame is `DrawCardFrame` with `CardStyle::Overlay` | `kPopupMaxColumns` editor columns at most, `kPopupAnchorGap` from its target, `kPopupEdgeMargin` inside the editor | no title row; a preferred side (below for completion and code actions, above for hover and signature help) and a flip to the other side when there is no room; shifted left at the right edge. A language-server hover (`lsp/HoverPresentation`, laid out by `render/MarkdownHoverCard`) is rendered once per response: the first fenced block (or the heading) as highlighted code, the prose in the UI font, a dim footer with the provider and the definition key A completion row is a dim kind letter (`m f v t k s`, `·` for none), the label without its parameter list with the characters the completion matcher scored in `accent` (`editor::ForEachCompletionMatch`, the ranker's own walk), and the detail right-aligned; a `kPopupFooterHeight` footer holds the selected item's signature and first doc sentence, and the list opens at the start of the word being completed and stays there while it grows. Signature help (`render/SignatureHelpCard`) opens over the call's opening parenthesis and is placed by `PlacePopupClearOfAnchor`, which cuts it to the room on its side rather than cover the line; the signature is code, its active parameter bold and underlined, "i of N" when there are several, and the doc at most two lines. |
| prompt | the prompt surface (`PromptSurfaceService`, `render/PromptDialogPaint`); every site reads its rects from `WorkspaceShell::PromptGeometry` | its own dialog sizes, counted by the size rule | the action Return runs is the one filled primary and follows Left/Right, every other action is plain; an input; an error line: a prompt that refuses what was typed stays open with the text kept, `PromptSurfaceService::RefuseInput` says why on a line under the field in the error tone and gives the field the error-tone border, and both go as soon as the text changes (`ShownPromptRefusal`: the refusal holds only for the text it refused); a refusal is never a toast and never silent. Rename Symbol is the in-place variant: no backdrop, no buttons, the input over the symbol (its text where the symbol's starts, the row's height), the reach line from the references under it, Return renames, Escape or a click elsewhere cancels |
| picker | `PickerLayout` (`PickerCardRect`, `LayoutPicker`, `LayoutOverlayList`) for the file finder, the palette and the quick picks; rows from `ListOverlayBuilder::EmitPickerRows`, marks from `PickerMatchSpans` (the file finder's own walk, `project/FuzzyMatch.h`), painted by `PaintOverlaySurface` (`render/OverlayPaint`) | `kPickerMinWidth`..`kPickerMaxWidth` wide, `kPickerMaxRows` rows of `kControlHeight`; one `kHeaderHeight` header row (the field, the count) | the prefix names the mode and an empty query's placeholder says it; a row is its label with the matched characters in `accent`, a dim location after it (a file's folder) and a right-aligned key or kind; selected (the accent bar), hover; marks only for visible rows, into the card's one span buffer |
| find widget | `FindWidgetLayout` (`ComputeFindWidgetLayout` for the editor and the terminal, `ComputeBufferFindWidgetLayout`): the disclosure, the field and its toggles, then a `ToolbarLayout` row for the count, Previous, Next and Close and one for Replace and Replace all; painted by `PaintFindWidget` (`render/OverlayPaint`) | `kHeaderHeight` rows of `kControlHeight` controls; the count four glyph buttons wide | the disclosure shows the replace row (Ctrl+H opens with it shown) and keeps both fields when it hides it; the toggles `Aa`, `ab`, `.*` and the in-selection glyph sit inside the field, a neutral fill when on; the count reads "N of M", or "No results" in the error tone with the field's border; the terminal's has no disclosure and two toggles |
| stepper | `DrawStepper` (`render/WorkspaceShellRenderPrimitives.h`); the Settings rows for numbers | two `kGlyphButtonWidth` x `kGlyphButtonHeight` chevrons around the value | default, a chevron hovered (`InRowControlHoverFill`, `text_primary` ink); the value in `text_primary`; no border |
| choice | `DrawChoice`, sized by `ChoiceWidth` (`render/ChoiceGeometry.h`); the Settings rows for enumerations | `kControlHeight`; the label after `kGapL`, then a `kGlyphButtonWidth` slot for the down chevron | default, hover (`InRowControlHoverFill`), open (the hover fill held while its values show in a menu anchored to it, the current value checked); the label in `accent`; no border |
| text field | `DrawTextFieldFrame` (`render/WorkspaceShellRenderPrimitives.h`) around an `editor/SingleLineEditor`: the picker's query, the find and replace fields, the prompt's input, the commit message, the search panel's fields, the shortcuts filter, a watch edit | `kControlHeight`; the text `kGapM` inside its edge | at rest (a `border` hairline), focused (`accent`), the find field's no-results border and a refused prompt's border in the error tone; a placeholder in `text_disabled` while it is empty; text that does not fit keeps its tail in view |
| toast | `NotificationService` holds them; `NotificationLayout.h` (`NotificationToastLayoutAt`) and `RenderViewModelBuilder::BuildNotifications` lay them out, `PaintNotificationToasts` (`render/NotificationToastPaint`) paints them | text between `kToastMinTextWidth` and `kToastMaxTextWidth`, 45% of the window in between; stacked over the right end of the status bar | a tone on its left edge (info, warning, error); the message; plain text actions under it, never a filled one and never a box: a failure has at most two and the last is Details, a remote conflict's decision has three; hover; a progress line along its bottom edge |
| menu | one `MenuPopupPaint` per `MenuPopupSlot` (popup, submenu, overflow, context); rows from `ForEachPopupRow` (`MenuPopupGeometry.h`), painted by `PaintMenuPopups` (`render/MenuPopupPaint`); the items of an open menu are built once, when it opens (`ResolvedMenu`) | rows of `kWorkspaceMenuPopupItemHeight`, separators of `kWorkspaceMenuPopupSeparatorHeight`, `kPopupInset` around them | default, hover, disabled, checked (the check glyph in `accent`); the key right-aligned and dropped before the label is cut; a separator is a hairline; a second column when the rows do not fit the height |
| status segment | `StatusBarService` names the segments and their side; `ForEachStatusBarSegmentRect` / `PlaceStatusSegment` place them and drop them in `kStatusDropOrder`, `SettleStatusBarSegments` settles their colours and `PaintStatusBar` paints them (`render/StatusBarPaint.h`) | a `kControlHeight` bar; `kGapL` between segments; a glyph in `kStatusGlyphSlot` | at most `kMaxStatusRuns` runs of a glyph and a text; a segment that acts on click is in `accent` and turns `text_primary` on the row highlight under the pointer; the branch and the position in `chrome_text`, the other facts secondary; a run's tone (the problem counts, the language server); the neutral dirty dot after the branch; the host falls back to its glyph when the bar is narrow |
| strip tab | `SettleTabStripTabs` / `DrawTabStripTabs` (`render/TabStripPaint.h`, `render/WorkspaceShellRenderPrimitives.h`) for the editor, project and panel strips; an editor tab is one damage unit of its strip | `kTabStripHeight`; `kAccentBar` on the active tab's top edge | default, hover, active, active in an unfocused group (dim); its close slot (`TabCloseSlot`) shows the close glyph, the neutral dirty dot or nothing, by `StripTabCloseSlot` (hovered: close; unsaved: dot; otherwise close if the tab closes at rest): an editor tab closes at rest when active, a project tab always, and its dot means a document of that project is unsaved (the `ui` query's `dirty`); the panel strip always closes. A title never carries `*`. Tabs that do not fit scroll to keep the active one in view, and one trailing hidden-tabs button (`TabStripOverflowControls`: the count and a down chevron) lists the others; choosing a row activates that tab. In the panel strip the output channels follow the terminals: each output tab leads its title with the list glyph (`DrawListGlyph`), and a `kStripGroupDividerCell` before the first one holds a hairline rule (`DrawStripGroupDivider`, its own damage unit) that belongs to no tab; a channel's tab opens only when the user asks (Details, Show Output, a panel tab), never when the channel is written to |
| reading view | `MarkdownViewService` (one per shell, made with the first view) holds each view's layout, built off the shell thread; `PrepareMarkdownViewFrame` (`markdown/MarkdownViewFrame`) makes one damage unit per visible row and one for the pane; `PaintMarkdownViews` (`render/MarkdownViewPaint`) paints each row in its own `PaintElement` | the content inset is `2 * kGapL`; `kGapL` between blocks, `kGapXs` between list items; a list indents three UI cells and a quote two; code blocks pad `kGapL`, table cells `kGapM`; headings 1 and 2 are the UI face at 1.5 and 1.25 times its size | prose in `text_primary`, links in `accent` and underlined while hovered, code on `surface_raised` in its token colours, front matter and pending images in `text_muted`; quote bars, rules and table lines in `border`, a table header on `chrome_background`; a bullet is a small fill, a task a drawn box (`accent` and a check when done), an ordinal its number; its strip tab leads with the reading-view glyph (`DrawReadingViewGlyph`) and never shows the dirty dot |
| glyph | `render/WorkspaceShellRenderPrimitives.h` (`Draw*Glyph`; one `DrawChevronGlyph` for the four directions) | strokes of `max(1, round(scale))` device px, dots of twice that and small fills (error, dirty dot, bolt, breakpoint) within 5 units of the rect's centre; the keyboard is 13 units wide and fits its glyph button | the colour its caller passes |

- A header's actions are `ToolbarLayout` items: the layout places them, moves what
  does not fit into the overflow menu in rank order, and answers the hit test, so the
  paint, the pointer and the `ui` query agree on every rect. The merge and compare
  headers are a `TabHeader` (`TabHeader.h`: a row, the status text left of the
  controls, and the items), the Files and Changes headers a `PanelHeader`; their
  paint is `PaintToolbar`. `CheckHeaderActionsUseToolbarLayout` fails a header that
  keeps a rect for an action of its own or paints a button by hand.
- A review's hunk actions (mark reviewed, comment) are glyph buttons over the
  line-number gutter of the hunk's first row, never over code. A tab that takes
  review marks keeps that gutter at least two glyph widths, so hovering moves
  nothing; a marked hunk keeps its check in place of the line number.
- The branch chip of the Changes header is a plain text action with its ahead and
  behind counts drawn as digits beside the arrow glyphs (`GitBranchChipPaint`).
- The component gallery (`tests/ComponentGalleryTests.cpp`, filter
  `ComponentGallery`) paints each of these in each state at 1.0, 1.5 and 2.0 with the
  real paint functions and fixed data. It fails when a component draws outside its
  element or draws nothing, when a glyph of this change's set (D11) leaves the box
  5 px around its button's centre, and when `WorkspaceShellRenderPrimitives.h`
  defines a `Draw*Glyph` the gallery does not show. With `MICROIDE_LOG_DIR` set
  (every `tools/run-checks.sh` lane sets it) it writes
  `microide-gallery-<scale>.bmp` there: one contact sheet per scale.
- A new component or glyph is added to the gallery in the change that adds it. A
  glyph replaces a text label only after the user has approved it on the sheet.
- A component's paint is a free function of its prepared snapshot, the theme and
  the text renderer (`PaintEditorBanner`, `PaintPromptDialog`, `PaintToolbarButton`,
  `PaintSidebarList`, `PaintSidebarRail`, `PaintNotificationToasts`, `PaintMenuPopups`,
  `PaintStatusBar`, `PaintOverlaySurface`, `PaintFindWidget`, `PaintBottomPanelHeader`):
  that is what lets the gallery, and any test, paint it without a shell.

## Render-Path Rules

- Rendering stays host-owned.
- Render functions consume typed POD-like view-model structs built by `RenderViewModelBuilder`. Do not call `WorkspaceShell` member functions, query coordinators, or read mutable shell state from inside a draw pass. The architectural-lint test rejects render TUs that read `context_.current_project_state` or call `CurrentTextInputSurface(...)`.
- View models do not hold pointers or references to the shell, coordinators, or services. They contain exactly the fields the surface needs.
- View models do not smuggle live project-state pointers either (`CheckRenderViewModelsOwnProjectState`): compose labels/rows in the builder (owned storage or frame-stable views) and pass narrow typed const pointers (a diagnostics store, a debug model) when live access is genuinely needed. Only `FrameSurfaceViewModel` and `SidebarSurfaceViewModel` still carry a `ProjectWorkspaceState*` escape hatch, pending their own passes.
- Mutating state during paint is a defect: viewport sizing, scroll clamps, and strip/tab precomputation belong in `PrepareFrameOnce` (see `PrepareCommitBodyViewportForFrame`, the overlay scroll clamp, and the bottom-panel tab-strip fill).
- `PrepareFrameOnce` is an ordered list of phases sharing one `FramePrepPass` (the view models, the layout, the chrome units committed at the end). New prep work goes into the phase that owns it, and a new derived surface gets its own `Prepare*Surface` member called from that phase -- never another inline block. The same shape holds for the cursor and mouse dispatch: `CursorKindForPosition`, `HandleMouseButtonDown` and `HandleMouseMotion` ask named steps in priority order, each returning `std::nullopt` for "not mine".
- A `WorkspaceShell` member that reads no shell state is a free function in the module it is about (`DiffSurfaceLayout.h`, `MergeTrackedConflicts.h`, `MenuPopupGeometry.h`, `state/EditorGroupTabs.h`), not a member: it costs the `WorkspaceShellMembers.inc` cap and couples its callers to the shell.
- Keep layout math, hover hit-testing, dirty-region invalidation, and interaction mapping explicit and reviewable.
- Avoid hidden redraw side effects. Invalidation should happen through clear pathways.
- Reuse host render primitives so the shell does not drift into many one-off drawing conventions.
- Protect typing, scrolling, and resize responsiveness when adding new UI behavior.

## Derived damage

What a partial frame repaints is derived from what changed, not requested by the
code that changed it (openspec `derived-damage`). A hand-written request was one
more thing to forget at every site that changes state, and each one forgotten was
stale pixels; a request that named too much (the whole editor surface, the window)
was paint no one saw.

- A **derived surface** (`DerivedSurface` in `render/DerivedDamage.h`) is prepared
  once per frame by its `Prepare*Frame`: it settles what it will paint into a
  snapshot on `PreparedFrameState`, and lays out **units**, each a rect and a
  fingerprint of everything drawn inside it. `DerivedDamage::Commit` compares them
  with the units last committed and damages the old and new rect of each that
  differs. Paint reads only the snapshot (`CheckDerivedSurfacePaintReadsOnlyItsSnapshot`
  checks the function bodies, the types they are handed, and every shell member
  they call, transitively). Key a snapshot struct with a `FingerprintOf` over a
  structured binding, so a field added to it does not compile until it is folded.
- **An editor row is a record.** `EditorViewRenderer::RunRows` builds each row into an
  `editor::EditorRowRecord` and `DrawEditorRowRecord` draws it; the draw reaches no
  viewport, document, store or service (`CheckEditorRowDrawReadsOnlyItsRecord`). The
  row's damage key is still an enumerated fold (`EditorRowUnits`), so in verify mode
  (`microide_tests`, the QA redraw verifier) prep also fingerprints every record
  through the same builder and reports a record that changed under an unchanged key
  (`RowKeyVerification`, `QA-STALE-KEY`). A new thing a row draws goes into the
  record and its `FingerprintOf`; the check then says which key input is missing.
- **Changed draws lie inside the frame's damage.** In verify mode prep runs each
  editor, compare and merge pane's paint under a `render::DrawRecorder`, which keeps
  every primitive draw (hash and clipped extent) instead of calling SDL, and
  `CheckChangedDrawsAreDamaged` requires each draw that came or went since the last
  frame to be covered by the derived damage. A draw primitive consults the recorder
  first (`CheckDrawPrimitivesConsultTheDrawRecorder`); a paint function a pane runs
  under it must be safe to run twice. `MICROIDE_DESCRIBE_STALE_KEYS=1` adds what each
  reported draw was.
- **Floating chrome is a display list.** The hover, signature and tooltip cards and
  a single-line field's selection, IME preedit and caret are `CardPaint`s
  (`render/HoverCardPaint.h`) laid out whole at prep -- frame, fills, placed and
  wrapped text, button -- keyed on `FingerprintOf(card)` and drawn by `PaintCard`,
  which reads nothing else. Prefer it for a new card.
- **Every Chrome unit names its painter** (`ChromePainter`). `RenderClip` runs a
  skippable pass (editor, window chrome, sidebar, right pane, bottom panel) only for
  a clip that touches its prepared extent -- its layout region plus the units it
  paints (`PreparedFrameState::paint_pass_extents`). While overrun recording is on
  (the redraw tests, the QA verifier) a pass drawing outside its extent is a
  `pass:<name>` overrun: a pixel a clip that skipped the pass would leave stale.
  The check sees every draw: paint draws only through the recorded primitives
  (`render/SurfacePrimitives.h`, including the batched `FillRectsInDrawColor`,
  `DrawGeometry`, `DrawTexture`, `DrawPolyline`) and `TextRenderer`, which reports
  strings and runs (`CheckSdlDrawCallsStayInTheAllowlist`: raw `SDL_Render*`
  draws only in the primitives, the text backends and the scene present).
- **A unit paints inside a `render::PaintElement` on its rect** -- the rect its damage
  unit reports, snapped by `SnapToDevicePixels`, the one rule clips, fills and damage
  share. The scope clips to it; text is fitted before it is drawn (`TruncateLabelView`),
  never cut by the scope. While overrun recording is on, a draw outside the innermost
  element is a recorded overrun naming it: `PaintAndDiffWithFullRepaint` fails the test
  and the QA verifier logs `QA-OVERRUN`. A `src/workspace` TU that draws names an element
  (`CheckWorkspaceDrawingTusPaintInElements`); the listed exceptions are scrolling rows
  under a pane clip (editor, compare, merge), held by their row keys instead.
- **The editor pass dispatches from prep** (`PreparedFrameState::editor_pass_panes`):
  which pane shows an editor, a diff or a merge, in what area and order. Like
  every pass `RenderClip` runs, it is under the snapshot lint.
- **Key everything paint draws.** A value paint reads that no key folds is a stale
  pixel the day it changes on its own (a language server's hover reply growing in
  the same card; a code lens republished at the same height; a tab brought to the
  front by a path that asked for nothing). Pointer state counts: hover is resolved
  with `PointerOver` at prep -- after `ResolvePointerOccluder` -- stored in the
  snapshot, keyed, and read by paint; paint never asks the pointer itself.
- **Hover resolves once per frame.** The editor hover target is resolved on every
  prepared frame at a fixed point (before the cards are keyed); whether it follows
  a change must not depend on which surface happened to commit first.
- **Ask for a frame, not a rect.** A change to a derived surface calls
  `RequestPreparedFrame()` (a coordinator's `request_frame` operation). It counts as
  a request for `EnsureRedraw` fallbacks. Keep a rect only for what is not derived
  yet.
- **Every surface commits every frame**, with no units while it is hidden. A
  surface that skipped `Commit` while hidden would keep units it no longer paints
  and damage nothing when it came back.
- **Units are cheap but not free.** Fold with `MixRowKey` / `MixRowKeyBytes` (one
  multiply a word), hash a line once for all its wrapped rows, view strings the
  model owns rather than copying them, and keep the snapshot's vectors' capacity:
  a steady frame allocates nothing (`tools/run-checks.sh perf-tests`).
- **Coalescing:** a surface damages at most `kSeparateRectsPerSurface` rects; past
  that the nearest pair merges. The window chrome commits `Coalesce::Apart`.
- **Clips merge only when the merge is cheap.** `AnalyzeDirtyRegions` joins two
  clips that overlap or touch when their bounding box adds little that neither
  damaged (`kMergeUndamagedPixelBudget`, or a quarter of what they damage). A row
  and a scrollbar strip that cross stay two clips: their box is the whole pane.
  Clips may overlap; a clip pass repaints its base, so painting a pixel twice is
  the same pixel.
- **Key a unit on what it paints, not on a revision that moves with every edit.**
  `FoldingModel::revision()` bumps on each re-resolve; the scrollbar and overview
  ruler keyed on it repainted on every keystroke
  (`QaFlowRegression/AKeystrokeDamagesItsRowNotTheScrollbarOrThePane`). Key on the
  mapping the unit reads (`OverviewRowMappingKey`).
- **Settled frames derive nothing.** `QaFlowRegression/ASettledFrameDerivesNoDamage`
  prepares each state twice: damage on the second prepare is a key that moves every
  frame (CPU) or a phase that changed state after a surface had committed (a stale
  frame until some later one).
- **Testing:** a QA finding is a failing-first `QaFlowRegression` test that changes
  state with no request (`frame.frame = true`) and compares the partial frame with
  a full one (`ExpectFresh`); bound the damaged area where the point is that less
  repaints. The redraw verifier in `tools/run-checks.sh qa` and the soak catch the
  keys nobody thought of.

## Editor text surface: decorated-row layer order

The normal-editor path builds `editor::EditorViewModel` in
`RenderViewModelBuilder::BuildEditorViewModel` (today: `fold_gutter_marks`,
`occurrence_ranges`) and renders through `EditorViewRenderer::Render`. Within each
visible row, **decoration fills** are appended to a `DecoratedTextRow` in this
order before the row is rasterized once via `DecoratedTextGridRenderer`:

1. Active-line row background (caret line highlight).
2. Buffer-search match highlights (when the buffer search overlay is active).
3. **Occurrence underlay** — viewport-bounded word matches from
   `EditorViewModel::occurrence_ranges` (seed match uses the active highlight
   color).
4. Text selection fills.
5. **Bracket pair match** — single-cell emphasis for opener and closer when the
   bracket-match toggle is on and a pair is resolved.
6. **Indent guides** — 1px vertical segments at indent columns (muted vs border
   color; “active” guide emphasized).
7. **Render-whitespace** glyphs — low-contrast dot / tab rule fills in the same
   decoration list (not a separate view-model vector).

Then the row draws **syntax-colored text runs**, **diagnostic underlines**, and
the combined decorations through the shared decorated-grid primitive.

After the text pass for that row, the gutter paints host-owned chrome (diagnostic
severity marker, the **fix bolt** in the marker slot on a line where a held
diagnostic starts that carries a fix (clangd attaches its fixes when the client
declares `codeActionsInline`, so the bolt costs no request; a breakpoint, plugin
mark or execution marker on the line takes the slot), **fold affordances** from `FoldGutterMark` / folding model state,
line numbers, secondary carets, primary caret). **Sticky scroll** renders a
host-owned band above the editor when fold state and the `editor.fold.sticky_scroll.enabled`
setting agree; `RenderViewModelBuilder::BuildEditorSurface` populates
`EditorViewModel::sticky_lines` and the renderer reserves height accordingly.

**Snippet overlay:** the in-tree `editor::SnippetEngine` plus the `Insert Snippet…`
overlay (`ActionId::InsertSnippet`, `ShowInsertSnippetOverlay`) drive snippet
sessions. New placeholder visuals should follow the decorated-row discipline and
sit relative to selection/caret per the editor-essential-capabilities spec.

## Glyph Surface Format: Coverage Lives In Alpha

A blended glyph render is the text colour at **every** pixel — the shape is
carried entirely by per-pixel alpha. Put one in a surface without an alpha
channel and the shape is discarded, leaving an opaque rectangle: every character
paints as a solid coloured block.

This shipped as a real bug. Glyph composites and the ASCII atlas are allocated in
the renderer's preferred texture format (so uploads do not swizzle), and the
**software renderer advertises `SDL_PIXELFORMAT_XRGB8888` first**. `opengles2`
offers `ARGB8888` first, so the shipped app was fine and only the perf harness
(software renderer) showed it. Fixed by `render/GlyphSurfaceFormat.h`: keep the
channel order, skip formats without alpha.

Diagnosing "text renders as blocks":

- **The tell:** strings containing a non-ASCII byte render *correctly* while pure
  ASCII is blocks. Non-ASCII skips the atlas for the whole-string SDL_ttf path, so
  the asymmetry points at the atlas/composite surface, not the font.
- `MICROIDE_RENDER_GLYPH_ATLAS=0` forces the composite path, splitting atlas from
  batched geometry in one run.
- Log `SDL_GetPixelFormatName(surface->format)` and check `Amask != 0`.
- **Trap:** dumping the atlas with `SDL_SaveBMP` and viewing it in ImageMagick is
  misleading — IM reads the 32-bit BMP's 4th channel as alpha and flattens an XRGB
  dump to all-black, which reads as "nothing was ever written". Do a direct pixel
  readback instead.
- A test that builds the atlas with an alpha-capable format proves nothing: the
  two pre-existing atlas tests both passed `SDL_PIXELFORMAT_RGBA32`, which is
  exactly the case that cannot fail. Assert on the format-selection helper.

## Interaction Rules

- Separate event routing from durable state models when possible.
- Keep mouse, keyboard, prompt, and text-input handling testable without requiring deep render inspection.
- Prefer deterministic helpers for hit-testing, geometry, and selection math.
- `LayoutMode` is resolved by the layout service from user override, compact breakpoint, and
  hysteresis. Compact mode should remove nonessential chrome, not hide durable commands; menu
  overflow/compact chrome must keep every top-level menu reachable.
- A menu row has two predicates. Its **context** (`MenuItemInContext`, read from the
  `MenuContext` that `ActionAvailability::CurrentMenuContext` snapshots when the menu opens:
  local or remote project, host connected, debugger on, a session, a repository) hides a row
  that cannot apply here; separators collapse around what is hidden. Its **enabled** state
  dims a row that applies but cannot run now, and the reason is that row's tooltip
  (`DisabledReason`), never part of its label. `GitAvailability::Unknown` hides nothing.
  With `debug.enabled` off the Debug menu is Enable Debugger alone, and no command but that
  one writes the switch: Start Debugging and F5 refuse with their reason. (The control
  channel's transient enable for a headless debug command writes no user setting.) With a
  session the menu lists the step commands in the debug toolbar's order.
- A checked menu row is named for the state it shows (Sidebar, Panel, Word Wrap, Reading View,
  Full Screen, Debug Pane), and `IsMenuItemChecked` reads that state. A row named with a verb
  carries no check; when the verb turns with the state the label turns with it (Maximize Panel
  and Restore Panel, Enable Debugger and Disable Debugger). A language action whose server is not
  ready keeps its plain label and is greyed with `LspMenuActionDisabledReason` as its tooltip.
  A row's accelerator is the keybinding registry's primary chord for its action (its first
  builtin binding), the chord Welcome shows too; `MenuAccelerators/MatchTheirKeybindings`
  fails a row that leads with any other chord.
- `ActionAvailability::DisabledReason` is the availability predicate: it names the first
  precondition that fails ("open a file first", "turn the debugger on first"), and
  `IsEnabled` is "no reason". A new `ActionId` case returns a reason, never a bare false.
  The command palette lists every command, whatever its context; one that cannot run shows
  that reason as its dim detail, and choosing it says the reason instead of running.
- Small visual controls keep explicit hit pads: resize handles, scrollbars, tab closes, terminal
  new-tab controls, and menu overflow affordances must be easier to hit than their visual size.
- The status bar, the Settings and Keyboard Shortcuts tabs and About are host-owned surfaces.
  Status-bar rows route to actions through segment ids, while Settings uses the shared
  `SettingsViewService` and view model rather than ad-hoc render or plugin-owned surfaces.
  Settings is an editor tab kind (one per project, opened or focused by `settings`, closed by
  Ctrl+W, persisted with the session); it lays out in its group's pane, and Escape there
  clears the filter rather than closing anything. A tool tab does not repeat its name: the
  tab and the breadcrumb already say it, so neither tool tab has a header row, and its
  first row is its filter, with the view's lone controls at the filter's right. In
  Settings those are the Modified only toggle and the scope pick-one, User or Project
  (the scope the view shows and writes; a user-scoped setting always reads and writes
  the user layer). A row is its name, a one-line
  description and its control; a row whose shown value differs from the default has a
  neutral dot and a reset glyph, and reset brings the shown scope back to the default.
  A category shows how many rows it holds under the filter. The view model is rebuilt
  only when the service's generation, the placement or the text metrics change.
- Keyboard Shortcuts is the other tool tab (`ShortcutsViewService`, one per project,
  opened or focused by `keyboard-shortcuts`, persisted with the session). It is a table:
  one row per binding, command, chord and when-context, from the resolved keybindings
  plus `registries/ViewKeyBindings.h`, the keys a sidebar view handles itself. Its filter
  always holds the keyboard; it matches the label and the when-context as text and the
  chord as a prefix that ends on a key boundary, so `ctrl+k` lists Ctrl+K and its chords
  but not Ctrl+Kp. Enter runs nothing: it is a reference, not a palette. Its count ("1 of
  159 shortcuts") sits at the right of the filter. A view key the
  sidebar coordinator gains or loses is a row added to or removed from that table.
- About is a confirm prompt on the existing prompt surface, not a dialog of its own: its
  message is the version, build date, SDL version, video driver, UI scale and any
  non-default startup mode joined on `kFactSeparator`, and Copy version info puts the
  same facts on the clipboard one per line (`workspace/AboutInfo.h`). The Help menu lists
  Keyboard Shortcuts and About microide as separate items.
- Status surfaces split by **time scale**, not by ownership: the footer status bar
  (`workspace-status-bar` spec, `WorkspaceShellRenderStatusBar.cpp`) is **static identity** —
  host-owned, closed enum, glanceable. It answers "where am I, what mode is this in, does a
  language server need attention?" A segment shows only what differs from the default (D9 of
  `workspace-surfaces-redesign`): the LSP segment appears only while a server starts, indexes
  or has failed, read passively (`ensure_started=false`). Plugins SHALL NOT add footer
  segments. The **breadcrumb status ribbon** (`WorkspaceStatusRegistry`,
  `WorkspaceShell::ComputeVisibleStatusItems`) is **transient signal** — plugin-extensible,
  priority-sorted, ephemeral. It answers "what is happening right now?" — in-flight LSP
  requests, plugin build/format/lint pings, similar dynamic state. Plugin authors targeting
  status SHALL contribute to the breadcrumb; do not propose adding plugin extensibility to
  the footer.
- Avoid embedding service logic directly in render or input handlers when a coordinator can own it.
- Single-line shell input surfaces (prompts, command input, overlay query, sidebar search) consume `editor/SingleLineEditor` plus `editor/SingleLineKeyHandler`. Do not reimplement insert / backspace / delete / movement / selection / clipboard / select-all per surface.
- The active editor viewport is owned by the active editor tab. Resolve it through `EditorTabService::ActiveViewport()` (or equivalent typed accessor); do not reintroduce a shell-level or project-level fallback under any name.

## Testing Expectations

- Add coverage for interaction behavior that crosses state and UI boundaries.
- Prefer tests that assert observable shell behavior, not private implementation structure.
- Use dummy-video SDL tests carefully and keep redraw-sensitive cases serial when global SDL state is involved.
- If UI logic is difficult to test, move the decision-making into a helper or coordinator with clearer inputs and outputs.
