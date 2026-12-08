# Tasks

## 0. Measurement and baseline

- [x] 0.1 Tally open clip-edge and in-clip signatures by surface, element and scale from the ledger; classify a sample's causes. Verify: the tables and the sample are in `notes.md`.
- [ ] 0.2 Classify 20 more sightings from their retained/reference crops (the crop script in `notes.md`), widening the sample past twelve. Verify: each has a cause from the four in `proposal.md` or a new one recorded. -- not done (2026-12-08): the November sightings' crops were pruned from the soak's findings store before the sample was widened, and the class is now at most four sightings a day (notes.md, "Closing"); the twelve stand as the sample.
- [ ] 0.3 Record base perf numbers (`perf-tests` and the paint scenarios, interleaved on one disk), as `derived-damage` 0.1 did. Verify: the table is in `notes.md`. -- not done as one table (2026-12-08): each stage's A/B measured its own base interleaved with its head (1.6, 3.2 in notes.md), which is the comparison the budget needs.

## 1. Framework and pilot (tab strips)

- [x] 1.1 `SnapToDevicePixels` in `src/render/ScopedRenderClip.h`; clips, damage requests and scoped fills use it. Verify: unit test -- at scales 1, 1.25, 1.5, 1.75, 2 and the soak's 0.75/3, a damage rect and the fill of the same logical rect cover the same device pixels.
- [x] 1.2 `PaintElement` scope (clip, opaque fill, overrun recorder behind the verifier flag) and the recorder in `RetainedRedraw`. Verify: a test element drawing one pixel past its rect fails `PaintAndDiffWithFullRepaint` naming the element (negative control recorded).
- [x] 1.3 Migrate the editor and project tab strips: each tab, its separator and the overflow chips are elements tiling the strip; labels fitted before drawing. Verify: the tab-gap regression (053365e38e57, dfaecf57f6db) as a failing-first `RetainedRedraw` test; a tiling assertion in the strip layout test.
- [x] 1.4 Lint (`CheckSdlDrawCallsStayInTheAllowlist`; the per-scope lexical lint follows the first TU fully migrated): draw calls in the migrated TU only inside a `PaintElement` scope. Verify: fixtures both ways in `ArchitectureRuleFixtures.cpp`; `RequireRuleTarget` on the TU.
- [x] 1.5 `tools/qa`: an overrun line becomes a `paint-overrun` finding with the element. Verify: a test in `test_findings.py`.
- [x] 1.6 Perf A/B for stage 1; the per-row clip cost spike (Open Question 1). Verify: numbers in `notes.md`, the D1 fallback decision recorded.

## 2. Editor surface (after derived-damage stage 2)

- [x] 2.1 Row, gutter, caret, scrollbar and divider elements on derived-damage's row records; wide glyphs widen their cell (D3). Verify: the terminal/editor wide-glyph and divider regressions as failing-first tests; QA lane green.
  - Split dividers and the editor banner: each a `PaintElement` (2026-12-08). The overview ruler's lane too.
  - Rows, gutter, caret and scrollbars: not elements. They paint under the pane's clip (`PaintEditorPane`) on derived-damage's row units, whose keys carry everything a row paints; a row's draws legitimately leave its band (wide glyphs, squiggles, the caret), so the row is held by its key and the `pass:editor` extent, not by a per-row clip. Compare and merge rows the same (listed in `CheckWorkspaceDrawingTusPaintInElements`). Regressions in place: `QaFlowRegression/EveryDividerDraggedToItsExtremesKeepsEveryFrameFresh`, `DividersDraggedInANarrowEditorColumnKeepEveryFrameFresh`, `AGutterThatWidensRepaintsThePaneAboveTheFirstRow`, `AnEditThatAddsTheHorizontalScrollbarRepaintsIt`, `WorkspaceShell/EditorSplitDividerDragPaintsCleanly`; the terminal's wide-glyph cell is 3.1's.
- [x] 2.2 Perf A/B. Verify: within budget. -- no per-row scope was added, so there is nothing per row to measure; the dividers and banner are one scope each (1.6's spike: a scope is in the noise). `perf-tests` green at the closing head.

## 3. Bottom panel

- [x] 3.1 Panel tab row, terminal cells (a wide glyph's cell and cursor), output rows, notifications, the panel divider. Verify: bfa3565938ee's shape as a failing-first test; QA lane green.
  - Panel header (tabs, chevrons, label, buttons) and the wide-glyph cursor (bfa3565938ee): done.
  - Output rows, empty hint and scrollbar: done, each a `PaintElement`.
  - Terminal chrome (pane hints, scrollbars, pane dividers): done.
  - The panel divider (it never showed: the header's fill covered it) and the notification toasts: done.
- [x] 3.2 Perf A/B. Verify: within budget.
  - Within budget (notes.md, 2026-11-22): the Output stream -34%, terminal scenarios within 1.5%, allocations unchanged but the Output's per-row rects.

## 4. Sidebar and right pane

- [x] 4.1 Sidebar rows (git panel messages opaque: eab90dac1acf, 0cb638ffcb39), debug-pane tabs and rows.
  - Debug-pane tabs and rows: done with derived-damage 3.1 (each a `PaintElement`; row text moved onto its band, it overran into the next row by a pixel). Sidebar rows next. Verify: failing-first tests for the git-panel overlap; QA lane green.
  - Sidebar rows: done with derived-damage 4.1 -- tree, list, search and git rows, the git panel's fields, buttons, message lines, caret and scrollbar are each a `PaintElement` (`TreeSidebarPaint`, `SidebarListPaint`, `SearchSidebarPaint`, `GitSidebarPaint`, `SidebarModeRowPaint`). The git-panel overlap: `QaFlowRegression/TheGitPanelHeadRepaintsWhatChangedWithNoDamageRequest`; every row state: `SidebarDamageFollowsEveryStateTransition`.
- [x] 4.2 Perf A/B. Verify: within budget. -- measured with derived-damage's sidebar stage (its notes.md, 4.1 and the review passes' A/B); `perf-tests` green at the closing head.

## 5. The rest, and docs

- [x] 5.1 Breadcrumb, overlays, prompts, settings, menus. Verify: the lint covers every render TU.
  - Done 2026-12-08 (91cde0b02 and the two fixes before it): every remaining Chrome unit paints in a `PaintElement` on the rect its damage unit reports -- cards, prompts, the palette overlay and its rows, the find widget, status-bar segments and items, menu-bar items, window buttons, breadcrumb bands, path drop/ghost, tab body drop, the debug toolbar, the settings card's categories, rows, picker and tooltip. The recorder found two spills on its first run (notes.md, "Closing").
  - The lint: `CheckWorkspaceDrawingTusPaintInElements` -- a `src/workspace` TU that draws names a `PaintElement`; three listed exceptions, each failing if it goes stale. The per-draw lexical lint D5 sketched is not written: it cannot follow helpers, and the recorder sees every draw.
- [x] 5.2 `dev-docs/project/architecture-invariants.md`, `guidelines/ui-shell.md` and the CLAUDE.md invariants list name the rule, the recorder and the lint. Verify: docs updated.

## Workflow follow-up

- After a week of soak on the final stage: clip-edge and in-clip sightings per day against `notes.md`'s baseline, then `openspec archive clip-discipline`.
