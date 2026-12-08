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
- [x] 2.2 `PaintEditorPane`'s bar drawing under `CheckDerivedSurfacePaintReadsOnlyItsSnapshot`: the bars are drawn in `PaintEditorPane`'s own body, which the rule already lists, so it applies with no new entry. Verify: the rule's existing fixtures (`RunDerivedSurfacePaintRuleFixtures`).

## 3. Editor rows

- [x] 3.1 `editor::EditorRowRecord` + `FingerprintOf` (five parts: text, gutter, carets, trailing, blame). Verify: `DerivedDamage/ARowRecordsFingerprintCoversEveryFieldItDraws` changes each field and expects its part to move; negative control: dropping `execution_marker` from the gutter part fails it.
- [x] 3.2 Row loop split (landed as one commit, `736b1c287`, not one per draw kind: the record is one struct and the loop one function; A/B against its parent at 15 interleaved iterations: typing 43.4 -> 42.5 ms, scroll 34.4 -> 34.8, guides 78.5 -> 78.3, whitespace 91.1 -> 90.0, allocations equal).
- [x] 3.3 Row-draw lint: `CheckEditorRowDrawReadsOnlyItsRecord` keeps `src/editor/EditorRowRecord.{h,cpp}` free of the viewport, document, stores, services, the clock and the pointer, as identifiers and as includes. Verify: `RunEditorRowDrawRuleFixtures` both ways, a draw it cannot find and a missing file reported.
  - Not covered: `EditorViewRenderer::RunRows` still draws the sticky rows, the guides and the pane-level passes itself; the lint covers what a row unit paints.
- [x] 3.4 Record-vs-key check in verify mode (`render/RowKeyVerification`): on in `microide_tests` (a finding fails the test that produced it; `MICROIDE_TEST_NO_ROW_KEY_CHECK` turns it off) and with the redraw verifier in the app (`QA-STALE-KEY`). Verify: dropping the diagnostics fold from the row key fails nine tests, three through this check alone; `DerivedDamage/ARowWhoseRecordChangedUnderAnUnchangedKeyIsReported`; the keystroke test asserts rows were compared. Suite cost within noise (20-23 s on, 24 s off, 24 shards).
  - It found one gap on its first run: no row key folded the theme (`ae3ee98d1`).
  - Negative control that did NOT bite: dropping the selection columns. A row entering or leaving the selection still changes its key, and the caret column covers the moving end; a selection whose anchor moves under a still caret is the uncovered case.
  - Open: keys that changed for an unchanged record are counted (`keys_changed_for_nothing`) but not reported as over-damage.

## 4. Compare and merge rows

- [x] 4.1 Compare and merge rows are checked by what they draw, not by a second record type (see design.md, "The draw recorder"). `render::DrawRecorder` turns every draw primitive into a kept `RecordedDraw` (hash, clipped extent) instead of an SDL call; in verify mode prep runs each pane's own paint under it (`RenderCompareSurface`, `RenderMergeSurface`, and `PaintEditorPane` as well) and, after every surface has committed, `CheckChangedDrawsAreDamaged` requires each draw that came or went since the previous frame to lie inside the frame's derived damage, padded as the app pads its clips. No unit attribution: a caret damaged by the Chrome caret unit and a row damaged by its row unit are both simply covered. Verify: `DerivedDamage/ADrawRecorderKeepsWhatWouldBeDrawnAndDrawsNothing`, `DerivedDamage/AChangedDrawOutsideTheFramesDamageIsReported`; `CheckDrawPrimitivesConsultTheDrawRecorder` with fixtures both ways; suite time unchanged (21 s on and off).
  - Negative controls that bite: the right side's text dropped from the compare row key is reported by this check in a test whose pixel assertions stay green (`ExternalRepoChange/AChangeKeepsAFileCompareAFileCompare`); the selected flag dropped from a merge conflict's key fails `AMergeTabsActionsRepaintWhatTheyChange`; editor row unit rects shifted by four pixels fail all 24 shards, six through this check before any pixel assertion.
  - It sees only derived damage: rects an event handler returns in its `EventResult` are not in the pending invalidation at prep, so a change that still relies on a hand-written rect is reported. None is, in the suite.
  - Cost of the hook in the primitives (a global load and a branch each): `editor_typing_paint`, `scroll_large_file`, `editor_indent_guides_paint`, `editor_render_whitespace_paint`, `terminal_scroll_long_output` at 25 iterations against the parent, on a loaded box (load 9): -0.7% .. +3.0% wall with mixed signs, allocations identical. To be re-measured on a quiet box with 5.3.
  - Not covered: the terminal grid's curly underline sets its draw colour through SDL directly (`BottomPanelTerminalGridPaint.cpp`), outside the recorder; no checked pane draws it.

## 5. Coverage and docs

- [ ] 5.1 `RetainedRedraw` fixtures at scale 1, 1.5 and 2.
- [ ] 5.2 Perf scenario bound: pixels repainted per keystroke in `editor_typing_paint`.
- [ ] 5.3 `architecture-invariants.md`, `guidelines/ui-shell.md`, CLAUDE.md; rebaseline `editor_typing_paint` on a quiet box.
