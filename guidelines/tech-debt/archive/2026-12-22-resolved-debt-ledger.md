# Resolved debt, 2026-12-22

Moved, verbatim, from `dev-docs/project/known-tech-debt.md`; the last paragraph of each says how it closed.

### TD-2026-12-05-459 — a keystroke in a diff still costs O(file) on the main thread.

c97037139 and the commit after it took typing into a diff with a 50 MB editable side
from ~440 to ~170 ms a key (release-equivalent build under Xvfb, whose software
rasterizer is about half of what is left): the left side's line split and lexer
state are kept across rebuilds, the right side's lexer checkpoints are carried
across an edit (those before it re-based, those after it adopted once a rescan
meets one in the same state), and the byte scans, the second serialization and the
linear row lookups are gone. `RefreshCompareTabDerivedState` still rebuilds the
whole model per key, and what remains scales with the file, not the edit
(frame-pointer profile of eight keys, share of the main thread):

- `TextViewport::SerializeDocumentText` of the right side (one buffer copy since
  414cbb438, still ~14%: a fresh 50 MB string's page faults) and its re-split into
  line views (~10-14%): only an edit-local rebuild avoids them -- re-diff the
  window between the equal rows around the edit and splice it into the model, the
  rows after it renumbered by the line delta. The rows' `right_text` views point into
  the model's single right buffer, so the splice needs the model to own the edited
  window's text separately (or the rows to address the viewport's lines);
- `MarkCompareModelBuilt`'s line-to-row index (~6%), rebuilt over every row;
- the common prefix and suffix the checkpoints and the byte census each take of
  the old and new right text (~3% each, block memcmp).

Reproduce: `compare-files base.txt big.txt` on a 50 MB text file with one line
changed, then type into the right side (the measurement script used the QA driver;
a perf-harness scenario for it would guard the result).

Resolved 2026-12-06 by 9d2424bd6, found stale on 2026-12-22: a compare over 1 MiB rebuilds its model on a
worker and keeps painting the one it has; only a smaller one rebuilds in place. What still scales with the
file on the main thread for a large one is the copy of the right side that the worker gets.

### TD-2026-12-16-474 — relative XDG base-directory variables are resolved against the working directory.

The XDG base-directory spec says a relative `XDG_STATE_HOME`,
`XDG_CONFIG_HOME`, `XDG_DATA_HOME` or `XDG_CACHE_HOME` is invalid and must be
ignored. `ResolveUserDirectory`'s `xdg` lambda in
`src/platform/AppDirectories.cpp` uses it as given, so state lands under
whatever directory the app was started in: a QA run that passed relative
paths "lost" its restored tabs because each launch ran in a fresh `/tmp/mqa-*`.
The fix is in that one reader (treat a non-absolute value as unset), plus a
test.

Resolved 2026-12-22: `BaseDirectoryFromEnvironment` reads every XDG base directory and takes a relative one
as unset; the font roots, the git sandbox, the control socket and the ssh control directory go through it.

### TD-2026-12-16-475 — marking a file reviewed recounts every file of the review, at O(files × marks).

`CountReviewedFiles` (`src/workspace/git/CompareTabReview.cpp`) calls
`BranchReviewStateService::FileStatus` for each of the review's files. Each
call copies the target, normalizes the path and scans the target's
`reviewed_files` linearly. At 20,000 files one mark costs 15 ms and 198k
allocations (`review_open_wide_branch`, phase `review.mark_file_wide_branch`),
and the cost grows with every file already marked. The fix: walk
`FindTarget(target)->reviewed_files` once and look each mark up with
`ReviewFileList::IndexOf`, counting distinct indices other than the tab's own
file (whose status uses its diff model). Re-record the scenario's baseline: the
phase's allocations fall to the tab's own work.

Resolved 2026-12-22: `CountReviewedFiles` walks the target's marks once and looks each one up in the
review's index.

### TD-2026-12-20-479 — two windows on one remote project share its mirror store. [RESOLVED 2026-12-22]

The entry as it last stood:

> The notes link locks its store (`MirrorLock`, `<notes>/.sync/lock`), but a remote
> project's mirror (`MirrorStore::DefaultDirectory(host, root)`) takes no lock. Two
> microide windows that open the same remote project each run a `MirrorSyncEngine` over
> the same `meta/`. Both write the table (`SaveBase`, `AppendDelta`) without
> coordination: the last table written wins, a delta one appends can be compacted
> away by the other, and a base one recorded can be replaced by the other's. One
> engine's start clears `incoming/` and can remove a fetch the other has in flight
> (the fetch fails and is retried). The host's compare-and-swap keeps the host safe:
> the losing engine gets a conflict and keeps a conflict copy. The fix decided with
> the user: the remote-project opener takes the same `MirrorLock`, and a second window
> is refused with a banner saying the project is open in another microide window.

Resolution: `RemoteProject::Open` takes the mirror's `MirrorLock` (`meta/lock`, an
`flock` the kernel drops with the process) before it writes or loads anything, and a
window that finds it held is refused: "it is open in another microide window". Removing
a mirror takes the same lock. Closing a project used to keep its `RemoteProject` alive,
marked closed, until the window closed, so the lock would have outlived the tab. Closing
now hands it to a thread of its own, which lets the mirror go first
(`RemoteProject::ReleaseMirror`: calls in flight fail, the engine saves its table and
ends, the lock goes) and only then waits for the ssh session, whose connect can hang
for as long as its timeouts. A reopen in the same window meanwhile takes the lock over
(`MirrorHandover`), and its engine loads the table, on its own queue, only after the
old one has let go.
