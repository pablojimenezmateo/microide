# Resolved debt, 2026-12-27

Moved, verbatim, from `dev-docs/project/known-tech-debt.md`; the last paragraph of each says how it closed.

### TD-2026-12-20-481 — `MirrorSyncEngine.cpp` was 2773 code lines and did three jobs. [RESOLVED 2026-12-27]

Notes sync grew the engine from 2131 to 2773 lines. It decides what to do with each
listed row, executes the pulls, pushes, deletes and tree ops on the host, and owns
conflicts, held deletes and the host-change history. `CheckSplitPendingFilesRatchetDown`
caps it, so it cannot grow further. Lower the cap whenever the file shrinks.

Done (2026-12-23): which paths are on their way, the batches and who waits for whom
are `MirrorPullSchedule`, which calls no host and has tests of its own. The removal
record is `HostRemovals`, and the copies set aside after a delete are `RecentlyDeleted`.

Done (2026-12-27): what a listed row and a path the host no longer lists mean for one
entry is `MirrorReconcile` (`ReconcileListedRow`, `ReconcileUnlisted`). It reads the
entry the table holds and the file here, and returns the entry to write or erase, the
change on the host to record and what it adds to the `MirrorPlan`. It calls no host and
no engine, and `MirrorReconcileTests` test it with a store alone. The engine applies
each result at once (`WriteReconciled`), so it is still the table's one writer and a
later row of the same pass sees an earlier row's write.

Done (2026-12-27, second step): the rest of what a pass decides. Which host change is a
rename is `HostRenamesAmong` over `RemovedFromHost`: the renames are steps the unit
returns and the engine carries (`CarryToHostRename`: the file move, the table writes)
before the rows are decided. Steps were chosen over an overlay of the unit's own writes
because they need no state at all: a carried rename is in the table when the rows read
it, and an overlay would be a second table to keep equal to the first. What a full
listing answers and no longer names is `AgainstListing`, what a delta removes is
`UnlistedByDelta`, and a row the host cannot read is `ReconcileUnreadableRow`. The
mass-delete rule is `HeldDeletes`: the held paths, when they were held and when the
repository moved, with the time passed in; it reads `RecentlyDeleted` and the plan.

Settled (2026-12-27): the engine drives the pass, row by row, and that is the design, not
a remainder. One function from a snapshot to a list of every write was measured for a
first listing of 50,000 files (a counting harness over `ReconcileListedRow` and
`MirrorStore::Put`, the two built the same way). The listing's rows hold 8.4 MB. Today's
loop peaks 30.5 MB over its start, all of it the table and the pulls it plans. The list
peaks at 49.3 MB with its size reserved and 54.6 MB without, so it costs 18.8 to 24.0 MB
more at the peak, two to three times the listing itself, and 20 to 50 % more bytes
allocated (the count of allocations is the same). A row reads only its own path, so the
loop loses nothing by writing each result at once. Do not buffer the writes.

Done (2026-12-27, third step): sending is `MirrorPusher` (read what waits, write the
batch to the host, record the answer through `SettlePush`). It reaches the table only
through the engine's writer (`MirrorPusher::Engine`: `put_entry`, `save`, `push_later`
…), so the engine is still the one writer and its mutex invariant is unchanged.

Done (2026-12-27, fourth step): the deletes are `MirrorDeleter` (`DeleteTreeOnHost`: a
tree removed here, sent to the host file by file and then its folders; `DeleteHere`: what
the host removed, set aside or moved to the trash; `Restore`: a held delete's files put
back). It is handed the ledgers it records in (`RecentlyDeleted`, `HeldDeletes`,
`HostRemovals`, the trash failures) and the engine's writer (`put_entry`, `erase_entry`),
and both rules name it: it writes no table entry itself and reads no environment.

Done (2026-12-27, fifth step): settling one conflict is `MirrorConflictSettler` (`Settle`:
read the three sides, ask the policy, then take the host's, keep this machine's, write
the merge or keep both with a named copy). `ConflictSides` and `Settlement` are its
types. It is handed the engine's writer and what the engine still owns of a settlement:
the resolution (`take_host`, `keep_local`, `take_host_keeping_the_copy`), the kept
version and the rename carrying. The engine keeps the loop over the conflicts
(`SettleConflicts`), which reads them under its mutex.

Done (2026-12-27, sixth step): the pulls are `MirrorPuller`. It owns what only a pull
needs: the `MirrorPullSchedule` (the launched batches, who waits for whom), the incoming
folder's file names, the token that lets a transfer's answer find it after the engine is
gone (`Detach`, called by the engine's destructor before its queue stops), and the two
counters of the status (`pulled_as_delta`, `pulled_from_store`, now atomics the engine's
`status()` reads, so applying a pull takes the engine's mutex only through the writer).
Its entries are `Run` (a pass's pulls: fill from the object store, start the schedule,
launch), `PullNow` (the interactive pull of `Prioritize`) and `StreamPriorityPull`;
`LaunchPulls`, `PullsArrived`, `ReleasePulls` and `ApplyFetched` are private to it. It is
handed the engine's queue (answers are posted to it, so a pull is still applied in line
with every other table write), the transfer (`RemoteWorkspace`), the store to read and
the object store, and the engine's side as `MirrorPuller::Engine`: the writer
(`put_entry`), the kept version (`keep_replaced`), the unreadable record, what a path
the host no longer has means (`host_no_longer_has`), the pass's epoch, the count of
transfers under way that `Flush` waits for (`begin_transfer`, `end_transfer`), and the
two moments the engine acts on (`pulls_released`: the rescan it owes; `run_drained`: the
save it deferred). The engine keeps `Prioritize` and `Execute`, which decide what to
pull, and asks the puller `idle()` / `nothing_underway()` where it read the schedule.
Both rules name the unit: it writes no table entry itself and reads no environment.

Done (2026-12-27, seventh step): the user's resolution of a conflict is beside `Settle`
in `MirrorConflictSettler` (`Resolve`, `FetchMergeSides`; `Resolution` and `MergeSides`
are its types), which removed three of the operations the settler was handed
(`take_host`, `keep_local`, `take_host_keeping_the_copy`). The copies of host content
the user looks at are `HostCopies` (`Current`, `Write`, `OfHostFile`), handed to the
settler and used by the engine for the history's copies and the rename carrying.

Done (2026-12-27, eighth step): the tree operations are `MirrorTreeOps` (`Record` what
the user did, `Drain` it to the host one operation at a time, `Covers` for the scan;
`LocalTreeOp` is its type). It is handed the deleter, the removal record and the
engine's writer. `TreeOpNow` lost a `CreateFile` branch nothing could reach: `Drain`
builds its operations from the pending list, which holds no file creation.

Closed at 1240 code lines. What the engine still holds is one job on one queue: the pass
(`SyncNow`, `ApplyWatchDelta`, the reconcile glue, the rename carrying, adopting
untracked files), the table's one writer with its persistence and its status, and a
constructor that is the wiring of its units. Each of those reads or writes the same
state in the same order, so a further unit would be handed that state back operation
by operation (the pulls already need fourteen for 310 lines). The family limit of 800
to 900 lines does not apply; `CheckSplitPendingFilesRatchetDown` holds the file at 1240
with that reason in its message, the cap only goes down, and a new job goes into a unit
of its own.

### TD-2026-12-11-464 — 102 spacings written as a bare number in an expression are off the token grid. [RESOLVED 2026-12-27]

`CheckInlineSpacingRatchetsDown` counts an `8`, `12`, `14`, `16` or `18` float
literal used as the operand of `+`, `-` or `*` in `src/workspace` and holds the
count at its cap, 102 (`kMaxInlineOffGridSpacings`); the rule's violation list names
every site. The ones that were an on-grid inset counted twice are gone and changed
no pixel: a text field's text width (`TextFieldTextWidth`, nine fields), and the
status-bar hover, the editor's inline-control hover and the compare row rect
(`2.0f * ui::kGapS` / `kGapM`).

What is left moves pixels when it moves, and each is a judgment the 4A.4 policy
states only in general ("each 8 and 12 becomes 6 or 10, each 16 becomes 10 or a
sum of tokens; a glyph's own extent is not a gap and stays"):

- compare and merge geometry, 25 sites in eight files (`shell/WorkspaceShellCompare.cpp`,
  `shell/WorkspaceShellMerge.cpp`, `render/WorkspaceShellRenderCompare.cpp`,
  `render/WorkspaceShellRenderMerge.cpp`, `WorkspaceLayoutMergeAndChrome.cpp`, the
  two mouse coordinators, `services/EditorBlameOverlayService.cpp`): the pane inset
  of 8, the 8 under the header row and the 16 that is both insets are one layout
  written in three places (layout, hit test, paint). They move together, behind
  named constants in one header, or not at all;
- the menu bar and its popups, 16 (`shell/WorkspaceShellMenu.cpp`,
  `render/WorkspaceShellRenderPrimitives.h` `WindowDragRegion`, `MenuPopupPaint.cpp`,
  `WorkspaceLayout.cpp`): the bar's edge inset of 8 against the content inset of 10;
- the tab strips, 9 (`services/TabStripService.cpp`): the 8 and 12 before the
  overflow and new-tab buttons;
- the settings overlay, 16 (`render/WorkspaceShellRenderSettingsOverlay.cpp`,
  `render/RenderViewModelBuilder.h`, `RenderViewModelBuilderSettings.cpp`): row text
  at 12, the footer at 14, the empty label at 18 -- `workspace-surfaces-redesign`
  rebuilt this surface and kept them;
- the debug pane's columns, 5; the hover popup's buttons, 4 (`+ 18.0f` is the
  button's padding around its label); the picker rows, 7 (`OverlayPaint.cpp`,
  `RenderViewModelBuilder.cpp`); the prompt dialog's 16 inset, 3; and eighteen
  single ones, some of which are a glyph's extent and only need a name
  (`DrawCheckGlyph`, the fold hit strip of 18, the drag ghost's offset of 14).

The count comes down by surface: one surface per change, its layout, hit test and
paint together, checked on screen (`tools/run-checks.sh qa`, and the media
regenerated where a screenshot shows it), the cap lowered to the new count.

Closed on 2026-12-27, the user having decided that they move to the grid: all 102 moved in
one change, with the shared geometry named (`kDiffPaneInset`, `kPromptDialogInset`,
`kStatusItemPadding`, the editor's text insets), and the cap is zero.

### TD-2026-12-20-478 — a hung name lookup holds a phone's connection attempt past its budget and its cancel. [RESOLVED 2026-12-27]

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

Looked at again on 2026-12-27, and not fixed, because every cancellable lookup
resolves fewer names than `getaddrinfo` does. `android_res_nquery` and the Java
`DnsResolver.query` (API 29, with a `CancellationSignal`) are the same path in the
platform: one raw query through `resolv_res_nsend`. In the DnsResolver module's
sources that path sets no mDNS flag, walks no search domains and reads no hosts
table; all three live in `getaddrinfo.cpp` only (`setMdnsFlag` and `res_searchN`
in `dns_getaddrinfo`, `files_getaddrinfo`). So a host saved as `desk.local`, or by
a short name that the network's search domain completes, would stop resolving.
`android_getaddrinfofornetwork` keeps the semantics and blocks like `getaddrinfo`.
What keeps every name is the blocking platform lookup on a thread that the attempt
does not wait for (on the Kotlin side `InetAddress.getAllByName`, the addresses
handed to the bridge), which is the parked thread that was rejected. The choice is
the user's: fewer names with a real cancel, or every name with a pool thread held
until the platform gives up (10 s measured).

Closed (2026-12-27), as the user decided: every name keeps the platform's own lookup,
and the attempt does not wait for it. `HostLookup` (`src/mobile/HostLookup.h`) runs
`getaddrinfo` on a pool of 4 threads and waits for the answer together with the cancel
and the budget, so a hung lookup ends its attempt at once. The lookup copies the name
and holds the answer weakly: once the attempt is gone it has nothing to write to. At most
4 lookups hang at a time; a fifth name waits for a place within its own budget, and a
lookup nobody waits for any more is not begun. An address that is a number is read where
the attempt runs and needs no place. The pool is never destroyed, since that would wait
for a hung lookup. `MobileSsh/AnAttemptLeavesALookupThatHangs` and
`MobileSsh/LookupsThatHangDoNotPileUp` hold it with an injected resolver.
