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

## 5. Debug pane sections

- [ ] 5.1 Stacked sections:
  - Call Stack takes its rows' height up to 30 %;
  - Variables takes the rest;
  - Watch and Breakpoints start collapsed with counts;
  - collapse state persists per project.

  The existing `DebugPaneMode` painters become section bodies. Verify with layout tests and a paused-session shell test that the stack and the variables show together.
- [ ] 5.2 The step toolbar goes into the pane header while the pane is open, with the paused reason from the DAP `stopped` event on the line under it; it floats in the focused editor pane only while the pane is closed. Update `CheckTabSurfacesLayOutInTheFocusedPane` and `dev-docs/project/architecture-invariants.md`. Verify with both scenarios in tests and the `qa` lane.
- [ ] 5.3 Watch eye and Breakpoints octagon glyphs replace `DrawSearchGlyph` and the 2 px dot. Verify with a paint test.

## 6. Merge header and review header

- [ ] 6.1 Rebuild the merge header on `ToolbarLayout`:
  - position and counts on the left;
  - previous and next glyphs, then Base and Resolved toggles;
  - ⋯ holding Open Result File, then Save as the primary.

  Delete `ComputeMergeSecondaryToolbarButtonRect` and the label-string `hit(...)` in `WorkspaceMergeMouseCoordinator`. Verify with merge shell tests, the toolbar hit-test test and the `qa` lane.
- [ ] 6.2 `MoveMergeSelection(±1)` moves among unresolved conflicts, wrapping, while any remain, and among all of them once none remain. "Jump to next unresolved" stays an `ActionId`. Verify with the "Next skips resolved conflicts" scenario.
- [ ] 6.3 Stale banner by cause:
  - `index_stale`: Reload, which reopens the resolver;
  - `external_result_stale`: Reload, which loads the disk result and rescans, and Keep mine, which clears the flag and re-baselines `disk_result_tick` and `persisted_output_baseline`.

  Paint it through the editor banner strip as a new `EditorBannerState::Kind::MergeStale`, not a merge-specific paint. Add the `merge-reload` and `merge-keep-mine` `ActionId`s, and point the validation messages at the banner. Verify with a test where an external write shows the banner, Keep mine plus save writes the in-app result, and Reload takes the disk content; plus an index-generation change test.
- [ ] 6.4 Compare and review header on one line: path and sides, change position and reviewed count, previous and next glyphs, a Reviewed toggle. Hunk actions move into the 48 px gutter strip on the hovered or caret hunk. Verify with review tests that no hunk action rect intersects the text area, and the `qa` lane.
- [ ] 6.5 Add the `CheckHeaderActionsUseToolbarLayout` lint over the migrated header TUs, with fixtures both ways and `RequireRuleTarget`. Verify it fails on an injected hand-placed button.

## 7. Separators

- [ ] 7.1 Add `kFactSeparator`, `kHierarchySeparator` and `kDirectionArrow` to `WorkspaceUiText.h`. The merge status reads "Conflict N of M · K unresolved · F files". Verify with a `MergeResolverContext` test.
- [ ] 7.2 The compare breadcrumb carries separate path and sides fields; `WorkspaceShellMouse.cpp:274` reads the path field and no longer cuts the label. Verify with a breadcrumb click test that passes with any separator.
- [ ] 7.3 Replace the remaining ` | ` and `->` literals: the problems row detail, `assist/ReferenceListing.cpp`, and any others the lint finds. Verify with the lint green.
- [ ] 7.4 Extend `CheckHintSegmentsUseTheSharedSeparator` to reject `" | "`, `"  |  "` and `" -> "` in `src/workspace`, exempting `control/` protocol text, tests and fixtures, with fixtures both ways and a missing-target guard. Verify it fails on an injected literal (`tools/check-invariants-bite.sh`).

## 8. Docs, media and checks

- [ ] 8.1 New commands (`merge-reload`, `merge-keep-mine`, and any dock toggle) get README bullets and a regenerated man page after rebuilding the binary. Verify the doc-sync tests pass.
- [ ] 8.2 Update `dev-docs/project/active-work.md`, `dev-docs/project/implementation-guide.md`, `guidelines/ui-shell.md` and `dev-docs/project/architecture-invariants.md`. Regenerate `docs/media` with `tools/capture-media.sh`.
- [ ] 8.3 Run `tools/run-checks.sh tests`, `qa`, `perf-tests`, `asan` and `clang-build` from a private log dir and verify all are green. Run `openspec validate workspace-chrome-redesign --strict`.
