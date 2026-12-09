# Resolved debt ledger — moved 2026-12-09

Moved from `dev-docs/project/known-tech-debt.md`'s open queue when they were
resolved or decided, with their resolutions in place. Newest first.

### TD-2026-12-09-463 — a remote open walks its mirror three times, the whole state is rewritten on every save, and a mirror is removed on the shell thread. [RESOLVED 2026-12-09]

The entry as it last stood:

> Its first two items were resolved the same day: a save appends only the entries
> that changed to `meta/state.log`, and a load walks the tree once, for both the
> sweep of abandoned write temporaries and the files no entry records, which the
> engine used to walk again for at every sync until one succeeded (see
> `dev-docs/design/remote-projects.md`, "The table is saved by what changed" and
> "The tree is walked once per load"). The file watcher's setup walk is the other
> walk of an open; it registers the watches and stays separate.
>
> - `RemoteHostService::RemoveMirror` (the `remote-remove` command) flushes the
>   engine, loads the state, stats every entry (`LocalWorkNotOnHost`) and deletes the
>   tree, all on the shell thread. It is a rare, explicit command, and it blocks the
>   window for seconds on a big mirror. `~RemoteProject` (closing the tab) likewise
>   waits for the engine's queue to drain.

Resolved in three commits the same day:

- b119b3a19: a save appends the changed entries to `meta/state.log`
  (`persistence::PersistedRecordLog`) and folds it into `meta/state` once it grows.
- fc12f98d0: `MirrorStore::Load` walks the tree once, for the sweep and for the
  files no entry records; the engine's adoption and `LocalWorkNotOnHost` take that
  list. `remote.mirror_tree_walks` counts the walks.
- The commit after it: `remote-remove-mirror` refuses at once what it can tell at
  once and runs the store's load, the count and the delete on the service's
  queue, telling the outcome in a notification keyed `remote.remove-mirror.<root>`;
  `MirrorStore::Remove` renames the mirror aside before deleting it, so a crash
  mid-delete no longer leaves a tree without its state, every file of which the
  next open would have taken for a new file to push.

`~RemoteProject` is not run when a tab closes, as the entry said: a closed
project keeps its `RemoteProject` (`RemoteHostService::ProjectClosed` only marks it
closed and disconnects). It runs at shutdown and when its mirror is removed, where
its engine, disconnected since the close, has nothing queued; it stays on the
shell thread so no engine write can follow the removal.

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
