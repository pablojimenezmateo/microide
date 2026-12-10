## Context

The design was settled with the user on 2026-12-10. Every board referenced below is on the canvas https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22:
- Sidebar: "A — CHOSEN" and "Where every view goes in A".
- Debug pane: "Debug D2 — CHOSEN".
- Toolbars: "Toolbars".
- Merge header: "Merge header".
- Separators: "Text separators".

The canvas is a visual reference. These specs are the contract.

Current state:
- **Sidebar views.** `SidebarMode` has 11 values and the mode row has `kSidebarModeRowTabs = 4` (Agents, Project, Search, Git) plus a ⋯ menu. Contextual views (Host, Changed on Host, Conflicts) appear on their own.
- **Layout.** `ComputeLayout` gives the bottom panel the full window width, except when maximized. `panel-maximize-keeps-chrome` already made the maximized panel take the editor column, with the sidebar and debug pane beside it. The right pane copies `layout.sidebar.y/h`.
- **Debug pane.** It has four icon tabs (`DebugPaneMode`). Watch draws `DrawSearchGlyph` and Breakpoints draws a 2 px dot.
- **Merge toolbar.** It is laid out and hit-tested by label string (`ComputeMergeSecondaryToolbarButtonRect(..., "Mark Resolved")`, `hit("Unresolved")`).
- **Stale merge state.** `MergeResultState::Stale` has two causes, `index_stale` and `external_result_stale`. Validation tells the user to "refresh the resolver", but no action does that.
- **Breadcrumb.** The compare breadcrumb is `"path  |  from -> to"`, and `WorkspaceShellMouse.cpp:274` parses it back by finding `"  |  "`.

Constraints:
- Speed first, then correctness, then CPU and memory.
- Rendering stays host-owned, and repaint damage is derived (`DerivedDamage::Commit`).
- The shell's member file sits at its ratcheting cap, so new state lives on services.
- No comments in source.
- Icons are drawn with primitives, never image assets.

## Goals / Non-Goals

**Goals:**
- One layout rule: the side panes are full height and the bottom panel always sits in the editor column.
- Places you go (the rail) are kept apart from things happening (the dock). No view appears on its own.
- A zero-cost path: with no status reports and no host, the dock does not exist. A folded dock causes no host traffic.
- One toolbar mechanism keyed by `ActionId`, with overflow you can test without SDL.
- Merge stale state you can act on, and merge navigation that skips resolved conflicts.
- Separators with one meaning each, enforced by lint.

**Non-Goals:**
- No settings overlay redesign, command palette or Go to File changes, Git menu pruning, terminal tab titles or welcome buttons. These are audited on the canvas and are separate changes.
- No user-drawn or plugin-supplied icon images.
- No draggable section splitters in the debug pane or the dock.
- No change to the program status protocol or the remote activity protocol.

## Decisions

### D1 One panel rule in `ComputeLayout`
`layout.bottom_panel` always uses the editor column's x and width. `side_pane_bottom` is always `window_height - status_bar_height`. Maximized then only collapses the editor's tab strip, breadcrumb and surface, as it already does.
- **Alternative rejected:** a setting to keep the full-width panel. That means two geometries to test and a damage surface for each, and the user asked for one.
- **Consequence:** the terminal's column count follows the sidebar width.
  - Dragging the sidebar keeps the terminal grid at its old size, clipped or padded, until release, then resizes the session once.
  - Toggling the sidebar resizes once.
  - The maximized-panel path already resizes on sidebar toggle; reuse it.

### D2 Rail = places; plugin views get letter tiles
A rail model replaces the mode row:
- **Built-in places, in order:** Files, Search, Changes, Outline, Problems, Tests.
- **Plugin views:** after a divider, ordered and hidden through the existing `SidebarViewPolicy`.
- **Settings:** at the bottom.

Internal ids stay (`tree`, `search`, `git`, `outline`, `problems`, `tests`); only the labels change (Project → Files, Source Control → Changes). That keeps the control channel, persisted state and QA flows stable.

**Geometry.** The rail is 40 logical px wide with 38 px items, above the pointer-target minimums in `responsive-shell-layout`. When the items do not fit the height, the lowest-ranked ones move into a ⋯ rail item.

**Plugin items.** A plugin provider supplies a label, not an icon. Each plugin item draws the label's first letter as a tile, like project tabs. One generic plugin glyph for every plugin would make the items indistinguishable.

**Badges.** Each badge is an integer read from its producer:
- the change count from the git repository summary;
- the error count from `DiagnosticsStore`;
- the failed-test count from the tests provider.

Nothing is counted per frame. A rail item's damage fingerprint is place, active, hover, badge value and tone.

### D3 Live dock service and its cost
A `LiveDockService` owns the per-project folded/expanded state and the dock's view model. It is persisted per project.

**When the dock exists.** It is present only when at least one program status record exists in any open project, or the current project's host is connected. Otherwise its height is 0 and it commits no units.

**Folded.** One line: "N need you", or "N working" when nothing needs the user, plus the host's name and connection state. The canvas mock shows a CPU figure folded; that is corrected here. A folded line never shows meters, because meters need an activity subscription, and `remote-host-activity` requires no requests while nothing shows them.

**Expanded:**
- The Agents roster: the existing row model, sort and wrapping, and its activation behaviour.
- Then, for a connected host:
  - the host row;
  - the CPU, Memory and Disk meters (the `host-view-meters` `MeterRow` model and colours);
  - a summary row, "server · N terminals · M processes", that opens the Host list (D4).

**Height and subscription.** The expanded dock takes at most 40 % of the sidebar's height and scrolls inside. It subscribes to host activity while expanded with a connected host, and unsubscribes when folded, hidden or disconnected.

**Repaints.** Roster rows are rebuilt only when the record table version changes (as today). Meter rows repaint only when their text or fill changes.

### D4 Host list is a panel detail opened on request
The full Host list (server, workspaces, terminals and processes, with Enter/Delete actions and Stop Host Server) is a panel detail with a back glyph in its header ("‹ Host · dev-box").
- **It opens** from the dock's summary row, from `Remote: Show Status` and from `sidebar-show host`.
- **The back glyph** returns to the last rail place.
- It has no rail item and never opens by itself, so the "no view appears on its own" goal holds.
- It reuses `RemoteHostActivityRows` unchanged. Its subscription follows it being open.

### D5 Changes absorbs the remote lists
The Changes panel shows these sections in order: Conflicts, Staged, Changes, Untracked, Outgoing. For a remote project it adds Host Conflicts (the mirror's conflicts) and Changed on Host.
- `remote-changes` and `remote-show-conflicts` open Changes and select that section.
- `remote-clear-changes` stays.
- The Changed on Host list keeps its own persistence (it outlives a restart today).

### D6 Retired view ids resolve; persisted ids map on read
| Old id | Resolves to |
| --- | --- |
| `agents` | expand the dock and focus its roster |
| `host` | the Host list |
| `host-changes` | Changes, at Changed on Host |
| `conflicts` | Changes, at Host Conflicts |

- A persisted `view_id` naming a retired id restores as `tree`.
- `kDefaultSidebarViewId` becomes `tree`.
- The persisted format does not change; this is a read-side mapping (forward-compatible per `persisted-state-format`).

### D7 Debug pane sections
The four `DebugPaneMode` painters become section bodies under one stacked layout:
- **Call Stack** takes its rows' height, up to 30 % of the pane.
- **Variables** takes the rest.
- **Watch and Breakpoints** are collapsed by default and show a count.

Collapse state persists per project. Sizes come from collapse state only, with no splitters.

**Header.** The pane header carries the step toolbar: continue/pause, step over, into, out, restart and stop, with the existing `Draw*Glyph` primitives. Under it is a one-line paused reason from the DAP `stopped` event ("Paused · breakpoint · main.cpp:9"). The toolbar floats in the focused editor pane only while the debug pane is closed.

**Rules that move:**
- `CheckTabSurfacesLayOutInTheFocusedPane` keeps the find widget. The debug toolbar's rule becomes "focused pane when the debug pane is closed, else the pane header". This is updated in `architecture-invariants.md` in the same change.
- The Variables content follows the selected frame, as today.

### D8 `ToolbarLayout`: pure, keyed by `ActionId`
`ToolbarLayout` lives at `src/workspace/ToolbarLayout.{h,cpp}`, the top-level shared vocabulary.

**Input:** the available rect, plus items with `ActionId`, glyph id, label, rank, kind (Primary, Glyph, Toggle, Text), enabled and toggled.

**Output:**
- placed rects;
- the overflow list (moved into ⋯ in rank order, lowest first);
- `HitTest(point) -> optional<ActionId>`.

Storage is a fixed-capacity `util::InlineVector`, so no allocation. It runs only when the surface's layout inputs change.

**Tooltips:**
- The text is the command label from `WorkspaceCommandRegistry` plus the bound chord from the keybinding registry, joined with `JoinHintSegments`, so tooltips match menus.
- They use the existing hover tooltip surface.
- Each item is one derived damage unit.

**Migration order:** the merge header first (removes label-string hit-testing), then the review header, the Source Control header and the Files header.

**Hunk actions** (mark reviewed, comment) move into a 48 px gutter strip shown on the hovered or caret hunk. They no longer paint over code.

A new lint, `CheckHeaderActionsUseToolbarLayout`, forbids hand-placed header buttons in the migrated surfaces. It uses `RequireRuleTarget` and fixtures both ways.

### D9 Merge navigation and the stale banner
**Navigation.** `MoveMergeSelection(±1)` moves to the previous or next unresolved conflict while `remaining > 0`, wrapping. With none left, it walks every conflict. "Jump to next unresolved" remains an `ActionId` (Alt+] keeps working) but loses its header button.

**The banner.** It is shown only in the Stale state, one per cause:
- **`index_stale`:** "Git's conflict state for this file changed." with **Reload**, which reopens the resolver from the index (the existing open path for that file).
- **`external_result_stale`:** "The merge result changed on disk after this merge opened." with:
  - **Reload:** discard the in-app result and load the disk file into the result, re-scanning conflicts;
  - **Keep mine:** clear `external_result_stale` and re-baseline `disk_result_tick` and `persisted_output_baseline` to the current disk contents, so the next save overwrites.

The banner paints through the existing editor banner strip (`EditorBannerState`, `ComputeEditorBannerButtonRects`) as a new `MergeStale` kind, not through a merge-specific paint. `workspace-surfaces-redesign` D8 builds on that strip.

New `ActionId`s: `merge-reload` and `merge-keep-mine`. The validation messages that said "refresh the resolver" name the banner's action instead.

**Status line:** "Conflict 1 of 1 · 1 unresolved · 1 file". The result state word appears only for invalid ("conflict markers remain"). Dirty shows on the tab like any editor, and stale shows as the banner.

### D10 Separators as constants and a structured breadcrumb
`WorkspaceUiText.h` gains `kFactSeparator` (`" · "`, the hint separator), `kHierarchySeparator` (`" › "`) and `kDirectionArrow` (`" → "`).

**Breadcrumb.** The compare breadcrumb becomes a struct with separate path and sides fields. `WorkspaceShellMouse.cpp:274` reads the path field; it no longer cuts the label.

**Lint.** `CheckHintSegmentsUseTheSharedSeparator` extends to reject `" | "`, `"  |  "` and `" -> "` string literals in `src/workspace`, with fixtures both ways. Exempt:
- `control/` text that is protocol, not UI;
- tests;
- `tests/fixtures`.

### D11 Glyphs
New primitives go in `WorkspaceShellRenderPrimitives.h`, in the existing style: 1 px lines and 2×2 dots within ±5 px of the rect centre, drawn through `RenderClipStableLine` and `FillRectInDrawColor`, so they go through the draw recorder.
- **New:** outline, problems, settings, watch (eye), breakpoint (octagon), collapse, discard, comment, sync, up/down chevrons.
- **Reused:** folder, search, branch, check, prompt, ellipsis, plus and the debug step glyphs.

### D12 Size tokens start here
This change creates `src/workspace/UiMetrics.h`, the one home for UI sizes. Its constants are in layout units and scaled like everything else:

| token | value |
| --- | --- |
| `kRowHeight` | 20 |
| `kHeaderHeight` | 28 |
| `kControlHeight` | 22 |
| `kGlyphButton` | 24 × 22 |
| `kBannerHeight` | 30 |
| `kRailWidth` | 40 |
| `kRailItemHeight` | 38 |
| `kGapXs` / `kGapS` / `kGapM` / `kGapL` | 2 / 4 / 6 / 10 |
| `kAccentBar` | 2 |

The rail, dock, `ToolbarLayout`, debug sections and merge header read only these tokens. The duplicate row heights they replace (`kSidebarModeRowHeight`, `kDebugPaneModeRowHeight`) are deleted. `workspace-surfaces-redesign` completes the system: catalog, lints and gallery (its D0).

## Risks / Trade-offs

- **Shell member and companion caps** → put new state on `LiveDockService`, `SidebarService` and the debug pane service. The shell gains glue only.
- **Terminal resize storms while dragging the sidebar** → resize once on release (D1). Add a test that a drag of N motion events produces exactly one session resize.
- **Renamed files make path-named lints vacuous** (`SidebarModeRowPaint` → rail paint) → repoint every rule target in the same commit, and use `RequireRuleTarget`/`ReadRuleTarget`.
- **QA flows and the soak name sidebar views and the mode row** (`tools/qa/flows_agents.py` and others) → the ids stay (D2, D6). Update flows that click mode-row geometry, and run the `qa` lane (redraw verifier) after each surface lands.
- **Pending changes overlap** (`host-view-meters`, `panel-maximize-keeps-chrome`) → archive both first; this change's MODIFIED blocks are written against their text.
- **Plugin letter tiles can collide** (two plugins starting with "T") → the tooltip carries the full label, and order is user-controlled through view policies. That is acceptable for the expected handful of plugins.
- **Dock height steals sidebar rows** → cap at 40 %, scroll inside, fold to one line.

## Migration Plan

Land in phases, each green on `tools/run-checks.sh tests`, with `qa` after any paint, damage or redraw work and `perf-tests` after view-model or render hot paths:
1. Layout rule (D1).
2. Glyph primitives (D11) and `ToolbarLayout` (D8), with unit tests.
3. Rail and panel (D2, D5, D6).
4. Live dock and Host list (D3, D4).
5. Debug pane sections (D7).
6. Merge header and banner (D9), then the review, Source Control and Files headers (D8).
7. Separators and lint (D10).
8. Docs, README and man page, media regeneration, spec archive.

Rollback is a revert per phase. No persisted format changes, so older builds read newer state (unknown sidebar ids fall back to their default).

## Open Questions

- Should Outline and Tests rail items hide when no provider serves the current language or project, or always show with an empty state? The default proposed here is always show, which is simpler and keeps positions stable.
- Should the rail's badge for Changes count only working-tree changes, or include outgoing commits? Proposed: working-tree plus conflicts; outgoing shows in the section only.
