# MicroIDE Performance Findings

What each performance pass measured, shipped and rejected, April to September 2026:
the full record (3,700 lines) moved, verbatim, to
[`../archive/performance-findings-2026-04-to-2026-09.md`](../archive/performance-findings-2026-04-to-2026-09.md)
on 2026-11-14. Search it before re-measuring something -- a tempting change may
already have been measured and rejected there. Its April "Still Worth Doing" list is
not a backlog: open performance debt lives in
[`../project/known-tech-debt.md`](../project/known-tech-debt.md), and the experiments
that must not be retried are its "Guardrails" section.

How to measure: [`perf-harness.md`](perf-harness.md),
[`runtime-profiling.md`](runtime-profiling.md),
[`startup-tracing.md`](startup-tracing.md).

Add a new pass's findings here, newest first, as its own dated section.

## 2026-12-19 notes sync: what the link costs

`tools/qa/remote.py WN` on the loopback host (`MQA_REMOTE_MEASURE=1`, redraw verifier
off), with a remote project open and settled, measures `notes.sync_host` off and then on
over the same 15 s window, one note write, and a first link of 2 000 notes:

| measure | sync off | sync on | budget |
| --- | --- | --- | --- |
| client idle CPU | 0.071 % | 0.074 % (+0.003) | +0.25 % |
| client idle wakeups | 13.6/s | 14.5/s (+1.0) | +6/s |
| host server idle CPU | 0.027 % | 0.035 % | 0.2 % |
| host server idle wakeups | 2.0/s | 2.3/s (+0.3) | 10/s |
| host server RSS | 15.9 MB | 16.8 MB (+0.9) | 32 MB |

The client's extra wakeup is the notes session's heartbeat on its `remote-io` thread
(one ping every 2 s and its pong); the server's is the same ping answered. Nothing else
wakes: the link's worker sleeps on its condition variable until a save, a report or a
push deadline, and the Notes place's watch exists only while the place shows.

One note write (typed, saved, `notes-sync`) lands on the hub in 0.21 s. Over that window
the host server read 593 B in 26 calls and wrote 3 310 B in 12, heartbeats and the note's
own file write included (`/proc/<pid>/io`): one push and its acknowledgement, no listing.

A first link of 2 000 notes (20 folders of 100) takes 4.1 s wall; CPU client 2.82 s, of it
1.28 s on the shell thread, server 2.04 s; peak RSS client 230 MB, server 18 MB; the host
server read 1.28 MB and wrote 0.67 MB. The shell thread's 1.28 s is not profiled yet: the
link's own work runs on its worker and the engine's queue, and its status reaches the
shell coalesced, one refresh at a time, so the likely cost is the frames that refresh
asks for while the count of waiting notes falls.

## 2026-12-13 reading view: what a document snapshot costs

The Markdown reading view (`markdown-reading-view`) parses a `TextViewport::SnapshotText()`
off the shell thread, so the shell thread's only per-edit cost is taking the snapshot.
`MarkdownView/SnapshotCostDoesNotGrowWithTheDocument` measures it
(`MICROIDE_REPORT_SNAPSHOT_COST=1` prints the time):

| document | after 200 one-character edits | per call (unoptimized build) |
| --- | --- | --- |
| 4 KB | ~400 pieces | 118 us |
| 1 MB | ~400 pieces | 133 us |

The snapshot walks the piece tree and copies span views and buffer owners, never bytes:
its cost follows the number of pieces, not the document's size, and in a perf build the
test asserts a 1 MB snapshot allocates no more often than a 4 KB one. That is cheap enough
per edit, but a burst of keystrokes inside one frame would take a snapshot each, so the
view takes its snapshot at frame preparation: at most one per frame, and only for a view
on screen whose document's `content_revision` moved.

`markdown_view_typing` holds the whole per-keystroke price against the same typing with
no view, both quiesced alike between keystrokes: the median keystroke takes 6 shell-thread
allocations without a view and 14 with one, the difference the snapshot's vectors and
shared state plus the job posted with it (the scenario allows 10). Three costs it found
on the way are gone: the snapshot grew its span, owner and traversal-stack vectors by
doubling, about nine allocations a call (they are now reserved from the live node
count); the frame compared
every tab's path to the view's document through `lexically_normal()` (now only a path
that has `.` or `..` parts is normalised, `SameDocument`), and each job copied the view's
document path and scope (now one shared `MarkdownPlace`).

## The passes in the archive, newest first

- 2026-09-20 instrumentation pass: two gates measuring a no-op, and the two O(n²) the scenario written to replace them found immediately
- 2026-08-17 compare pass: "does this have to happen?" was the wrong question
- 2026-08-17 interaction pass: three shapes, and one of them was invisible to the suite
- 2026-08-17 launch, third pass: the ignore filter was 73 % of the tree walk, and a zero said otherwise
- 2026-08-17 launch, second pass: the shell thread was waiting, and the retained scene was dead
- 2026-08-15 launch: what the shell thread does before the window is on screen
- 2026-08-13 (seventh pass) the two per-line caches free what the next frame rebuilds
- 2026-08-06 (sixth pass) opening a file you already have open (perf-runner-v1)
- 2026-08-05 (fifth pass) no caller wants the whole line (perf-runner-v1)
- 2026-08-05 (fourth pass) the rest of the long-line interactions (perf-runner-v1)
- 2026-08-05 (third pass) closing the render and folding paths on a long line (perf-runner-v1)
- 2026-08-05 (second pass) closing the edit path on a long line (perf-runner-v1)
- 2026-08-05 the edit path on a line with no newlines in it (perf-runner-v1)
- 2026-08-04 `FoldingModel` rewrite, ninth round (perf-runner-v1)
- 2026-08-04 measurement pass, eighth round (perf-runner-v1)
- 2026-08-03 measurement pass, seventh round (perf-runner-v1)
- 2026-08-01 measurement pass, sixth round (perf-runner-v1)
- 2026-08-01 measurement pass, fifth round (perf-runner-v1)
- 2026-08-01 measurement pass, fourth round (perf-runner-v1)
- 2026-08-01 measurement pass, third round (perf-runner-v1)
- 2026-08-01 measurement pass, second round (perf-runner-v1)
- 2026-08-01 measurement pass (perf-runner-v1)
- 2026-07-31 measurement pass (perf-runner-v1)
- 2026-07-04 measurement pass (perf-runner-v1)
- Fixed 2026-07-02 (compare/merge render allocations + sidebar status cache)
- Recent Optimization Pass (2026-04-22)
- Second Performance Pass (2026-04-23)
- Deep-Dive Findings (2026-04-23)
- Recent LSP Optimization Pass
- Throughput Bottleneck Performance Pass (2026-05-13)
- Plugin-Rendering Zero-Cost Verification (2026-06-26)
- Deep First-Paint Freeze Fix (2026-06-27)
- Large-file overhaul — Phase 4: direct-load fast path
- Large-file overhaul — Phase 5: incremental buffer-local find
- Large-file overhaul — Phase 6: multi-caret edit capture regression + Snapshot audit
- Compare/Merge Allocation Pass (2026-06-29)
