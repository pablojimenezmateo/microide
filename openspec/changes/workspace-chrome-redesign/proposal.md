## Why

The left sidebar has been collecting unrelated things: 10 built-in views and every plugin view share four tab slots and a ⋯ menu. Live state (agents waiting on the user, a remote host's load) is visible only while its view is open, and Agents, Host, Changed on Host and Conflicts appear and disappear as contextual views. Because the bottom panel spans the whole window, opening the terminal shortens the sidebar and the debug pane. The same habit of adding bordered text buttons shows up across headers. They get cut off ("Discard A…"), stack into two rows (the merge header has seven), paint over code (hunk actions), and are laid out and hit-tested by label string. Text separators mean nothing consistent (" | ", "->", " · ").

The design was settled with the user on 2026-12-10 on the canvas https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22, which includes these chosen options: sidebar A, debug pane D2, the toolbar pattern, the merge header, and the separators.

## What Changes

- **BREAKING** The sidebar and the right-hand debug pane run from the menu bar to the status bar. The bottom panel always takes the editor column, as a maximized panel already does, so the window has one layout rule for the panel.
- **BREAKING** The sidebar becomes an **icon rail** of places plus one **panel** that shows the selected place:
  - Rail items: Files, Search, Changes, Outline, Problems, Tests, then plugin views below a divider and Settings at the bottom.
  - Rail badges show the change count and the error count.
  - Icons are drawn with the existing 1 px glyph primitives, never image assets.
- **BREAKING** A foldable **live dock** at the bottom of the sidebar holds the Agents roster and, for a connected host, its meters.
  - Folded, the dock is one line: how many agents need the user, and the host's connection state.
  - The dock is absent when no program reports status and no host is connected.
  - The full Host list (server, workspaces, terminals, processes, with their actions) opens in the panel from the dock's host row. It replaces the contextual Host view.
- **BREAKING** View consolidation: the Agents, Host, Changed on Host and Conflicts views are retired.
  - Changed on Host and the mirror's conflicts become sections of Changes.
  - The default view becomes Files instead of Agents.
  - Old view ids still resolve (`sidebar-show agents` expands the dock), so control scripts keep working.
- **BREAKING** The debug pane shows Call Stack, Variables, Watch and Breakpoints as stacked collapsible sections instead of four icon tabs.
  - Its header holds the step toolbar and the reason the session is paused.
  - The toolbar floats over the focused editor pane only while the debug pane is closed.
  - Watch gets an eye glyph, and Breakpoints a filled octagon.
- A single **toolbar action pattern** applies to the Files header, the Source Control header, the review header and the merge header:
  - one filled primary button per surface;
  - every other action a glyph button whose tooltip names the command and its shortcut;
  - row actions on the hovered or selected row;
  - ranked overflow into ⋯, never a cut label;
  - destructive actions never one click in a header;
  - nothing painted over code (hunk actions move to the gutter).

  A pure `ToolbarLayout` lays out and hit-tests by `ActionId`.
- **BREAKING** The merge header becomes one line:
  - Save as the primary button, Previous/Next arrows, Base and Resolved toggles, Open Result in ⋯.
  - The arrows skip resolved conflicts while any remain, which folds the separate "Unresolved" button into them.
  - The `stale` result state becomes a banner that says what changed, with Reload and, when only the result file changed, Keep mine.
- Text separators get one meaning each, enforced by lint: `·` between facts, `›` for a path or hierarchy, `→` for a direction. ` | ` and `->` are retired from user-visible workspace text.

## Capabilities

### New Capabilities
- `sidebar-rail-and-dock`: full-height side panes, the icon rail and its badges, the panel, the live dock, view consolidation, retired view ids, compact-mode behaviour, and cost when unused.
- `debug-pane-sections`: stacked debug sections, the step toolbar and paused reason in the pane header, and the glyphs.
- `toolbar-action-pattern`: the action rules, ranked overflow, `ActionId`-keyed layout and hit-testing, and gutter hunk actions.
- `ui-text-separators`: the three separators and the lint that enforces them.

### Modified Capabilities
- `program-status-agents`: the roster moves from a sidebar view (the default and first tab) into the live dock. The "follows the user into the agent's project" rule applies to the dock.
- `remote-host-activity`: the Host view becomes the dock's host section plus a Host list opened on request. Subscribing follows the dock being expanded or the list being open.
- `remote-project-mirror`: Changed on Host becomes a section of Changes. `remote-changes` opens Changes at that section.
- `git-sidebar-command-center`: Changes gains Changed on Host and Host Conflicts sections for a remote project. The header follows the toolbar pattern.
- `diff-merge-editor`: merge navigation skips resolved conflicts. The stale result state is a banner with Reload / Keep mine. The debug toolbar no longer floats over the focused pane while the debug pane is open.
- `ui-command-labeling-and-discoverability`: the "actions on a dedicated second row" sidebar header rule is replaced by the toolbar pattern.
- `responsive-shell-layout`: in Compact mode the rail stays, the panel opens as an overlay, and the dock folds into a rail badge.

## Impact

- **Prerequisite:** archive `host-view-meters` and `panel-maximize-keeps-chrome` first. Their tasks are complete, and their spec deltas rewrite the Host view and Agents requirements this change modifies.
- **Layout:** `WorkspaceLayout.cpp` (`ComputeLayout`: the side panes are full height and the bottom panel sits in the editor column), `SidebarMetrics.h`, `LayoutModeService`. Terminal width now follows the sidebar width, so the pty resize happens once on drag end.
- **Sidebar:**
  - `WorkspaceSidebarState.h`: `SidebarMode`, the mode-row layout and `kDefaultSidebarViewId` are replaced.
  - `WorkspaceSidebarRegistry`, `SidebarService`.
  - `SidebarModeRowPaint` becomes a rail paint, plus a new dock paint and its view models.
  - `RemoteHostActivityRows`, `GitSidebarCommandCenter`, `WorkspaceGitSidebarPresentation`.
- **Debug pane:** `DebugPaneRender.cpp`, `DebugPaneLayout.cpp`, the debug toolbar placement and `CheckTabSurfacesLayOutInTheFocusedPane`.
- **Toolbars:** a new `ToolbarLayout`, then `WorkspaceShellMerge.cpp` and `WorkspaceMergeMouseCoordinator.cpp` (label-string hit-testing goes away), the compare review header, and the Files and Git sidebar headers.
- **Text:** `MergeResolverContext.cpp`, `WorkspaceProjectPresentation.cpp` and the `"  |  "` label parse in `WorkspaceShellMouse.cpp:274`, `WorkspaceSidebarCoordinatorRefresh.cpp`, `assist/ReferenceListing.cpp`.
- **Glyphs:** new primitives in `WorkspaceShellRenderPrimitives.h` for outline, problems, plugin, settings, watch, breakpoint, collapse, discard, comment and sync.
- **Persisted state:** the saved sidebar view id maps retired ids on read. Dock folded/expanded state persists per project. No format break.
- **Docs and tests:** README and man page for new commands, `dev-docs/project/architecture-invariants.md`, `docs/media` (regenerate with `tools/capture-media.sh`), and the QA flows that name sidebar views.
