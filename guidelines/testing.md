# Testing Guide

Purpose: define the durable testing strategy and minimum validation expectations for `microide`.

## Quick Scan

- Test behavior and ownership boundaries, not incidental implementation details.
- Every meaningful bug fix should add or tighten regression coverage.
- Use the existing CMake and CTest flow; the primary automated binary is `microide_tests`.
- Prefer focused subsystem tests and fixtures over broad end-to-end-style harnesses.
- Redraw-sensitive tests that share SDL global state should stay serial under SDL dummy video.

## Test Stack

- Build and register tests through CMake.
- Run the full suite with `ctest --test-dir build --output-on-failure`.
- Run focused coverage with `./build/microide/microide_tests <filter>`.
- Keep fixtures and test support under `tests/`.

Useful commands:

```bash
cmake -S . -B build
cmake --build build -j8
ctest --test-dir build --output-on-failure
./build/microide/microide_tests TextViewport
```

Logging wrapper (tees build+test output to `/tmp/microide-<target>.log` so results
can be read back without rerunning — prefer this for full suite and sanitizer runs):

```bash
tools/run-checks.sh tests   # -> /tmp/microide-tests.log
tools/run-checks.sh asan    # -> /tmp/microide-asan.log (address and undefined behavior)
tools/run-checks.sh tsan    # -> /tmp/microide-tsan.log
tools/run-checks.sh perf-tests  # -> /tmp/microide-perf-tests.log (allocation counting armed)
tools/run-checks.sh perf-canary # -> /tmp/microide-perf-canary.log (proves the perf gate can fail)
tools/run-checks.sh clang-build # -> /tmp/microide-clang-build.log (2nd compiler, warnings-as-errors)
tools/run-checks.sh all
```

`clang-build` is the only lane that compiles the whole tree with clang and the only
one that sets `MICROIDE_WARNINGS_AS_ERRORS=ON`. Everything else uses GCC — the
sanitizer presets set no compiler — and `coverage` builds only `microide_tests`,
so `src/app/main.cpp`, `microide_perf` and the three bench binaries had a single
compiler between them. Run it after touching anything the default flow does not
build, and after adding a source to a curated target list.

`perf-canary` answers the question the rest of the perf lane cannot: *if the
product got slower, would the harness say so?* It runs `perf_gate_canary` clean
(must pass) and again inflated 4x (must **fail**), and reports loudly if the
inflated run passes — that would mean every baseline in `tests/perf/baselines/` is
unenforced. `PerfBaselineTests` covers the comparison arithmetic with hand-written
numbers; this covers the pipeline that feeds it. Same reasoning as the
positive-control fixtures on the architecture lint: a check that can only go green
is not evidence. See `dev-docs/project/validation-traps.md`.

The default `tests` target leaves `MICROIDE_PERF_HARNESS_BUILD` OFF, which is what
arms the counting `operator new`/`delete`. Every `#if MICROIDE_PERF_HARNESS_BUILD`
assertion — all of `PluginPresentationAllocationTests` and
`EditorRenderViewModelAllocationTests`, plus parts of `TextViewportTests` — therefore
compiles to nothing there. Run `perf-tests` after touching a render, view-model, or
presentation hot path, or those "must not allocate" contracts go unchecked.

After a run, read `/tmp/microide-<target>.log` instead of rebuilding and rerunning.

Sanitizer and fuzzing commands:

```bash
cmake --preset microide-asan && cmake --build build/microide-asan -j8 && ctest --test-dir build/microide-asan --output-on-failure
cmake --preset microide-tsan && cmake --build build/microide-tsan -j8
# No sudo: setarch -R clears ASLR for this process only. `sudo sysctl
# vm.mmap_rnd_bits=28` is the machine-wide fallback if personality() is blocked.
setarch -R env TSAN_OPTIONS=suppressions=tests/tsan.supp \
  ctest --test-dir build/microide-tsan --output-on-failure
cmake -S . -B build/microide-fuzz -DMICROIDE_FUZZ=ON -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build/microide-fuzz -j8
./build/microide-fuzz/microide/PersistedRecordReaderFuzz -max_total_time=60 tests/fuzz/corpora/PersistedRecordReaderFuzz
```

## Coverage Expectations

Add or update tests when work changes:

- editor model behavior
- compare or merge behavior
- project search, indexing, or file operations
- git integration and parser behavior
- terminal session behavior
- plugin lifecycle, registries, or plugin-facing contracts
- redraw invalidation or shell interaction behavior

Prefer the smallest harness that proves the behavior while still exercising the real boundary that is at risk.

## Fixture Strategy

- Use focused committed fixtures for git, search, compare, merge, syntax, and large-file scenarios.
- Keep fixtures explicit and scenario-specific.
- Extend `tests/fixtures/` or `tests/TestSupport.*` when the same setup will be reused.
- Regenerate fixture corpora through documented scripts such as `tests/generate_fixtures.py` instead of hand-editing generated manifests.

## Cross-Thread And Timing

Tests that exercise background-thread work (file watchers, PTY/terminal, subprocess,
DAP/LSP clients, `ProjectBackgroundExecutor`/`TaskExecutor`, project search, the control
socket) must not assert state immediately after a fixed `std::this_thread::sleep_for`.
A single check after a fixed wait races the background thread and goes intermittently
red on otherwise-correct code.

- **Poll a condition until a bounded deadline.** Repeatedly drain/check inside a
  `while (steady_clock::now() < deadline)` loop with a short sleep between iterations.
  Reuse the existing helpers (`WaitFor`, `PollUntil`, `WaitForProjectReload`,
  `WaitForLspReadinessState`, `ExchangeLine`) or follow their shape.
- **Prefer a deterministic signal over any sleep** where one exists — a drained
  callback, a future, a `condition_variable`, or an `std::atomic` flag the background
  thread sets (e.g. the `reader_running` signal in `tests/SubprocessTests.cpp`).
- **Absence assertions** ("must NOT fire / must NOT publish after X") still need a
  bound, and the best one is an event, not a time: send something after it that must
  arrive, wait for that, and assert the first never came.
- **A test never depends on time or load.** It passes or fails the same on an idle
  machine and on one at three times its cores. When a delay is what is tested, inject
  the clock, or set the delay so far out that real time cannot reach it; when a file's
  time must differ, set it (`std::filesystem::last_write_time`). A fixed `sleep_for`,
  a retry or a longer timeout is not a fix.
- **Prove it:** `python3 tools/crowded-run.py [--kernel] FILTER` runs a test hundreds of
  times with all its threads on one CPU. Run it on every test you change for this.
- The fixed waits left from before are recorded per file in `tools/fixed-waits.tsv` and
  only go down (`tools/fixed-wait-check.py`, a ctest). A sleep inside a loop that polls
  a condition is not one of them.
- **A wait has no deadline.** `Await(condition, what)` polls until the condition holds;
  when it never does, the runner's watchdog fails the test and names what was awaited
  (pass a callable for `what` when the description needs the state at that moment). A
  deadline (`WaitUntil`, `WaitFor`, `wait_for`, `wait_until`) is a guess at how slow the
  machine may be. To assert that something does not happen, wait for something that
  must happen after the point where it would have: a marker posted behind it on the
  same queue or stream. The deadline waits left are recorded per file in
  `tools/deadline-waits.tsv` and only go down; a file not listed there has none.
- **Watcher backends share one contract suite** (`tests/FileIndexWatcherContractTests.cpp`,
  TD-2026-07-17-036): behavioral changes to `FileIndexWatcher` belong there, asserted
  through the `project::FileIndex` end state so they hold for every backend. Force the
  poll fallback with `SetForcePollForTesting(true)` + a short `SetPollIntervalForTesting`;
  a new platform backend must pass the suite unchanged.
- **Terminal teardown paths are stress-covered with real PTYs**
  (`tests/TerminalLifecycleStressTests.cpp`, TD-2026-07-17-015). The rest of the suite
  runs placeholder terminals; if you touch backend/session shutdown (Stop, the signal
  ladder, reader-thread lifetime), extend that suite — and remember its assertions only
  bite fully under the sanitizers.

## UI And SDL Caveats

- Tests that initialize SDL should be deterministic under the dummy video driver.
- Redraw comparison tests that share global SDL state should not be parallelized.
- Keep shell tests focused on observable state, action routing, dirty-region behavior, and rendered contracts that the host intends to preserve.
- `WorkspaceShell/ShiftAltClickAddsColumnCarets` exercises Shift+Alt column caret placement in the active editor viewport. It disables sticky-scroll metrics adjustment, resets modifier state, and renders one frame before reading editor metrics so column-hit routing matches `EditorMouseCoordinator`. Avoid local names like `has_line0` / `has_line1` in tests that include SDL headers; X11 macros can shadow them and make boolean checks lie even when caret state is correct.
- `WorkspaceLspClient/DidOpenQueuedBeforeInitializeStillDeliversFullText` starts a Python LSP stub with a delayed `initialize` response. The test polls the marker file for up to five seconds and exits early if the client stops running; slow CI hosts may still need a rerun rather than weakening the assertion.
- `TerminalSession/StopEscalatesToKillForStubbornChild` uses `fork()` and is skipped automatically when the host blocks process creation (common in Cursor agent sandboxes). Run terminal signal tests with full permissions on a normal Linux workstation.

- The component gallery (`ComponentGallery` filter) paints every catalogued chrome
  component and every glyph at 1.0, 1.5 and 2.0 and fails on a draw outside its
  element. Run it with `MICROIDE_LOG_DIR=<dir>` to get the contact sheets
  (`microide-gallery-<scale>.bmp`) and look at them after changing a component's
  paint; see `guidelines/ui-shell.md` § Design system.

## Not Fooling Yourself

A passing check is only evidence if the check could have failed. `dev-docs/project/validation-traps.md`
collects the ways that stopped being true here — a failed build leaving ctest at
100 %, architecture lints that were structurally incapable of firing, fixtures
that passed vacuously after a file move, and the mechanical sweeps
(extra warnings, second compiler, hardened stdlib, clone detector, reachability)
that found real bugs a manual read did not. Read it before trusting a green run
on anything load-bearing, and before adding a lint rule.

## Silent Bugs Get Loud Checks

The defects the QA monkey finds live where no oracle looks. When a bug was silent
-- a release build laid a line out against a stale width, a buffer stayed stale
after an outside edit, a fold reopened itself -- the fix lands with the check that
would have made it loud, not only the regression test:

- an `assert` at the boundary that went wrong (the focus-ring assert in frame prep,
  the wrapped-row cross-check in `TextLayoutCache`). The default build has no
  `NDEBUG`, so the unit suite, the `qa` lane and the soak runner's default job all
  run with assertions on;
- a `*ForTesting` verifier a stateful sweep can call after every step
  (`TextViewport::VerifyDerivedCachesForTesting`);
- an oracle the monkey runs (`tools/qa/monkey_oracles.py`);
- an architecture rule when the mistake is a pattern (`tests/architecture/`).

Each new check gets a negative control that shows it can fail, recorded under
`tools/negative-controls/` and replayed by `tools/check-invariants-bite.sh`
(`dev-docs/project/safety-plan.md` W10).

The soak runner (`tools/soak/soak.py`, a `systemd --user` service) runs the
monkey continuously on the dev PC and hands each finding over as a bundle with a
`FINDING.md`; `tools/soak/AGENT.md` is the fixing loop.

## Validation Loop

For meaningful work:

1. run the focused tests for the changed subsystem
2. run any broader suite needed to protect nearby ownership boundaries
3. update docs if the change altered a durable contract

If a change is hard to test, treat that as a design smell and improve the seam.

When modifying parser or persistence paths, extend at least one relevant fuzz target under
`tests/fuzz/` and add or refresh seed corpus entries under `tests/fuzz/corpora/<target>/`.
