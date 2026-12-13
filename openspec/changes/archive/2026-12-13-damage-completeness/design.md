# Design

## Context

- `DerivedDamage` keeps, per surface, the units of the frame last painted (rect +
  64-bit fingerprint) and damages what differs. Every surface commits every frame.
- For most surfaces the fingerprint is folded from the snapshot paint reads, and
  `CheckDerivedSurfacePaintReadsOnlyItsSnapshot` keeps paint off live state.
- Editor, compare and merge rows are the exception (`derived-damage` D5): eager
  records cost 0.1-0.25 ms a frame against 0.26 ms of editor paint, so a row's key
  is folded from cheap inputs and the row is built only when painted.
- Row paint already has a record shape: `RowDecorationInput` -> `BuildDecoratedRow`
  -> `DecoratedTextRow`, shared by the editor and compare. What is outside it is
  drawn by the row loop directly: gutter number, fold and breakpoint marks, line
  background, selection and match fills, indent guides, caret, blame, inlays.

## Goals / Non-Goals

**Goals**
- A missing key input is reported deterministically, on the frame and the row
  where it happens, in every lane that runs the shell -- not only where a pixel
  comparison happens to follow.
- Paint cannot read an input the record does not hold (lint).
- Zero release-path cost; the verify-mode cost is bounded and measured.

**Non-Goals**
- Eager records in release. Removing the cheap keys.

## Decisions

### D1. Verify every prepared frame

`Application::Render` runs `RedrawVerifier::Verify` on a prepared-only frame that
derived no damage, when the verifier is on and a retained scene exists. The
comparison is the existing one (full render into the reference, diff with the
scene); the report's reason is `no-damage`, its clip list empty. A control command
(`verify-redraw`) prepares and verifies a frame when none is owed, for the QA
driver to call after a step that changed state without input.

Caret phase and other clock-driven units: prep runs once and both the scene and
the reference are painted from that one prepared frame, as today.

*Alternative:* verify only in the driver. Rejected: the app knows which frame
derived nothing; the driver does not.

### D2. A row record is everything a row draws

`RowRecord` = the `RowDecorationInput` plus the row loop's own draws as a small
display list (fills, glyph runs, icons), built into reused scratch. `DrawRow`
takes a `RowRecord` and immutable resources and nothing else. The existing
`render::PaintElement` recording already sees every draw; the record is the same
information before it reaches the renderer.

`FingerprintOf(RowRecord)` is written next to the struct with the
field-completeness test `derived-damage` D2 uses for view models.

### D3. The record checks the key, in verify mode

When verification is on, prep builds the record of every visible row (not only
damaged ones) and keeps last frame's record fingerprints per unit.

- record changed, key unchanged -> `QA-STALE-KEY surface row line field` and, in
  the test binary, a recorded failure the shell fixtures assert on teardown.
- key changed, record unchanged -> counted as `over-damage` for that unit from the
  first frame (a counter and, past a threshold, a finding).

Verify mode is `MICROIDE_QA_VERIFY_REDRAW` in the app and on by default for
`microide_tests` shell fixtures (a few dozen rows per frame; the suite's cost is
measured in stage 3 and the default is dropped to opt-in if it exceeds 5%).

*Alternative:* hash the recorded draw stream of every `PaintElement` instead of a
typed record. Simpler, and covers every surface with no per-surface code, but it
needs a full paint per frame (it is the pixel verifier with attribution). Kept as
the fallback for surfaces whose record is not worth typing.

### D4. Bars are a prepared snapshot

`PrepareTextPaneUnits` lays out the overview markers (the cache moves from paint's
thread-local to `PreparedFrameState::EditorPanePaint`), folds the unit's
fingerprint from the track, thumb, drag state and the markers themselves, and
`PaintEditorPane` draws that snapshot. The marker cache keeps its signature so a
steady frame lays out nothing.

### D5. Keys fold values a unit reads

A revision is acceptable in a key only when it is not coarser than the unit in
time (it does not move on frames where the unit's inputs did not). The
`QA-OVERDAMAGE` per-unit counter of D3 enforces it; `guidelines/ui-shell.md`
states it.

## Risks / Trade-offs

- [Splitting `EditorViewRenderer::Render`'s row loop is a large refactor of the
  hottest paint path] -> staged: record introduced beside the loop, draws moved one
  kind at a time, each step green on `tests`, `qa`, `perf-tests` and an A/B of
  `editor_typing_paint` / `scroll_large_file` (no p50 above +2%, allocations equal).
- [Verify mode slows the test suite] -> measured; opt-in fallback (D3).
- [The record itself misses a draw] -> the row-draw lint (no viewport in
  `DrawRow`'s reach) and the pixel verifier, which stays.
- [No-damage verification doubles QA frame cost on idle frames] -> only prepared
  frames are verified, and an idle app prepares none.

## Migration Plan

1. Verifier on no-damage frames + `verify-redraw` (small, strengthens every later
   stage's evidence).
2. Bars snapshot (D4).
3. Editor rows: record, draw-from-record, lint, record-vs-key check.
4. Compare and merge rows the same.
5. Scales in the redraw tests; per-keystroke repaint bound in the perf harness;
   docs (`architecture-invariants.md`, `ui-shell.md`, CLAUDE.md).

Each stage is its own commit(s); reverting one restores the previous behaviour.

## The draw recorder (added while implementing stage 4)

Stage 3 gave editor rows a record struct because the row loop was one function that could be split in place. Compare and merge paint through 1,500 lines of shell members that interleave building and drawing; a record type per surface would have been a rewrite of each, repeated for every surface after them.

Every SDL draw already goes through five files (`CheckSdlDrawCallsStayInTheAllowlist`). `render::DrawRecorder` hooks those primitives: while one is active, a fill, outline, line, shape or text draw is kept as a `RecordedDraw` (a hash of everything that reaches the pixels, and its extent clipped as SDL would clip it) and no SDL call is made. Paint code is unchanged.

The invariant checked is the one the whole system exists for, stated without units or keys: **a draw that came or went since the previous frame lies inside the frame's damage.** In verify mode prep runs the pane's real paint function under a recorder, and after all surfaces commit the draws are compared, as a multiset, with the previous frame's; each one in the difference must be covered by the union of the pending damage rects (padded by `PartialRedrawClipPadding`, as `Application` pads its clips).

What this buys over a per-surface record:
- It checks rects as well as keys (a unit laid out four pixels off is reported), and it is indifferent to which surface's unit covers a draw.
- A new surface is checked by one call around its paint function.
- The builder paint uses and the builder the check uses are the same code by construction, with no `painting` flag to keep honest.

What it costs: one global load and branch per draw primitive when off (measured, see tasks 4.1), and the paint function must be safe to run twice in a frame (the one counter that was not is skipped while recording).

The editor's record-versus-key check of stage 3 stays: it runs under the null renderer too, and names the part of the row that moved.
