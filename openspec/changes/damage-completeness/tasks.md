# Tasks

## 0. Review fixes already in the tree (2026-12-08)

- [x] 0.1 Scrollbar/overview unit keyed on the row mapping, not the fold resolve revision. Verify: `QaFlowRegression/AKeystrokeDamagesItsRowNotTheScrollbarOrThePane` (fails on the old key).
- [x] 0.2 Clip merge bounded by the undamaged area it adds. Verify: `DirtyRegionPolicy/ACrossingRowAndStripStayTwoClips`.
- [x] 0.3 Word-wise `PaintFingerprint`; no per-frame copy of the dirty rects; a dropped frame invalidates the scene. Verify: `DerivedDamage/PaintFingerprintKeepsNearbyInputsApart`, `tests`, `perf-tests`, `qa`.

## 1. The verifier checks every prepared frame

- [x] 1.1 `Application::Render` verifies a prepared frame that derived no damage (`VerifyFrameWithoutDamage`; a scene found stale is invalidated so it is reported once and repainted in full). Verify: `Application/RedrawVerifierChecksAFrameThatDerivedNoDamage` corrupts the scene behind the units' back and the frame is reported with `clips=none`; a settled scene is quiet; off, it costs nothing. `tools/run-checks.sh qa` 241/241 with it on (2026-12-08): no flow was hiding a no-damage stale frame. Not yet shown: how many no-damage frames the lane verified (add a counter to the trace line with 1.2).
- [ ] 1.2 `verify-redraw` control command; the QA driver calls it after each step. Verify: `tools/qa` driver test; `tools/run-checks.sh qa` green; control-channel doc updated.
- [ ] 1.3 Negative control recorded for `tools/check-invariants-bite.sh`.

## 2. Bars snapshot

- [x] 2.1 Overview markers laid out in prep into `EditorPanePaint::bars` (`EditorBarsPaint`, `LayOutEditorOverviewMarkers`); the unit's fingerprint is folded from the track, thumb, drag state and the markers; `PaintEditorPane` draws the snapshot and no longer computes the scroll layout or reads diagnostics. The bar's key and its paint had disagreed on two inputs (`focused` against `pane.active` for the find matches and the drag); there is one source now. Verify: `QaFlowRegression/TheOverviewRulerFollowsWhatItMarks` and `...FollowsRowsThatShiftWithoutChangingTheirCount`, damage from the units alone; `ASettledFrameDerivesNoDamage`; the keystroke test of 0.1; typing paint unchanged (43 ms, 1327 allocations).
  - Negative control that did NOT bite: zeroing `row_mapping` in the marker cache's signature leaves both tests green, because an edit also bumps the diagnostics (or matches) revision whenever there is a marker to move. The key stays for a fold swap with no edit; it has no failing-first test. The cache's signature is still an enumerated list: stage 3.4's verify mode should lay the markers out uncached and compare.
- [ ] 2.2 `PaintEditorPane`'s bar drawing under `CheckDerivedSurfacePaintReadsOnlyItsSnapshot`. Verify: fixtures both ways.

## 3. Editor rows

- [ ] 3.1 `RowRecord` + `FingerprintOf` + field-completeness test.
- [ ] 3.2 Row loop split: build record / draw record, one draw kind per commit. Verify per commit: `tests`, `qa`, `perf-tests`, A/B of `editor_typing_paint`, `scroll_large_file`, `editor_indent_guides_paint`, `editor_render_whitespace_paint`.
- [ ] 3.3 Row-draw lint (no `TextViewport` in `DrawRow`'s parameters or the members it calls). Verify: fixtures both ways, loud missing target.
- [ ] 3.4 Record-vs-key check in verify mode; `QA-STALE-KEY` and per-unit over-damage. Verify: a key input removed by a negative control is reported on the frame it matters, with no pixel comparison; suite cost measured.

## 4. Compare and merge rows

- [ ] 4.1 The same record, draw, lint and check for `CompareRowUnits` and the merge rows.

## 5. Coverage and docs

- [ ] 5.1 `RetainedRedraw` fixtures at scale 1, 1.5 and 2.
- [ ] 5.2 Perf scenario bound: pixels repainted per keystroke in `editor_typing_paint`.
- [ ] 5.3 `architecture-invariants.md`, `guidelines/ui-shell.md`, CLAUDE.md; rebaseline `editor_typing_paint` on a quiet box.
