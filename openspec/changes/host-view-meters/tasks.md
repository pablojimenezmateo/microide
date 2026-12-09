# Tasks

## 1. Server and protocol

- [x] 1.1 `server/HostActivity`: CPU share from `/proc/stat`, memory from `/proc/meminfo`, a path's mount point. Verify with `RemoteHostActivity/HostFiguresComeFromProcStatAndMeminfo`.
- [x] 1.2 `RemoteServer::StatusJson`: `host` and per-workspace `disk_mount` only with `activity`. Verify with `RemoteHostActivity/StatusListsTerminalsAndProcessesAcrossRoots`.
- [x] 1.3 Decode `host` and `disk_mount` as untrusted. Verify with `RemoteHostActivity/DecoderTrustsNoActivityField`.
- [x] 1.4 `ServerStatusText`: figure columns, used-of-total bytes, host figures, distinct disks; `microide-server status` prints the host line. Verify with `RemoteHostActivity/StatusTableAndFigureWords`.

## 2. Sidebar rows

- [x] 2.1 `SidebarItem::detail_trailing` and `SidebarItem::meter`, carried through `SidebarListRow` into the prepared row and its fingerprint; `DrawTrailingRowText`, `DrawMeterBar` (the status bar's progress uses it too). Verify with `RenderViewModelBuilder/ASidebarMeterRowRepaintsWithItsFigureAndKeepsItsDetailWhole`.
- [x] 2.2 `BuildHostActivityRows`: host row, meters, server, groups with figure columns. Verify with `RemoteHostView/RowsCarryFiguresInColumns`, `RemoteHostView/RowsFromAnOlderServer`, `RemoteHostView/ShowsAndEndsWhatTheHostRuns`, `RemoteHostView/ListsEveryOpenHost`.
- [x] 2.3 Meter levels (`CpuPressure`, `MemoryPressure`, `DiskPressure`) drawn green, yellow, red. Verify with `RemoteHostActivity/StatusTableAndFigureWords` and the meter paint test of 2.1.

## 3. Project tab tooltip

- [x] 3.1 `RemoteStatusSummary` in the tab tooltip; the strip fingerprint follows `remote_status_revision`; a shown tooltip follows a background project's status; multi-line tooltips. Verify with `QaFlowRegression/ARemoteProjectTabsTooltipSaysTheConnectionsState` and `RemoteHostService` tooltip assertions.
- [x] 3.2 The `ui` control query reports the shown tooltip. Verify with `tools/qa/remote.py V` (`V.tab-tooltip-says-connected`).

## 4. Docs and checks

- [x] 4.1 Update `dev-docs/design/remote-projects.md` (§ 6.12, § 7.2, § 7.9a), `dev-docs/control/control-channel.md`, `README.md`, `CHANGELOG.md`; verify `openspec validate host-view-meters --strict` passes.
- [x] 4.2 Run `tools/run-checks.sh tests`, `clang-build`, `perf-tests`, `qa` and `qa-remote` from a private log dir and verify they are green.
