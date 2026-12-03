# Design

## Context

OSC handling lives in `TerminalSession::HandleOscSequenceLocked` (session mutex
held). The UI thread drains every pane of every open project once per terminal
tick in `WorkspaceShell::ConsumeTerminalSessionUpdates` (bells, OSC 9/777, OSC 52,
host requests). Host terminals (the local host server and remote hosts) run the
pty and the parser in `src/server/TerminalTable`; clients mirror frames
(`TerminalHostFrame`), and one pty may have several clients. The sidebar's
host-owned item views (Host, Changed on Host, Conflicts) paint through the derived
`SidebarList` surface from `plugin::PluginHost::SidebarItem` rows.

## Goals / Non-Goals

Goals: correct to the OSC 7501 spec (limits, lifetime, clear, inheritance, query);
zero cost when no program reports (no allocation, no copy, no rebuild); a report
reaches the view within one terminal tick, local or remote; one place decides
"needs you" so the view, the tab marks, next-alert and notifications agree.

Non-goals: see proposal.

## Decisions

### D1. Kernel table, owned by the session

`terminal/ProgramStatus.h` (SDL-free, `microide_kernel`):

- `ParseProgramStatus(payload) -> ProgramStatusCommand` = `Query | Report | Clear |
  Ignored`. Pure; validates every spec limit (sequence 4096, key 16, `msg` 2732/2048,
  `title` 256/192, `app` 1-32 of `[A-Za-z0-9_.+-]`, id 128 / segment 32 / depth 8);
  a broken limit, bad base64 or a decoded control character drops the whole report;
  a malformed pair is skipped; unknown keys ignored; last repeat wins.
- `ProgramStatusTable`: records sorted by id (binary search; at most 256), each
  with a table-local `serial` stamped on every accepted report. `Apply` replaces a
  record whole; `Clear(id)` removes the id and its descendants (no id: all);
  `DropTransient()` removes working/blocked/idle; `Reset()` (RIS) removes all; the
  least recently updated record is evicted at 257. `generation()` counts changes.
  `EffectiveApp(index)` walks ancestors for `app` inheritance.

The session holds a table under its mutex and mirrors its generation in an
`std::atomic<std::uint64_t>`, so the UI's per-tick check is one relaxed load per
pane; `ProgramStatusSnapshot()` copies under the lock only when that changed.

Hooks: OSC 7501 (`?` answered `ESC ] 7501 ; ? ST`), OSC 133 `A` and child exit
(`DropTransient`), RIS (`Reset`). `idle` is dropped at a prompt too: the spec
allows it, and an agent that exited to the shell is not idle any more.

### D2. Host terminals send the table, per client, when it changed

`TerminalHostFrame::program_status`: `optional<vector<ProgramStatusRecord>>`
(whole table; a few hundred bytes). `CaptureForHost` takes the generation the
client last received and copies the table only when it differs; `TerminalTable`'s
`Client` keeps that generation (0 on attach, so a new or reattaching client always
gets the current table). A client mirror replaces its table from the frame and
bumps its own generation. Client and server upgrade in lockstep; the frame's
optional-field mask gains one bit.

### D3. Pane serial, cached records, seen mark

`TerminalPaneState` gains `serial` (from a counter in `WorkspaceContext`, unique for
the app's life, never reused), the cached `program_status` copy, the generation it
was copied at, and `seen_serial`: the highest record serial shown to the user. A
pane's records are seen when its terminal tab is on screen in the front project and
the window has the focus; then `seen_serial` = the table's newest serial. A done or
error record with `serial <= seen_serial` is "seen".

Why serial, not pointer or index: rows survive tab moves, pane splits and project
switches; a click resolves the serial to (project, tab, pane) by a scan at click
time only.

### D4. `AgentStatusService`: one roster, rebuilt only when its inputs change

The drain loop already visits every pane each tick. For each, it (a) refreshes the
cache when the session's generation moved, recording entries into blocked / done /
error for the notification, and (b) folds `(project index, remote?, tab, pane
serial, cache generation, seen_serial)` of panes with records into a fingerprint.
After the drain, when the fingerprint differs from the last one, the service
rebuilds its roster: groups (project, local/remote, host, connection stage), each
pane's rows sorted by urgency, children under them, and per-project / per-tab
"needs you" flags. Otherwise nothing is touched. A pane with no records costs one
atomic load per tick.

`NeedsYou(record)` = blocked, or (done | error) and not seen. The roster's flags are
what the tab marks, `NextAlert`, the view's ordering and the `invariants` check
read, so they cannot disagree.

### D5. The view: a host-owned item view on the derived sidebar list

`SidebarMode::Agents` ("agents", "Agents") joins `UsesPluginItemSurface` /
`IsHostOwnedItemView`. Rows come from the service through the coordinator's
`host_view_rows` hook. `SidebarItem` gains a host-only `mark` (none, idle, working,
blocked, done, error, remote) and `dimmed`; `SidebarListRow` carries them;
`PrepareSidebarListFrame` folds them into the row fingerprint, and
`PaintSidebarList` draws a status dot (blocked: accent-warning, error: deleted,
done: added, working: accent, idle: muted) and the dimmed text color. A remote group
row draws the project tab's remote corner mark in its connection stage color and
the `· host` secondary text. Group rows collapse (`toggle_host_view_row`).

Row text: pane row = `title` or `app` (inherited) or the terminal's label; detail =
the state (`needs permission` / `has a question` / `needs auth` / `blocked`,
`working 42%`, `done`, `error`, `idle`) and the decoded `msg`. Strings are built at
roster rebuild, not per frame.

Activation: `ActionId::AgentsFocus` (`agents-focus <serial>`, hidden from the
palette) resolves the serial, switches project if needed
(`SwitchProject`), `ActivateTerminalTab`, sets `active_pane`, shows the panel and
focuses it. A stale serial (pane closed since) rejects with "That terminal is gone".

### D6. Marks, next-alert, notifications

`ProjectTabBadgeStyle`/`VisibleStripTab::bell_mark` and `BottomPanelTabModel::bell`
OR in the roster's needs-you flags. `TerminalPanelService::NextAlert` visits a tab
with `has_unseen_bell` or roster needs-you. A record entering blocked, done or error
(a new serial whose state differs from the cached one under the same id) goes
through `DecideTerminalAlert` as a notification (title `<app> needs you` /
`finished` / `failed`, body `msg`); when the same pane also delivered OSC 9/777 in
that tick, one alert is posted, not two.

### D7. QA and soak

- Kernel tests: every limit both sides, clear subtree, eviction order, inheritance,
  DropTransient, the query reply; `ProgramStatusParseFuzz` with a corpus.
- Session tests: OSC 7501 split across reads, BEL and ST terminators, OSC 133 A,
  exit, RIS; host round trip through `TerminalTable` with two clients and a late
  attach.
- Workspace tests: roster order, grouping, seen/dim, fingerprint stability (a
  settled tick rebuilds nothing), stale serial activation, `RetainedRedraw`
  partial-vs-full for a row's state change.
- Control: `ui` gains `agents` (groups, rows with serial, state, seen, remote);
  `invariants` checks every row resolves to a live pane, the marks equal the
  roster's flags, and no pane with records is missing.
- `tools/qa/flows_agents.py`: local (two projects, two tabs, children, clear,
  prompt drop, exit drop, seen dim, click focus, malformed ignored) and a remote
  scenario in the remote lane (the remote mark, a host terminal's table after
  reattach).
- Monkey `terminal` source: valid, child, clear, malformed, over-limit and rapid
  reports; the agents view is in the `surface` inventory so the view source reaches
  it; `surface-extra.toml` lists "terminal program status (OSC 7501)".

## Risks

- Double notification from agents emitting OSC 9 and OSC 7501 in different ticks:
  bounded by the one-per-second admission.
- A program that never clears `done` keeps a dimmed row: by design (spec lifetime).
