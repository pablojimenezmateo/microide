# Resolved debt ledger — moved 2026-12-09

Moved from `dev-docs/project/known-tech-debt.md`'s open queue when they were
resolved or decided, with their resolutions in place. Newest first.

### TD-2026-12-09-462 — every switch to a big project walks and indexes its tree again. [WON'T DO 2026-12-09]

The entry as filed:

> Measured 2026-12-09 on a 120,000-file tree (optimized build, warm cache), local or
> mirrored alike, on EVERY switch to the project, not only the first. Both run on the
> `index-watcher` thread, so the window does not wait for them, but Go to File is
> empty until they finish and the CPU is spent each time:
>
> - `watch::NativeSetupWalk` walks the whole tree: 510 - 870 ms of CPU, 1.4 s cold;
> - `FileIndex::ApplyBatch::InitialBulkLoad` then rebuilds the index: 77 - 90 ms.
>
> `StartFileIndexWatcherForCurrentProject` stops the one watcher and starts a new one,
> so the index and the watches of a project that was only switched away from are
> thrown away and rebuilt. Keep them per project while its tab is open (a background
> project's tree has to stay current anyway), bounded by the kernel's watch budget.

Re-measured the same day on a 120,000-file tree in 10,000 folders (RelWithDebInfo at
b119b3a19, warm cache, `project-next` between it and a one-file project, the index
queried through the `ui` query's `overlay.index` with Go to File open):

- Go to File is not empty after a switch. The `FileIndex` moves with
  `ProjectWorkspaceState`, so the project comes back with all 120,000 files indexed
  the moment it is active; only the watcher is new.
- The switch itself costs the window under 20 ms (no shell-thread scope above the
  20 ms trace floor).
- The catch-up, off the shell thread: the setup walk 250 ms of CPU, the reload of
  the index from it 40 ms. A project's first open walks for 440 ms of CPU.

The walk is how a project that was switched away from learns what changed while it
had no watcher; keeping one watcher per open project would replace it, and that is
not a trade worth making. The tree held 10,000 watches; the user's whole inotify
budget is `max_user_watches` (65,536 here), shared with every other program, so a
handful of big inactive projects would exhaust it and file watching would break
silently everywhere, this window's active project included. The background CPU of a
switch is the cheaper cost, and nothing waits for it.

An apparent finding on the way, recorded so it is not chased again: driving the
switches with `App.settle_quiet(n)` showed the big project's index at 0 files
forever. `settle_quiet` returns at the app's next idle point, not after `n`
seconds, so every query ran while the 400 ms walk was still in flight and the next
switch cancelled it. With real waits the index is full.
