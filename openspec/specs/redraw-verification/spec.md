# redraw-verification Specification

## Purpose
With MICROIDE_QA_VERIFY_REDRAW=1 the app renders every partial frame a second time in full and diffs the two, logging a `QA-STALE` line (and optionally the two images) for stale paint: a missed damage rect, a wrong surface skip, or state that changed without damage. Off by default, at the cost of one flag check per frame.

## Requirements

### Requirement: Partial frames are verified against a full render on demand

When the environment variable `MICROIDE_QA_VERIFY_REDRAW` is `1` at startup, the application SHALL, after presenting every frame it rendered partially (from dirty rects, not a full redraw), render the same prepared frame in full into a separate offscreen target, compare the two images pixel by pixel, and report any difference. The comparison SHALL use the frame exactly as the user saw it -- the retained scene after the partial render -- not a re-render of it.

#### Scenario: A correct partial frame reports nothing
- **WHEN** the verifier is on and a partial frame repaints the rects its damage asked for and every other pixel was already current
- **THEN** no report is written for that frame

#### Scenario: A stale partial frame is reported
- **WHEN** the verifier is on and a partial frame leaves pixels that differ from a full render of the same state (for example a surface skipped while the frame base painted over it)
- **THEN** one log line beginning `QA-STALE` is written for that frame, carrying the bounding box and count of differing pixels, the frame's merged clip rects, and the frame's redraw reason

#### Scenario: Full frames are not compared
- **WHEN** the verifier is on and a frame is rendered in full (requested full, promoted to full, or a fallback)
- **THEN** no comparison is made for it, because there is nothing retained to be stale

### Requirement: The verifier costs nothing when off

With `MICROIDE_QA_VERIFY_REDRAW` unset or not `1`, the application SHALL allocate no second render target, read back no pixels and perform no comparison; the only cost SHALL be one flag check per frame.

#### Scenario: Normal runs are unaffected
- **WHEN** the application runs without the variable
- **THEN** frame rendering does the same work as before the verifier existed, and the perf gate is unchanged

### Requirement: Verifier findings do not change what the user sees

The verifier SHALL NOT repair a stale frame: the retained scene and the presented frame SHALL be exactly what the partial render produced, so a finding can also be seen and screenshotted.

#### Scenario: The stale frame stays on screen
- **WHEN** the verifier reports a stale frame
- **THEN** the presented window still shows the stale pixels until the application's own next repaint covers them

### Requirement: The verifier is proven able to fire

The change SHALL include an in-process test that runs the application's render path with the verifier on, paints a partial frame over a correct retained scene and asserts no report, then paints the same partial frame over a retained scene holding pixels no state explains (the residue a missed damage rect or a wrong surface skip leaves) and asserts exactly one `QA-STALE` report naming that region. A verifier whose failing half is not exercised SHALL NOT count as shipped.

#### Scenario: A stale retained region is reported
- **WHEN** the test paints over the retained scene behind the shell's back and then renders a partial frame elsewhere
- **THEN** one `QA-STALE` line is reported for that frame, and its bounding box is the painted region

#### Scenario: A correct frame under the same test is quiet
- **WHEN** the same test paints a partial frame with correct damage, or one that repaints the stale region
- **THEN** no `QA-STALE` line is reported

### Requirement: Paint overruns are reported where they happen

With the verifier on, a paint scope SHALL record each draw call that falls outside
its element's rect, once per element per frame, naming the element and the
overrun. A redraw test SHALL fail on a recorded overrun, and the QA driver SHALL
file one as a `paint-overrun` finding keyed on the element's kind. With the
verifier off, recording SHALL cost nothing beyond the scope's clip.

#### Scenario: An element draws one pixel past its rect
- **WHEN** a test paints an element whose fill extends one pixel past its layout rect
- **THEN** the redraw test fails naming the element and the one-pixel overrun, without a stale frame being needed to find it

### Requirement: Every prepared frame is verified

With the redraw verifier on, the application SHALL compare the retained scene with
a full render after every prepared frame, including a frame that derived no
damage, and SHALL report a difference on that frame with the reason `no-damage`.

#### Scenario: A unit whose key misses an input is reported on its own frame
- **WHEN** state a surface paints changes, a frame is prepared, and no unit's
  fingerprint changes
- **THEN** the verifier reports a stale frame for that frame, not for a later one

#### Scenario: A change with no frame request can be checked
- **WHEN** the QA driver sends `verify-redraw` and no frame is owed
- **THEN** a frame is prepared and verified, and the response says whether it was stale
