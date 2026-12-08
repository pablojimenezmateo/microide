# Proposal

## Why

`derived-damage` (archived 2026-12-08) made repaint damage a function of what each
surface paints, and stale pixels are still sighted. A review on the same day found
three reasons the guarantee does not hold yet, and one cost bug of the same root:

1. **The oracle is blind where the bug lives.** The redraw verifier compares a
   partial frame with a full render only when the frame *has* damage
   (`Application::Render`: a prepared frame that derives nothing returns before
   `Verify`). A unit whose key is missing an input derives nothing, so the frame
   that shows the stale pixel is the one frame never checked. It is found, if at
   all, by a later unrelated partial frame, under that frame's reason. A change no
   code announced (no frame request) is not examined at all.
2. **The editor, compare and merge rows are keyed by hand.** `derived-damage` D5
   took the lazy fallback: a row's key is an enumerated list (`EditorRowUnits`,
   `CompareRowUnits`), and row paint reads the live `TextViewport`. The spec's
   "paint reads only its snapshot" does not hold on the surface with 60-65% of
   sightings; its guard is a property test over the transitions someone listed.
3. **The editor pane's bars paint from live state.** The scrollbar and overview
   ruler compute their markers in paint from the viewport and diagnostics, with a
   key written separately.
4. **A key that moves with every edit over-damages, and the clip merge amplified
   it.** The bar unit folded the fold model's resolve revision; with the old
   bounding-box merge a keystroke repainted the pane (fixed in the review:
   `editor_typing_paint` 133 -> 44 ms). Sixty-frame `QA-OVERDAMAGE` did not see it,
   because the strip's pixels sit inside a clip whose other pixels change.

## What Changes

- **The verifier checks every prepared frame**, with damage or without: under
  `MICROIDE_QA_VERIFY_REDRAW` a frame that derives no damage is still compared
  with a full render, and the QA driver can ask for a check when no frame is owed.
  A stale frame is reported on the frame that made it.
- **Row paint draws from a row record, and the record is the key's oracle.** Each
  row surface (editor, compare, merge) builds a row record -- the complete input
  of that row's draw calls -- and draws from the record alone (linted). Release
  builds keep the cheap key and build records only for damaged rows, as today. In
  verify mode (the test binary's shell tests, the QA lane, the soak) frame prep
  builds every visible row's record, fingerprints it, and reports `QA-STALE-KEY`
  when a record changed and its cheap key did not -- at prep, without pixels,
  naming the row and the first field that differs.
- **The editor pane's bars become a prepared snapshot**: markers are laid out in
  prep, the unit's fingerprint is folded from the markers it will paint, and paint
  reads the snapshot.
- **Over-damage is measured per unit, not per clip**: in verify mode a unit whose
  key changed while its record (or its pixels) did not is counted from the first
  frame, and a perf scenario bounds pixels repainted per keystroke.
- **The redraw tests run at more than one scale** (1, 1.5, 2): this workstation's
  session is 2.0 and every lane but `qa-scale` is 1.0.

Not in scope: changing what any surface draws; eager row records in release builds
(measured over budget in `derived-damage` 2.1); the clip discipline.

## Capabilities

### Modified Capabilities
- `redraw-verification`: every prepared frame is verified, not only frames with
  damage; a check can be requested when no frame is owed.
- `frame-damage-derivation`: row surfaces draw from row records; in verify mode
  the record is compared with the key; a unit's key folds what it paints, not a
  revision that moves with every edit.

## Impact

- `src/app/Application.cpp`, `RedrawVerifier` (stage 1).
- `src/workspace/render/WorkspaceShellRenderFrame.cpp`, `PreparedFrameState.h`,
  `OverviewRuler` (stage 2).
- `src/editor/EditorViewRenderer`, `RowDecorationBuilder`, `EditorRowUnits`,
  `CompareRowUnits`, the compare/merge render TUs (stages 3-4): the row loop is
  split into "build the record" and "draw the record". No release-path cost: the
  split moves code, the oracle runs only in verify mode.
- `tests/architecture/` (row-draw lint), `tests/support/RetainedRedraw.h`,
  `tools/qa` (the new finding kinds).
- No user-visible behaviour change; no persisted-state or protocol change.
