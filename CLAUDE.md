# Agent Guide

Purpose: first-stop operating guide for agents working in this repository.

## Quick Scan

- `microide` is a native desktop IDE shell built in C++20 with CMake and SDL3.
- The current priority is speed first, then correctness, then low CPU usage, then low memory. Speed leads because latency is the product; correctness still outranks CPU/memory/clarity, so a fast path that is wrong on a routine input is not a valid solution. See `AGENTS.md` § Priority Order.
- Plugin support is an active expansion phase; keep plugin seams narrow and host-owned.
- `AGENTS.md` owns repo policy, `dev-docs/project/active-work.md` owns current direction, and `dev-docs/project/implementation-guide.md` owns the durable product map.
- Build with `cmake`, test with `ctest`, and use focused `microide_tests` filters for quick validation.
- Prefer explicit ownership, deterministic helpers, and thin coordinators over broad mutable facades.

## Project Context

`microide` is a compact single-window desktop editor and IDE shell. The codebase currently centers on built-in editor, compare, merge, search, git, terminal, and plugin workflows.

### Where things live in `src/workspace/`

`src/workspace` is the largest subsystem (~58% of the tree). It is split by what a
file *is*, first match wins — subsystem beats role, role beats catch-all:

| directory | holds |
| --- | --- |
| `shell/` | `WorkspaceShell` + its companion TUs (the thin orchestrator and its per-area entry points) |
| `render/` | every `WorkspaceShellRender*` TU, `RenderViewModelBuilder`, and the other view-model-only paint units (`DebugPaneRender`, the hover TUs) |
| `coordinators/` | `Workspace*Coordinator*` — including a coordinator's continuation TUs |
| `services/` | `*Service` host-owned service boundaries |
| `registries/` | `*Registry` contribution/lookup tables |
| `actions/` | `ActionId` types, requests, executors, dispatch |
| `state/` | `Workspace*State` models |
| `assist/`, `lsp/`, `debug/`, `git/`, `markdown/`, `persistence/`, `control/` | subsystem-owned clients, protocols, models, and presentation |
| top level | shared workspace vocabulary every bucket includes (`WorkspaceContext`, `WorkspaceLayout`, `WorkspaceUiText`, `FileUri`, …) |

Put a new file in the directory that matches what it is. The architecture lint
iterates `src/workspace` **recursively** and selects files by filename, so a
correctly-named file is covered wherever it sits — but a rule that names an
explicit path must be repointed when a file moves, and `RequireRuleTarget` /
`ReadRuleTarget` will hard-fail the run if you forget rather than going quietly
green. Use those helpers for any new path-named rule.

## Source Of Truth

When guidance conflicts, use this order:

1. `AGENTS.md`
2. `openspec/specs/` — authoritative product contracts (vision, diff/merge, performance budgets)
3. `dev-docs/project/active-work.md`
4. `dev-docs/project/implementation-guide.md`
5. Focused subsystem docs in `dev-docs/`
6. The handbook under `guidelines/`

The list above orders *durable contracts* (specs over docs). It is not a recency
order: `dev-docs/project/active-work.md` is the single source of truth for the
**current shipped baseline and active priority stack**, so for "what is true /
what to do right now" decisions it supersedes the forward-looking material in
`openspec/specs/` and the roadmap. Consult active-work.md first when a spec or
roadmap entry describes intended rather than shipped state.

## Agent Best Practices

- Start by narrowing the problem with fast repo inspection. Prefer `rg`, `rg --files`, `sed -n`, `git show`, and targeted reads over broad dumps.
- Match the repo's design direction instead of preserving stale boundaries. Broad refactors are acceptable when they improve correctness or subsystem ownership.
- Keep rendering host-owned. Plugins should contribute data, commands, providers, or structured requests, not raw shell internals.
- Avoid growing `WorkspaceShell` as a catch-all object. If work wants shell access, look for or add a narrower registry, coordinator, or service boundary.
- Prefer RAII, explicit ownership, and value semantics. Reach for inheritance only when there is a durable polymorphic boundary; otherwise prefer plain types, composition, and focused helpers.
- Keep deterministic logic out of SDL event glue and paint code when possible. Thin orchestration layers are easier to test and safer to refactor.
- Avoid hidden coupling through mutable global state, shared singleton-style services, or broad friend access.
- Cleanup passes (duplication, smells, dead code, god classes) follow `AGENTS.md` § Cleanup Passes: start from `known-tech-debt.md`, check `tools/refactor-churn.py` for oscillation, and encode every settled direction as a ratcheting architecture rule in the same change.
- Treat performance-sensitive work as measurable engineering. Use `dev-docs/performance/startup-tracing.md` and `dev-docs/performance/runtime-profiling.md` instead of guessing.
- Do not write comments in source code. Make the code say it through names, types and small functions; put the why in the commit message or `dev-docs/`. The only comments allowed are tool directives: `NOLINT`, `IWYU pragma`, and the perf harness's `perf-measure-builds-input:` / `perf-measure-waits-on-clock:` exemptions. `CheckNoCommentsInSources` (generated tables and `tests/fixtures` data are exempt).

## Development Workflow

Full guide, with the reasoning behind each lane: `dev-docs/project/development-workflow.md`.

```bash
cmake -S . -B build && cmake --build build -j8          # configure + full build
# inner loop: the two test binaries only, and only their shards
cmake --build build --target microide_tests microide_kernel_tests -j8
ctest --test-dir build -R _tests_shard --output-on-failure -j$(nproc)
./build/microide/microide_tests "WorkspaceShell/EditorDirty"   # focused filters (substrings)
python3 tools/check-changed.py [--filter WORD]   # after an edit: clang, scanners, rules, tests, side by side
```

- Two test binaries: `microide_kernel_tests` (the SDL-free kernel: util, platform,
  project, compare, persistence, terminal; links `microide_kernel` alone) and
  `microide_tests`. A kernel test that needs SDL or the shell moves to
  `microide_tests`. `-R microide_tests_shard` alone skips every kernel test.
- A plain `ctest` after the narrow build runs STALE perf/probe binaries and reports
  green. Before concluding anything: `tools/run-checks.sh tests`, which builds every
  target ctest invokes. ccache and ld.lld are used automatically when installed.
- `tools/run-checks.sh <lane>` tees to `/tmp/microide-<lane>.log` (or
  `$MICROIDE_LOG_DIR`); read the log instead of rerunning. Lanes: `tests`, `asan`
  (address and undefined behavior in one build), `tsan`, `perf-tests` (arms the allocation counters and runs the perf
  harness's own ctests -- run after touching a render, view-model or presentation hot
  path), `mobile-tests` (the phone bridge's tests on Linux -- run after touching the
  terminal or remote kernel), `local` (`tests` + `mobile-tests` + `perf-tests`: run it
  before handing over a sha), `perf-canary` (proves the perf gate
  can fail), `clang-build` (second compiler, warnings as errors -- run after adding a
  source to a curated target list), `hardened` (`_GLIBCXX_ASSERTIONS`), `tidy`, `qa`
  (GUI QA on Xvfb with the redraw verifier -- run after touching damage, redraw,
  hover, focus or paint), `qa-asan`, `qa-remote`, `qa-wayland`, `qa-scale`,
  `wake-race`, `mutation` (every mutant of the soak's oracles killed: `tools/qa/mutation-test.sh`,
  `--only <Class.method>` for one function), `all`. `tools/check-invariants-bite.sh` proves every recorded negative
  control still fails its check.
- Sanitizer and fuzz recipes (presets, `setarch -R` for TSan, LSan/TSan
  suppressions, fuzz corpora) are in the full guide.
- The QA monkey runs continuously on the dev PC: `tools/soak/soak.py run` (a
  `systemd --user` unit) follows `main`, and `tools/soak/soak.py status` / `report`
  read its findings ledger (`build/soak`, a `FINDING.md` per finding); `soak.py
  health` says whether every cell runs and what the soak does not reach (the
  surface's gap list, the source coverage: `soak.py coverage`).
  `tools/soak/AGENT.md` is the brief for fixing what it finds -- for a finding
  no replay reproduces, from its `rr` recording (`soak.py hunt SIG` makes one).
  The app's QA hooks (`invariants`, `crash-points`, the crash backtrace and
  stall watchdog) are in `dev-docs/control/control-channel.md`.
- Configuring writes `build/compile_commands.json`, so clangd (the LSP tool) answers
  definitions, references and callers across the tree; prefer it to a text search for
  "who uses this". `tools/compiler-check.py [--with gcc-13] FILE...` says what
  clang-build would, or the older gcc that CI builds with (the `gcc-13` lane).
- The sessions share the computer: a lane takes one of its two places and half the
  cores, and says whom it waits for; a landing takes both, one lane at a time. Run any other heavy
  command as `tools/with-place.py COMMAND`.
- A red lane ends with what failed and the log line (`tools/failure-summary.py LOG`).
- Tests are deterministic: wait for a condition or inject the clock, never sleep.
  `tools/fixed-wait-check.py`; `guidelines/testing.md` § Cross-Thread And Timing.
- Performance work: `dev-docs/performance/perf-harness.md`, then the startup/runtime
  tracing docs.

## Architecture Stance

- Correctness beats compatibility unless compatibility is explicitly required.
- Plugin expansion should tighten host boundaries, not widen ad hoc shell access.
- Rendering, redraw policy, layout, and shell chrome remain host-owned.
- External tools and OS integration should stay behind narrow services in `src/project/*`, `src/platform/*`, or similarly focused modules.
- Coordinators should translate input or intent into state changes and service calls; they should not become long-lived ownership sinks.
- If a subsystem boundary is wrong, fix the boundary rather than adding a compatibility shim around it.

## Hard Architectural Invariants

Do not reintroduce what these rules removed. Each names the check in
`tests/ArchitectureInvariantsTests.cpp` / `tests/architecture/` that hard-fails it
(fixtures both ways in `tests/architecture/ArchitectureRuleFixtures.cpp`), or says it
is reviewer-enforced. The reasoning behind each -- the bug that made it a rule -- is
in `dev-docs/project/architecture-invariants.md`; read it before relaxing one. A new
lint needs fixtures both ways and a loud missing-target guard (`RequireRuleTarget` /
`ReadRuleTarget`); see `dev-docs/project/validation-traps.md`.

Shell and coordinators
- Coordinator constructors take service interfaces, never `WorkspaceShell&`/`*`. `CheckCoordinatorShellConstructors`
- No `friend` in `src/workspace/*` except the `*TestAccess` backdoor. `CheckWorkspaceFriends`
- The shell is a thin orchestrator: `WorkspaceShell.h` <= 400 and `WorkspaceShell.cpp` <= 600 code lines, `WorkspaceShellMembers.inc` under a cap that ratchets DOWN (read it from the test, never from memory), companion TUs capped at 45. New behavior lands on a service. `CheckShellFileSize`, `CheckWorkspaceShellCompanionTuCount`
- `Make*Service()`/`Make*Coordinator()` results are bound by reference and never captured by value into a lambda. `CheckShellGlueIsBoundByReference`, `CheckFactoryResultsAreNotCapturedByValue`
- No `platform::RunSubprocess` and no synchronous subprocess wait in workspace code; dispatch through `ProjectBackgroundExecutor`. `CheckNoSynchronousSubprocessInWorkspace`, `CheckNoSynchronousSubprocessWaitInWorkspace`
- A git gather (`run_off_shell_thread`) runs on `file_io_.gathers`, never on a file reader: closing or leaving a project cancels that project's gathers without waiting. `CheckGitGathersRunOnTheGatherWorker`
- Closing or leaving a project cancels its file reads and waits for none: a read's `on_worker` step captures values and shared pointers only (no `this`, reference or address; a launcher as `shared_launcher()`), and only a save in flight is waited for. `CheckReadWorkerStepsOwnWhatTheyTouch`
- What a close posts to a worker is a `ClosedContent` (`services/ClosedTabHeapRelease.h`): vectors of the listed buffer-owning types, whose destructors only free memory; never a `TabEntry`, and no listed type may gain a callback, an SDL or font object, a thread, a weak pointer or a reference to a service. `CheckClosedContentHoldsOnlyInertBuffers`
- `project::` git entry points called from `src/workspace` outside the git worker units are counted against a cap that ratchets DOWN; a diff reads git through `git/CompareTabLoad` on the reader thread. `CheckWorkspaceGitCallsRatchetDown`
- Overlays hide through `DismissOverlay` / `HideOverlay(state)`, never a bare `overlay.visible = false`. `CheckOverlayDismissalIsCentralized`
- A coordinator calls the services it uses through a `Services` struct of references, not through one-line `Make*` hooks that only forward to a service; the count of such hooks ratchets DOWN (read the cap from the test). A hook stays only as a test seam a test actually fakes. `CheckFactoryHooksDoNotForwardToServices`
- A hook that asks for a repaint is `request_frame`; no per-surface `request_*_redraw` names. `CheckRedrawHooksAreRequestFrame`
- Only a user action opens an output channel: a service posts its toast with `DetailsAction(channel id)`, never a `show_output_panel` callback; the panel switches to output only in `ShowOutputChannel`. `CheckOnlyUserActionsRevealOutput`
- Responsive shell surfaces (`LayoutModeService`, `StatusBarService`, `SettingsViewService`) stay host-owned and service-backed. Reviewer.

Editor, tabs and panes
- The active editor viewport resolves through `EditorTabService::ActiveViewport()`; no shell- or project-level fallback viewport under any name. `CheckNoFallbackEditorViewportSymbols` (renamed revivals: reviewer)
- `EditorSplitTree`'s leaves are `editor_groups` in order: a TU that reshapes the groups calls a structural tree method; the cap is `kMaxEditorGroups` (8). `CheckEditorGroupsMutateWithTheSplitTree`
- Compare, merge, the find widget and the debug toolbar lay out in the FOCUSED pane (`ActiveTabSurface`), never `layout.editor_surface`. `CheckTabSurfacesLayOutInTheFocusedPane`
- `TextViewport` editing never snapshot-copies `document_->lines`; capture affected ranges only. `CheckTextViewportNoFullDocCopy`
- Filetype detection goes through `TextViewport::language_id()`; the content-reading `DetectFiletype(path, lines)` is reserved for that memo. `CheckViewportFiletypeGoesThroughTheViewportMemo`
- Same-language tabs share one `LanguageContractView` (`WorkspaceLanguageContract::ResolveEditorView`); never an owned view per tab. Perf scenario `settings_change_many_tabs`.
- Single-line inputs use `editor/SingleLineEditor` + `SingleLineKeyHandler`. Reviewer.

Rendering
- Render TUs consume view models from `RenderViewModelBuilder`; they never read `context_.current_project_state` or call `CurrentTextInputSurface`. `CheckRenderSurfaceStateAccess`
- View models own their data: no `OverlayState` in `RenderViewModelBuilder.h`, a `ProjectWorkspaceState*` only in `FrameSurfaceViewModel` / `SidebarSurfaceViewModel`, and no pointers to the shell, coordinators or services. `CheckRenderViewModelsOwnProjectState` (pointers to services: reviewer)
- Render TUs (`WorkspaceShellRender*.cpp` and every `*Paint.cpp`) materialize no strings in hot paths. Compare/merge render TUs keep their `WorkspaceShellRender*` names, paint through the reused scratch rows and truncate through `TruncateLabelView`. `CheckRenderTuDoesNotMaterializeStrings`, `CheckRenderTuDoesNotMaterializeSingleCharOrPrefixStrings`, `CheckCompareMergeRenderUsesScratchRows`
- Frame preparation runs once per frame; `ComputeLayout()` only when the layout is dirty; the idle loop never spins `SDL_PollEvent` at zero delay (`IdleHint`). Reviewer.
- Repaint damage is derived, not requested: a derived surface's `Prepare*Frame` lays out its units (a rect plus a fingerprint of everything that unit paints) and `DerivedDamage::Commit` damages what changed; its paint reads only that prepared snapshot. A change to a derived surface asks for a frame (`RequestPreparedFrame` / a `request_frame` operation), never a rect; a hand-written rect is only for what is not derived yet. Every surface commits every frame, shown or not. Every Chrome unit names its `ChromePainter`; `RenderClip` skips passes only by their prepared extents, and a pass drawing outside its extent is a `pass:` overrun. `CheckDerivedSurfacePaintReadsOnlyItsSnapshot` (body, parameter types, and the shell members it calls); key completeness: the QA redraw verifier, the `*RowDamageFollowsEveryStateTransition` property tests and `ASettledFrameDerivesNoDamage`.
- An editor row is built into an `editor::EditorRowRecord` and drawn from it; the draw reaches no viewport, document, store, service, clock or pointer. In verify mode (`microide_tests`, the QA redraw verifier) a record that changed under an unchanged row key is a finding (`QA-STALE-KEY`). `CheckEditorRowDrawReadsOnlyItsRecord`; key completeness: `RowKeyVerification`.
- Every draw primitive (`render/SurfacePrimitives.h`, `ClipStableLine.h`, `TextRenderer`'s draws) consults `render::ActiveDrawRecorder()` first and records instead of drawing: in verify mode each editor, compare and merge pane's paint runs under a recorder at prep, and a draw that came or went outside the frame's derived damage is a finding. `CheckDrawPrimitivesConsultTheDrawRecorder`; `CheckChangedDrawsAreDamaged`.
- A prepared snapshot read between frames (hover, tooltip, hit tests, cursor, control query) owns its text, names the `shared_ptr` member that keeps it alive, or is read for geometry only; every such `frame_state_` read is classified in `kBetweenFrameReads`. Static text in a snapshot is `util::StaticText`. `CheckBetweenFrameReadsHoldNoBorrowedText`
- A damage unit paints inside a `render::PaintElement` on the rect it reports (one snapping rule, `SnapToDevicePixels`, for clips, fills and damage); text is fitted before drawing, not cut by the scope. A draw outside its element is a recorded overrun (the redraw tests fail on it, the QA verifier logs `QA-OVERRUN`). A `src/workspace` TU that draws names an element; scrolling rows under a pane clip (editor, compare, merge) are the listed exceptions. `CheckWorkspaceDrawingTusPaintInElements`, `CheckSdlDrawCallsStayInTheAllowlist`

Persistence, files and processes
- Workspace state persists through `PersistenceService` + `PersistedRecordReader`/`Writer`; no hand-rolled format, no direct file I/O elsewhere, no legacy persistence symbols. `CheckPersistenceFileIoBoundary`, `CheckNoLegacyPersistenceSymbols`
- Every descriptor-creating call requests close-on-exec on the call itself (`SOCK_CLOEXEC`/`O_CLOEXEC`/`IN_CLOEXEC`); no plain `accept(`. `CheckDescriptorCreationIsCloseOnExec`
- Write/start APIs whose dropped result is a silent failure are `[[nodiscard]]`; a deliberate discard is an explicit `(void)`. Reviewer.
- `FileWriteGate::WriteText` captures a post-write signature only on `Signature::Capture` (the editor's save). Reviewer.
- Git availability is three states (`GitAvailability{Unknown, Repository, NotARepository}`), never a bool. Reviewer.
- A remote project's mirror never runs on the shell thread: the engine's queue loads the table (`LoadStore`), is its one writer (`PutEntry` / `EraseEntry`, a copy of the entry in between), and holds `mutex_` over no file, host, queue or callback call. `CheckRemoteProjectLoadsItsMirrorOnTheEngine`, `CheckMirrorEngineHoldsItsMutexOverNoBlockingWork`
- Notes sync reaches the hub only through `NotesSyncLink`'s worker: `NotesSyncService` is built from operations and names no shell, engine, store, workspace or session, and the link holds its `mutex_` over no session, engine, file or callback call. `CheckNotesSyncServiceReachesSyncOnlyThroughItsLink`, `CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork`
- The units that run on workers (the notes kernel in `src/project`, the sync link and engine, the mirror units, the host session and connection, the local tree ops) are handed what the environment decides and read none of it: no `NotesRoot()`, `getenv`, `SystemTrashFolder`, `MoveToTrash`, `LocateServerBinaries` or `FlagEnabled` there beyond the listed resolves. A `Trash` tree op carries its trash folder (`project::MoveToTrash`, built on the shell thread). `CheckWorkerRunUnitsReadNoEnvironment` (worker lambdas in `src/workspace`: reviewer)
- A trace or QA flag (`MICROIDE_TRACE_*`, `MICROIDE_QA_*_DRY_RUN`, `MICROIDE_QA_VERIFY_REDRAW`) is a value of `util/TraceFlags.h`, read once before `main`; no `PerformanceTrace::FlagEnabled` call anywhere else. `CheckTraceFlagsAreReadAtStartup`
- The phone's JNI layer (`src/mobile/Jni*`) never makes a JNI call with an exception pending: a call that can throw is wrapped in `Checked(env, ...)`, followed by `Failed(env)`, or returned at once. Text crosses the bridge's C API as a `MiText` (bytes and a length), never as a C string, so a U+0000 that was typed or pasted cuts nothing: no `const char*` parameter in `MobileBridge.h`, no `c_str()` in the JNI layer. `CheckJniCallsThatCanThrowAreChecked`, `CheckJniHandsTextOverWithItsLength`
- Numeric tokens parse through `util/Parse.h`; no `try`/`catch` around `std::sto*`. `CheckThrowingStoParsers`
- LSP `didOpen`/`didChange` are never sent synchronously on the tab-activation path. `CheckLspDidOpenIsNonBlocking`

Plugins
- `lua_State*` and Lua headers stay behind `plugin/LuaRuntime` (sole exemption: `SyntaxDefinitionLoader.cpp`'s sandbox); no `src/plugin/*.cpp` over 800 lines. `CheckLuaStaysBehindPluginBoundary`, `CheckPluginTranslationUnitSize`
- Lua errors never `longjmp` over live C++ destructors: no `luaL_error` in `src/plugin`; raise with `lua_error_util::PushMessage` then `lua_error` after every non-trivial local is gone; rerun `tools/audit-lua-longjmp.py` after touching raise paths. `CheckPluginLuaErrorDoesNotLongjmpOverCppLocals`
- Project reactivation refreshes plugin surfaces, never reloads plugins; reload/shutdown drains async process workers first. `CheckReactivationDoesNotReloadPlugins` (the drain: reviewer)

User-visible text
- Bool settings read with a literal key are declared in `WorkspaceSettingsRegistry`. `CheckSettingsReadAreRegistered`
- Key-hint lists join through `AppendHintSegment`/`JoinHintSegments` (`kFactSeparator`, `" · "`); a path's levels join on `kHierarchySeparator` (`›`) and a direction on `kDirectionArrow` (`→`); no literal joins on `" | "` or `" -> "`. `CheckHintSegmentsUseTheSharedSeparator`
- The two sides of a conflict, merge or compare are **Local** and **Remote** in every user-visible string; "Host" names the remote machine. `CheckSideNamesAreLocalAndRemote`

Design system (vocabulary and component catalog: `guidelines/ui-shell.md` § Design system)
- UI sizes are the tokens of `workspace/UiMetrics.h`, or expressions of them; a named literal size elsewhere in `src/workspace` counts against a cap that ratchets DOWN (read it from the test). `CheckChromeSizeConstantsRatchetDown`
- A spacing written inline is a gap token or a sum of them; an inline `8`, `12`, `14`, `16` or `18` operand in `src/workspace` counts against a cap that ratchets DOWN (read it from the test). `CheckInlineSpacingRatchetsDown`
- Colours are `render::Theme` roles, and a state colour is a tone through `render/TonePaint.h`; `SDL_Color` literals in `src/workspace` are capped. `CheckChromeColorLiteralsRatchetDown`
- A mark is a drawn glyph, never a typed character: none of `◆ ◐ ● ○ ◌ ✓ ✕ × ■ ▸ ▾ ⌄ ⌃ ‹ ↑ ↓ ⋯ ⇅` in a `src/workspace` string literal (exempt: `control/` protocol text, `WindowTitleText.h`). `CheckMarksAreDrawnNotTyped`
- A text action is the one filled primary of its surface (`DrawPrimaryAction`) or a plain text action (`DrawTextAction`), a toggle shows "on" as a neutral fill (`DrawTextToggle`), and nothing is a bordered box: the bordered style is deleted and no site may draw one again. `CheckNoBorderedButtons`
- A tab or panel header's actions are `ToolbarItem`s that `LayoutToolbar` places, ranks and overflows, and `PaintToolbar` paints; a header type holds no rect of its own beyond its row, status, title and back. `CheckHeaderActionsUseToolbarLayout`
- The 2 px accent bar marks the selected one of a set and nothing else; a neutral dot is unsaved, an accent dot wants attention; a position reads "N of M". Reviewer.

Durable contracts: `openspec/specs/workspace-architecture/spec.md`,
`persisted-state-format/spec.md`, `shared-edit-primitives/spec.md`; update them in the
same change when an invariant moves.

## Validation Expectations

- Every meaningful bug fix should add or tighten regression coverage.
- Run targeted builds and tests for the changed area before considering work complete.
- Run sanitizer presets for memory/thread-sensitive changes and keep ASAN/UBSAN/TSAN clean.
- Extend and execute relevant fuzz targets when touching persistence and parser pipelines.
- Keep redraw comparison tests serial under SDL dummy video when they share global SDL state.
- Use focused fixtures for git, search, compare, merge, terminal, and plugin-adjacent workflows.
- Run `tools/run-checks.sh qa` after touching damage, redraw, hover, focus or paint code: the redraw verifier (`MICROIDE_QA_VERIFY_REDRAW=1`) compares every partial frame with a full render, so stale paint fails the lane without a reference image. A QA finding lands as a failing-first unit test (`tests/support/RetainedRedraw.h`: `DispatchEvents`, `PaintAndDiffWithFullRepaint`) plus its fix.
- Update docs when a durable architecture decision, workflow, or shipped capability changes.

## Related Docs

- `AGENTS.md`: repo policy, priorities, and iteration loop
- `dev-docs/project/architecture-invariants.md`: each invariant above with the bug that made it a rule
- `dev-docs/project/development-workflow.md`: the full build/test/lane guide, sanitizer and fuzz recipes
- `dev-docs/debugger/dap-integration.md`: debugger/DAP architecture, status, and phased roadmap (shipped on `main` in v2.0.0; Phases 0–10 done)
- `dev-docs/control/control-channel.md`: external control channel for headless/LLM-driven control. Headless entry point: `microide --control [--set <id> <value>]... [--control-spec <file>]` force-starts the channel and mirrors responses/events/applied lines to stdout as JSONL (live AF_UNIX socket + `--control-spec` cold start also supported)
- `dev-docs/project/media-generation.md`: how the showcase screenshots + hero video under `docs/media/` are generated (`tools/capture-media.sh`); regenerate them whenever the UI changes. `tools/release.sh` drives the full release (build → tests → media → signed `.deb`)
- `dev-docs/project/validation-traps.md`: how a green run stops being evidence — stale-binary ctest passes, architecture lints structurally incapable of firing, vacuous fixtures, and the mechanical sweeps (extra warnings, second compiler, hardened stdlib, clone detector, reachability) that found real bugs. Read before trusting a green run or adding a lint rule
- `dev-docs/project/active-work.md`: current shipped baseline and active phases
- `dev-docs/project/implementation-guide.md`: durable product and subsystem map
- `guidelines/architecture.md`: handbook summary of subsystem boundaries
- `guidelines/host-services.md`: service and integration rules
- `guidelines/ui-shell.md`: shell composition and render-path rules
- `guidelines/android-ui.md`: the Android app's design system: colour roles, type roles, size tokens, the control catalogue and its checks
- `guidelines/cpp.md`: C++ ownership and implementation guidance
- `guidelines/plugins.md`: plugin extension rules and boundaries
- `guidelines/performance.md`: profiling and performance expectations
- `guidelines/testing.md`: test strategy and validation loop
