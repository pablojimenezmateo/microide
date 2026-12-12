## MODIFIED Requirements

### Requirement: Status Bar Segments Are Host-Owned And Click-Routable
Status-bar segments SHALL be defined by a closed enum owned by the host. Each segment SHALL declare label text, an optional icon glyph, an optional click target action, and a tooltip. Plugins SHALL NOT add status-bar segments through the host; plugin contributions to status remain limited to the existing notification and diagnostics surfaces. A segment SHALL be shown only when it states something that is not the default.

#### Scenario: Segment list at first slice
- **WHEN** the status bar is built
- **THEN** the segment list SHALL be, from the left: host (remote projects only: host glyph, host name, connection state), branch (branch glyph, branch name, a dirty-dot glyph when the working tree has changes); and from the right: transient message, problems (error and warning glyph counts, omitted at zero), line/column, language, indent display, encoding and line ending (each omitted when equal to the effective default: the configured indent, UTF-8, LF), and LSP state — and any segment whose data is unavailable SHALL be omitted, never rendered as empty or as an internal token such as `scm-unknown` or `no-scm`

#### Scenario: Click on a clickable segment
- **WHEN** the user clicks on a segment that declares a click target action
- **THEN** the host SHALL route the click through `WorkspaceActionCoordinator` to that action (for example, the branch segment opens Changes; language opens the language picker; problems opens Problems; host opens the Remote menu)

#### Scenario: Tooltip on hover
- **WHEN** the user hovers a segment for the configured tooltip delay
- **THEN** a tooltip SHALL render with the segment's full text, mirroring the existing chrome-tab tooltip pattern

#### Scenario: Footer LSP segment reports readiness, not activity
- **WHEN** the footer LSP segment is populated
- **THEN** it SHALL be shown only while a server is starting or indexing, or has failed, in the warning tone, and SHALL be omitted when the server is ready or idle (no server configured, or none started yet); its state SHALL come from a passive query (`ensure_started=false`) that SHALL NOT start a server as a side effect, and ephemeral activity signals SHALL be surfaced through the breadcrumb status ribbon (`WorkspaceStatusRegistry`) rather than the footer

#### Scenario: Transient message
- **WHEN** a host action posts a transient message such as `No references to Task`
- **THEN** the message segment shows it for 2 s in its tone, the only frame scheduled for it is the one at expiry, and a newer message replaces it

### Requirement: Status Bar Adapts To Layout Mode
In `Compact` mode the status bar SHALL keep the same vertical height but SHALL drop low-priority segments to fit. The drop order SHALL be deterministic and documented.

#### Scenario: Compact-mode segment drop order
- **WHEN** `LayoutMode` is `Compact` and the status bar's segments would not all fit horizontally
- **THEN** the host SHALL drop segments in this order until the row fits: language, indent display, encoding, line ending, then a shown transient message, worktree count and startup mode, then the host segment's state text (keeping its glyph and tone), then a shown LSP state — and SHALL keep branch, problems and line/column visible at all sizes ≥ `ui.layout_compact_breakpoint_px / 2`; a shown LSP state SHALL stay visible at the breakpoint itself (at half of it the four kept segments plus `LSP: Starting…` need 384 px of the 344 px row)

#### Scenario: Status bar never overlaps the bottom panel
- **WHEN** the bottom panel is visible and the status bar is enabled
- **THEN** the layout SHALL place the status bar strictly below the bottom panel and the bottom-panel resize handle, with no overlap, and the bottom-panel-height clamp SHALL account for `kWorkspaceStatusBarHeight`
