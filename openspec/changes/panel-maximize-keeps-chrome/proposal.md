# Proposal

## Why

A maximized panel takes the whole window below the project strip, so it paints over
the sidebar and the status bar, and it restores itself the moment the sidebar takes
the keyboard. With the Agents view that is the wrong shape: the roster and a
full-size terminal cannot be on screen together, and stepping through agents into a
project whose panel was left maximized makes the roster disappear under it.

## What Changes

- **BREAKING** `Maximize Panel` gives the panel the editor column (editor tab strip,
  breadcrumb, editor) instead of the window. The sidebar, the right-hand debug pane
  and the status bar keep the place and visibility they had.
- The status bar is shown under a maximized panel exactly as it is otherwise; its
  segments do not change.
- Only the editor taking the keyboard (or an editor overlay opening) restores a
  maximized panel. The sidebar and the debug pane taking the keyboard no longer do.
- Maximized stays a per-project state. Following an agent into another project does
  not carry it.
- Activating an agent from the Agents view in another project shows the Agents view
  there even when that project's sidebar was hidden, at the width the roster had in
  the project the user came from. That sidebar state stays with the target project.
  `agents-focus` run while the roster is not showing opens no sidebar.

## Capabilities

### New Capabilities
- `bottom-panel-maximize`: what a maximized bottom panel covers, what stays beside
  it, and what restores it.

### Modified Capabilities
- `program-status-agents`: the Agents view follows the user into the project of the
  agent they activate.

## Impact

- `src/workspace/WorkspaceLayout.cpp` (`ComputeLayout`): the maximized panel's rect,
  the sidebar / right pane heights and the status bar reserve.
- `src/workspace/services/TerminalPanelService.cpp`
  (`SyncPanelMaximizedWithFocus`): the surfaces whose focus restores the panel.
- `src/workspace/actions/WorkspaceSearchActionExecutor.cpp` (`AgentsFocus`): the
  roster's width follows the project switch.
- Tests that pin the window-filling layout and the sidebar-focus restore
  (`TerminalPaneLayoutTests`, `WorkspaceShellTerminalTests`,
  `WorkspaceShellChromeTests`, `QaFlowRegressionTests`, `WorkspaceShellPluginTests`).
- Docs: `dev-docs/platform/terminal-emulation.md`, `dev-docs/project/active-work.md`.
- No persisted-format change: `panel_maximized`, the sidebar's visibility, view and
  width are already per-project session fields.
