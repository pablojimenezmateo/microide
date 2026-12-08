# Proposal

## Why

Several terminals, in several projects, run long programs -- coding agents,
builds, deploys -- and each may stop and wait for the user. Today the only cross-
project signal is the bell mark (BEL / OSC 9 / OSC 777), which says "something
happened", not "this one is blocked on a permission prompt" or "this one finished
and you have not looked". OSC 7501, the Program Status Protocol
(<https://www.superlogical.com/rex/docs/build/program-status>), lets a program state
that itself: `idle`, `working`, `blocked` (with a `kind`: permission, question,
auth), `done`, `error`, with an `app`, a `title`, a one-line `msg` and `progress`.
Claude Code, Codex, Hermes, Pi and plain shell functions already emit it.

## What Changes

- **The terminal keeps a program status table** (kernel, `terminal/ProgramStatus`):
  OSC 7501 reports are parsed and validated to the spec's limits; records are keyed
  by id (root + `/`-separated children, at most 256 per terminal, least recently
  updated evicted); `clear` removes a subtree; `working`/`blocked`/`idle` records
  drop at a new shell prompt (OSC 133 `A`) and at process exit, `done`/`error`
  stay; RIS empties the table; `OSC 7501 ; ?` is answered. Nothing is parsed or
  copied unless a report arrives.
- **Host terminals carry the table** (local host server and remote hosts): the
  host's session owns it; a frame carries the whole table only when its generation
  differs from what that client was last sent (a new client gets it on attach).
- **An `Agents` sidebar view** lists every terminal pane that has a record, in every
  open project, grouped by project tab (local, or remote with the host and its
  connection mark as the project tab shows it). Groups that need the user sort
  first; within a group: blocked, error, done, working, idle. Child records are
  indented under their pane. A `done`/`error` the user has seen (the terminal tab
  shown while the window has the focus) dims and sorts below unseen ones; the record
  itself stays until the program replaces or clears it. Clicking a row (or Enter)
  brings its project forward, shows its terminal tab and focuses its pane.
- **Needs-you marks**: a project tab and a terminal tab holding a blocked record, or
  an unseen done/error, show the bell mark; `term-next-alert` (Ctrl+Shift+N) visits
  them too.
- **Desktop notification**: a record entering blocked, done or error while the
  window is unfocused goes through the existing terminal alert path
  (`DecideTerminalAlert`, `terminal.alert_when_unfocused`, one per second).

## Non-Goals

- No host-owned AI: the view shows what any program reports (non-ai-product-scope).
- No heartbeat, polling or screen scraping; no agent-specific detection.
- No persistence of records or of "seen" across restarts; host terminals that
  survive a restart resend their table on attach.
- No plugin API for the view in this change.

## Impact

- `src/terminal`: `ProgramStatus.{h,cpp}`, `TerminalSession*`, `TerminalHostWire`.
- `src/server/TerminalTable.cpp`: per-client table generation.
- `src/workspace`: `TerminalPaneState` (serial, cached records, seen mark),
  `services/AgentStatusService`, sidebar registry/coordinator (`SidebarMode::Agents`),
  sidebar list rows (status mark, dimmed), tab marks, `ActionId::AgentsFocus`,
  control `ui`/`invariants`.
- QA: kernel/unit tests, `ProgramStatusParseFuzz`, `flows_agents.py` (local and
  remote), the monkey's terminal source, `surface-extra.toml`.
