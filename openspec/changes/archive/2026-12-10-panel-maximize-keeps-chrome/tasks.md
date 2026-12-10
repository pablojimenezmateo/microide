# Tasks

## 1. Layout

- [x] 1.1 `ComputeLayout`: a maximized panel takes the editor column's x and width from the chrome top to the status bar; the sidebar and right pane keep their full height; the status bar reserve ignores the maximized flag. Verify with the rewritten `WorkspaceLayout/MaximizedPanel*` test in `tests/TerminalPaneLayoutTests.cpp` (sidebar open and hidden, right pane, status bar).
- [x] 1.2 Rewrite the shell tests that pin the window-filling layout (`WorkspaceShell/PanelMaximizeTakesTheWindowAndRestoresOnEditorFocus`, `WorkspaceShell/MaximizedPanelPaintsNoHiddenSurface`, `WorkspaceShell/PluginStatusItemsHideUnderAMaximizedPanel` if affected) and verify they pass.

## 2. Focus rule

- [x] 2.1 `SyncPanelMaximizedWithFocus`: only editor focus or an editor overlay restores; the first-frame baseline pulls the keyboard off the editor only. Verify with a test that focuses the sidebar under a maximized panel and stays maximized, and one that opens a file from the sidebar and restores.
- [x] 2.2 Rewrite `WorkspaceShell/SidebarShowUnderAMaximizedPanelShowsIt` and `QaFlowRegression/APanelShownMaximizedTakesTheKeyboardAtOnce` to the new rule and verify they pass.
- [x] 2.3 Closing the sidebar or the debug pane while it holds the keyboard hands it to a maximized panel, not to the editor the panel covers (otherwise hiding the sidebar would restore the panel). Verify in the rewritten `WorkspaceShell/SidebarShowBesideAMaximizedPanelKeepsItMaximized`.
- [x] 2.4 Tree activation (Enter and click) goes through one `SidebarCoordinator::ActivateTreeSelection` that leaves the keyboard on the editor when the panel covers the editor column, so the file is shown; the mouse coordinator's now-unused `open_file` hook is deleted. Verify in `WorkspaceShell/SidebarShowBesideAMaximizedPanelKeepsItMaximized` and `ArchitectureInvariants/Workspace/CheckCoordinatorOperationsAreCalled`.

## 3. Roster follow

- [x] 3.1 `AgentsFocus`: carry the source project's sidebar width to the target project when the roster was showing and the project changed. Verify with a test: project B has a hidden sidebar and a maximized panel; activating B's row from A's roster shows the Agents view in B at A's width, B stays maximized, A's maximized state is unchanged; `agents-focus` with the roster hidden leaves B's sidebar hidden.

## 4. Docs and checks

- [x] 4.1 Update `dev-docs/platform/terminal-emulation.md` (the maximized panel paragraph) and `dev-docs/project/active-work.md` (the terminal hardening paragraph); verify `openspec validate panel-maximize-keeps-chrome --strict` passes.
- [x] 4.2 Run `tools/run-checks.sh tests` and `tools/run-checks.sh qa` from a private log dir and verify both are green.
