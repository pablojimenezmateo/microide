# Tasks

## 1. Kernel

- [x] 1.1 `terminal/ProgramStatus.{h,cpp}`: parser, table, inheritance. Verify: `ProgramStatusTests` (limits both sides, clear subtree, eviction, inheritance, DropTransient).
- [x] 1.2 `ProgramStatusParseFuzz` + corpus. Verify: builds in the fuzz preset; corpus runs clean.
- [x] 1.3 `TerminalSession`: OSC 7501, `?` reply, OSC 133 A, exit, RIS; atomic generation; snapshot. Verify: session tests (BEL and ST, split reads, prompt, exit, RIS).

## 2. Host terminals

- [x] 2.1 Wire field + codec; `CaptureForHost(known_generation)`; mirror apply. Verify: `TerminalHostWire` round trip; wire fuzz still clean.
- [x] 2.2 Per-client generation in `TerminalHostFrameBuilder`; attach sends the table. Verify: `ProgramStatus/EachClientIsSentTheTableItLacks`, `ProgramStatus/HostCarriesTheTableOncePerChange` (late attach), `RemoteTerminal` end to end.

## 3. Workspace

- [x] 3.1 Pane serial, cache, seen mark; drain refresh + fingerprint. Verify: settled tick rebuilds nothing.
- [x] 3.2 `AgentStatusService` roster, needs-you flags, rows. Verify: ordering/grouping/seen unit tests.
- [x] 3.3 `SidebarMode::Agents`, rows with mark/dimmed through the derived list. Verify: `RetainedRedraw` partial-vs-full on a state change.
- [x] 3.4 `ActionId::AgentsFocus`; NextAlert; tab marks; notifications. Verify: activation and stale-serial tests; alert de-duplication test.
- [x] 3.5 Control `ui.agents` + `invariants`. Verify: invariants test with a corrupted roster fails.

## 4. QA and soak

- [x] 4.1 `flows_agents.py` (local) + remote scenario. Verify: qa and qa-remote lanes.
- [x] 4.2 Monkey terminal source reports; `surface-extra.toml`. Verify: soak `surface` lists the view; a private soak run reaches it.

## 5. Docs and lanes

- [x] 5.1 Specs (`remote-terminal` outward signals), implementation guide, active work, control-channel doc.
- [x] 5.2 tests, clang-build, qa, perf-tests, asan lanes green. -- 2026-12-08: asan at 2a79282e5; tests, clang-build, qa (241/241, monkey seed 1 clean) and perf-tests at fddecd4e5. On this box the qa lane ran with `MQA_ALLOW_MISSING_TOOLS=1`: `lsp-typescript` and `lsp-csharp` skip, their language servers are not installed here.
