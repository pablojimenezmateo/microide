# Architecture Invariants — the full record

The compact list agents read is `CLAUDE.md` § Hard Architectural Invariants: one
line per rule and the check that enforces it. This file keeps each rule's full
reasoning -- the bug that made it a rule, the earlier lint that passed while blind
-- moved here verbatim on 2026-11-14 from `CLAUDE.md` and from `AGENTS.md`
§ Do-Not-Regress Patterns, which had grown to repeat each other. Most rules are
enforced by `tests/ArchitectureInvariantsTests.cpp` and `tests/architecture/`
(a `Check…` function per rule, with fixtures both ways in
`tests/architecture/ArchitectureRuleFixtures.cpp`); read this before changing or
relaxing one.

## From CLAUDE.md

Several patterns were intentionally removed by the 2026-04-29 `comprehensive-tech-debt-cleanup` change. Do not reintroduce them. The architectural-lint test (`tests/ArchitectureInvariantsTests.cpp`) hard-fails on the load-bearing ones; the policy ones are reviewer-enforced.

- Workspace coordinator constructors take service-interface references, never `WorkspaceShell&` or `WorkspaceShell*`. Services live alongside the shell (`EditorTabService`, `ProjectCatalogService`, `PromptSurfaceService`, `SidebarService`, `CompareMergeService`, `TerminalPanelService`, `PluginRuntimeService`, `PersistenceService`).
- No `friend class`/`friend struct` in `src/workspace/*`, except the sanctioned `WorkspaceShell::TestAccess` backdoor (now declared unconditionally so the shared `microide_core` object library compiles an ODR-identical `WorkspaceShell` for the production and test binaries; the lint exempts friends naming a `*TestAccess` type).
- Numeric token parsing uses `util/Parse.h` (`ParseInt`, `ParseInt64`, `ParseSize`, `ParseFloat`). No `try`/`catch` around `std::sto*`.
- The shell stays a thin orchestrator, bounded by THREE hard-linted caps, not the two that used to be quoted here: `src/workspace/shell/WorkspaceShell.h` ≤ 400 lines, `src/workspace/shell/WorkspaceShell.cpp` ≤ 600 code lines, and `src/workspace/shell/WorkspaceShellMembers.inc` under a ratcheting code-line cap. The header is ~158 lines only because the class's real declaration surface is that `.inc`, included inside the class body — quoting the 400 on its own reads as a bound on the class and is not one (TD-2026-09-13-293a). All three count CODE lines (comments and blanks are free), and the `.inc` cap ratchets DOWN only: read its current number from `tests/ArchitectureInvariantsTests.cpp`, never from memory. New shell-adjacent behavior lands on a service — the `WorkspaceShell*.cpp` companion count is at its ratchet-only cap of 45, so there is no room for another companion TU either.
- Workspace-state persistence (project state, user config, session restore) routes through `PersistenceService` plus `PersistedRecordReader`/`PersistedRecordWriter`. Do not hand-roll a new text format or open these files directly elsewhere.
- Single-line input surfaces consume `editor/SingleLineEditor` plus `editor/SingleLineKeyHandler`.
- The active editor viewport is owned by the active editor tab; resolve it through `EditorTabService::ActiveViewport()`. Do not reintroduce a shell-level or project-level viewport fallback under any name.
- Plugin host stays decomposed; `lua_State*` lives behind `plugin/LuaRuntime` only, and no `src/plugin/*.cpp` translation unit exceeds 800 lines. Production code outside `src/plugin` must not name `lua_State`, include a Lua header, or include a Lua-exposing plugin header (transitively) — enforced by the hard invariant `CheckLuaStaysBehindPluginBoundary`; the outward-facing surfaces (`PluginHost.h`, `PluginThread.h`) stay Lua-free at the type level. Sole exemption: `src/editor/SyntaxDefinitionLoader.cpp`'s self-contained sandbox state.
- Plugin Lua errors never `longjmp` over live C++ destructors. The project links the C build of Lua, so `luaL_error` unwinds the native stack without running C++ destructors. Raise via `lua_error_util::PushMessage` (`src/plugin/LuaError.h`) then `lua_error` only after every `std::string`/`std::vector`/`std::filesystem::path` local has destructed; delegating TUs return `lua_error_util::kPendingError` and let the thin `.inc` wrapper raise; wrappers bind null-host fallbacks by reference (no temporaries). `luaL_error` is banned in `src/plugin` by the hard invariant `CheckPluginLuaErrorDoesNotLongjmpOverCppLocals` (entry-only `luaL_check*` stays allowed). After touching raise paths in `src/plugin`, rerun the AST scope audit `tools/audit-lua-longjmp.py` (verifies no raise-capable Lua call has a live non-trivially-destructible local in scope; see its docstring for setup).
- Render TUs covered by the lint (`WorkspaceShellRenderFrame`, `OverlayPaint`, `WorkspaceShellRenderTextInput`, `WorkspaceShellRenderSidebar`, `WorkspaceShellRenderBottomPanel`, `WorkspaceShellHoverPopup`, `WorkspaceShellHoverTargets`, `DebugPaneRender`) consume view models built by `RenderViewModelBuilder` and do not read `context_.current_project_state` or call `CurrentTextInputSurface(...)`. The debug pane's state-reading geometry/scroll helpers live in `DebugPaneLayout.cpp` (not lint-covered), keeping the render TU view-model-only.
- Repaint damage is derived per frame (openspec `derived-damage`, 2026-11). Before it, every state change named the pixels it changed by hand (`RequestEditorSurfaceRedraw`, `RequestActiveTabRedraw`, ~120 editor-side sites alone), and each surface's prep compared a dozen `painted_*` fields with what it was about to paint. The soak's QA-STALE families were almost all a request some path forgot, and the over-broad ones (an LSP request repainting the window twice, a compare keystroke the whole surface, a click the whole editor) were the cost of being safe. Now a derived surface's `Prepare*Frame` lays out units -- a rect and a fingerprint of everything drawn in it -- and `DerivedDamage::Commit` damages the ones that changed; paint reads only the prepared snapshot (`CheckDerivedSurfacePaintReadsOnlyItsSnapshot`, which also rejects a paint function handed a store or service through its parameters, negative control `paint-handed-a-store`). Changes ask for a frame (`RequestPreparedFrame`), which counts as damage for `EnsureRedraw` fallbacks -- it did not at first, and a click the editor answered with a frame still repainted the whole surface from its button-up fallback. Every surface commits every frame; `DerivedDamage::Reset()` was removed because forgetting the painted tables made the next commit damage nothing. Key completeness is what the redraw verifier and the `*RowDamageFollowsEveryStateTransition` property tests guard; every key gap found so far (a hover card's text, a republished code lens, a gutter that widened under the pane's head, the panel body below its rows, the active tab, the blame card's summary, the project strip's hover, an IME preedit) was a value paint read and no key folded. Since 2026-11-24 the lint follows a migrated paint into every shell member it calls (the blame card's paint was clean and asked the blame service through a helper), the floating cards and the field overlays are `CardPaint` display lists keyed on what they draw, and `RenderClip`'s pass skipping reads prepared extents -- each Chrome unit names the pass that paints it -- instead of a list it assembled from live drag state, with every skippable pass's draws checked against its extent (`render::PaintPassScope`, a `pass:` overrun) whenever overrun recording is on. The check compares device pixels: a draw is inside its pass when its `SnapToDevicePixels` rect lies in the snapped rect of one of the pass's extents, the hull a clip or damage of that extent covers. A draw there cannot differ between frames, because every damage clip is snapped to the same grid, so any clip reaching the draw also touches the extent and runs the pass. The first version allowed a fixed logical pixel of slack instead. That was too strict at fractional scales, where the grid is several logical pixels wide: 53k `pass:editor` sightings were all editor text inside its pane's hull. It was also too loose at whole scales, where a pixel past the extent is a pixel no clip of it repaints.
- An editor row is a record its draw reads, and its key is checked against it (openspec `damage-completeness`, 2026-12). A row's damage key is a hand-enumerated fold of what the row loop reads (`EditorRowUnits`), and the loop read the live viewport: an input the loop used and the key did not name was a row that kept its old pixels, found only when a pixel comparison happened to land on it. The loop now builds an `editor::EditorRowRecord` per row and `DrawEditorRowRecord` draws only that (`CheckEditorRowDrawReadsOnlyItsRecord`); in verify mode prep fingerprints the records through the same builder and reports a record that changed while its key did not (`RowKeyVerification`: a failing test in `microide_tests`, `QA-STALE-KEY` in the QA lanes). Its first run found that no row key folded the theme -- a theme toggle repainted only because the command also asked for a full redraw. A report names the part of the record that changed (`part=`): the row's place, its fills, its runs' positions, colours or characters, its underlines, the gutter, the carets, the trailing text or the blame, so a sighting no replay reproduces still says which input the key misses.
- Draw primitives are recordable, and a changed draw must be damaged (openspec `damage-completeness`, 2026-12). Compare and merge rows had the editor's problem -- a hand-enumerated key next to 1,500 lines of paint -- without a row loop that could be split into a record. Since every SDL draw already goes through five files, `render::DrawRecorder` hooks them: under a recorder a draw is kept (hash, clipped extent) and not drawn, and in verify mode prep runs each pane's paint that way and requires every draw that came or went to lie inside the frame's derived damage (`CheckChangedDrawsAreDamaged`). A primitive that reached SDL without consulting the recorder would be invisible to the check, hence `CheckDrawPrimitivesConsultTheDrawRecorder`. Its negative control: the right side's text dropped from the compare row key was reported in a test whose pixel assertions stayed green.
- A prepared snapshot read between frames owns its text (`CheckBetweenFrameReadsHoldNoBorrowedText`, 2026-12). The frame snapshot used to be read only by the frame that prepared it, so its rows held `string_view`s into the state they were laid out from. The cut-row tooltips (Files, Changes, the shared lists, Outline, the roster) made the hover a reader that runs between frames, and the Files tree's rows still viewed `project::TreeEntry::label`: opening a file rebuilds the tree, the vector reallocates, and the hover that follows before the next frame measured freed memory (ASan and TSan on main, `TestADoubleClickOnAFileGivesTheEditorTheKeyboard`; short names are the ones that dangle, since a long name's heap buffer moves with its entry). Now each snapshot a between-frame reader touches owns its text in a reused buffer with offsets (the tree, like the menus and the sidebar lists before it), holds static text as `util::StaticText` (a consteval constructor, so it can only view static storage), or names the owning handle that keeps its views alive (`git_panel` rows view the `presentation` it holds by `shared_ptr`). What a view points at is decided by an assignment at run time, which a text lint cannot follow, so the rule is a classification: every `frame_state_` field read outside `render/`, and every field a function handed the whole frame reads, is listed in `kBetweenFrameReads` as owning (checked transitively: no `string_view`, `span` or `char*` member down its member types), kept alive by a named `std::shared_ptr` member (checked to exist), or read for geometry only (reviewer: `shortcuts_tab`, whose row text views the shortcuts service but whose between-frame readers take only rects). An unclassified read, a whole frame bound or passed on where its reads cannot be followed, and a classification nothing reads any more all fail. A batch that adds a reader of prepared frame data outside the frame runs the asan lane before it lands.
- A damage unit paints inside its own paint element (openspec `clip-discipline`, 2026-11 .. 12). Elements used to paint with no clip of their own and rely on the frame's damage clip, so whatever one drew past its rect showed in a full frame and was cut in a partial one: the soak's `clip-edge` and `in-clip` stale families (150 - 700 sightings a day in mid-November) were label spills into a tab gap, a fill and a clip rounding one device pixel apart, a wide glyph under a terminal cursor, and text repainted over older text. Now each unit paints inside `render::PaintElement` on the rect its damage unit reports, snapped by `SnapToDevicePixels` (the one rule for clips, fills and damage); text is fitted at layout (`TruncateLabelView`); and with overrun recording on (`PaintAndDiffWithFullRepaint`, the QA verifier's `QA-OVERRUN`) a draw outside the innermost element is reported with the element's name where it happens. Draws reach the recorder because raw `SDL_Render*` calls live only in the primitives (`CheckSdlDrawCallsStayInTheAllowlist`), and a `src/workspace` TU that draws must name an element (`CheckWorkspaceDrawingTusPaintInElements`). The listed exceptions are scrolling rows painted under a pane clip -- editor, compare, merge -- whose first and last rows legitimately leave the surface rect; they are held by their row keys and the `pass:editor` extent. Do not add a draw that depends on the frame clip to stay inside its unit, and do not clip text that should have been fitted.
- Render view models own their data (`CheckRenderViewModelsOwnProjectState`, TD-2026-07-17-084/26): no `OverlayState` in `RenderViewModelBuilder.h`, and a `ProjectWorkspaceState*` only in the two documented escape hatches (`FrameSurfaceViewModel`, `SidebarSurfaceViewModel`). The converted render TUs (Overlay, BottomPanel, TextInput, HoverPopup, HoverTargets, DebugPaneRender) must not name either broad state type — labels/rows are precomposed in the builder (owned `label_storage` blob or frame-stable views), and paint-time state mutation moved to frame prep (overlay scroll clamp, bottom-panel tab-strip fill, `PrepareCommitBodyViewportForFrame`).
- Responsive shell surfaces (`LayoutModeService`, `StatusBarService`, `SettingsViewService`) stay host-owned and service-backed. Menu overflow, status-bar actions, Settings, Keyboard Shortcuts and About route through action/service state and `RenderViewModelBuilder`, not plugin-owned rendering or render-TU product logic.
- No legacy persistence symbols (`WorkspacePersistenceLegacyFormat`, `EncodeSessionNodePath`, `DecodeSessionNodePath`, `ParseUserConfigText`, `ParseProjectConfigText`, `ParseProjectSessionText`, `ParseWorkspaceSessionText`) may appear in `src/`, `tests/`, or `tools/`; the legacy importer path is deleted and must not be revived.
- No `platform::RunSubprocess(...)` calls in workspace `.cpp` units; dispatch through `ProjectBackgroundExecutor` to avoid shell-thread stalls.
- Render translation units must not materialize new strings in hot paths (`std::string(...)`, string `+`/`+=`, `to_string`, or `std::format`/`fmt::format`); compute render text in `RenderViewModelBuilder` instead. The compare/merge surface render TUs are named `WorkspaceShellRenderCompare.cpp` / `WorkspaceShellRenderMerge.cpp` (the `WorkspaceShellRender*` prefix is what pulls them under the lint set); do not rename them back to `*CompareRender`/`*MergeRender` or they silently escape the string, single-char, and structural-gate rules. They render one `editor::DecoratedTextRow` per visible row via reused scratch members (`compare_left/right_scratch_row_`, `merge_incoming/current_scratch_row_`) — never a fresh per-row `DecoratedTextRow` — and truncate hot labels through `TruncateLabelView` (allocation-free fits-case), enforced by `CheckCompareMergeRenderUsesScratchRows` and `CheckRenderTuDoesNotMaterializeSingleCharOrPrefixStrings`.
- Coordinators reach services directly (2026-11-25, TD-456). Every `Make*` factory used to wire the coordinator's `Operations` as hundreds of `[this]` lambdas, and many did nothing but call one method on a shell-owned service (`MakeKeyInputCoordinator` alone had 53). Each was a `std::function` to allocate, a name to keep in sync and a null check at the call site for a hook that was always set, and agents in different passes kept adding new forwards next to coordinators that had already been moved to direct service calls. A coordinator now takes a `Services` struct of references (`KeyInputCoordinator`, the mouse, text-input, path-mutation and lifecycle coordinators are the model) and `CheckFactoryHooksDoNotForwardToServices` counts the remaining one-line forwards against a cap that ratchets DOWN: lower it in the same change that removes some, never raise it. The exceptions are hooks a test fakes to observe behaviour it could not see through the real service (`DebugPaneMouseCoordinator`'s DAP focus hooks, faked by `DebugPaneTests`).
- A repaint hook is `request_frame` (2026-11-25). Under derived damage the per-surface names (`request_window_redraw`, `request_sidebar_redraw`, `request_overlay_redraw`, `request_tab_strip_redraw`, ...) were all wired to `RequestPreparedFrame` and claimed a precision that no longer exists; twenty of them were folded and `CheckRedrawHooksAreRequestFrame` keeps a new one from appearing in `src/workspace`.
- Git reads leave the shell thread, and the count of the ones left ratchets down (2026-11-25, TD-453). `CheckNoSynchronousSubprocessInWorkspace` looks for `platform::RunSubprocess`, so a `project::` git helper that spawns was invisible to it: that is how a blocking `git cat-file` per open diff, per change, reached the shell thread (soak a509a3f35fe0). Opening, reopening, restoring and renaming a diff now read git on the reader thread (`git/CompareTabLoad`: a stand-in tab loads when first shown), and `CheckWorkspaceGitCallsRatchetDown` counts the `project::` git entry points (`ReadGitFileAtCommit`, `CollectGit*`, `RunGit*`, `GitMetadataFor`, `GitStage*`/`GitUnstage*`/`GitDiscard*`) called from `src/workspace` outside the worker units (`git/CompareTabLoad.cpp`, `git/GitOperationService.cpp`, `git/ReviewSessionCoordinator.cpp`, whose calls all run in dispatched work). The count includes the synchronous fallbacks a coordinator built without its async hook still has, and the sidebar's stage/unstage/discard; lower the cap in the change that moves one, never raise it.
- A git gather never waits in a file reader (`CheckGitGathersRunOnTheGatherWorker`, 2026-12-16, soak 7ff52075dc30). `run_off_shell_thread` -- the worktree pick, the commit pick and every review session -- used to post its git work to `file_io_.reads` as a `read_path = false` request, and closing or switching a project flushes that reader (`SettleTabIoBeforeTeardown`): a worktree pick's `git status` per linked tree held project-close for 18.7 s with the window frozen. Gathers now run on `project::BackgroundGatherService` (`file_io_.gathers`, one lazily started worker). Gathers are keyed by project root: closing or leaving a project calls `gathers.Cancel(root)` for that project only (closing project B leaves the Switch Worktree pick loading in project A running, and it delivers), and shutdown calls `CancelAll()`. Neither waits: the gather in flight finishes the one git call it is in, checks its `CancellationToken` before the next one, and its result is dropped (it is never posted, and a result already posted is dropped at the drain, where the token is checked again). What close still waits for is the true file reads and writes. A gather holds the project's launcher by shared ownership (`ProjectLocality::launcher` is a `shared_ptr`; the local launcher is borrowed through `BorrowLauncher`), so a closed remote project's `RemoteProcessLauncher` lives on only until its one in-flight command returns; that command is not killed by the cancel: closing disconnects the session, whose thread drops the connection and fails its client, and the command's wait sees the client gone within one 200 ms poll slice and returns "the connection to the host was lost". Reopening or reconnecting the project waits for none of this; a reconnect makes a new client, which the old command never touches. Shutdown cancels first and then joins the worker, so it too waits for at most one git call.
- Only a user action opens an output channel (openspec `workspace-surfaces-redesign` 2.4, 2026-12). `GitOperationService` called a `show_output_panel` callback on every failed push, pull or fetch, and other services copied it: a background failure took the bottom panel over, switched its tab away from the terminal the user was typing in, and said the same thing a second time next to its toast. A service now posts its notification with `DetailsAction(channel id)` and the user opens the channel from the toast. `CheckOnlyUserActionsRevealOutput` rejects the name `show_output_panel` anywhere in `src/workspace`, lets only `WorkspaceShell::ShowOutputChannel` (`shell/WorkspaceShellOutput.cpp`) switch the panel to an output channel, and lets only the listed user-action sites (a command, a panel tab, the debug console, a listing the user asked for) call it. A new caller is a user action added to that list in the same change, never a service.
- `Make*Service()`/`Make*Coordinator()` return a reference into the shell-owned `ShellGlueCache`; bind with `auto&` or `Type&`, never by value (a value binding copies the whole coordinator — 17 `std::function`s — per call, undoing the caching). Enforced by `CheckShellGlueIsBoundByReference`. Capturing such a local BY VALUE into a lambda is the same copy per hook even when the local is a reference, and is enforced by `CheckFactoryResultsAreNotCapturedByValue` (which matches both spellings — matching only `auto x = …` once left it scanning nothing).
- Write/start APIs whose dropped result is a silent failure carry `[[nodiscard]]` (`WriteTextFileAtomically`, `TextViewport::Save`, `FileWriteGate::WriteText`, both `Start()`s). A deliberate discard is `(void)` plus the reason. New APIs of this shape get the attribute.
- `FileWriteGate::WriteText` takes `Signature::Skip` by default and only captures a post-write signature on `Signature::Capture`. The editor's save is the one caller that wants it; statting for the others (replace-in-project over N files, the plugin file API, the merge rollback) is a stat per file nobody reads.
- `FileWriteGate::WriteText` takes a `WriteExpectation` from every caller: `Anything`, `NoFile` or `Seen` (what the buffer last saw, or its own last write; for replace-in-project and a restored note version, the file as it was read). The gate compares right before it writes, because a save is checked on the shell thread and written later on a worker: a host change pulled in between was replaced here and, its hash being the new base, on the host too, with no conflict. `MirrorWriteGate` compares under the path lock a pull takes, so nothing lands in between. Workspace code therefore never takes `LocalFileWriteGate()` itself (`CheckProjectWritesGoThroughTheWriteGate`): replacing a note with a kept version did, and could overwrite what a notes sync was writing. A local project has no such lock: another program can still write between the comparison and the rename, only in a much shorter time. A refused save is `ChangedUnseenError`: the buffer stays dirty and the changed-on-disk banner shows.
- The shell thread never waits on a mirror (2026-12-09). A remote project's mirror of a 120,000-file tree is an 18 MB state file and a 120,000-entry table. `RemoteProject::Open` read and decoded it, swept the tree and re-hashed the pulled hint on the thread that activated the project, and the engine's worker held the mutex the shell reads the engine under while it walked, stat-ed, hashed and saved: switching to a restored remote tab stalled the window for over a second, and again for 0.4 - 0.8 s whenever a sync was running. Now the table is loaded by the engine's queue (`MirrorSyncEngine::LoadStore`; `CheckRemoteProjectLoadsItsMirrorOnTheEngine` fails `store_->Open(` / `store_->Load(` in `RemoteProject.cpp`), and the table has one writer: the queue thread reads it freely, works on a copy of an entry, and writes through `PutEntry` / `EraseEntry`, which hold `mutex_` for the map update alone. `CheckMirrorEngineHoldsItsMutexOverNoBlockingWork` fails any file, host, queue or callback call inside a `mutex_` scope of `MirrorSyncEngine.cpp` and any `store_.Put` / `Erase` / `Adopt` outside one. The table's entries are `const` outside `MirrorStore::Put` / `Erase`, which also keep the tallies and the conflict / blocked / unsent sets, so nothing recounts or rescans the table (first backfill of that tree: 56.8 s -> 9.3 s). Design and numbers: `dev-docs/design/remote-projects.md` § 6.10. A unit the engine runs for part of its execution (`MirrorPusher`) is handed the engine's writer and never writes the table itself; the same check scans it for `store_.Put` / `Erase` / `Adopt`.
- Notes sync runs off the shell thread too (2026-12-19). The notes link owns a session, a workspace, a store and an engine of its own and reaches the hub on its own worker; the shell thread only queues a save and reads the status line, both under the link's `mutex_`. `CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork` fails a session, engine, workspace, file, hub-record, callback or job call inside a `mutex_` scope of `NotesSyncLink.cpp`, and `CheckNotesSyncServiceReachesSyncOnlyThroughItsLink` fails `NotesSyncService` naming the shell, the engine, the store, the workspace or the session, or flushing: it is built from `Operations` and calls `link_->` only. The engine is the remote projects' `MirrorSyncEngine`, so its own mutex rule covers the notes root as it stands.
- Git availability is THREE states (`project::GitAvailability{Unknown, Repository, NotARepository}`), not a bool. The local source never returns `Unknown`; a remote one is unknown until its first `git/metadata`, and rendering that as "not a repository" is a claim about the user's directory. The status bar omits its branch segment until the answer is `Repository`, so neither state claims anything.
- `TextViewport` non-const editing paths must not snapshot-copy `document_->lines`; capture affected ranges only for undo/edit operations.
- Overlay dismissal is centralized: no bare `overlay.visible = false` in `src/workspace/*.cpp` outside `WorkspaceShellOverlay.cpp` (canonical `DismissOverlay`) and `WorkspacePersistenceCoordinatorSessionRestore.cpp` (full-state restore reset). Hide overlays via `WorkspaceShell::DismissOverlay` or the focus-safe `HideOverlay(state)` helper so keyboard focus never strands on a hidden surface (enforced by `CheckOverlayDismissalIsCentralized`).
- Every descriptor-creating call (`socket`, `accept4`, `open`/`openat`, `pipe2`, `inotify_init1`) must request close-on-exec **on the creating call itself** (`SOCK_CLOEXEC` / `O_CLOEXEC` / `IN_CLOEXEC`), never via a follow-up `fcntl(F_SETFD)` — another thread can fork/exec in the window between the two. The editor spawns terminal shells, LSP servers, DAP adapters, git, and plugin tools, so an unflagged descriptor is inherited by all of them; for the control socket that is a containment hole, not just a leak. Enforced by `CheckDescriptorCreationIsCloseOnExec`, which also bans plain `accept(`, code-masks matches (so `open(`/`socket(` inside string literals are not call sites), and fails loudly if it finds no call sites at all rather than passing vacuously. That rule shipped with `openat?` as its `open` pattern — which matches `opena`/`openat` and never plain `open(` — so it passed green while blind; it now carries negative + positive control fixtures in `tests/architecture/ArchitectureRuleFixtures.cpp`, and any new lint should too.
- Every bool setting read in `src/` through `SettingFlagEnabled`/`SettingEnabled`/`SettingOn`/`SettingBoolIsOn` with a literal dotted key must be declared in `WorkspaceSettingsRegistry`. An unregistered key is silent — it reads as its default forever, stays out of the Settings overlay, and is reachable only by hand-editing a config file with a name found in a source comment. Enforced by `CheckSettingsReadAreRegistered` (code-masked, with the same loud-missing-target guard).

- The editor area's panes are ONE structure in two containers: `EditorSplitTree`'s
  leaves are `ProjectWorkspaceState::editor_groups`, in order (leaf ordinal ==
  group index), so every group-indexed cache, the focused index and the pane rects
  all read that correspondence. A site that inserts or erases a group without a
  matching `InsertLeaf`/`RemoveLeaf`/`Reset` leaves a group with no pane rect, and
  nothing reports it — the group is simply never drawn. Enforced per-TU by
  `CheckEditorGroupsMutateWithTheSplitTree` (a TU that reshapes `editor_groups`
  must call a structural tree method; pairing each individual mutation with its
  tree call stays reviewer-enforced). The cap is `kMaxEditorGroups` (8) and it is
  the capacity of every per-pane inline container plus the tree's node budget
  (2N-1), so raising it cannot leave one behind.

- A compare, a merge and the find widget lay out and hit-test in the FOCUSED
  PANE -- `WorkspaceShell::ActiveTabSurface(layout)` (memoized) or
  `FocusedGroupSurface(layout, split, focused)` -- never in `layout.editor_surface`,
  which is the whole editor column. With one group they are the same rect, which is
  how a diff in a split came to paint over every other pane (TD-2026-11-11-439).
  Each pane renders its own front tab, a diff or merge included. Enforced by
  `CheckTabSurfacesLayOutInTheFocusedPane` (no layout entry point of those surfaces
  fed `*.editor_surface`; fixtures both ways).

- The debug step toolbar has one placement, decided in one place:
  `WorkspaceShell::PlaceDebugToolbar(layout)` (`debug/DebugToolbarSurface.cpp`).
  While the debug pane is open the toolbar is the pane's header
  (`ComputeDebugPaneHeaderLayout`: the step buttons, wrapped onto more rows in a
  narrow pane, and under them the line that says why the session paused), and
  nothing floats over the editor. While the pane is closed, or has no area, it
  floats in the focused pane (`ComputeDebugToolbarLayout` on `ActiveTabSurface`),
  under the find widget and the editor banner -- and not over a compare or a merge,
  where it was never painted. Paint, the press, the cursor, the tooltip and the
  control channel all read that one `DebugToolbarPlacement`; before, each computed
  the floating layout itself, and the paint alone left it out over a diff, so the
  buttons were listed and clickable where nothing was drawn. The same
  `CheckTabSurfacesLayOutInTheFocusedPane` enforces it: a call to either layout
  entry point outside `PlaceDebugToolbar` is a violation, the floating one is
  never fed `*.editor_surface`, and the rule fails loudly if the resolver stops
  laying out both (fixtures both ways).

- Key-hint lists join through `AppendHintSegment`/`JoinHintSegments` in `workspace/WorkspaceUiText.h` (separator `kFactSeparator`, `" · "`). Do not re-declare `AppendHintSegment` in a TU — two files independently grew byte-identical private copies joining on `"  |  "`, which is how the git sidebar's action line and the compare review header ended up spelled differently from every other hint in the app. (The "both are also mirrored into Help/About" once recorded here is not true of the compare one: its strings live only in `CompareTabReview.cpp`, and as of 2026-09-19 that line is not drawn at all — see TD-2026-09-19-296.) Enforced by `CheckHintSegmentsUseTheSharedSeparator`, which has **two** halves. The first targets the redefinition. The second (2026-09-19) targets a string literal that contains `"  |  "` as part of a larger line: scoping to the redefinition alone missed every line that simply typed the wrong separator inline, which was two more — the dirty prompt's hint line, and the git sidebar action line's **no-selection** variant, so the very line the first cleanup was about still changed punctuation as the selection came and went. A third half (2026-12-11) retires the pipe and the ASCII arrow from workspace text altogether: in `src/workspace` outside `control/` (protocol text), a literal that is `" | "`, `"  |  "` or `" -> "`, or that opens or closes with ` | ` or ` -> `, fails; text joins on `kFactSeparator`, `kHierarchySeparator` (`" › "`) and `kDirectionArrow` (`" → "`), one meaning each. The bare `"  |  "` this rule once left legal "between unrelated fields" is what kept the compare breadcrumb as `path  |  left -> right`, which a click then parsed back by searching for the separator; the breadcrumb is a `BreadcrumbText` with fields now. A pipe or arrow in the middle of a literal (a log line, the man page synopsis, the `  12 | code` snippet gutter) is not a joiner and passes. That half walks string literals itself rather than matching with a regex and skipping on `BuildCodeMask` — the mask marks literal BODIES as not-code, so the mask-and-skip draft was structurally incapable of firing, and `std::regex` recursed per character and segfaulted on this repo's longer sources.

- UI sizes are the tokens of `workspace/UiMetrics.h` (row 20, control 22, header 28, tab strip 32, the glyph button, the rail, the four gaps 2 / 4 / 6 / 10, the accent bar), or expressions of them. Each surface used to choose its own: the screenshot pass of 2026-12 found seven strip heights (25, 26, 28, 24, 30, 32, 34) and six spacings (4, 6, 8, 10, 12, 16) on one screen, and the first attempt to fix it by convention failed within days -- the rail, the dock and the Changes header, written to "read only tokens", landed with `kFoldedHeight = 30`, `kGlyphSize`, `kPluginTileSize` and `kInset = 10` of their own. Enforced by `CheckChromeSizeConstantsRatchetDown`: it counts the float declarations in `src/workspace` outside `UiMetrics.h` whose name ends in a size word and whose value is a numeric literal, against a cap that only goes down (what is left are single-owner sizes such as a scrollbar's thickness). It does not see a size written inline in an expression (TD-2026-12-11-464).

- Colours are `render::Theme` roles; a state colour is a tone (`StatusTone`) resolved through `workspace/render/TonePaint.h`. A literal colour does not follow the user's colour scheme: it is right in one scheme and unreadable in the other. Three paint units had their own tone-to-colour switch (the status bar, the rail badge, the toast) and disagreed on what "no tone" meant. Enforced by `CheckChromeColorLiteralsRatchetDown` (a cap on `SDL_Color` literals in `src/workspace`: the project badge palette and the file icon colours, which are data, and three single ones).
- A cap equals its count (2026-12-22). `RequireCountAtCap` fails a count above the cap and one below it: the colour cap stood at 18 with 7 literals left, so eleven new ones would have passed, and the recorded control for it did.

- A mark that is not part of a sentence is a glyph primitive (`render/WorkspaceShellRenderPrimitives.h`), never a font character. A typed mark is drawn in the user's `editor.font_family`: its size, weight and baseline change with the font, a font without the character shows a box, and it never matches the 1 px strokes of the glyphs beside it. The banner's dismiss control was the letter "x" in a box while every tab used the close glyph, and the branch chip typed `↑` and `↓`. Enforced by `CheckMarksAreDrawnNotTyped`: none of the eighteen mark characters in a `src/workspace` string literal, whether written as the character, a `\u` escape or `\x` bytes. Exempt: `control/` (the `ui` query describes the chip to its drivers as text) and `WindowTitleText.h` (the operating system draws the title); the rule reports a missing target if that file is gone or types no mark.

- A text action is drawn in one of two styles: the one filled primary of its surface (`DrawPrimaryAction`), or a plain text action (`DrawTextAction`); an on/off toggle shows "on" as a neutral fill (`DrawTextToggle`). Nothing is a bordered box and there is no destructive style -- a destructive action ends in "…" and asks first. Bordered text boxes were the habit the 2026-12 redesign set out to remove: a header of five bordered words reads as five equally loud things, and each surface had sized and coloured its own. A ratchet counted the sites that still called the bordered paints until the last ones (the compare rows, the merge conflict actions, the floating debug toolbar) left on 2026-12-12; `ButtonTone` and `DrawButtonCentered` were deleted then, and `CheckNoBorderedButtons` now fails any unit under `src/workspace` that draws one again, the primitives header included.

- A header's actions are `ToolbarItem`s keyed by `ActionId`: `LayoutToolbar` places them right-aligned, drops the lowest rank into the ⋯ menu first and keeps the primary, and `PaintToolbar` paints them. The merge, compare and panel headers each placed their own buttons, measured their own labels and kept their own hit kinds: at a narrow width the compare header's buttons slid under the summary, the merge header grew a second row, and a click, a tooltip, the pointer cursor and the control-channel `ui` query each answered from a different rect. Now one layout answers all of them. Enforced by `CheckHeaderActionsUseToolbarLayout`: a header type (`TabHeader.h`, `PanelHeader.h`) declares no `SDL_FRect` beyond `row`, `status`, `title` and `back`; each header layout unit calls `LayoutToolbar`; and `PaintCompareHeader` / `PaintMergeHeader` call `PaintToolbar` and draw no button of their own. Each target is required, so a rename reports a missing target; negative control `tools/negative-controls/header-hand-placed-button.patch`.

- The 2 px accent bar marks the selected one of a set and nothing else (the active rail item, the active tab, the chosen segment of a pick-one control); a neutral dot means unsaved or modified, an accent dot that something wants the user; a position reads "N of M". The editor banner carried an accent bar that meant nothing, and when banners gained tones it would have become a second, coloured meaning for the same mark. Reviewer-enforced.

- The two sides of a conflict, a merge or a compare are **Local** and **Remote** in every user-visible string -- menus, buttons, palette titles and command ids (`git-accept-local`, `remote-resolve <path> local|remote`), toasts, row details, pane captions, compare titles. Never mine / yours / ours / theirs / the host's, nor current / incoming. The same two sides had five names across the app ("Keep Mine" / "Take Host's", "Accept Ours" / "Accept Theirs", "Accept Current (Keep Ours)", "(yours)"), and a row of conflicts could not be read for which button kept what. "Host" stays the remote machine's name ("Open Folder on Host…"). Enforced by `CheckSideNamesAreLocalAndRemote` (literal-walking, short literals only, anchored on the remote conflict row's labels).

- Buffer-content filetype detection goes through `TextViewport::language_id()`, which memoizes on (document identity, content revision, path, syntax-registry revision). Four independent caches for this had accreted — `runtime_syntax::FiletypeMemo` with two instances, plus `LspUiState::language_cache_*`, whose path-only key silently pinned a stale language for content-detected buffers (a shebang with no extension). The content-reading two-argument `DetectFiletype(path, lines)` overload is reserved for that memo; the one-argument path-only form stays legal for callers with no buffer in hand. Enforced by `CheckViewportFiletypeGoesThroughTheViewportMemo` (code-masked, arity-aware, loud on a missing target).

- Same-language editor tabs share ONE `editor::LanguageContractView`, held by `shared_ptr<const>` and built/cached by `WorkspaceLanguageContract::ResolveEditorView` (keyed by language id, dropped whole when the contract revision or any of the three editor toggles changes). Do not give `TextViewport` an owned view back: `ApplyEditorPreferences` walks every open tab, so an owned view means one deep copy of four vectors and three strings per tab per settings change, project activation and session restore. Gated by the `settings_change_many_tabs` perf scenario (TD-2026-08-03-110).

The durable contracts live in `openspec/specs/workspace-architecture/spec.md`, `openspec/specs/persisted-state-format/spec.md`, and `openspec/specs/shared-edit-primitives/spec.md`. The full reasoning is in `AGENTS.md` § Do-Not-Regress Patterns and in the archived change at `openspec/changes/archive/2026-04-29-comprehensive-tech-debt-cleanup/`.

## From AGENTS.md § Do-Not-Regress Patterns

The 2026-04-29 `comprehensive-tech-debt-cleanup` (archived under
`openspec/changes/archive/2026-04-29-comprehensive-tech-debt-cleanup/`) removed several patterns
that had previously grown back. Do not reintroduce any of them. The architectural-lint test
(`tests/ArchitectureInvariantsTests.cpp`, registered as `ArchitectureInvariants/SoftChecks` in the
default `ctest` run) hard-fails on most of these; the rest are policy and reviewer-enforced.

Hard-fail invariants (lint will reject the change):

- No `friend class` or `friend struct` in `src/workspace/*`. Use a service interface or an
  explicit narrow accessor instead.
- No `WorkspaceShell&` or `WorkspaceShell*` parameters in any
  `src/workspace/Workspace*Coordinator*.h` constructor. Inject the specific service interface
  (`EditorTabService`, `ProjectCatalogService`, `PromptSurfaceService`, `SidebarService`,
  `CompareMergeService`, `TerminalPanelService`, `PluginRuntimeService`, `PersistenceService`) or
  a small callback bundle.
- No `try`/`catch` around `std::stoi`, `std::stoll`, `std::stoull`, `std::stof`, or `std::stod`.
  Use the non-throwing `util/Parse.h` helpers (`ParseInt`, `ParseInt64`, `ParseSize`,
  `ParseFloat`) and handle `std::optional` directly.
- `src/workspace/shell/WorkspaceShell.h` ≤ 400 code lines, `src/workspace/shell/WorkspaceShell.cpp` ≤ 600 code lines, and `src/workspace/shell/WorkspaceShellMembers.inc` under its own ratcheting code-line cap.
  All three are hard-linted and count CODE lines only. The `.inc` belongs in that list: it is
  the class's real declaration surface (included inside the class body), so the header's 400
  bounds one of the class's two halves, not the class (TD-2026-09-13-293a). Its cap ratchets
  DOWN only — take the number from `tests/ArchitectureInvariantsTests.cpp`, not from memory.
  Add behavior to a service, not the shell.
- The render translation units covered by `CheckRenderSurfaceStateAccess`
  (`WorkspaceShellRenderFrame`, `OverlayPaint`, `WorkspaceShellRenderTextInput`,
  `WorkspaceShellRenderSidebar`, `WorkspaceShellRenderBottomPanel`, `WorkspaceShellHoverPopup`,
  `WorkspaceShellHoverTargets`, `DebugPaneRender`) consume view models built by `RenderViewModelBuilder`. Do not read
  `context_.current_project_state` or call `CurrentTextInputSurface(...)` from these files.
- Render view models are owned/precomputed data, not live state pointers
  (`CheckRenderViewModelsOwnProjectState`, TD-2026-07-17-084/26): `OverlayState` must not appear
  in `RenderViewModelBuilder.h` at all, and a `ProjectWorkspaceState` pointer is allowed only in
  the two documented escape hatches (`FrameSurfaceViewModel`, `SidebarSurfaceViewModel`) until
  their own view-model passes land. The converted render TUs (`OverlayPaint`,
  `WorkspaceShellRenderBottomPanel`, `WorkspaceShellRenderTextInput`, `WorkspaceShellHoverPopup`,
  `WorkspaceShellHoverTargets`, `DebugPaneRender`) must not name either broad state type.
- The two sides of a conflict, a merge or a compare are **Local** and **Remote** in every
  user-visible string: buttons, menus, palette titles and command ids, toasts, row details, pane
  captions, compare titles. Never mine / yours / ours / theirs / the host's, nor current /
  incoming (git's own mergetool calls them `$LOCAL` and `$REMOTE`). "Host" stays the name of the
  remote *machine* ("Open Folder on Host…", "Changed on Host"); prose that merely addresses the
  user ("your ~/.ssh/config") is not a side name. Enforced by `CheckSideNamesAreLocalAndRemote`
  (string literals naming a side after Keep/Take/Accept/Copy/Use, as a parenthesised suffix, or
  as a whole caption).

Policy invariants (no automated lint, but reviewers will reject):

- No project-level or shell-level fallback editor viewport. Resolve the active editor target
  through `EditorTabService::ActiveViewport()` (or equivalent typed accessor). The legacy symbols
  `text_viewport_` and `current_project_state_.text_viewport` were deleted intentionally; do not
  reintroduce equivalents under a new name. (The `text_viewport_` spelling itself is now
  hard-linted by `CheckNoFallbackEditorViewportSymbols`; renamed revivals stay reviewer-enforced.)
- No bespoke per-section parser for project state, user config, and session restore.
  These artifacts route through `PersistedRecordReader`/`PersistedRecordWriter`
  and `PersistenceService`. Add a typed record, do not hand-roll a text format.
- No new direct file I/O for workspace/session/config/conversation state outside
  `PersistenceService`. (Now hard-linted as a ratchet: `CheckPersistenceFileIoBoundary` bans
  raw file streams across `src/workspace/*` outside a documented three-TU allowlist —
  PersistenceService, ControlChannelService, LspService.)
- No per-surface duplicate of single-line edit operations (insert, backspace, delete-forward,
  caret movement, selection, copy, cut, paste, select-all). Single-line surfaces consume
  `editor/SingleLineEditor.{h,cpp}` plus `editor/SingleLineKeyHandler.{h,cpp}`.
- No `lua_State*` outside `plugin/LuaRuntime.{h,cpp}`. Plugin extension-surface modules consume
  the runtime through opaque handles.
- Plugin extension surfaces stay split across focused translation units (commands, sidebars,
  syntax, diagnostics, hover, providers, lifecycle); do not collapse them back into a monolithic
  `PluginHost.cpp`. Each `src/plugin/*.cpp` translation unit stays at or below 800 lines.
- View models do not hold pointers or references to `WorkspaceShell`, coordinators, or services.
  They are POD-like structs populated by the builder.
- Responsive shell surfaces (`LayoutModeService`, `StatusBarService`, `SettingsViewService`) stay
  host-owned and service-backed. Menu overflow, status-bar actions, Settings, Keyboard
  Shortcuts and About must route through action/service state and `RenderViewModelBuilder`, not plugin-owned
  rendering or render-TU product logic.
- Project reactivation paths do not reload plugins. Leaving a project closes it in the
  loaded plugin host (`WorkspacePluginRuntime::LeaveProject`: the worker is drained and
  `on_project_close` runs) and coming back opens it there (`EnterProject`); shutting the
  host down instead left every plugin dead after a switch back. What a plugin registers
  during `on_project_open` is removed when the project closes (`setup_contributions`). Only a load that was cut
  short by leaving is started again. Reactivation refresh uses
  `refresh_plugin_surfaces_for_reactivation` and must not call
  `ReloadPluginsForCurrentProject`. (Now hard-linted for the ProjectCatalogService flow by
  `CheckReactivationDoesNotReloadPlugins`, with a loud-missing-target vacuity guard.)
- Compare-surface rendering is structurally gated by `RenderViewModelBuilder` output. Render units
  must not inspect shell or project state to decide whether compare content renders.
- Per-frame preparation work executes once per frame. Per-clip entry points must not rebuild frame
  layout, normalize state, or rebuild render view models.
- Plugin reload/shutdown must drain async process workers before plugin teardown using the bounded
  drain seam; do not call teardown directly without the drain step.

The 2026-05-02 `deferred-work-and-throughput-pass` added four further invariants:

- No synchronous subprocess wait on the main thread in workspace code (`src/workspace/`). New code
  that needs subprocess results must dispatch through `ProjectBackgroundExecutor` or a similar
  background executor and deliver results via SDL user event. The
  `CheckNoSynchronousSubprocessWaitInWorkspace` lint rule hard-fails on direct `Subprocess::Wait`,
  `waitpid`, `WaitForSingleObject`, or `WaitForMultipleObjects` calls in workspace TUs.
- LSP `textDocument/didOpen` and `textDocument/didChange` notifications must not be sent
  synchronously on the `ActivateTab` call path. The hydration notification must be posted
  asynchronously so the tab is visible before any LSP acknowledgement is awaited.
- `ComputeLayout()` must be skipped when the layout-dirty flag is clear. Layout recomputation must
  only run when a window-resize, divider-drag, sidebar-toggle, or panel-toggle event has set the
  dirty flag; do not call it unconditionally from `PrepareFrameOnce`.
- The SDL event loop must never use a zero-delay `SDL_PollEvent` spin at idle. Use the
  `IdleHint`-driven strategy: `Full` hint → `SDL_PollEvent`; `CaretOnly` hint →
  `SDL_WaitEventTimeout(caret_remaining_ms)`; `Idle` hint → `SDL_WaitEvent`.

The 2026-05-06 `codebase-cleanup-perf-and-debt` adds four further hard invariants:

- No legacy persistence symbols (`WorkspacePersistenceLegacyFormat`, `EncodeSessionNodePath`,
  `DecodeSessionNodePath`, `ParseUserConfigText`, `ParseProjectConfigText`,
  `ParseProjectSessionText`, `ParseWorkspaceSessionText`) anywhere in `src/`, `tests/`, or
  `tools/`; this prevents accidental resurrection of the deleted importer path.
- No `platform::RunSubprocess(...)` calls in `src/workspace/*.cpp`; workspace subprocess work must
  route through `ProjectBackgroundExecutor` to keep shell-thread latency predictable.
- Render translation units (`WorkspaceShellRender*.cpp`, and every paint unit named `*Paint.cpp`:
  the rules select both through `IsWorkspaceRenderUnitName`) must not materialize new strings in hot
  paths; string assembly belongs in `RenderViewModelBuilder` so per-frame rendering stays lean.
  Until 2026-12-12 the rules matched the `WorkspaceShellRender` prefix alone, so the nineteen
  `*Paint.cpp` units the redesigns moved paint into were outside them, and renaming a shell-free
  render unit to its paint name would have dropped it from four rules without a word.
  This includes the compare/merge surface render TUs `WorkspaceShellRenderCompare.cpp` and
  `WorkspaceShellRenderMerge.cpp` — the `WorkspaceShellRender*` prefix is what places them under the
  lint set, so do not rename them back to `*CompareRender`/`*MergeRender`. They reuse scratch
  `DecoratedTextRow` members instead of a fresh per-row row and truncate hot labels through
  `TruncateLabelView` (`CheckCompareMergeRenderUsesScratchRows`).
- A `Make*Service()` / `Make*Coordinator()` result must be bound by REFERENCE (`auto&`, or
  `Type&`), never copied. These factories return a reference into the shell-owned
  `ShellGlueCache`; a value binding copies the whole coordinator — two references and
  seventeen `std::function`s — on every call, which silently undoes the caching. Twenty-two
  sites had drifted back to the value spelling by 2026-09-29, one of them inside the
  watcher's per-changed-file loop. Enforced by `CheckShellGlueIsBoundByReference`, which is
  loud rather than vacuous when it finds no factory calls at all.
- Capturing one of those locals BY VALUE into a lambda is the same copy per hook, and a
  reference binding does not make it free — `[svc]` on a reference copies the referent.
  Enforced by `CheckFactoryResultsAreNotCapturedByValue` (TD-2026-08-10-177), which matches
  BOTH the value and reference spellings: it once matched only `auto x = Make…()`, so the
  sweep to `auto&` left it scanning nothing and only its missing-target guard said so.
- Write and start APIs whose dropped result is a silent failure are `[[nodiscard]]`:
  `util::WriteTextFileAtomically`, `TextViewport::Save`, `FileWriteGate::WriteText`,
  `ControlSocketServer::Start`, `ControlChannelService::Start`. Deliberate discards use
  `(void)` WITH the reason — an ignored `Start()` was once a control channel that did not
  exist with nothing anywhere explaining why. Add the attribute to new APIs of this shape.
- `TextViewport` non-const mutation paths must not copy `document_->lines` wholesale; undo and
  edit flows should capture only the affected ranges to avoid large-buffer copy regressions.

The durable contracts these rules implement live in
`openspec/specs/workspace-architecture/spec.md`, `openspec/specs/persisted-state-format/spec.md`,
and `openspec/specs/shared-edit-primitives/spec.md`. Update those specs in the same change when a
durable invariant moves.
