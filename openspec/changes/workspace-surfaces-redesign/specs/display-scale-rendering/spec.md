## ADDED Requirements

### Requirement: Glyphs and hairlines follow one scale rule
Glyph primitives SHALL be specified on a 16-unit grid and SHALL draw strokes of `max(1, round(scale))` device pixels, and dots of twice that, snapped with `SnapToDevicePixels`. Separators and borders SHALL stay one device pixel at every scale.

#### Scenario: Fractional scale
- **WHEN** the UI scale is 1.5
- **THEN** glyph strokes are 2 device pixels wide and a panel border is 1 device pixel

### Requirement: Every redesigned surface is checked at 2.0
The `qa-scale` lane SHALL keep its runs at 1.25 and 1.75 and SHALL add a pass at 2.0 that captures each surface introduced or changed by this change and by `workspace-chrome-redesign`, with the redraw verifier on. A surface SHALL pass it before its task is complete.

#### Scenario: Rail at scale 2.0
- **WHEN** the `qa-scale` lane's 2.0 pass runs the rail scenario
- **THEN** the redraw verifier reports no stale paint and no overrun for the rail units
