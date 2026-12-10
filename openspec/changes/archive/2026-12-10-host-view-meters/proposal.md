# Proposal

## Why

`Remote: Show Status` opens the Host view to answer "how is that box doing, and
what of mine is on it". Today it answers only the second half, and badly: it
lists what microide runs on the host, but nothing about the host itself (no CPU,
no memory; disk only as a phrase at the end of a workspace row), and every row
is one long `a · b · c · d` phrase that the sidebar cuts off before the figures
(`microide-server … pid 19414…`, `Processes 0 · … · …`).

A remote project's connection state is also only visible on the project's own
home page and status bar. With several projects open, the tab of a background
project says nothing about whether it is still connected; its tooltip is just
`host:/path`.

## What Changes

- The server's activity reply carries the host's own figures: CPU count, CPU
  share over all CPUs, memory total and available. Each workspace says which
  mount point its filesystem is. Additive fields, sampled only when activity is
  asked for or subscribed to, as today.
- The Host view is laid out as: the host's row with its connection state; CPU,
  Memory and Disk meters with the host's totals (one Disk row per filesystem),
  each a flat bar in green, yellow or red by how full it is; the server; then
  Workspaces, Terminals and Processes with CPU and memory right-aligned in two
  fixed columns that are never truncated. Rows say only what is unusual.
- Sidebar item rows gain two host-owned presentation options: a detail drawn at
  the row's right edge, and a meter.
- `microide-server status` prints the host's figures on a second line.
- A remote project tab's tooltip carries the connection's stages under the
  location, and a failure's reason. Tooltips render one row per line of text.
- The `ui` control query reports the shown tooltip's text.

## Capabilities

### Modified Capabilities
- `remote-host-activity`: the server reports the host's figures; the Host
  view's layout.
- `project-identity`: a remote project tab's tooltip carries the connection.

## Impact

- Server: `src/server/HostActivity.{h,cpp}` (new), `RemoteServer::StatusJson`.
- Protocol decode and text: `project/remote/RemoteProtocol`, `ServerStatusText`.
- Client rows: `workspace/services/RemoteHostActivityRows`,
  `RemoteHostServiceActivity`.
- Sidebar list paint: `plugin::PluginHost::SidebarItem` (`detail_trailing`,
  `meter`), `render/SidebarListPaint`, `WorkspaceShellRenderPrimitives.h`
  (`DrawTrailingRowText`, `DrawMeterBar`, shared with the status bar's progress).
- Tooltip: `WorkspaceProjectPresentation` (`RemoteStatusSummary`),
  `WorkspaceShellPresentation`, `BuildTooltipLayout`, `CardPaint::Tooltip`.
- No protocol version change (client and server ship together; an older server
  simply reports no host figures). No persisted-format change.
