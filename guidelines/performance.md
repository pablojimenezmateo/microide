# Performance Guide

Purpose: define the durable performance expectations and measurement workflow for `microide`.

## Quick Scan

- Correctness comes first, but speed is the primary optimization target after that.
- CPU usage matters more than memory usage, especially on idle and redraw paths.
- Measure before and after performance-sensitive changes.
- Protect startup, typing, scrolling, resize, and redraw responsiveness.
- Prefer deleting redundant work over adding speculative caching.

## When To Measure

Collect evidence when work touches:

- startup or bootstrap paths
- redraw invalidation or render composition
- text layout, syntax highlighting, or editor scrolling
- project search, indexing, compare, or merge paths
- terminal rendering or buffer handling
- plugin loading, reload, or contribution dispatch

## Tools And Entry Points

- Use `dev-docs/performance/perf-harness.md` as the primary performance regression oracle.
- Run smoke scenarios locally through `microide_perf_tests` and treat `perf-runner-v1` baseline checks as the merge gate for perf-sensitive changes.
- Use `dev-docs/performance/startup-tracing.md` for startup investigation.
- Use `dev-docs/performance/runtime-profiling.md` for runtime and redraw profiling.
- Use the in-tree benchmark utilities when search or diff behavior changes.
- Keep before-and-after notes when a change claims a performance improvement.

To find *which* code to look at, start with the ranked summary rather than the
per-scope stream:

```bash
env MICROIDE_PERF_SUMMARY=1 MICROIDE_PERF_COUNTERS=1 ./build/microide/microide
```

It prints one table at shutdown ranked by self time, plus a second ranked by
main-thread time only. **Read the main-thread column first.** Self time ranks CPU
cost; main time ranks what the user waits on, and they routinely disagree — a
background tree walk and 20 git subprocesses were the top two rows of a real
startup summary and cost zero frames between them. Optimizing the top of the
self-time table would have been wasted work.

## Adding Instrumentation

- New scopes go through `util::PerformanceTrace::Scope`; new event counters go in
  the `MICROIDE_PERF_COUNTERS` X-macro list in `util/PerformanceCounters.h`
  (id and wire name in one row — do not add a parallel name table).
- Build a label that carries the path/index it ran on with
  `PerformanceTrace::ScopeLabel`, never a hand-rolled `if (Enabled())` guard
  around string concatenation. A missed guard is a heap allocation per call in
  production.
- Scope at the granularity the cost actually has. Per chunk, per request, per
  build — not per byte, per line, or per glyph. A counter on a path that runs
  millions of times costs more than it can reveal, which is why the piece tree's
  `LineView` is deliberately uninstrumented.
- Label by the stable part, not the operands: `git::RunCommand(sub=status)`, not
  the full argv. A label minted per invocation blows the 4096-label cap and turns
  the ranked table back into a log.
- If a subsystem already measures itself in a shape a scope cannot wrap, feed
  the number in with `PerformanceTrace::RecordSampleNs` instead of adding a
  second measurement.
- Instrumenting a file adds a link dependency on the tracer. Bench and fuzz
  targets list their sources by hand; append `MICROIDE_INSTRUMENTATION_SOURCES`
  rather than naming the util files individually (fuzz targets get it
  automatically). Fuzz-target link breaks are silent — no default build flow
  compiles them.

## Redraw And Interaction Rules

- Treat typing, scrolling, mouse movement, and resize paths as latency-sensitive.
- Keep dirty-region invalidation explicit and reviewable.
- Avoid hidden full-frame repaint regressions.
- Be careful when adding work to hover, caret, or animation-related paths.
- If a feature adds background work, verify that it does not create idle CPU churn or unnecessary wakeups.

## Optimization Heuristics

- Remove redundant work before reaching for caches.
- Keep caches scoped, invalidated explicitly, and justified by measured wins.
- Push expensive integration work off hot UI paths when that does not compromise correctness.
- Prefer focused data-flow cleanup over broad cleverness that obscures ownership.
- A `std::vector` that carries one or two small structs on a per-event path is a
  heap round-trip for nothing. Two replacements live in `src/util`, and they are
  **not** interchangeable — picking the first where the second belongs silently
  drops data:
  - `util::InlineVector<T, N>` — fixed capacity, no heap fallback. For a cap that
    is a *design fact* enforced upstream by a shared constant (`kMaxEditorGroups`),
    where exceeding it is a bug.
  - `util::SmallVector<T, N>` — inline storage with a heap spill, trivially
    copyable `T` only. For a size that is usually small but genuinely unbounded
    (per-event redraw damage).
  - `util::ReserveGrowing` (`util/ScratchVector.h`) — for a reused `std::vector`
    scratch buffer whose size grows a little each refill.
  When you pick an inline capacity, add a counter for the spill and read it from a
  real scenario. The redraw damage list was sized at 4 by inspection and spilled on
  *every* menu-hover event; the counter said 7 and it became 8.

## Memory The Allocator Keeps

glibc's malloc does not return a freed chunk below the top of its heap, its mmap
threshold rises to 32 MB with the first big buffers freed, and a worker thread's
arena keeps its 64 MB heaps. After work on a huge file the tables of later ones
therefore live in the heaps and stay resident when they are freed: after one 50 MB
diff the compare-build thread's arena held 65.6 MB with 27 KB in use.

The containers that hold megabytes per document do not allocate there. A
`util::LargeVector` (`util/LargeBlockPool.h`) takes every buffer of 256 KB or more
from `util::LargeBlockPool`: a mapping of its own, in size classes of an eighth per
doubling. A released block of up to 32 MB is kept and serves the next request of
its class, so work in progress maps nothing new and faults no page twice; a larger
block is unmapped at once, as malloc's own mappings are. The diff's ops and rows,
the line tables of the compare build, `FlatDedupSet`, the compare tab's line-row
tables, `SurfaceTokenWindow` and the piece tree's nodes and newline tables are
`LargeVector`s. So is text held whole: a `util::OwnedText` owns either a
`std::string` or a pooled `LargeVector<char>`, and it is what a compare side
(`compare::CompareTextBuffer`) and a document's original text
(`PieceTree::original_`) are. A compare of two files reads each straight into a
pooled buffer (`util::ReadTextFilePooled`, `ReadFileCompareInput`), a diff's
working-tree side is read the same way, the text a compare build works on is
serialized into one (`PooledCompareText`), and loading makes line endings
canonical in place (`ClassifyBytes`) or into a pooled buffer (`LoadContent`), so a
load allocates no second copy of the file in the heap. Under a sanitizer the pool
serves nothing and they are plain vectors.

A compare rebuild after an edit copies no document on the shell thread: it hands
the worker a `TextViewport::TextSnapshot` (the piece tree's spans, shared), and the
worker serializes it into the pooled text (`RunCompareModelBuild`). The counter
`editor.document_serialized_bytes` counts what is serialized, on either thread.

Closing content hands the kept blocks back: `TabCoordinator` gives the closed tab
to `ReleaseClosedContent` (`services/ClosedTabHeapRelease.h`),
`util::FreedHeapTally` adds the bytes up, and at 4 MB the shell posts one job to a
background executor. The job does not own the tab. `TakeClosedContent` moves the
large parts of every closed tab of 4 MB or more into a `ClosedContent` (the
viewports with their documents, the folding model, the compare and merge models,
the presentation rows, the wrap layouts, the token windows, the line maps, the
texts) and the `TabEntry` dies where it lived, on the shell thread; what the
worker destroys only frees memory, which `CheckClosedContentHoldsOnlyInertBuffers`
holds for the type (`dev-docs/project/architecture-invariants.md`). The job's
`ClosedContentRelease` destroys the content and calls
`LargeBlockPool::ReleaseKeptBlocks()` in its destructor, so a release that is
cancelled in the queue (`Cancel`, `Drain`, shutdown) still releases; closing a
project hands its open tabs over the same way. A moved-from viewport still shares
its document, so the hand-over resets the tab's `editor_state`, `compare` and
`merge` before it posts. The release takes the list under the pool's mutex and unmaps outside it
(`madvise(MADV_DONTNEED)` first, so the pages go under the shared mapping lock and
the `munmap` that follows has nothing to zap). No allocator lock is held over any
of it. Nothing runs while nothing closes.

It replaced a `malloc_trim` on that executor, which holds each arena's lock for
its whole walk: a shell-thread allocation or free that needs the arena waits.
Measured 2026-12-27, 20 closes of a 50 MB diff per arm, each followed by typing
into the next tab, an `LD_PRELOAD` shim timing every allocator call of the shell
thread (ms, median / worst; the machine was loaded, so judge the difference):

| | content and pool released on the worker | pool release, content freed by the shell | `malloc_trim` | no release |
| --- | --- | --- | --- | --- |
| release work on the worker | 82.4 / 132.4 | 20.2 / 37.5 | 8.2 / 18.6 | - |
| longest shell-thread allocator call overlapping it | 0 / 4.1 | 0 / 2.1 | 5.2 / 8.8 | - |
| longest shell-thread allocator call in the close | 0 / 4.1 | 7.4 / 10.7 | 9.6 / 17.0 | 8.7 / 10.9 |
| shell-thread allocator calls over 0.2 ms in the close, summed | 0 / 4.1 | 15.1 / 26.0 | 54.3 / 93.2 | 46.1 / 61.1 |
| resident after the close (MB) | 169 / 171 | 171 / 175 | 168 / 198 | 235 / 293 |

The first column is what ships, measured again on 2026-12-28 with the hand-over a
`ClosedContent` and the texts pooled; a zero is "no call over 0.2 ms".

The trim's wait grows with the heap it walks (539 MB took about 50 ms of kernel
time in one call from gdb), so it could pass a frame; the pool's release cannot
make the shell thread wait on a lock, and with the closed content destroyed on
the worker the shell thread frees none of it.

Three rounds of opening and closing diffs of 50, 16, 8, 4 and 2 MB files (five
typed characters and five undos in each), resident set after each round's close
(168 MB at start), page faults per round:

| | resident after close | minor faults per round |
| --- | --- | --- |
| no release | 704 / 723 / 723 MB | 910k / 707k / 702k |
| the pool, its release, every whole text pooled (two runs, 2026-12-28) | 198 / 199 / 218 MB and 181 / 181 / 181 MB | 849k / 807k / 811k and 962k / 975k / 996k |
| the same with only the rebuild's text pooled | 244 / 259 / 261 MB | 875k / 825k / 807k |
| the pool with the rebuild's text a `std::string` | 273 / 309 / 311 MB | 871k / 801k / 793k |
| `malloc_trim` after a close instead | 176 / 195 / 203 MB | 915k / 836k / 833k |
| fixed `M_MMAP_THRESHOLD` of 1 MB instead | 192 / 192 / 192 MB | 1735k / 1686k / 1613k |
| fixed `M_MMAP_THRESHOLD` of 4 MB instead | 289 / 331 / 364 MB | 1634k / 1338k / 1290k |

The fixed thresholds were rejected: every buffer above one is a fresh mapping, up
to a million more page faults per round while the files are open and worked on.
With the texts pooled the pool is level with the trim over three rounds: 181 to
218 MB in two runs against the trim's 176 to 203 MB, the two runs further apart
than the two arms. The main arena holds 92 MB with 65 MB in use after the rounds (155 MB held
while the files were read into `std::string`s); what it still keeps free, 14 to
53 MB by `heap.free`, is not text.

It levels off after five rounds at about 208 MB. A run of twenty (2026-12-27)
ended its first five at 179, 196, 196, 203 and 208 MB and the fifteen after them
between 207.6 and 207.9 MB, with one at 200 MB. That is the ceiling to compare
with: a build that passes it by more than one buffer of the largest file has
something new that stays.

It is fragmentation, not a leak. A shim that records each block of the main
arena with its call stack found 63.9 MB in the same 60 200 blocks after every
round from the first to the seventh, in an arena that stops growing at the second
(92.5 MB). Of the 27 MB free in it, 18 to 21 MB is one run at the top, below glibc's
trim threshold, which rises with the largest buffer it ever unmapped; most of
the rest is held apart by what the first frames of the first diff allocate and
keep: the driver's slabs (two of 1 MB) and the 336 textures of the string cache,
with SDL's property tables for each. No block of the editor's own above 100 KB is
among them.

The runs that keep less fault more: the second run and the first
rounds of the third took about a million faults a round, against the trim's 833k
to 915k. Serializing the rebuild's text into a `std::string`
on the worker was measured too and rejected: its arena kept a 53 MB heap after
one 50 MB diff (218 MB resident after the close instead of 169 MB). The `status` query's
`heap.free` shows what the main arena holds.

The perf harness counts `operator new` calls; a pooled buffer is not one, so a
scenario's allocation count no longer includes its buffers of 256 KB and more.

## Reading A Measurement

Most reported regressions are not regressions. Before spending time on a number,
apply the triage in `dev-docs/performance/perf-harness.md` § Reading A Measurement:
re-run anything flagged at `ITERATIONS=25`, treat identical allocation counts on
both sides as proof no extra work is being done, and check the machine was quiet.
`max_wall_ms`-only movement with a flat p50 is a single sample.

## Validation

- For changes that can affect startup, typing, scroll, project switch, search, compare/merge, or idle behavior, run targeted perf-harness scenarios and compare baseline deltas.
- Compare measurements before and after the change.
- Call out tradeoffs when a correctness fix knowingly costs performance.
- Update docs when the performance workflow, benchmark expectations, or preserved constraints materially change.

## Durable Budget Contract

The authoritative latency, CPU, idle, and measured-before-merged policy lives in
`openspec/specs/performance-budgets/spec.md`. This guide explains the workflow; the spec defines
what changes must prove before merge.

## Declared Size Caps

- Markdown reading view: a document over 8 MiB
  (`MarkdownViewService::kMaxDocumentBytes`) is never snapshotted, parsed or laid out;
  the view shows one line saying the document is too large. The editor has no single
  large-file threshold to share, so the view declares its own, the size the editor
  already stops at for whole-content disk checks (`util::FileSignature::kMaxConfirmBytes`).
  The reading view's scenarios (`markdown_view_*`) measure documents under the cap.
