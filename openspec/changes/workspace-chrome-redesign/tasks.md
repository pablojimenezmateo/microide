# Tasks

Every phase ends green on `tools/run-checks.sh tests`, run from a private `MICROIDE_LOG_DIR`. After paint, damage, hover, focus or redraw work, also run `tools/run-checks.sh qa`. After view-model or render hot paths, also run `tools/run-checks.sh perf-tests`. Land one commit per task. The canvas https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22 is the visual reference.

## 0. Prerequisites

- [x] 0.1 Archive `host-view-meters` and `panel-maximize-keeps-chrome` (all their tasks are checked) with `openspec archive`, then confirm that `openspec validate workspace-chrome-redesign --strict` still passes against the updated `openspec/specs/`.

## 1. Layout rule

- [x] 1.1 `ComputeLayout`: the bottom panel always takes the editor column's x and width; the sidebar and right pane run to the status bar whether the panel is shown or maximized. Verify with `WorkspaceLayout` tests: sidebar open and hidden, right pane open, panel shown, panel maximized.
- [x] 1.2 Sidebar and debug-pane divider drags keep the terminal sessions' size until release, then resize once; show and hide resize once. Verify with a test that sends 200 motion events and counts exactly one `TerminalSession::Resize` per visible session.
- [x] 1.3 Rewrite the shell, redraw and QA-flow tests that pin a full-width panel, and verify they pass with the `qa` lane green.

## 2. Glyphs and `ToolbarLayout`

- [x] 2.0 Create `src/workspace/UiMetrics.h` with the size tokens in D12, and delete `kSidebarModeRowHeight` and `kDebugPaneModeRowHeight` in favour of `kRowHeight`. Every surface this change adds or rewrites reads sizes only from it. Verify with the build, the existing layout tests unchanged, and a grep that the deleted names are gone.
- [x] 2.1 Add the glyph primitives to `WorkspaceShellRenderPrimitives.h`: outline, problems, settings, watch (eye), breakpoint (octagon), collapse, discard, comment, sync, chevron up/down. Use the existing ±5 px 1 px-line style, drawn through the draw-recorder primitives. Verify with a paint test per glyph that it draws inside its rect, and `CheckDrawPrimitivesConsultTheDrawRecorder`.
- [x] 2.2 Add the pure `ToolbarLayout` (`src/workspace/ToolbarLayout.{h,cpp}`): items of `ActionId`, glyph, label, rank, kind, enabled and toggled; output of rects, the overflow list and a `HitTest`; `util::InlineVector` storage. Verify with kernel-style unit tests: rank-ordered overflow, a primary that never overflows before glyphs, deterministic output, zero allocations through the counter, and hit-testing at edges.
- [x] 2.3 Tooltip text for toolbar items comes from the command label plus the bound chord, joined with `JoinHintSegments`. Verify with a test that the merge Next tooltip reads the registry's label and Alt+].

## 3. Rail and panel

- [x] 3.1 Replace the mode row with the rail model:
  - places Files, Search, Changes, Outline, Problems, Tests;
  - plugin views by `SidebarViewPolicy`, with letter tiles;
  - Settings at the bottom;
  - ⋯ overflow by rank.

  The internal ids stay; the labels become Files and Changes. Verify with registry and layout tests, including a short window.
- [x] 3.2 Rail paint as a derived surface. Each item's fingerprint is place, active, hover, badge value and tone; the accent bar sits on the panel-side edge. Repoint every lint target that named `SidebarModeRowPaint`, using `RequireRuleTarget`. Verify with `ASettledFrameDerivesNoDamage` and a test that one new diagnostic damages only the Problems item.
- [x] 3.3 Badges read kept counts: changes plus conflicts from the git summary, errors from `DiagnosticsStore`, failed tests from the tests provider. Verify with a counter-absence test that no scan runs per frame.
- [x] 3.4 Changes absorbs Host Conflicts and Changed on Host as sections for remote projects. `remote-changes` and `remote-show-conflicts` open Changes at their section. Verify with remote fixture tests and the existing Changed on Host persistence tests.
- [x] 3.5 Retired ids resolve (`agents`, `host`, `host-changes`, `conflicts`); a persisted retired id restores as `tree`; `kDefaultSidebarViewId = "tree"`. Verify with control-channel tests for each id and a persistence round-trip from a state file that names `agents`.
- [x] 3.6 Files and Changes headers follow the toolbar pattern:
  - Files: Collapse as a glyph, Refresh in ⋯.
  - Changes: branch chip with ahead/behind, Sync, ⋯, commit input and one Commit button.
  - Stage all and Discard all on the section header on hover or selection, with Discard confirming.

  Verify with view-model tests and the `qa` lane.

## 4. Live dock and Host list

- [x] 4.1 Add a `LiveDockService` that owns presence, folded or expanded per project (persisted), the 40 % cap and the view model. Presence follows any status record, or a connected host for the current project. Verify with service tests: absent, folded, expanded, and persisted across a restart.
- [x] 4.2 Dock paint as a derived surface:
  - folded line with the needs-you or working count and the host's connection state, never meters;
  - expanded roster from the existing Agents row model;
  - host row, meters (the `MeterRow` model and colours) and summary row.

  Verify with redraw tests and `ASettledFrameDerivesNoDamage` with the dock expanded and an unchanged record.
- [x] 4.3 Subscribe to host activity only while expanded with a connected host, or while the Host list is open. Verify with the fake host's request log: no activity traffic for 60 s folded, and subscribe and unsubscribe on toggle.
- [x] 4.4 Host list as a panel detail with a back glyph to the last place. It opens from the summary row, `Remote: Show Status` and `sidebar-show host`, and reuses `RemoteHostActivityRows` and its actions. Verify with the existing Host view tests retargeted, plus a back-navigation test.
- [x] 4.5 Agents follow into another project with the dock expanded (the retargeted `AgentsFocus` test from `panel-maximize-keeps-chrome`); `agents-focus` with the dock folded leaves the target sidebar as it was. Verify both scenarios.
- [x] 4.6 Compact mode: the rail stays; the panel opens as an overlay and closes on Escape or when the editor takes focus; the dock shows as a rail badge. Verify with layout-mode tests and `qa-scale`.

## 4A. Design system (D12; runs after 4.6 and before phase 5)

Added on 2026-12-11. One commit per task; each ends green on `tests` and `qa`. Tests and QA flows that pin pixel geometry are rewritten against the tokens, never against new literals.

- [x] 4A.1 Bring `UiMetrics.h` to the D12 table: add `kTabStripHeight` (32) and delete `kBannerHeight`. Move what phases 3 and 4 declared for themselves onto tokens: `LiveDockService::kFoldedHeight` becomes `kHeaderHeight`, `GitSidebarHeaderLayout`'s `kInset` becomes `kGapL`, and `SidebarRailPaint`'s `kGlyphSize` and `kPluginTileSize` become expressions of tokens or stay as counted single-owner constants. Verify with the layout tests and a grep that the deleted names are gone.
- [x] 4A.2 Add the size ratchet rule (name suggestion: `CheckChromeSizeConstantsRatchetDown`): float declarations in `src/workspace` outside `UiMetrics.h` whose name ends in Height, Width, Size, Inset, Padding, Gap, Margin, Thickness or Slot and whose value is a numeric literal; an expression of tokens is free. Record today's count as the cap. Verify that a fixture with `constexpr float kFooHeight = 23.0f;` fails, that `constexpr float kBand = ui::kRowHeight + ui::kGapM;` passes, that `kPi` is not counted, and that the missing-target guard fires (`tools/check-invariants-bite.sh`).
- [x] 4A.3 Snap every strip height to its token:
  - menu bar, sidebar and workspace headers, breadcrumb, bottom panel header, find row, banner and folded dock line: `kHeaderHeight`;
  - editor and project tab strips: `kTabStripHeight`;
  - status bar: `kControlHeight`.

  Delete the constants they replace and lower the cap. Verify with `WorkspaceLayout` tests that assert each strip's height from its token at scales 1.0 and 2.0, and with the `qa` and `qa-scale` lanes.
- [x] 4A.4 Snap every spacing constant in `src/workspace` to 2, 4, 6 or 10: each 8 and 12 becomes 6 or 10, each 16 becomes 10 or a sum of tokens, and every panel's text starts `kGapL` from its left edge. Lower the cap to what remains (single-owner sizes only). Verify with a test that the first text column of Files, Changes, Search and the debug pane starts at `kGapL`, and with the `qa`, `qa-scale` and `perf-tests` lanes.
- [x] 4A.5 Add the tone helper (tone → foreground and background from `render::Theme` roles) and use it in the banner strip, the dock's attention tone and the rail badges. Add the `SDL_Color` literal cap rule. Verify with unit tests under the default and light schemes and fixtures both ways for the rule.
- [x] 4A.6 Marks are drawn, not typed:
  - the banner's dismiss control draws `DrawCloseGlyph` instead of the letter "x";
  - the branch chip's ahead and behind counts use the chevron glyphs instead of `↑` and `↓`;
  - every other typed mark the rule finds is replaced.

  Add the rule that rejects the mark characters listed in D12 in `src/workspace` string literals, exempting `control/` protocol text, the window title, tests and fixtures. Verify with paint tests for the two fixes, fixtures both ways, and the missing-target guard.
- [x] 4A.7 Two text action styles:
  - add the plain text action paint and the neutral-fill toggle to the `ToolbarLayout` paint;
  - convert the banner strip's actions and the Files and Changes headers to them (Commit stays the one filled button);
  - add the rule that counts bordered-button call sites, with today's count after this task as the cap.

  Verify with paint tests (no border rect in a banner or a header), fixtures both ways, and the `qa` lane.
- [x] 4A.8 Document the vocabulary and the catalog in `guidelines/ui-shell.md` (tokens, marks and letters, bar and dot, the two text styles, "N of M", each component with its states, tokens and owner). Add the four rules to `CLAUDE.md` § Hard Architectural Invariants and to `dev-docs/project/architecture-invariants.md` with the reason for each. Verify with the doc-sync tests.
- [x] 4A.9 Add the component gallery test to `microide_tests`: every catalogued component and every glyph primitive in every state, at 1.0, 1.5 and 2.0, under the draw recorder, from fixed fixture data. It fails on a draw outside its element and writes one contact sheet per scale into `$MICROIDE_LOG_DIR`. Verify that an injected overrun in one glyph fails it, and that `tools/run-checks.sh tests` leaves the three sheets.
- [x] 4A.10 Glyph sign-off: give the user the 1.0 and 2.0 contact sheets and get their approval of every glyph that phases 5 to 7 will show without a label. Redraw what they reject and repeat. Record the approval date in `design.md` D12. Phases 5 to 7 do not replace a label with an unapproved glyph.
- [ ] 4A.11 Regenerate `docs/media` with `tools/capture-media.sh`, then run `tools/run-checks.sh tests`, `qa`, `qa-scale`, `perf-tests` and `clang-build` from a private log dir and verify all are green.

## 5. Debug pane sections

- [x] 5.1 Stacked sections:
  - Call Stack takes its rows' height up to 30 %;
  - Variables takes the rest;
  - Watch and Breakpoints start collapsed with counts;
  - collapse state persists per project.

  The existing `DebugPaneMode` painters become section bodies. Verify with layout tests and a paused-session shell test that the stack and the variables show together.
- [x] 5.2 The step toolbar goes into the pane header while the pane is open, with the paused reason from the DAP `stopped` event on the line under it; it floats in the focused editor pane only while the pane is closed. Update `CheckTabSurfacesLayOutInTheFocusedPane` and `dev-docs/project/architecture-invariants.md`. Verify with both scenarios in tests and the `qa` lane.
- [ ] 5.3 Watch eye and Breakpoints octagon glyphs replace `DrawSearchGlyph` and the 2 px dot. Verify with a paint test.

## 6. Merge header and review header

- [x] 6.1 Rebuild the merge header on `ToolbarLayout`:
  - position and counts on the left;
  - previous and next glyphs, then Base and Resolved text toggles (a neutral fill when on, no border);
  - ⋯ holding Open Result File, then Save as the primary.

  Delete `ComputeMergeSecondaryToolbarButtonRect` and the label-string `hit(...)` in `WorkspaceMergeMouseCoordinator`. Verify with merge shell tests, the toolbar hit-test test and the `qa` lane.
- [x] 6.2 `MoveMergeSelection(±1)` moves among unresolved conflicts, wrapping, while any remain, and among all of them once none remain. "Jump to next unresolved" stays an `ActionId`. `MoveCompareSelection(±1)` follows the same rule in a review: among unreviewed changes while any remain, among all once none remain. Verify with the "Next skips resolved conflicts" and "Next skips reviewed changes" scenarios.
- [x] 6.3 Stale banner by cause:
  - `index_stale`: Reload, which reopens the resolver;
  - `external_result_stale`: Reload, which loads the disk result and rescans, and Keep my edits, which clears the flag and re-baselines `disk_result_tick` and `persisted_output_baseline`.

  Paint it through the editor banner strip as new `EditorBannerState` kinds (`MergeStaleIndex`, `MergeStaleResult`; see D9), not a merge-specific paint; its actions are plain text actions. Add the `merge-reload` and `merge-keep-my-edits` `ActionId`s, and point the validation messages at the banner. Verify with a test where an external write shows the banner, Keep my edits plus save writes the in-app result, and Reload takes the disk content; plus an index-generation change test.
- [x] 6.4 Compare and review header on one line: path and sides, the position as "Change N of M" and the reviewed count, previous and next glyphs, a Reviewed text toggle. Hunk actions are two glyph buttons over the line-number gutter of the hunk's first row while the hunk is hovered or holds the caret; that row's line numbers are not drawn meanwhile, and no column is reserved. Verify with review tests that no hunk action rect intersects the text area, that the text area's x and width are the same with and without a hovered hunk, and the `qa` lane.
- [x] 6.5 Add the `CheckHeaderActionsUseToolbarLayout` lint over the migrated header TUs, with fixtures both ways and `RequireRuleTarget`. Verify it fails on an injected hand-placed button.

## 7. Separators

- [x] 7.1 Add `kFactSeparator`, `kHierarchySeparator` and `kDirectionArrow` to `WorkspaceUiText.h`. The merge status reads "Conflict N of M · K unresolved · F files". Verify with a `MergeResolverContext` test.
- [x] 7.2 The compare breadcrumb carries separate path and sides fields; `WorkspaceShellMouse.cpp:274` reads the path field and no longer cuts the label. Verify with a breadcrumb click test that passes with any separator.
- [x] 7.3 Replace the remaining ` | ` and `->` literals: the problems row detail, `assist/ReferenceListing.cpp`, and any others the lint finds. Verify with the lint green.
- [x] 7.4 Extend `CheckHintSegmentsUseTheSharedSeparator` to reject `" | "`, `"  |  "` and `" -> "` in `src/workspace`, exempting `control/` protocol text, tests and fixtures, with fixtures both ways and a missing-target guard. Verify it fails on an injected literal (`tools/check-invariants-bite.sh`).

## 8. Docs, media and checks

- [x] 8.1 New commands (`merge-reload`, `merge-keep-my-edits`, and any dock toggle) get README bullets and a regenerated man page after rebuilding the binary. Verify the doc-sync tests pass.
- [x] 8.2 Update `dev-docs/project/active-work.md`, `dev-docs/project/implementation-guide.md`, `guidelines/ui-shell.md` and `dev-docs/project/architecture-invariants.md`. Regenerate `docs/media` with `tools/capture-media.sh`.
- [ ] 8.3 Run `tools/run-checks.sh tests`, `qa`, `qa-scale`, `perf-tests`, `asan` and `clang-build` from a private log dir and verify all are green. Run `openspec validate workspace-chrome-redesign --strict`.
