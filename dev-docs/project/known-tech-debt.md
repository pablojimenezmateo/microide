# MicroIDE Known Tech Debt

The queue of debt that is open, actionable and still present in the tree. Closed
debt does not live here: when an entry is resolved, decided or won't-do, it moves
to the dated ledger under `guidelines/tech-debt/archive/` (see "Where the history
lives" at the end), so the open work is not buried among the record of the closed.

Reviewed 2026-11-03: the file had drifted back to a record -- 290 of its 294 sections
were resolved, closed or decided, and the head of the file was ~500 lines of pass
summaries. They moved, verbatim, to
`guidelines/tech-debt/archive/2026-11-03-resolved-debt-ledger.md`; the four open
entries and the guardrails stayed.

Reviewed 2026-11-08: the eight entries resolved or closed since (TD-406, 408, 429-434)
moved, verbatim, to `guidelines/tech-debt/archive/2026-11-08-resolved-debt-ledger.md`.

## Open items

The 2026-11-28 pass resolved TD-435, 452 and 458; they moved to
`guidelines/tech-debt/archive/2026-11-28-resolved-debt-ledger.md`.
TD-462 (won't-do) and TD-463 (resolved) moved on 2026-12-09 to
`guidelines/tech-debt/archive/2026-12-09-resolved-debt-ledger.md`.
TD-459, 474, 475 and 479 (resolved) moved on 2026-12-22 to
`guidelines/tech-debt/archive/2026-12-22-resolved-debt-ledger.md`.

### TD-2026-12-05-460 — on CI's qa-asan, Go to File's index of a freshly opened big project can stay empty.

The `big-repo` QA scenario (a `--shared` clone of this repository opened with
`project-open`) failed on qa-deep run 47526024237 (main at b5b430e88), first try and
retry: the tree listed `src` at once, but Go to File found nothing for 50 s, and the
overlay's index said `{files: 0, version: 2, truncated: false, scansSuperseded: 0}`.
The scenario's own comment records two earlier CI failures of the same shape; the
three runs before it on main passed it in 4-7 s, and the same commit's ASan build
passes it locally in 14 s. Version 2 is the deferred `SetRoot` plus one applied
initial batch, so an initial batch with no created files was applied -- the native
setup walk (`watch::NativeSetupWalk`, 2.3 s into the run in the log) listed nothing,
or a walk stopped part-way (`stop_native_setup`, which publishes nothing) was
followed by one that did. The app log has no `FileIndexWatcher` warning (watch
exhaustion keeps listing files anyway: `CollectTrackedCreations` collects whether or
not a watch was added). Since the commit after this entry, the overlay's index dump also carries the
index's own file count (`indexFiles`; `files` is the finder's cache), how many
initial batches the index applied since its root was set (`initialBuilds`) and how
many files the last one listed (`lastInitialFiles`), and the watcher starts so far
(`watcherStarts`): `initialBuilds: 0` is a walk that never published (stopped, or a
restarted watcher's generation guard dropped it); `initialBuilds >= 1,
lastInitialFiles: 0` is a walk that listed nothing. Read those at the next sighting.

### TD-2026-12-09-461 — after work on huge files the allocator keeps a gigabyte the editor has freed.

Soak 141660795954 (editing, 2a79282e5): a run over 50 MB files and diffs of them
ended at 2.19 GB resident, 1.94 GB above its baseline. The `status` query's heap
figures at that moment: 981 MB in use, 1097 MB free -- memory the editor had given
back and glibc's malloc kept (freed chunks below the top of the main heap are not
returned, and the dynamic mmap threshold, raised to 32 MB by the first big buffers
freed, sends every later buffer under that size to the heap instead of to its own
mapping). The open views accounted for 341 MB of what was in use.

It is not a leak, and the soak's oracle no longer files it as one (a leak is judged
on what is still held). It is resident memory the user pays for until the process
ends. Not decided, because each remedy costs speed, which ranks first:

- `util::ReleaseFreedHeap()` (malloc_trim) after a tab that held a big buffer or a
  diff's tables closes: it holds each arena's lock while it walks its free chunks, so
  a trim of a gigabyte on any thread can stall a main-thread allocation for as long
  (unmeasured; the server and the mirror already trim, off the main thread);
- a fixed `M_MMAP_THRESHOLD` (1 MB, say): buffers above it always get their own
  mapping and go back on free, at a fresh mapping's page faults on every such
  allocation -- the diff's per-key 50 MB serialization (TD-2026-12-05-459) would pay
  them each key.

Measure both on the huge-diff scenario before choosing; the `status` query's
`heap.free` is the figure to bring down.

### TD-2026-12-11-464 — spacing written as a bare number in an expression is not on the token grid yet.

The design-system pass (openspec `workspace-chrome-redesign`, task 4A.4) moved every
named spacing constant in `src/workspace` onto the four gap tokens of
`workspace/UiMetrics.h`, and `CheckChromeSizeConstantsRatchetDown` counts the named
literal sizes that are left. It does not see a size written inline: about 150
expressions such as `rect.w - 8.0f` or `x + 12.0f` remain, most of them in
`render/WorkspaceShellRenderSettingsOverlay.cpp`, `render/WorkspaceShellHoverPopup.cpp`,
`render/WorkspaceShellRenderPrimitives.h`, `services/TabStripService.cpp` and the
compare and merge render units.

Find them with
`grep -rnE "[-+*] *(8|12|14|16|18)\.0f\b" src/workspace`. Each is a judgment (a gap
becomes `kGapM` or `kGapL`; a glyph's own extent is not a gap and stays), so they
were not swept mechanically. The surfaces that `workspace-surfaces-redesign`
rebuilds (settings, hover cards, tabs, pickers, dialogs) take theirs with them; what
is left after that change is this entry's work, together with a rule that counts a
bare off-grid literal in a layout or render unit.

### TD-2026-12-12-465 — the inline blame line is rebuilt, with copies, on every prepared frame.

`EditorBlameOverlayService::EditorOverlayForFrame` caches per prepared frame only.
With `editor.blame.inline.enabled` on (the default) and the active file tracked by
git, every frame that prepares the editor (a caret blink, a keystroke, a hover)
copies a `GitBlameSnapshot` out of `GitBlameService::Snapshot` (four strings per
line), rebuilds the caret line's `EditorBlameLine` (a truncated text, the commit,
author and summary copied again, a formatted date) and copies the whole overlay
into `SetVisibleOverlay`. `GitBlameService::Request` itself is allocation-free in
steady state (thread-local key scratch, a validation skip).

The fix: `GitBlameService` publishes a revision bumped whenever a file cache
changes (a result applied, an invalidation, a clear), and the overlay service keys
its overlay on that revision, the request window, the caret lines, the pane rect
and the metrics generation, rebuilding only when one moves; `SetVisibleOverlay`
takes the cached overlay by reference. Measure first with a perf scenario that
opens a tracked file with blame on and blinks the caret; there is none today (the
harness fixtures are not git repositories, so `BlameableBuffer` rejects them).

### TD-2026-12-14-466 — the host server's poll of members under skipped directories is cut at 4,096 paths without a word.

The host server watches a remote project with inotify, but not inside a directory
its traversal filter skips: one `.gitignore` excludes, or one of the default skip
names (`build/`, `bin/`, `obj/`, `out/`, `dist/`, `target/`, `node_modules/`,
`.cache/`, ...). A file git tracks under such a directory is stat-polled every two
seconds instead (`WorkspaceTree::UnwatchedMembers`, `WorkspaceWatch::SetPolledPaths`).
`SetPolledPaths` keeps the first `kMaxPolledPaths` (4,096) of them and drops the
rest: their host edits never reach the mirror, and nothing says so. The project
reads Ready, nothing pending, no conflict row -- the same silent divergence the
J fix (tracked files the ignore rules match in watched directories, now followed
by their events) removed for the other case.

This repository polls one such member. A project that tracks a vendored tree or a
committed `bin/`, `out/` or `dist/` crosses the cap, and the poll's cost grows with
the list well before it does (the poll version of the J fix cost 0.23-0.26 % idle
CPU for 3,092 paths, against a 0.2 % budget).

The fix is open: either watch a skipped directory that holds tracked members (its
events then pass the tracked-file predicate the J fix added, at no idle cost), or,
if the watch must stay off it, the server reports the cut and the client shows it.
Measure the member count on a large real repository first.

### TD-2026-12-15-467 — a theme switch paints the whole window twice.

After `colorscheme <name>` (or `toggle-theme`) the frame that applies the switch
repaints the whole window, and leaves a second whole-window damage rect queued, so
the next frame repaints all of it again. Measured on main at 55f740059 and with the
terminal palette batch alike, at 1280x720: the switch and its two frames take
0.2-0.4 ms on the test canvas, the same with an empty terminal and with 100,001
lines of coloured scrollback (no cell is touched; only what is on screen paints).
It only happens on a switch, so it costs one frame per switch and nothing at idle.

The fix: find who queues the second rect. Break on `RenderInvalidation::Add` for a
window-sized rect during the frame after `ApplyColorscheme`. The likely source is
a surface whose fingerprint reads the theme only when its prepared snapshot is
rebuilt one frame late. Then make the switch derive its damage in the one frame.
`ATerminalsSixteenColoursFollowTheTheme` is the harness to extend: render, consume
the invalidation, and expect none left.

### TD-2026-12-15-468 — a terminal title change makes 22 small allocations of our own.

A program that animates its terminal title (an agent's spinner, ten times a
second) costs, per title change, measured with heaptrack over 400 changes against
none on a plain terminal tab (the harness's own strings reused):
- 9: the bottom panel's tab list is rebuilt, every tab's label string and the
  vectors, for one changed title (`TabStripService::ComputeVisibleBottomPanelTabs`
  / `BuildBottomPanelTabs`);
- 4: `TerminalSession::Title()` returns a copy of the title each time it is read;
- 2: the OSC parse (`SanitizeOscTitle`) builds a new string;
- the rest is the git metadata poll that lands in those frames, and the frame's
  damage bookkeeping.
The perf counter's 49.5 per change in `ATitleThatChangesTenTimesASecondRepaintsOnlyItsRow`
also counts that test's own strings and vectors. SDL's draw queue is not counted
(about 90 mallocs per change in the software renderer the tests use).

A title change of unchanged length could reuse its buffers: `Title()` copying into
a caller's buffer or handing a view under the lock (4), the tab list patched in
place by tab rather than rebuilt (9), and the sanitize writing into the session's
existing title (2). Not worth doing until terminal title churn shows in a profile.


### TD-2026-12-15-469 — a line comment whose change is gone shows at the top of the diff with its stored line.

A line comment finds its change by position, by text, or by the base lines the
change covers (batch R, "a comment whose code changed stays visible"). When none
of the three finds a change, as when the agent deletes every line of an addition
the comment was on, the comment is detached: it shows at the top of the file's
diff as "line N: text", editable and deletable, and is sent with N, its stored
new-side line. After lines were added above it, N names different code.

The fix: place a detached line comment at the place its change was, by mapping
its stored base line (`old_start`) through the current model's rows to the
new-side line there. Draw it under that row and send it with that line. A line
comment would then need an anchor that is not a hunk. `ResolveLineNotes` and the
presentation's line-note anchors are where it goes, and
`ReviewSession/ACommentWhoseCodeChangedStaysWhereItIsSent` is the harness: add an
addition-deleted case.

### TD-2026-12-15-470 — sending review comments uses the place each comment had when its diff last loaded.

`NotesAsReferences` reads each comment's stored change and lines. A comment's
place is written back only when its file's diff is placed again (a load, a
reload, a rerun of the review). A file changed outside the IDE whose diff has
not been reloaded since sends its old line. In the normal loop this does not
show: an open review tab reloads on the file change, and the review's files are
all open. It does show for a file past the review's tab cap, or after its tab
was closed.

The fix: place a file's comments against its current diff before sending, off
the shell thread through the git reader (`CompareTabLoad`'s path), and send once
every file in scope is placed. Or refuse to send a file whose diff is older than
the worktree and say so. Harness: `ACommentWhoseCodeChangedStaysWhereItIsSent`
with the tab closed before the outside edit.

### TD-2026-12-15-471 — the hero video's last caption names the control channel over a debug console.

The hero video (`tools/capture-media/record-hero.sh`) ends on "JSONL control
channel for agents" while its bottom panel shows the debug console ("[debug]
session ended"), not a shell running `microide control-send` as `shot-control`
does. The fix: the video's control scene runs `control-send` in the terminal
panel before that caption shows; then re-capture the video.

### TD-2026-12-16-472 — the TerminalSession.h size cap guards nothing: every feature that touched the header raised it.

`CheckTerminalSessionHeaderSize` (`tests/architecture/TerminalArchitectureRules.cpp`)
caps `src/terminal/TerminalSession.h` at a code-line count, and each feature
that added a member raised it by what it added: 300 in the ledger's day, then
307, 309, 311, 314, ... 335, and 337 for the terminal start failure
(`start_failure()`). A cap that moves with every change bounds nothing. The
fix is what the rule's own message says: move the internal helpers out of the
public header (the escape parser's states and `Consume*Locked` steps, the
host-mirror state the 2026-11 ledger already named), then set the cap at the
result and keep it there.

### TD-2026-12-19-476 — an overwriting tree op is still two steps on a filesystem with neither hard links nor `RENAME_EXCHANGE`.

An overwriting rename or create (`ApplyLocalTreeOps`, used by the file tree, path
mutations, LSP workspace edits and a remote project's mirror) keeps the old file
for the batch's undo by a hard link and replaces it in one `rename(2)`; where
links are refused it swaps the new one in with `renameat2(RENAME_EXCHANGE)`. On a
filesystem that supports neither (exFAT, some FUSE filesystems) it still sets the
destination aside under its staging name (`.<name>.microide-staging.<pid>.<seq>`)
first and then moves the new one in: a kill between the two renames leaves the
destination missing, its old bytes only under the staging name, until someone
renames it back. The fix would be a third tier: copy the old file aside, one copy
of the file on those filesystems only, then replace in one `rename(2)`; the test
is `LocalWriteFaultMatrix/EveryCrashPointOfAnOverwritingTreeOpLeavesTheOldOrTheNewTree`
with both the link and the exchange refused by fault points. Not done because no
supported setup needs it yet (feature minimalism, 2026-12-19).

### TD-2026-12-20-478 — a hung name lookup holds a phone's connection attempt past its budget and its cancel.

The phone's ssh opener (`src/mobile/SshLink.cpp`, `ConnectSocket`) resolves the
host with a blocking `getaddrinfo` before it creates the socket that the open's
budget and its cancel act on. A resolver that does not answer therefore holds the
attempt for its own timeouts. In AOSP's DnsResolver (`res_send.cpp`) those are 5 s
per name server per try, with 2 tries. Measured on the API 33 emulator, whose one
name server forwarded to an address that never answers: `getaddrinfo` as
`ConnectSocket` calls it gave up after 10.0 s (four lookups, 10012-10035 ms). A
network with more silent name servers was not measured. Nothing blocks a tap: `Stop()`
returns at once, and the app closes a link on its own `link-close` thread. But the
host reads Connecting… until the lookup gives up, then Disconnected, and closing
the link waits for it on that thread. A detached resolver thread is rejected.
The fix without one is Android's own asynchronous lookup (`android_res_nquery`,
API 29, below the app's minimum of 33): it returns a descriptor the opener can poll
together with the budget and a socket registered with the cancel, and
`android_res_cancel` drops the query. Its cost is a second, Android-only resolver
path that the desktop tests cannot reach.

### TD-2026-12-20-480 — two windows on one notes folder both ring its reminders.

Each window runs a `NoteReminderService` over the same `<notes>/.reminders/`, so
an overdue reminder shows a toast in both, and both write the reminder file on seen
or snooze. Every write replaces the whole file and carries its change time, so the
later change wins: nothing is lost or corrupted, but the user sees two toasts. The
sync lock (`<notes>/.sync/lock`) does not gate ringing. A fix would let only
the window that holds the notes lock ring, or take a sibling lock on
`.reminders/`; left until a second window on one notes folder is a real use.

### TD-2026-12-20-481 — `MirrorSyncEngine.cpp` is 2475 code lines and does three jobs.

Notes sync grew the engine from 2131 to 2773 lines. It decides what to do with each
listed row, executes the pulls, pushes, deletes and tree ops on the host, and owns
conflicts, held deletes and the host-change history. `CheckSplitPendingFilesRatchetDown`
caps it, so it cannot grow further. Lower the cap whenever the file shrinks.

Done (2026-12-23): which paths are on their way, the batches and who waits for whom
are `MirrorPullSchedule`, which calls no host and has tests of its own. The removal
record is `HostRemovals`, and the copies set aside after a delete are `RecentlyDeleted`.

The cut: the reconcile/plan step becomes a unit that reads a snapshot of the
table and returns a `Plan`. That step is `ReconcileRow`, `ReconcileListedFile`,
`ReconcileDelete`, `HoldMassDelete`, `ApplyWatchDelta`, `ReconcileMissingPulls`
and the rename following (`FollowHostRenames` … `RenameOnHostFirst`). It does no host call,
so it can be tested without a fake peer. The engine keeps execution (`Execute`,
`PullNow`, `ApplyFetched`, `PushNow`, `DeleteTreeNow`, `DeleteNow`, `TreeOpNow`,
`RestoreNow`), the queue and the table's one writer (the mutex invariant
`CheckMirrorEngineHoldsItsMutexOverNoBlockingWork` stays on the engine).

The split is not move-only. The reconcile step reads the table and the removal
record, and writes the table itself through `PutEntry`. Splitting it out means a
snapshot going in and the entries to write coming back in the `Plan`. It
was left out of notes-folders-and-sync (2026-12-20) so the remote flows that series
passed stay valid.

### TD-2026-12-23-482 — the exception filters of the breakpoints panel are shared by all adapters.

Which filters are on, and whether an adapter's defaults were taken over, is one record
per project (`enabled_exception_filters`, `exception_filters_seeded`). The defaults of the
first adapter that announces filters are used; a second adapter in the same project, for
another language, starts with its own default filters off, and a filter both know by the
same id is one switch.

To fix it, keep the choice per adapter type, in the panel and in the persisted record.

### TD-2026-12-27-485 — what the soak still does not reach on purpose.

Left from the 2026-12-27 coverage round (`tools/qa/README.md` names what was added):

- **Older rows of a host terminal** (`TerminalSessionHostHistory.cpp`: `RequestOlderHostHistory`,
  `PrependHostHistory`, `FillHostGap`). They run when a terminal on the host holds more rows than
  the attach sent (500 by default) and the user scrolls to its top. The `remote` profile opens host
  terminals but never does the three steps in a row. Needed: a remote step that prints a few
  thousand numbered lines, cuts the link, and scrolls to the top after the reattach, with an oracle
  that the first line printed is reached (the host kept it) and no row is shown twice.
- **A pull cut mid-transfer.** The link cut and server kill of the `remote` profile land between
  operations far more often than inside one. A fault that stops the host's server (`SIGSTOP`, as
  `HostStall` does) once a large file's transfer has started, then kills it, would aim at
  `MirrorSyncEngine::ApplyFetched`'s partial paths; `RemoteConvergence` already judges the result.
- **A second notes client that speaks the sync protocol.** `apply_to_notes_hub` writes the hub's
  files as another machine's sync would leave them; it does not hold a session, so the hub's
  per-client state (`NotesHubRecord`, the tombstone and conflict-copy paths of `NotesSyncPolicy`
  that need two tables) is reached only by `remote.py`'s NC group in the qa-remote lane. Needed: a
  second headless app (`--control`) with its own notes folder linked to the same hub.

### TD-2026-12-27-484 — product functions that only tests call.

The soak's function coverage (2026-12-27, `tools/soak/codecov.py`) lists these as never
called, and no code under `src/` calls them: each is reached only through a test or the
test access. The first three are how eleven tests each find a rect the product computes
another way, so those tests check geometry the app does not use.

| function | lines | tests that use it |
| --- | --- | --- |
| `WorkspaceShell::CurrentEditorLineRangeRect` (`shell/WorkspaceShellRedraw.cpp`) | 53 | 11 uses through `ActiveEditorLineRangeRect` |
| `WorkspaceShell::CurrentMergeConflictRect` (`shell/WorkspaceShellMerge.cpp`) | 50 | 2, one test of `WorkspaceShellSessionTests.cpp` |
| `TabStripService::ComputeVisibleTerminalTabs` (`services/TabStripService.cpp`) | 39 | 11 uses through `TerminalTabRect` / `ActiveTerminalTabRect`, with a header height of its own (28) |
| `PluginHost::QueryDefinition`, `QueryReferences`, the synchronous ones (`plugin/PluginHostPublicApi.inc`) | 40 | 5; the app asks through the `Async` pair |
| `SidebarViews` (`registries/WorkspaceSidebarRegistry.cpp`) | 21 | 2; the app lists through `OrderedSidebarViews` / `RailSidebarViews` |
| `TerminalSelectionContainsCell` (`terminal/TerminalSelection.cpp`) | 16 | 7 |
| `DocumentSnapshot::FromLines` (`editor/DocumentSnapshot.cpp`) | 15 | 3, as a fixture builder |

To fix it, move each test to what the product reads (the prepared frame's rects, the
strip's own cache, the asynchronous query) and delete the function; `FromLines` moves to
the tests' support. `util::Sha256FileHex` and `DiagnosticsStore::SnapshotForOwner`, which
had only a test of themselves, were deleted on 2026-12-27.

## Guardrails — rejected experiments, do not retry

These are dead ends proven by the perf gate. Re-attempting them in the same shape wastes effort and
the gate will reject them again.

- **Preferring the Vulkan render driver for a faster launch** (2026-08-17). `SDL_CreateRenderer`
  costs 63-80 ms with SDL's own pick here (`opengles2`) and 41 ms with `vulkan`, and
  `SDL_HINT_RENDER_DRIVER` takes a comma-separated fallback list, so the ~30 ms looked free. It is
  paid back immediately: `render::TextBackend::UploadStringTexture` measures **8.9-10.6 ms per 95
  uploads on opengles2 and 27.1-29.0 ms on vulkan** — 3x, on the shell thread, on a path that runs
  on every glyph-cache miss. Trading interactive latency for a one-time 30 ms is the wrong direction
  for a project whose first priority is latency. Do not retry without re-measuring the upload path;
  the startup number is not the one that decides it. (`software` also takes ~75 ms to create here,
  which is the tell that the cost is the Mesa/EGL load rather than anything GL-specific — there is
  no cheap driver to switch to, only a different trade.)

- **Pre-warming the GL stack on a background thread** (2026-08-17). `SDL_CreateRenderer` is
  60-90 ms and traces almost entirely to Mesa's `eglInitialize` — a dlopen chain of 35 shared
  objects including libLLVM, plus DRM ioctls. The shell thread is idle before it, so warming the
  stack from a thread started at the top of `Application::Initialize` looked like most of that
  moved off the critical path. Measured, ten interleaved rounds each, time from process start to a
  created renderer: **108.8 ms cold vs 121.2 ms warmed** — worse. The warm does cut SDL's own
  renderer creation (86 -> 58-64 ms), but it costs 62-66 ms to do it and only ~20 ms of that
  overlaps anything (`SDL_Init` plus window creation), so the join eats the rest. Warming with
  `dlopen` alone and no `eglInitialize` costs 0.4 ms and saves nothing (99.5 vs 102.8 ms): the
  expensive part is the driver initialization, not loading libEGL. And an EGL display we initialize
  on the default (X11/DRM) native display is not the one SDL initializes on the Wayland one, so
  part of the work is done twice by construction. Do not retry without a way to warm *SDL's own*
  display before it needs it.

- **Deferring VSync until the window is mapped** (2026-08-17). The renderer is created with VSync on
  and the first two presents (the startup frame, and the re-blit after `SDL_ShowWindow`) happen
  while the window is still hidden, so pacing them to a refresh boundary looked like up to a frame
  interval each of pure waste. Measured five interleaved launches each on a Wayland session: time to
  `Application::FirstRender` **104.9 ms vs 105.9 ms** — no effect. A present against an unmapped
  surface does not block for a frame callback that was never requested, so there was nothing to
  save. Reverted rather than kept "because it cannot hurt": it is a second VSync state to reason
  about for zero measured gain.

- **Capacity-preserving line assembly in `PieceTree::ExtractLineRange`** (2026-08-10). The spanning
  line path does `out.push_back(std::move(current))`, which hands the buffer away and leaves `current`
  at zero capacity, so the next line that spans pieces re-allocates and grows geometrically. Copying
  out of `current` instead (and constructing single-piece lines straight into `out`) makes it exactly
  one allocation per line in every case. Measured **zero** on `editor_long_line_select_all_edit`,
  `editor_typing_minified_line`, `editor_smart_indent_typing`, `editor_sort_lines_large`,
  `first_line_edit`, `mid_file_edit`, `typing_large_file`, `toggle_line_comment` — before and after,
  same build, identical counts. The reason is structural: an insert appends its whole text as ONE
  piece, so a multi-line slice's lines do not span pieces; only an intra-line edit splits a line, and
  the paths that slice after those edits record inline undo entries instead. The shape the fix
  addresses is not produced by the editor. Do not retry without first exhibiting a scenario whose
  slice actually spans pieces.

- **Editor glyph atlas on the draw path** (GPU / `SDL_RenderGeometry`). RESOLVED 2026-06-28 on
  `perf/gpu-render-path`: the three preconditions were met with measurement (GPU backend confirmed +
  measurable via the new `--renderer=auto` advisory lane; the `editor_scroll_fresh_content_large`
  sweep shows ~9.7% texture-cache miss with heavy eviction churn), and a **GPU-gated, row/gutter-batched**
  atlas shipped — pixel-identical to the composite path (0-pixel-diff certified on `opengles2`),
  −8% to −15% on heavy text scenarios, software path unchanged, default-on for GPU with
  `MICROIDE_RENDER_GLYPH_ATLAS=0` as escape hatch. The original *per-quad* shape stayed wrong (it
  regressed whitespace +27% by flapping the batcher); the fix was batching per row + per gutter flush.
  The 2026-05-15 +48–83% figures were a software-renderer artifact (`SDL_RenderGeometry` rasterizes
  per-pixel there). Detail:
  `guidelines/tech-debt/archive/2026-06-16-terminal-headless-and-glyph-atlas-closeout.md` (§13 Update
  2026-06-28). (The endorsed *miss-path* colour-independent coverage atlas also remains —
  `src/render/AsciiGlyphAtlas.{h,cpp}` — now also the GPU atlas's texture source.)
- **`TextDocumentModel` ownership extraction** from `TextViewport`. Rejected: it regressed hot
  editor/render scenarios (~+15% to +30% wall) and broadly increased allocations. Do not reintroduce
  in the same shape without first proving line access, mutation, revision updates, and cache
  invalidation are allocation-free and performance-neutral in the editor benchmarks. Detail:
  `guidelines/tech-debt/archive/2026-05-20-textviewport-and-shell-decomposition.md`.
- **`UNITY_BUILD` on `microide_tests`** (build-speed). Rejected 2026-06-29: 116 of 121 test TUs
  define helpers in anonymous namespaces, with confirmed same-name collisions across files
  (`MakeService`, `MakeViewport`, `MakeFixtureRoot`, …). CMake's unity batching concatenates files
  into one TU without isolating their unnamed namespaces, so those become colliding
  `(anonymous namespace)::` symbols → redefinition errors. Making it compile would mean rewriting
  ~116 files (per-file `UNITY_BUILD_UNIQUE_ID` namespace wrapping) for a speculative win. Do
  not retry without first solving the anonymous-namespace collision mechanically.
- **Precompiled headers** (build-speed). Shipped 2026-06-29, removed 2026-12-22. gcc writes one as a
  memory image that differs on every build, so an object compiled through it is never the same input in
  two checkouts, and the compiler cache shared nothing between worktrees, the lanes and the soak (7.5%
  hits). It saved about 7% of a compile; a shared object saves all of it. Do not bring them back.

## Shipped build-speed wins (2026-06-29)

- **Shared `microide_core` object library.** `MICROIDE_CORE_SOURCES` (≈373 TUs) is now an
  `OBJECT` library compiled once and spliced (`$<TARGET_OBJECTS:microide_core>`) into
  `microide`/`microide_tests`/`microide_perf`, instead of being re-listed in each target. This
  removed the previous double compile of the entire core. The prerequisite was making core
  **`MICROIDE_TESTING`-free**: ABI-neutral seams (`*ForTesting` methods, `TestAccess`/test friends,
  the `before_cache_apply_hook`, `test_sent_bytes_`) are now compiled unconditionally, and the
  genuinely behavioral forks (placeholder-vs-real terminal startup, project-init default terminal,
  `SendBytes` capture) are gated at **runtime** via `terminal::SetUsePlaceholderTerminalsForTesting`
  (the test/perf `main()` enables it), mirroring the existing `SetHostPlatformOverrideForTesting`
  precedent. Core must stay free of `#ifdef MICROIDE_TESTING`, or the shared object set diverges by
  ABI between binaries. Measured: clean build of `microide` + `microide_tests` 148 s → 91 s (~38%,
  ccache disabled for the comparison). `WorkspaceShellTestAccess.h` keeps its guard — it is a
  test-only header, never compiled into core.
- **ccache + ld.lld**, both conditionally enabled in `CMakeLists.txt` (no-ops when the
  tool is absent; toggle with `-DMICROIDE_USE_CCACHE=OFF` / `-DMICROIDE_USE_LLD=OFF`). lld is skipped
  under LTO so the `microide-perf` preset keeps its default linker. Since 2026-12-22 one compile
  serves every checkout: the cache key holds no path of the checkout, and debug info names the build tree
  `.`. Split DWARF went with that, since a `.dwo` is found through the absolute build path.
- **Scoped inner-loop build.** `tools/run-checks.sh tests` and the documented loop build
  `--target microide_tests` (the only binary `ctest` invokes), skipping `microide` and the bench
  binaries.
- **Splitting `microide_tests` into multiple filtered `add_test` invocations for `ctest -j`**
  (test-run speed). Rejected 2026-06-29: partitioning ~121 files' worth of tests by name-substring
  filters is a silent-coverage hazard — a test matching no subset is dropped from the run with no
  signal, trading a correctness guarantee for ~2× wall-clock on an already-acceptable 47 s suite. The
  in-binary substring filter (`TestRunnerCli`) already covers focused local iteration. Do not retry
  without a mechanically-proven complete-and-disjoint partition (e.g. generated from the registry, not
  hand-maintained filter strings).

## Where the history lives

The detailed record of closed debt — the 2026-04-29 comprehensive cleanup, the render/layout perf
batch, the throughput-pass follow-ups, the layout-revision tiers, the event-driven search/index
work, the `TextViewport` / `WorkspaceShell` decomposition, the 2026-06-11 deep correctness audit, the
2026-06-15/16 render/app/util/terminal closeouts, and the 2026-07-12 deferred-backlog sweep (the
cross-subsystem bug-hunt passes 5–24 closeout) — now lives in:

- `guidelines/tech-debt/archive/` — per-pass archive records (with reproduction notes and lessons),
  and the ledgers of entries resolved here: `2026-08-04-resolved-debt-ledger.md`,
  `2026-11-03-resolved-debt-ledger.md` (every TD id from 2026-08-04 to 2026-11-02 not listed
  above, with the per-pass review summaries that headed this file) and
  `2026-11-08-resolved-debt-ledger.md` (TD-406, 408, 429-434) and
  `2026-11-13-resolved-debt-ledger.md` (TD-437 to 439, 441 to 443, 445 onward) and
  `2026-11-25-resolved-debt-ledger.md` (TD-436, 440, 444, 449, 451, 453, 454, 455) and
  `2026-11-28-resolved-debt-ledger.md` (TD-435, 452, 458) and
  `2026-12-09-resolved-debt-ledger.md` (TD-462, 463) and
  `2026-12-22-resolved-debt-ledger.md` (TD-479)
- `CHANGELOG.md` — shipped, user-facing release history
- `openspec/changes/archive/` — the full proposal/spec/tasks record per shipped change

The broader 2026-04-20 architectural review is archived at
`dev-docs/archive/production-tech-debt-review.md`.
