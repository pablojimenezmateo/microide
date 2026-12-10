# Design

## Context

See `proposal.md` for the motivation. The pieces involved today:

- `ComputeLayout` treats `bottom_panel_maximized` as "the panel is the window": the
  panel rect starts at x = 0 with the window's width, `content` collapses to zero
  height (which takes the sidebar and the right pane with it, both sized from
  `content`), and the status bar reserve is dropped.
- `TerminalPanelService::SyncPanelMaximizedWithFocus` runs in frame prep. It treats
  editor, sidebar and debug pane as surfaces the panel hides: on the first frame it
  pulls the keyboard off them, afterwards it restores the panel when one of them
  takes focus.
- `AgentsFocus` remembers whether the Agents view was showing, switches project, and
  re-shows the view in the target project when it is not showing there. Sidebar
  visibility, view and width are per-project session state.

## Goals / Non-Goals

**Goals:**
- One layout rule: maximized replaces the editor column and nothing else.
- The focus rule matches the layout: a surface that is still on screen does not
  restore the panel.
- The roster stays where the user's pointer is while they step through agents.

**Non-Goals:**
- No second "immersive" mode or setting. Hiding the sidebar (already per project)
  next to a maximized panel is the immersive arrangement.
- No change to the status bar's segments or model.
- No carrying of the maximized state between projects, and no restore of the target
  project's previous sidebar state when the user leaves it.
- No persisted-format change.

## Decisions

**The maximized panel's rect is the editor column's.** In `ComputeLayout` the panel
takes `x = editor_area_x`, `w = editor_area_width`, from the chrome top to the status
bar. The sidebar and right pane are sized from a `column` extent (chrome top to the
status bar top, or to the panel top when the panel is regular) instead of from
`content`, so they keep their full height when `content` collapses. The regular
(non-maximized) layout is unchanged: the panel still spans the window under the
sidebar.
*Alternative:* keep the window-wide panel and draw the sidebar over it. Rejected:
two surfaces would own the same pixels, which the derived-damage and paint-element
rules exist to prevent.

**The status bar reserve no longer looks at the maximized flag.** It is
`reserve_status_bar` alone, which is also what `workspace-status-bar` already says.

**`SyncPanelMaximizedWithFocus` treats only the editor as hidden.** The first-frame
baseline pulls the keyboard off the editor only, and only editor focus or an editor
overlay restores. `FocusTarget::Sidebar` and `FocusTarget::DebugPane` join
`FocusTarget::Panel` as "stay maximized".
*Alternative:* keep restoring on sidebar focus except for the Agents view. Rejected:
a layout that depends on which view the sidebar shows is not predictable.

**A side pane that closes hands the keyboard to the maximized panel.** Closing the
sidebar or the debug pane while it holds the keyboard used to move focus to the
editor; under a maximized panel that would restore it, so hiding the sidebar would
undo the maximize. `FocusAfterSidePaneCloses` picks the panel when it covers the
editor column (`PanelCoversEditorColumn`) and the editor otherwise.

**Opening a tree file under a maximized panel gives the editor the keyboard.** The
tree deliberately keeps the keyboard after Enter or a click so the user can keep
browsing beside the file. Under a maximized panel there is no "beside": the file
would open unseen. The two call sites (key and mouse) become one
`SidebarCoordinator::ActivateTreeSelection`, which leaves focus on the editor when
the panel covers the editor column, so the one restore rule shows the file.
*Alternative:* restore from frame prep when the active editor tab changes. Rejected:
re-opening the tab that is already active changes nothing to diff, and the press
would do nothing visible.

**The roster's width follows in `AgentsFocus`.** The action reads the sidebar width
before the project switch and, when the roster was showing and the project changed,
sets it on the target project after showing the view there (through the existing
`SetSidebarWidth`, which clamps to the window). Everything else about the follow is
the code that exists.
*Alternative:* make the Agents view window-global state. Rejected as far larger than
the problem: sidebar state is per project everywhere else, including the session
format.

## Risks / Trade-offs

- [Maximizing with the sidebar open now changes the terminal's column count, not only
  its rows] → Same reflow path as a window resize; programs get one SIGWINCH per
  toggle, as before.
- [Users who relied on one keystroke for a window-filling terminal with the sidebar
  open now need `Ctrl+B` as well] → The sidebar's visibility is remembered per
  project, so it is a one-time step. Accepted in the discussion that led here.
- [Following the roster rewrites the target project's sidebar visibility, view and
  width] → Intended and stated in the spec; one `Ctrl+B` undoes it.
- [Tests and QA flows pin the old layout] → They are rewritten to the new contract in
  the same task group as the code they cover; `tools/run-checks.sh qa` runs after,
  since this touches layout, focus and paint extents.
