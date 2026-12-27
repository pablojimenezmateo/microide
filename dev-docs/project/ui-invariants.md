# UI Invariants

Rules the shell's surfaces must keep holding. Each one is here because it was
*broken once*, usually invisibly, and the fix is not self-evident from the code.
They were previously buried inside `active-work.md`'s "shipped baseline" list,
where they read as history rather than as rules.

Reviewer-enforced unless a named test is given.

## Painting

### A painted frame is fully opaque
The scene renders into a retained RGBA texture blitted whole to a window that is
never cleared, so a translucent pixel re-composites against its own previous
output on every present until the region goes flat. Translucent fills must
therefore **composite, never overwrite**: `render::SetDrawColor` picks the blend
mode from the colour's alpha, every shell draw primitive routes through it, and
the scene texture presents with `SDL_BLENDMODE_NONE`.

Do not call `SDL_SetRenderDrawColor` directly from a render TU.

Guarded by `WorkspaceShell/RenderedFrameIsFullyOpaque`.

### Derived chrome asks for its own repaint
The status bar is built from state owned by *other* surfaces, so no `Request*Redraw`
helper covered it and it simply never repainted on a partial frame. `StatusBarService`
tracks whether a **painted** value changed and frame prep requests the strip when one
did.

Redraws requested from the render path must not strand: the event loop does not
block with one pending, and `HandleScheduledWake` merges them in.

### The mouse cursor rides redraw invalidation, not an input allowlist
A single `cursor_hit_generation_` is bumped by every cursor-relevant redraw, and the
per-frame `UpdateMouseCursor` fast path recomputes whenever the pointer moved or that
generation changed. On Wayland the shape only becomes visible once the compositor
recomposites, so an event-time cursor change must be followed by a present.

Do not reintroduce a per-field cursor fingerprint, do not poll the live OS pointer
(`SDL_GetMouseState`) from the render path, and do not make an event-time cursor
change that skips the present. Full reasoning: `dev-docs/platform/wayland-stale-cursor.md`.

## Surfaces and layout

### One quick-open surface
The file finder, the command palette, and the git commit and launch pickers share
one `PickerLayout` (`workspace/PickerLayout.h`): the card anchors under the menu bar,
centred in the window and independent of the editor area and the bottom panel, with a
width of `clamp(kPickerMinWidth, 0.5 × window, kPickerMaxWidth)` and a height that fits
up to `kPickerMaxRows` rows. Its one header row holds the query field and the result
count; there is no title or key-hint row, and an empty query's placeholder names the
mode and its keys. `LayoutPicker` and `LayoutOverlayList` are read by the view-model
builder, the caret and the click hit-test, so a field cannot be painted off its own hit
target.

The first character of the query is the mode (`state/QuickOpenMode.h`): `>` commands,
none files, `@` symbols in the file, `#` workspace symbols, `:` a line, `!` notes. The prefix stays
in the input and each mode's matcher reads the text after it. Only a user edit (typing,
Backspace, a paste) switches: when the edited query's first character names another
mode, that mode opens with the text. Backspace on a bare prefix therefore returns to
files. An opener seeds its prefix (Ctrl+Shift+P `>`, Ctrl+G `:`, Ctrl+Shift+O `@`)
without switching. Go to Line is the picker's line mode, not a prompt; leaving it by
Escape or by another mode restores the caret and the scroll it previewed over.

A row is its label, the characters the mode's matcher matched drawn in the accent colour,
a dim location after the label and a right-aligned key, kind or position. A file row's
label is the file name and its location the folder; the marks come from the same walk
that ranked the file (`project/FuzzyMatch.h`), so a mark is never a character the ranking
did not score. A command row marks every query word; a quick pick marks its query, fuzzily
when the server filtered it. Marks are computed for the visible rows only, into the
card's one `match_spans` buffer, which keeps its capacity: a settled picker frame
allocates nothing (`PickerRows/ASettledPickerFrameDoesNotAllocate`, armed in the
`perf-tests` lane). An empty query lists recent files and recent commands first.

Do not reintroduce a per-mode overlay rect.

### A group's active tab is hydrated, or its pane paints the Welcome screen
Only a group's ACTIVE tab is eagerly loaded on session restore; every other tab
holds a deferred handle. `GroupActiveViewport` falls back to that group's welcome
surface whenever its active tab has no editor state, so an unhydrated active tab
paints Welcome over a strip that is highlighting a file. Every operation that
PROMOTES a tab to active in a group — closing the active one, dragging it out
into the other half of a split — therefore has to run the promoted neighbour
through `TabCoordinator::HydrateGroupActiveTab`. Closing had it spelled inline
and the cross-group move had nothing, so dragging a tab across a split blanked
the half it came from until 2026-08-18.

Guarded by `WorkspaceShell/MoveTabToGroupHydratesSourceGroupNeighbor`.

### Chrome painted over a pane names THAT pane
The editor area holds up to `kMaxEditorGroups` panes, and every band drawn inside
it belongs to the pane it sits over — not to whichever pane happens to hold
focus. The breadcrumb was the counter-example: one band across the whole editor
area, filled from the focused pane's active tab, so with a split open the left
column's band named the file the right column was showing. It reads as a stale or
broken label, because a band directly above a buffer is read as describing that
buffer.

`ComputeEditorGroupRects` is what makes this cheap to honour: it returns each
pane's own strip / breadcrumb / surface rects, with a zero-width breadcrumb for a
pane that is not at the top of the editor area (its column's band belongs to the
pane above it). Window chrome that genuinely IS global — the contributed status
items — stays laid out across the whole band, and only pushes aside the text of
the columns it actually overlaps. A single pane must come out byte-identical to
the full-width band, which is what keeps the unsplit case honest.

Guarded by `WorkspaceShell/BreadcrumbIsPerPane`.

### Text that does not fit is truncated or wrapped, never sheared
Toasts scale their width with the window and ellipsize through
`TruncateToWidthEphemeralView`; narrow-rail empty states word-wrap through
`DrawWrappedPlaceholderIn` / `ForEachWrappedLabelLine`. A wrap is given its box,
never just a top and a width, and spends only the lines the box holds whole
(soak 3cf85812902b). Guarded by `RenderViewModelBuilder/AWrappedHintDrawsNothingOutsideItsBox`.

## Carets

### A caret is never on a line nothing paints
A collapsed fold's body has no row on screen, so a caret inside it is invisible
and the next keystroke rewrites text the user cannot see.

Vertical motion honoured this from the start because it walks visual rows.
Horizontal and word motion did not: they crossed a line boundary by stepping to
`line + 1`, so Right, End+Right and Ctrl+Right at the end of a fold's opener all
landed on the first hidden body line. VS Code does not have the shape at all —
its cursor moves in VIEW space and the hidden lines are not in the view model, so
Right there lands on the next view line.

Both directions and both granularities now cross the whole region through
`FoldingModel::FirstVisibleLineAtOrAfter` / `LastVisibleLineAtOrBefore`, which
jump region-by-region off the prefix-max index `IsLineHidden` already builds —
walking lines would be O(region log n) on a per-keystroke path.

Guarded by `EditorFolding/HorizontalMotionStepsOverACollapsedFold` and by
`EditorMultiCaretMotion/AcrossACollapsedFold`, which asserts the rule after EVERY
motion. It used to exempt the non-vertical ones, on the grounds that only
vertical motion was fold-aware — which was a description of the bug rather than a
reason to skip, and is why it could not see this.

### A viewport's caret set describes the document it currently has
Two panes on one file share one `DocumentState` but keep their own caret sets,
and an edit made through one does not touch the other's. Delete three lines in
one pane and the other held a caret past the end of the shorter document; the
next keystroke clamped two stale carets onto the same position without
normalising, so typing one character inserted two.

A viewport reconciles its set the first time it is used after someone else moved
the document: clamp every caret and anchor, then run the same normalise tail
every caret-set mutation runs. It is keyed on the document's content revision and
the editing viewport stamps itself current inside `InvalidateDerivedCaches`, so
the common path is one integer compare.

Three corollaries, each learned the hard way:

- **`RestoreViewState` owes the same reconciliation.** It writes the captured set
  in verbatim, and on a shared document that set may have been captured by the
  other pane. Undo/redo normalises at `ApplyHistoryStep`.
- **`ApplyHistoryEntry` may not change the caret set's SIZE.** It is not only the
  undo path — the multi-caret appliers replay each per-caret edit through it while
  holding a snapshot of `secondary_carets_` and indexing into it afterwards. A
  normalise there shrinks the vector mid-walk and the walk writes past its end.
- **The clamp runs on every edit, so it must be O(1) per caret.** It reads the
  caret neighbourhood, never `LineView`, which materializes a whole line that
  spans pieces — which every edited line does.

Guarded by `TextViewport/SplitSiblingCaretsSurviveAForeignEdit`,
`TextViewport/StaleSiblingIsReconciledByEveryVerb` (23 verbs, so an entry point
that forgets the guard fails rather than passing quietly) and the foreign-edit
step of `EditorMultiCaretMotion/KeepsTheSetWellFormed`.

### A gesture anchored to the caret ends when someone else moves the buffer
`PlacePrimaryCaret` ends a keyboard column-select gesture, because the box is
anchored to where the caret WAS and any caret placement that is not the gesture's
own invalidates it. That covers every path that places THIS viewport's caret.

It does not cover an edit made elsewhere — the other pane of a split, a disk
reload, a formatter, a plugin — and the action executor reads
`column_selection()` before it touches the viewport, so the next chord extended a
box from corners the document no longer had. The gesture carries the content
revision it was armed at, and a gesture armed against a revision the document has
left reports as no gesture at all.

Guarded by `ColumnSelection/GestureEndsWhenSomebodyElseEditsTheBuffer`.

## Lists and empty states

### An empty list says so once, in the list
The count row sits directly above the list area, so a count that spells out the
empty state prints the same sentence twice. `BuildFilteredCountSummary` returns
empty at zero matches and every surface pairs it with its own list-area label.
There is no "0 of N" and no synthetic count.

This has regressed twice, which is why `RenderViewModelBuilder/EmptyPickerStatesAreNotStatedTwice`
walks every picker mode rather than trusting per-surface tests.

### Empty groups are hidden — unless the header owns a control
A clean checkout used to be ten rows of prose saying nothing. `ShouldShowSection`
drops an empty group and one headerless line covers the whole-panel state, as in
VSCode.

The exception is load-bearing and general: `Outgoing` is always shown because its
*header row* carries the base-branch button, so hiding the group would remove the
only control that could make it non-empty. **Before hiding any empty group, check
whether its header is also a control surface.**

### A view with no tab still needs a way in
The sidebar rail draws three primary tabs and pushes everything else — Problems,
Tests, Outline, plugin views — into the overflow menu, lighting the overflow button
whenever the active view lives behind it. Filtering a view out of *both* the row and
the menu leaves it reachable only by command, with nothing on screen saying which
view is showing.

### Every filtered surface reports its own filter
Settings carries the quick-open footer — `N of M` left, key hint right — and a
zero-match query puts a line in the list area instead of leaving a blank card.
Hints are per-surface, not copied: Settings is editable, so it says
`Tab pane · Up/Down move · Enter edit`, not the picker's `Enter choose`.

### Key hints join through the shared separator
`AppendHintSegment` / `JoinHintSegments` in `workspace/WorkspaceUiText.h`, separator
`kFactSeparator` (`" · "`). Do not re-declare `AppendHintSegment` in a TU — two files
independently grew byte-identical private copies joining on `"  |  "`, which is how
the git sidebar and the compare review header ended up spelled differently from every
other hint in the app.

Enforced by `CheckHintSegmentsUseTheSharedSeparator`, which flags the redefinition
and a `"  |  "` typed into a larger literal anywhere in `src`.

### Each separator has one meaning
User-visible workspace text separates items with three constants from
`util/TextSeparators.h`, each for one meaning: `kFactSeparator` (`" · "`)
between separate facts, `kHierarchySeparator` (`" › "`) between levels of a path or
hierarchy, `kDirectionArrow` (`" → "`) from one side to the other. The pipe and the
ASCII arrow are retired: the merge status reads `Conflict 1 of 3 · 3 unresolved · 1 file`
and a compare breadcrumb `src › scheduler.cpp · main → Working tree`.

A label built from parts carries those parts as fields; nothing recovers data by
searching a label for a separator. The compare and merge breadcrumb is a
`BreadcrumbText` (path, sides, label), and a click reads its path.

The same check enforces it in `src/workspace` and `src/compare`: a string literal that is `" | "`,
`"  |  "` or `" -> "`, or that opens or closes with ` | ` or ` -> `, fails. `control/`
is exempt (protocol text, not UI). A pipe or an arrow in the middle of a literal is
not a joiner and passes: a log line, the man page's synopsis, and the compiler-style
snippet gutter (`  12 | code`), which is `kContextSnippetGutterRule` because the
output panel parses it. Negative control:
`tools/negative-controls/problems-detail-pipe-joiner.patch`.

## Drags

### A live drag owns the pointer: no hover, no tooltip, no full-window repaint
Every pointer-owning gesture — the dividers, the scrollbars, a selection, a tab
reorder — is handled near the TOP of `HandleMouseMotion`, before the hover
pipeline, and damages only the surface it moves. A drag handled after the hover
pipeline pays two tooltip resolutions, two interactive-rect hit tests and the
sidebar/status/floating probes per motion event, for hover state the drag cannot
change; the tab drag did exactly that, and then asked for a full-window repaint,
until 2026-08-14.

Three consequences follow from the drag not re-resolving hover, and all three are
the drag path's job to honour:

- `last_mouse_*` freezes at the press, so nothing may claim hover from it
  (`tab_hovered` and the bottom-panel `PointerOver` both refuse while dragging);
- `HoveredTooltip` refuses outright while a tab drag is live, and the frame that
  STARTS the drag damages where the card was, because the drag's own damage is
  scoped to the strip and the card hangs below it;
- the cursor shape stays whatever the press resolved — a drag is logically still
  on its own surface wherever the pointer physically is.

### A drop target is only shown for a drop that would change something
The drag-to-split overlay paints exactly the region the tab would take, and
paints nothing at all when the release would be a no-op — the middle of the pane
the tab already lives in, an edge of the pane the tab already lives in when it is
that pane's only tab (carving it out empties the pane, which collapses straight
back), or any edge zone while the editor area is already at `kMaxEditorGroups`.
Dropping another pane's last tab on an edge is NOT a no-op: that pane collapses
and the target gains a neighbour. A highlight promising a move that will not happen
is worse than no highlight: the user reads the release as broken rather than as
refused. Both halves are one field, `TabDragState::body_drop_zone`, so the
renderer and the commit cannot disagree about whether a drop is live.

Guarded by `WorkspaceShell/EditorTabDragOverOwnPaneCenterOffersNoDrop`,
`WorkspaceShell/EditorTabDragToPaneEdgeRefusesLoneTab`, and
`WorkspaceShell/EditorTabDragToPaneEdgeMovesAcrossPanes`.

### A drag does not survive losing the window, and Escape abandons it
The focus-lost handler ends every in-flight gesture: the button-up goes to
whoever took the focus, so a gesture left "in progress" is still in progress on
the next click. Escape does the same thing deliberately, ahead of every surface
that also answers Escape. Abandoning is not committing: an abandoned tab drag
glides the lifted tab home and reorders nothing.

### The drop lands where the dragged thing is drawn
A reorder resolves its slot from the DRAGGED item's own box — its centre — not
from the cursor. Keying it off the cursor makes the landing spot depend on where
inside the item it was grabbed, so grabbing a wide tab near an edge reads as the
strip lagging half a tab behind the drag. The probe is unclamped even though the
ghost's paint position is pinned inside the strip, so pulling further than the
ghost can render still reads as "put it first / last".

On an overflowing strip both ends of the drop pin to what is VISIBLE — answering
"index 0" / "the end" would teleport the item to a slot nobody can see — and the
strip auto-scrolls under a pointer parked at its edge, pumped from the animation
tick so a perfectly still pointer keeps stepping. Those two go together: the pin
is what makes the drop honest, and the auto-scroll is what keeps the far end
reachable.

### A click and the drag that continues it answer the same question
A double- or triple-click selects a unit and hands the drag that follows it a
*seed*; the drag then resolves the unit under the pointer and unions it with that
seed. Both halves therefore ask "what unit is here?", and they have to ask the
SAME function -- which is the part that broke twice, in opposite directions.

The click selected the run under the pointer (identifier, whitespace, or operator)
while the drag resolved the unit with the identifier-only rule, so double-clicking
`===` selected the run and then dragging out of it advanced one character a step.
And the triple-click selected `[line, 0]`..`[line, length]` while the drag
resolved every line as `[line, 0]`..`[line + 1, 0]`, so triple-click-then-drag
disagreed with a plain triple-click about its own first line -- and Delete after
a triple-click left a blank line where the line had been.

Neither is visible from a viewport fixture: each half is correct on its own, and
only the gesture as a whole is wrong. When a selection verb gains a variant, give
`selection_granularity` the range form of the SAME verb rather than the nearest
existing one.

Guarded by `SelectionGranularity/*` (`tests/SelectionGranularityTests.cpp`).

## Workflow

### Commit pre-check Warning is advisory; Blocking is not
`RequestCommit` handles three cases separately:

- a `Blocking` check refuses outright, every time, and nothing acknowledges it;
- nothing staged refuses with `Nothing staged`;
- unacknowledged `Warning` checks raise a `ConfirmCommitWarnings` prompt listing them.
  Confirming records the acknowledgements and dispatches the operation the user
  originally asked for; cancelling acknowledges nothing, so the next attempt asks
  again. `Open()` and a successful commit both clear the set.

Before this, `acknowledged_warning_ids` had no reachable writer, so every Warning
behaved exactly like Blocking — a repository with any untracked file could not be
committed at all.

Do not re-merge the Blocking and Warning arms of `RequestCommit`, and do not add a
Warning-severity pre-check expecting it to hard-block: use `Blocking` for that.
