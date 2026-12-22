# Validation Traps

How to avoid concluding the tree is healthy when it is not. Every item here cost
real time at least once; several were green checkmarks over live defects.

The theme: **a passing check is only evidence if the check could have failed.**
Most entries below are ways that stopped being true without anyone noticing.

## One caret is not the shape the bugs are in

`tools/qa/run.py invariants` (formerly `tools/sweep-editor-invariants.py`) checks algebraic properties (undo restores it,
the inverse restores it, sorting twice changes nothing) for every editing command
at every probed caret -- and until 2026-09-14 every probe reset to a SINGLE
caret. A command could be correct for one cursor and lose data for three, and the
run stayed green. That is the exact shape of the multi-caret line cut that
deleted every cursor's line while copying only the primary's: a cut/paste
inverse failure, in a suite whose whole job is inverse failures, that the suite
could not reach.

The `MULTI_CURSOR` caret setup closes it. Two lessons came with it:

- **A new property can be wrong.** It fired immediately on `move-line-up`/`down`,
  which are genuinely NOT inverse under several cursors -- `MoveLines` drops only
  the region blocked at the buffer edge and moves the rest, as VS Code does. The
  fix was to narrow the property and write down why, not to change the product to
  satisfy a check I had just invented.
- **Read the applied counts, not just the verdict.** `outdent-lines` applied in 4
  of 66 cases, because no probed caret sat on an indented line -- so its inverse
  was very nearly untested while reporting green. The counts are printed for this
  reason; a low one means the property held vacuously, not that the command is
  sound.

## Two files, one question

A constant defined in two files is two answers to one question, and only one of
them is enforced. `kMaxRequestLineBytes` existed on both sides of the control
wire -- the client's comment saying it mirrored the server's, at 16x the value --
so the client framed request lines the server answered by shedding the
connection, with nothing reporting why. The merge toolbar's button metrics and
the sidebar list's origin had not drifted yet, but each was re-derived by the
side that PAINTS and the side that HIT-TESTS, so a change to either copy moves
the buttons away from the clicks.

`tools/duplicate-constant-scan.py` reports every `constexpr` name defined in more
than one file and exits 1 for any group not listed in its `ACCEPTED_DUPLICATES`
with a reason. A shared name is not automatically a bug -- `kInset` means
different things in three panels -- so the list is the point: it is where
"deliberately separate" is written down, and a stale entry fails the run too, so
it cannot rot into a rubber stamp.

The comment form of the same trap is worth grepping by hand: a comment asserting
that two paths agree ("mirrors", "matching", "same as") is a testable claim, and
three of the five found this way were false.

## Build And Test Result Traps

### A failed build leaves ctest reporting 100%

`cmake --build build` failing does **not** stop `ctest --test-dir build` from
running. The previous `microide_tests` binary is still on disk, so ctest reports
`100% tests passed, 0 tests failed out of 24` against code that no longer
compiles. Hit on 2026-07-27 after a symbol deletion: four compile errors, then a
clean green ctest run.

It is easy to walk into because the usual habit is piping the build through
`grep -E "error:"` to keep output short — which discards the exit status, and the
next command then reads as confirmation. Sharded ctest (24 processes) makes the
green look especially authoritative.

- Never conclude from a ctest result alone. Check the build's real status
  (`cmake --build … ; echo rc=$?` — not `${PIPESTATUS}` after a grep that already
  swallowed it), or confirm it printed `Built target microide_tests` with no
  error lines.
- `tools/run-checks.sh` already does this correctly: it `set -e`s build and test
  into one `bash -c`, so a build failure fails the run. Prefer it for anything
  conclusive.

### `run-checks.sh` logs live at fixed paths, so a stale one reads as this run's result

`tools/run-checks.sh <lane>` writes to `/tmp/microide-<lane>.log`, deterministically
and without a timestamp in the name. That is the point — you can read a result back
without rerunning it — but the file **outlives the session that produced it**, and
nothing in its contents says when it was written.

Hit on 2026-08-06: a watcher tailing `/tmp/microide-{asan,ubsan,tsan}.log` reported
`100% tests passed, 0 tests failed out of 24` on all three lanes within seconds of
the sequence starting. The three lanes had not started — the sequence was still on a
prerequisite build. The logs were another session's, over an hour old, and the green
they carried was for a different tree. This is the previous trap one level up: there
the stale artifact was a binary, here it is the log *about* a binary, and neither
announces itself.

- **`rm -f /tmp/microide-<lane>.log` before starting the lane** if anything is going
  to read it programmatically. A missing file is unambiguous; a stale one is not.
- Otherwise check `ls -la` on the log against the wall clock before believing it,
  and confirm the lane actually ran (`run-checks: <lane> finished (exit N)` is the
  last line the wrapper writes).
- The same applies to `/tmp/microide-perf-*.log`, `--report-json` output paths, and
  any other fixed-path artifact reused across sessions.

### Two builds in the same directory clobber each other, and ctest says the binary is missing

`cmake --build build` is not safe to run twice concurrently against the same build
directory. The second invocation's link overwrites the first's output while it is
still being written, and the window where the file exists at zero bytes — or not at
all — is long enough for a `ctest` in the other pipeline to fail with
`Could not find executable .../microide_tests`, followed by twenty-four
`(Not Run)` lines.

Hit repeatedly on 2026-08-30. It is easy to walk into when builds are backgrounded
to keep working during them: a `run_in_background` build plus one started in the
foreground "just to check the errors" is two builds. The failure does not look like
a race — it looks like the build never produced a binary — and re-running it
usually succeeds, which makes it read as a transient.

Worse than the noise: the two builds interleave object files from *different source
states* if a source was edited between them, which is the same ODR-mismatch shape as
editing source mid-run (§ "Editing source while a build or sanitizer run is in flight").

Worst of all, and found on 2026-10-28: two ninjas writing `.ninja_deps` at once can
leave an object's dependency record EMPTY (`ninja -t deps` prints `#deps 0`). That
does not fail anything. ninja reads an empty record as "depends on nothing", so the
object is never rebuilt again however many headers change — the corruption outlives
the race that caused it. `src/app/Application.cpp.o` in `build/` kept yesterday's
`WorkspaceShell` layout through a members change; `microide_tests` (which does not
link it) stayed green on every shard, and the production binary segfaulted in
`SetRenderBackendInfo` at startup, so all 219 QA scenarios failed as "exited at
startup". The race was an unlocked `cmake --build build` run by hand while a
`run-checks.sh` lane held the tree's build lock.

- One build at a time, per build directory. Wait for it before starting another,
  and before starting `ctest`. A build started by hand while lanes run goes through
  the lanes' lock: `flock build/.run-checks-build.lock cmake --build build ...`.
- Every C++ TU includes at least one header, so `#deps 0` is always corruption:
  `(cd build && ninja -t deps | grep '#deps 0')`, delete the listed objects, rebuild.
- If a build ends with a missing or zero-byte binary, check for a second builder
  (`pgrep -c cc1plus`) before believing the error.
- Separate build directories (`build/`, `build/microide-asan`, a worktree) are
  independent and may run in parallel; `tools/run-checks.sh` lanes each use their
  own, which is why they compose.

### Piping `run-checks.sh` into `tail` throws away the exit code that says whether it ran

`tools/run-checks.sh <lane> 2>&1 | tail -8` is the natural way to read a long lane's
result, and it is wrong: in a pipeline the shell reports **`tail`'s** status, which
is always 0. The wrapper's own exit code — the one that distinguishes "the lane ran
and passed" from "the lane never got past its build" — is discarded.

Hit on 2026-08-13. A TSAN run reported success while its *build* had failed on a
missing include: the last eight lines of a 323-step ninja build are eight
`Building CXX object` lines, so the tail looked exactly like a healthy run in
progress, and the harness that reported the command's status saw `tail`'s zero.
The failure was two lines further down (`ninja: build stopped`), and the wrapper had
written `run-checks: tsan finished (exit 1)` to the log.

- Redirect, then read: `tools/run-checks.sh tsan > /tmp/out 2>&1; echo $?`.
- Or grep the log for the wrapper's own last line, `run-checks: <lane> finished
  (exit N)`, and believe the N — never the tail's shape.
- `set -o pipefail` fixes it in a script; it is not on in an interactive shell.

### The documented inner-loop build is Release, so `#ifndef NDEBUG` tests never run in it

`cmake -S . -B build` produces `CMAKE_BUILD_TYPE=Release`, and a family of tests
is compiled out there: every counter behind `#ifndef NDEBUG`
(`WrappedRowLayoutBuildCountForDebug`, the incremental splice/in-place counters,
the visual-column ones) and every `AddTest` registration guarded by the same.
`microide_tests` prints a smaller test count in `build/` than in a sanitizer build
and says nothing about the difference.

Hit on 2026-08-12: a change to `SetViewportSize` broke
`SoftWrapViewportResizeRebuildsWrapCacheLazily`, and three full green
`./build/microide/microide_tests` runs (2,819 passed) did not notice, because that
test does not exist in a Release build. The ASAN lane — which is Debug — failed it
on the first try, at 2,825 tests.

- A green Release run is not evidence for anything a debug-only counter asserts.
  Before concluding, run the same change through a Debug build: either a
  sanitizer lane, or `./build/microide-asan/microide/microide_tests <filter>`.
- The test-count difference between the two builds is the tell. If it is not the
  number you expect, some assertions are compiled out.

### A type trait can answer differently in the two compilers, so one lane rejects code five lanes take

`clang-build` is not just a warnings lane. It is the only place in the repo that
compiles the tree with a second front end, and front ends disagree about more than
diagnostics — they disagree about **type traits**, which are load-bearing for
overload resolution in the standard library.

Hit on 2026-08-14 merging the tab-drag branch. `TabEntry` declares
`std::optional<EditorTabState> editor_state;` as a member of the class
`EditorTabState` is nested in. Clang evaluates `__is_constructible(EditorTabState)`
at that declaration, while `TabEntry` is still incomplete, and caches **false**
for the rest of the TU; GCC re-evaluates later and answers true. So
`optional<EditorTabState>::emplace()` — which is constrained on exactly that trait
— has no viable overload under clang and compiles fine under GCC. A test using it
passed `tests`, `perf-tests` and every sanitizer lane, and `clang-build` was the
single thing that failed. See [TD-2026-08-14-214](known-tech-debt.md).

- The failure does not look like a portability problem from the GCC side; it looks
  like working code. There is no warning to escalate and no runtime symptom,
  because the translation unit never builds at all under the other compiler.
- Reducing it is worth the five minutes: a `static_assert` on the trait, plus the
  same struct copied out to namespace scope, separates "my type is broken" from
  "my type is fine and the trait is context-dependent". Here the copy was
  constructible and the nested original was not, which is the whole answer.
- `T a;` compiling is not evidence that `is_constructible_v<T>` is true. They are
  different questions to a compiler that has cached one of them.
- Run `clang-build` before a merge, not only after adding a source to a curated
  target list. It is the cheapest lane that can reject code nothing else rejects.

### Editing source while a build or sanitizer run is in flight

This produces an object set where some TUs saw the old class layout and some the
new. `microide_core` is a shared object library across
`microide`/`microide_tests`/`microide_perf`, so one changed header contaminates
everything linked from it.

The symptom is not a link error. It is a plausible-looking sanitizer report:

```
/usr/include/c++/13/optional:473:58: runtime error: load of value 80,
    which is not a valid value for type 'bool'
/usr/include/c++/13/bits/stl_construct.h:163:19: runtime error:
    reference binding to null pointer of type 'struct basic_string'
LspService.cpp:320:20: runtime error: member access within null pointer
    of type 'struct WorkspaceContext'
0% tests passed, 24 tests failed out of 24   (one SEGFAULT)
```

Every one of those was an artifact (2026-08-03: two members removed from a cache
struct while the UBSAN shards were running).

- Treat a sanitizer or full-build run as a barrier. Finish every edit, confirm
  `git status` is clean, then start the run.
- The tell that a report is an artifact is **breadth**: many shards, unrelated
  files, garbage values inside `std::optional`/`std::string` internals. A real
  finding is usually one site.
- On suspicion, `rm -rf build/microide-{asan,ubsan,tsan}` and re-run rather than
  rebuilding incrementally. ccache makes the from-scratch rebuild cheap.

### A failure message built before the wait describes the state before the wait

`Expect(WaitForText(session, "ready"), "the shell answers:\n" + ScreenText(session))`
reads as "wait, then on failure show the screen". It is not: the two arguments of
a call are evaluated in an unspecified order, and GCC builds the message first.
So a failure shows the screen as it was BEFORE the 15 s wait -- blank, every
time -- and that was written up as "the first client's screen stayed entirely
empty for 15 s" (TD-2026-10-27-406). A diagnostic added to a flaky test later
reported its own initial value, "never listed", for the same reason
(TD-2026-10-28-413).

- When a message reads state the condition waits on, pass it as a callable:
  `Expect(Wait...(...), [&] { return "..." + ScreenText(session); })`. The
  overload in tests/TestSupport.h builds it only on failure, after the wait.
- Or run the wait into a `const bool` first and `Expect` on that.
- A message made of literals, or of values fixed before the wait, is fine either
  way.

### A test that only fails under TSAN is a product race until proven otherwise

`WorkspaceShell/ReplaceAllFallsBackWhenResultsTruncated` went red on the tsan
lane in CI four times across 2026-08-03/04. It was diagnosed twice as a test
problem — once "a TSAN race", once "the index-size wait is wrong" — and twice
the fix was a better wait in the test. Both times the message it printed got
sharper, and the third sharpening is what identified the actual defect: project
search stopped claiming candidate files the moment the result cap filled, but
only flagged `truncated` when a worker *attempted* a match past the cap. Fill the
cap exactly and no worker ever attempts one, so files went unscanned while the
sidebar reported a complete result set. TSAN was not perturbing the test; its
slower scheduling was just making a real product race reproducible.

The tell was in the failure text, because a previous round had put the numbers
there: `candidates=210, results=200`. The precondition (all 210 files reached the
search) had already passed, so "the test did not wait long enough" was
excluded by the message itself.

- A sanitizer lane is a scheduler, not a mutation. Anything it makes fail is
  reachable in production on a loaded machine.
- Before adding a wait, make the assertion **name the numbers it compared**. Two
  rounds of that here converted an unfalsifiable "must mark the results
  truncated" into a defect report. It is also what makes a single CI occurrence
  actionable without a local repro — see the sibling
  `FilesShortcutOpensMatchedFileAfterDeferredIndexCacheBuild`, which now samples
  the finder's state *before* the Enter that destroys it.
- A regression test for a boundary race usually has to *remove* concurrency to
  be honest. The one added here passed five for five against the un-fixed
  service at full worker count — several workers are mid-file when the cap
  fills, one of them attempts an over-cap match, and the old code path fires.
  Pinning `MICROIDE_SEARCH_WORKER_LIMIT=1` is what exposes the exact-fill
  boundary with nothing left to mask it.

### A sanitizer report from a SPAWNED process does not fail the test

The remote tests start real `microide-server` daemons. On 2026-10-08 the tsan lane
reported data races inside those daemons (their teardown reset two tables while
connection threads still used them) and still finished green: the daemon's
sanitizer killed the daemon, but the test that spawned it had already got what it
asserted on, so the test passed and ctest reported success. ASAN saw the same
defect as a SEGV and failed only because one test happened to depend on the
daemon outliving it.

- `check_sanitizer` in `tools/run-checks.sh` now fails a lane whose log holds ANY
  sanitizer report (`WARNING: ThreadSanitizer`, `ERROR: …Sanitizer`, `runtime
  error:`), whichever process wrote it. Do not loosen that to "only the test
  binary's".
- The same daemon had never run its destructor at all (`_exit` straight out of
  the listener), which hid both the leak of its children and the teardown race.
  Code that only runs at exit is code no green run has exercised until something
  makes it run.
- `tests/lsan.supp` exists for leaks in SYSTEM libraries only (fontconfig's
  process-lifetime config parse on Ubuntu 26.04). A leak in `src/` is a bug to
  fix, never an entry to add.

### A lane that runs a test binary directly gets none of ctest's fixture setup

The `perf-canary` lane runs `microide_perf --scenarios=perf_gate_canary`
straight from `run-checks.sh`. The large `editor_essentials_*` fixture trees are
gitignored and generated by the ctest setup test `microide_perf_fixtures`, which
that lane never runs — so on a clean CI checkout the trees were absent, PerfMain
hashed them anyway, and reported the empty-tree digest
(`e3b0c442…b855` — SHA-256 of nothing, worth recognizing on sight) as a fixture
**corruption** mismatch. Red for five consecutive runs on a lane that reads no
fixture at all.

- `FIXTURES_SETUP`/`FIXTURES_REQUIRED` only bind inside ctest. Any lane invoking
  the binary itself must either do the setup or not need it.
- Startup-time global validation costs every invocation, including the ones that
  touch none of what it validates. Check what the selected work actually uses.
- One "the fixture is not here" policy per binary. Two — a hard failure at
  startup and a graceful skip per scenario — is how the disagreement stayed
  invisible until a lane hit only the strict one.

### A lane that narrows the build target but not the test selection

The inverse of the trap above, and it shipped in the same script. `run-checks.sh
tests` built `--target microide_tests` for inner-loop speed and then ran the
whole of `ctest` — which also invokes `microide_perf --smoke`. That binary was
therefore whatever the last full build produced, and nothing said so:

- The loud direction: a perf scenario registered after the last `microide_perf`
  build makes `FindStaleBaselineScenarios` report 13 committed baselines as
  belonging to unregistered scenarios. The message describes a source problem
  that does not exist. Found 2026-08-10, and it cost a diagnosis.
- The quiet direction is the one that matters: any change to the perf harness or
  to product code the smoke run exercises is validated against the previous
  build, and the lane reports green.

If a lane scopes the build, it must scope the test selection to match, or build
every target the selection invokes. Fixed by building `microide_tests
microide_perf` — the two binaries ctest actually runs in the default build.

**It recurred on 2026-09-29, in the place hardest to see: `CLAUDE.md` itself.**
The Development Workflow section told every reader to build `--target
microide_tests` for the inner loop *because* "`ctest` invokes just
`microide_tests`" — which is false. `ctest` also runs `microide_perf_tests`,
`microide_kernel_link_probe` and the fixture generators. So the agent guide
prescribed exactly the trap this entry describes, and an entire session of
"31/31 tests passed" was reported while the perf gate had not been rebuilt once
and therefore had not run at all. When it finally did run, under
`run-checks.sh all`, it failed immediately — on a configuration defect
(§ "A gate whose verdict depends on `--iterations`") that had been sitting there
unseen for the same reason.

Two lessons, and the second is the general one:

- The fast loop now narrows BOTH halves: `--target microide_tests
  microide_kernel_tests` plus `ctest -R _tests_shard` (two test binaries since
  2026-10-08; `-R microide_tests_shard` alone skips every kernel test). A narrow build with a wide test selection is
  the bug; a narrow build with a narrow selection is honest, because what it does
  not run, it also does not claim.
- A trap fixed in one place is not fixed. This one was found in `run-checks.sh`,
  fixed there, written down here — and was simultaneously being prescribed by the
  project's own front-page guide. When an entry is added here, grep for the
  pattern everywhere else it could live, starting with the docs that tell people
  what to run.

### A lane that builds a binary the product then declines to install

`qa-remote` runs `tools/build-server.sh` every time, but the binary that serves the
QA host is the one the EDITOR installs on first connect -- and the editor installs
only over a missing or incompatible server. A dev build keeps its release string,
so once `~/.cache/microide-qa/sshd/hosthome` held a server, every later run kept
it: the lane ran a 2026-10-22 server until 2026-10-27. The fix for
TD-2026-10-22-385 is half on the server (the write answer's `manifest_id`); the
client got `0` and its skip never fired, so the very race it closed came back in
scenario J and was filed as "recurred once". The lane's build step was green the
whole time.

- When a lane builds X but the system under test obtains X through its own
  update policy, check which copy actually ran. Here: one temporary log line of
  the write answer showed `answer=0` at once.
- A persistent fixture directory is state the lane must reset, not just reuse:
  `local-sshd.sh start` now removes the host's installed server, so each run's
  first connect installs (and so also tests the install of) this build.
- A fix split across two binaries is only verified where both are current.

### A header the dev PC has system-wide builds in every local lane and fails only in CI

The dev PC has `libsdl3-dev`, so `/usr/include/SDL3` is on every compiler's
default path; CI builds SDL from source and has no system copy. A target that
includes an SDL header without linking an SDL target (`SDL3::Headers` at least)
therefore builds in every local lane and fails only in CI: `microide_theme_check`
did, and on 96371e92e clang-build, asan, ubsan and tsan all stopped compiling it,
so none of them ran a test. Closed locally: the `clang-build` lane now runs under
`bwrap --dev-bind / / --tmpfs /usr/include/SDL3 --tmpfs /usr/include/SDL3_ttf`,
so the same include fails there (`clang_build_ci_view` in `tools/run-checks.sh`;
without a working `bwrap` it prints a NOTE instead). Around the build only: under
bwrap's user namespace `/tmp` reads as owned by uid 65534, and the remote server
refuses a socket directory below it, so the remote tests fail there for that
alone, which is why no test lane runs under it.

### A test binary without assets beside it measures text in a system font

Only the `microide` target used to copy `assets/` next to the binaries. A lane
that builds just the test binaries (CI's tests, perf-tests, hardened and coverage)
had no bundled font in reach, so `SdlTtfTextBackend::LocateFontFile` fell back to
the system DejaVu Sans Mono, 2 px a line shorter than the JetBrains Mono the app
ships, and every test measured text in a font no user sees. No local lane could
fail: the asset search's `../../microide/assets` candidate reaches from any build
directory into the full build's `build/microide/assets`, so every local run
borrowed the shipped font. It surfaced on 2b2f76687 as
ReviewControls/TheCommentPromptLeavesItsLinesInView failing only in those CI jobs
(lines 14-16 at y 202 + 50 there, 212 + 56 here) while the sanitizer presets,
which build every target, passed. Closed by `microide_runtime_assets`, a copy
target that microide, microide_tests and microide_perf depend on, and held by
TextRenderer/TheTestBinaryMeasuresTextInTheFontTheAppShips: the asset directory
the test binary resolves must be the one beside it, holding the bundled font.
The `../../microide/assets` candidate is gone too, so no build can borrow another's
assets again (RuntimePaths/DoNotBorrowASiblingBuildsAssets).

### `git checkout <file>` on a `git mv`'d file restores pre-rewrite content

During a large move, `git checkout` on a moved file restores the version from the
index — which is the pre-rewrite content, silently undoing include fixups. Hit
during the 312-file `src/workspace` split.

## Architecture-Lint Vacuity

A green `ArchitectureInvariants` run is **not** evidence the tree is clean. On
2026-07-26 several hard rules were passing because their pattern could never
match: three were structurally dead and two were hiding real defects (an
unflagged `open()` without `O_CLOEXEC`, and a synchronous `git rev-parse` on the
shell thread).

Causes seen so far:

- `CheckDescriptorCreationIsCloseOnExec` spelled its pattern `openat?` — the `?`
  binds to the preceding `t`, so it matched `opena`/`openat` and never plain
  `open(`.
- `CheckTerminalSessionNoExtractedImpl` used `^` without `std::regex::multiline`,
  which in `std::regex` means offset 0 of the whole file.
- `CheckNoDirectGitRepositoryInWorkspace` matched only `GitRepository(` — the
  temporary form nobody writes — while every real site is `GitRepository repo(…)`.

### A lint whose cost is (patterns x files) is one busy machine from the watchdog

The architecture lint reads the whole tree with `std::regex`. Two of its rules
did it once per *pattern* rather than once per file, and the cost compounds
invisibly: `CheckCoordinatorOperationsAreCalled` compiled a regex per
`Operations` field and ran it over that field's whole include scope — ~200
fields x ~1,000 files. 3.3 s natively, and **326 s under TSAN with six ctest
shards on four cores**, which is past `microide_tests`' 300 s per-test watchdog.
The lane went red with zero ThreadSanitizer warnings, so the failure said
"Subprocess aborted" and nothing about why.

Two rules to take from it:

- **A slow lint is a flaky lint.** A per-test timeout turns "slow" into "fails
  under load", and load is exactly what a sanitizer lane has. Measure a new rule
  natively and assume ~100x under TSAN with contention: anything over ~2 s
  natively is already inside the failure envelope.
- **Sharding is not the fix; the scan is.** TD-2026-08-10-171 first split
  aggregate rule tests into one ctest case per rule, which was right and did not
  help here — the slow thing was one rule. Collect what every file says once and
  query it per pattern, rather than asking each pattern of every file.

When you do rewrite a rule's scan, the evidence that it still works is its
positive **and** negative fixtures (`ArchitectureInvariants/TargetedScannerFixtures`),
not a green run of the rule itself: a rule that now matches nothing also passes.

### Five vacuity vectors

1. **Stale fixtures.** A rule's meta-fixture writes files into a temp root. When
   the rule's target path moves, `ReadText` returns `""`, the rule emits a "could
   not locate body" violation, and a negative-only `Expect(!violations.empty())`
   passes without ever exercising the pattern scan.
2. **Stale explicit paths in the rule itself.** A stale-path audit on 2026-07-24
   found two silently vacuous rules: `CheckPersistenceFileIoBoundary` (all four
   exemption paths named deleted files) and `CheckStatusBarRefreshIsAsyncOnly`
   (scanned a retired TU; `if (!exists) return result;` = silent pass).
   Now mitigated: `RequireRuleTarget` / `ReadRuleTarget` record `missing_targets`
   and the real-repo run fails on those as well as on violations.
3. **Masking a rule out of its own subject matter.** `BuildCodeMask` marks
   comments **and string-literal bodies** as not-code, and nearly every rule
   ends its match loop with `if (!is_code[offset]) continue;`. That is right for
   a rule about calls or declarations, and it makes a rule *about literal text*
   structurally incapable of firing. The 2026-09-19 second half of
   `CheckHintSegmentsUseTheSharedSeparator` — which flags a key-hint separator
   typed inline into a literal — was written that way first and would have
   passed green while blind over the very two defects it was added for. A rule
   whose subject is the contents of a literal has to walk literals itself; the
   mask can then only tell it which literals sit inside a comment.
4. **Non-recursive `directory_iterator` — the only silent one left.** Twelve
   rules enumerated `directory_iterator(repo_root / "src/workspace")` and
   selected by filename. An enumerating rule that simply *sees fewer files* has
   nothing to report: it stays green while covering less. They were already blind
   to `src/workspace/testaccess/` before anything moved. Converting all twelve to
   `recursive_directory_iterator` is what let the 312-file subsystem split land
   safely (`bc30036e`) — do that **first**, before moving anything.
5. **A lexer that misreads a token hides the rest of the file.** Until
   2026-12-20, `BuildCodeMask` took the `'` of a digit separator
   (`1'000'000'000`) for the start of a character literal. Everything up to the
   next stray quote, about 1,700 lines of `MirrorSyncEngine.cpp`, was masked as
   not-code, so every mask-based rule was blind there and its code-line count
   read 926 instead of 2640. A quote now opens a character literal only when the
   token it sits in does not start with a digit, so `u8'x'` is still a literal.
   When a count or a match looks low, check where the mask turns off before you
   trust it.

### Probing a rule

No rebuild needed; the test binary reads the live tree.

```bash
cp "$file" /tmp/probe.bak
printf '%s\n' "<synthetic violation>" >> "$file"
./build/microide/microide_tests "ArchitectureInvariants/Workspace/$rule"
cp /tmp/probe.bak "$file"
```

- Craft the probe from the rule's **actual regex**, not its comment — several
  rules are narrowly scoped and a plausible-looking probe just misses. The
  coordinator rule builds its regex from the file *stem*, so a probe naming a
  different type proves nothing.
- Detected-but-green means `result.hard_fail` was never set (warn-only).
- For required-presence rules, delete the anchor token instead of appending.
- After moving files, probe at the **new** path, one probe per rule family.
- Stale-path audit one-liner, worth re-running after any lint edit or `src/`
  rename: extract `repo_root / "…"` and quoted `"src/…"` literals from
  `tests/architecture/*.cpp` and check each for existence.

### Writing a rule that stays honest

- Fixtures go in `tests/architecture/ArchitectureRuleFixtures.cpp`, not
  `ArchitectureInvariantsTests.cpp` (capped as a dispatcher at 320 code lines).
- Always add a **positive control**: a clean fixture asserted to produce zero
  violations. A negative-only check cannot distinguish "rule caught the bad
  pattern" from "rule could not find the file at all".
- Gate every named target on `RequireRuleTarget`/`ReadRuleTarget`, and make a
  rule that finds *no* call sites at all report that as a violation rather than
  passing vacuously.
- Prefer a hand-written scan to `std::regex` for anything that runs over whole
  source files. libstdc++'s implementation recurses per character: the first
  draft of the hint-separator literal check **segfaulted** on this repo's longer
  sources rather than reporting anything. A crash at least announces itself; the
  same pattern one file smaller would have passed.
- When a lint enforces A-implies-B over two lists, ask whether B-implies-A is
  also a bug. For settings it was the worse one — see below.

## Perf-Gate Vacuity

The lint is not the only instrument that can go quietly blind. The perf gate has
the same shape of problem and, unlike the lint, a track record: this suite's wall
numbers have been silently wrong twice for purely environmental reasons — an
xvfb-wrapped video lane inflating frame-pumping scenarios 2-12x, and hybrid-CPU
placement adding another 2.4x. Both looked exactly like code regressions. Both
cost real sessions before the lane was identified.

`PerfBaselineTests` covers `CompareToBaseline` with hand-written numbers. That
proves the comparison arithmetic and nothing about the pipeline feeding it: if
measurement, aggregation, baseline loading or the process exit code breaks, every
scenario reports a clean run, and a clean run is indistinguishable from a real
pass.

### The probe

`tools/run-checks.sh perf-canary` runs `perf_gate_canary`
(`tests/perf/PerfGateCanaryScenario.cpp`) twice and asserts **both** directions:

| run | expected | what a wrong result means |
| --- | --- | --- |
| clean | PASS | a failure means the committed baseline does not describe this machine, so the probe concludes nothing |
| inflated 4x | **FAIL** | a pass means the gate has stopped gating and every baseline in `tests/perf/baselines/` is unenforced |

The second direction is the entire point, and it is the direction ordinary checks
never test. Verify the probe itself the same way you verify a lint rule — run it
with `MICROIDE_PERF_CANARY_FACTOR=1` (inflate by nothing) and confirm it goes red.

### Why the canary's baseline is portable

Real baselines are absolute timings from `perf-runner-v1` and cannot run on a
hosted runner. The canary can, because its allocation count is fixed by its own
source (one `std::vector` construction per block — no container growth policy, no
stdlib version dependence), so inflating by N multiplies it by exactly N against a
10% tolerance. Its wall/CPU envelopes are set to 100000% on purpose: wall time in a
synthetic memset loop says nothing about the product, and gating it would only
manufacture cross-machine flakes. Keep it that way — the canary measures the
instrument, not the product.

### A gate whose verdict depends on `--iterations`

A scenario whose first iterations cost more than its steady state does not have a
noisy gate — it has a gate that answers a *different question* at each iteration
count, because p50/p95 are order statistics over however many samples you took.
Two of them were caught this way on 2026-08-04, both failing at `--iterations=8`
and passing at `--iterations=20` from the same binary:

| scenario | cold shape | metric that flipped |
| --- | --- | --- |
| `repo_open_rss_idle` | iteration 0 = 3,685 allocations, steady state 550 | `p95_allocations` +55% |
| `merge_next_conflict_large_file` | settles over ~7 iterations (39,069 → 11,27x → 7,779 allocations; RSS growth 9.3 MB → 0) | `p50_rss_growth_bytes` +2259% |

Neither was a code regression, and neither was noise: allocation counts here are
deterministic to the unit across runs. The fix is `warmup_iterations`, which the
harness already supports and which several scenarios already carry with comments
saying exactly this.

**How to tell them apart from a real regression**, since both present as a red
gate: print the per-iteration series, not the summary. `--report-json` carries
every iteration's `allocations`, `rss_growth_bytes` and `wall_ms`. A regression
moves the *whole* series; a missing warmup leaves a steady tail sitting at or
below the committed baseline with a head that does not. If the tail is clean, the
scenario needs a warmup, not a fix — and rebaselining it instead would bake the
cold pass into the number and hide the next real regression underneath it.

#### The mirror: a settling statistic gated at a short count

The entry above is about a scenario that needs a warmup. This is about a metric
that needs a sample size, and it produced a **476 % phantom regression** on an
unchanged binary.

`p50_net_heap_bytes` is documented as deterministic to the byte, and it is — *at
a fixed iteration count*, which is not the same claim.
`editor_indent_guides_paint`, one binary, ten iterations:

```
12,286,512  341,770  297,236  63,389  -7,535  29,836  48,084  -20,348  50,584  25,080
```

p50 over 3 = 341,770. Over 5 = 297,236. Over 10 = 49,334, against a 59,735
baseline. Five of twelve editor scenarios were red at `--iterations=5` and green
at 10, and the failure line named the metric, the percentage and the envelope —
everything except the sample size (TD-2026-08-10-173).

Two rules come out of it:

- **Before gating a statistic, ask whether it converges.** `mean_rss_growth_bytes`
  and `p50_net_heap_bytes` are both statistics over a settling series, and both
  had to learn separately (TD-2026-08-06-148, then TD-2026-08-10-173) to decline
  a comparison against a baseline recorded over more iterations. Durations carry
  machine state and are already annotated.
- **"Allocation percentiles are safe by construction" was wrong, and this
  document said it.** An allocation *count* is deterministic; a *percentile over
  a settling series of them* is not. Twelve phase `p50_allocations` gates fail at
  `--iterations=2` and pass at 10 on an unchanged binary (TD-2026-08-10-181) —
  including `merge_large.open_to_first_paint`, whose 185-allocation baseline is
  the *re-open* an already-open merge tab costs, while the open it is named for
  costs 27,293 and happens only on iteration 0. Phase allocation gates carry no
  "NOT ENFORCED at a short count" guard because they are believed exact, and the
  tracer workflow this repo documents (`perf-harness.md` § Finding *where* a
  phase allocates) tells you to run `--iterations=2`. So the documented debugging
  loop produces a dozen red gates and nothing explains them.
- **A phase gate whose baseline is far BELOW its own first iteration is naming an
  operation it does not run.** That is the `merge_*.open_to_first_paint` shape:
  the scenario re-runs its open command per iteration against a driver that
  reuses the already-open tab. Compare a phase's committed `p50_allocations`
  against its `max_allocations` in the same baseline — a two-orders-of-magnitude
  gap is that tell, and it is visible without running anything.
- **A red gate on a short run is a suspect, not a result.** Both metrics now say
  `NOT ENFORCED: this run measured 5 iterations against a baseline recorded over
  10`. Read the note before starting a bisect.

### A scenario can regress 1.9x from a change that cannot reach its code

`reference_snippet_file_window` — which writes a temp file and calls
`util::ReadFileLineWindow`, touching no editor and no subsystem the change went
near — went from 35 ms to 65 ms across the 2026-08-04 fold rewrite. Rock solid:
four runs of each binary spread 34.5–35.8 and 64.9–65.6, order-independent, same
allocation count to the unit, CPU time equal to wall.

It was code alignment. Check this **before** believing any cross-binary wall
delta:

1. `md5sum` the object file of the code that got slower in both builds. Here
   `TextFileIO.cpp.o` was byte-identical — same source, same flags, no LTO — so
   the machine code was not what changed.
2. `nm -C <binary> | grep <symbol>` in both. The function sat at a 64-byte
   boundary in one build and 32 bytes into a cache line in the other, because an
   unrelated translation unit ahead of it in link order had changed size.
3. Rebuild with `-falign-functions=64 -falign-loops=32`. The "slow" source then
   ran the scenario at **32.8 ms** — faster than the "fast" binary — which
   confirms layout rather than work.

Step 3 is a diagnostic, not a fix, and it was measured rather than assumed:
building the whole suite with those flags is a **wash** — mean −0.6%, median
−0.5% across 93 scenarios, with individual swings from −21% to +10% in both
directions. Alignment moves this suite around by ±20% at random; it does not make
it faster.

The moral is that **a wall delta on a scenario the change cannot reach is not
evidence of a regression**, and the three checks above settle it in minutes.
Allocation counts do not have this failure mode, which is the reason this suite
gates primarily on them.

### A green suite proves nothing about a shape no fixture has

The gate can be perfectly healthy and still be blind, because coverage is a
property of the *fixtures*, not of the gate. On 2026-08-05 the whole 95-scenario
suite was green while a one-character insert allocated **13x the affected line's
bytes** — five redundant whole-line copies per keystroke on the editor's single
hottest path.

Nothing was broken about the instrument. Every editor fixture in the tree is
ordinary line-broken text (the widest line in `large_project` is 20 bytes), so
no scenario ever put a long line through the edit path, and a cost that is
proportional to line length is a rounding error on 20 bytes. The same code on a
minified bundle — one line of megabytes, which the editor opens with no size
guard — was ~22 ms per keystroke.

The generalisation is worth more than the instance: **for any cost that scales
with some input dimension, ask which fixture spans that dimension.** Line length
had no fixture. Others to check before assuming they are covered: a file with
one enormous line (now `editor_essentials_minified`), a file with hundreds of
thousands of very short lines, a line with dense non-ASCII, a project with one
directory of 50k files.

Two habits made the instance findable in about an hour, both already in the tree:

- `MICROIDE_PERF_BIG_ALLOC_BYTES=<n>` prints a backtrace for every allocation at
  or above `n` (`tests/perf/AllocationCounter.cpp`). Resolve the frames with
  `addr2line -e <binary> -f -C <offset>`. It named all five sites directly;
  no profiler is needed and none works on this host anyway.
- `MICROIDE_PERF_ALLOC_TRACE=<min>[:<max>]` is its complement, and the one to
  reach for when the problem is *many small* allocations rather than a few large
  ones. It captures a stack for every allocation in the size **band** and
  **aggregates** by stack, printing the table most-frequent-first at the end of the
  run. One backtrace per hit is unreadable at 960 hits, and a floor cannot express
  "exactly 32 bytes". TD-2026-08-06-139 needed a 90-commit bisect for want of this;
  after it, `MICROIDE_PERF_ALLOC_TRACE=32:32` named the site in one run. Resolve
  with `addr2line -e <binary> -f -C -p -i <offset>...` — `-i` matters, because
  everything interesting is inlined.
- `MICROIDE_PERF_ALLOC_TRACE_PHASE=<substring>` scopes that table to the measured
  phase, and you almost always want it. The band filter narrows by size; this
  narrows by **when**. Without it the table is whole-*run*, and a scenario's setup
  out-allocates its measured phase by an order of magnitude: chasing the
  allocations left in `editor_mouse_selection_drag` after TD-2026-08-06-145, the
  printed top twelve were all syntax-registry and plugin-reload sites the phase
  never executes, and the phase's own two sites did not appear at all. The trap is
  that the table looks like it answered. With the filter set,
  `ScenarioContext::Measure` arms recording only inside matching phases and the
  same run named both sites from four rows. A filter that matches no phase says so
  loudly rather than printing an empty table, which would read exactly like "the
  phase allocates nothing".
- `MICROIDE_PERF_SUMMARY=1` ranks `PerformanceTrace::Scope` regions by self time.
  The edit path carried **no scopes at all** — `BuildRangeHistoryEntry`,
  `ApplyHistoryEntry` and the buffer write were unmeasurable — so the first step
  was adding them. A hot path with no scopes is itself a finding.

And when you close the gap, **gate on bytes or counts, not duration**, and check
the tolerance is tight enough to catch what you just fixed: the default 10%
allocation envelope would have passed the +7.7% regression that
`editor_typing_minified_line` exists to catch, so it runs at 1%. Then reintroduce
one fix's worth of the regression and confirm the gate goes red — it did, at
+1.93%.

### A differential test whose control shares the code path is only a consistency check

On 2026-08-05, three row match-fill loops were changed to narrow their span list by
the row's visible columns instead of only by its line. The risk of any narrowing is
the opposite failure — dropping something that should have been drawn — so the
change came with a pixel differential: render the scrolled row, render the same
bytes unscrolled as a control, require the two identical.

**Three of four deliberately injected bound bugs passed it.** The control goes
through the same production narrowing, so a bound that is wrong the *same way on
both sides* loses the same fills in both renders and the two still match. The
differential catches asymmetric bugs and is structurally blind to symmetric ones —
which is the class an off-by-one or a too-tight bound most often produces.

The second attempt was no better: count pixels painted in the highlight color.
Highlight fills are alpha-blended and then overpainted by glyphs, so the color
never appears literally and the count is always zero.

What works is an oracle that does not touch the code under test: compute each
in-window match's cell position from `ComputeMetrics` and the char width, then
assert each one changed pixels against a render of the same frame with no matches
at all. All six injected bound bugs fail that.

Generalising: **when a change makes something narrower, the reference has to be
something that could not have been narrowed.** A second run of the same code with
different inputs is not one. Ask what would still be true if the new bound were
wrong in both directions at once — if the test would still pass, it is measuring
self-consistency, not correctness.

The same run is also the source of the sibling rule in
`### A bound in lines is not a bound on work` below.

### A bound in lines is not a bound on work

Two independent stalls in the same 2026-08-05 sweep were both "we already bounded
this", with the bound in the wrong unit:

- `FindBracketMatch` bounds its scan by `max_lines_each_side` (2000). On a file
  with no line breaks in it, two thousand lines is the whole document, so one
  arrow key next to the closing bracket read megabytes — 1.7 ms per caret move.
- The bracket matchers' string/comment suppression is a per-LINE question asked
  per COLUMN, so a scan cost one highlight-cache probe per BYTE: 12,584,364 of
  them across 40 frames.

A bound expressed in lines, rows, entries or elements bounds work only if those
units have bounded size. When the unit is user-controlled — a line, a match, a
directory entry, a terminal row — state the bound in bytes as well, and size it
against the widest realistic input rather than a round number
(`kMaxBracketMatchScanBytes` is 512 KiB because the 50k-line C++ fixture's full
2000-line window measures ~326 KB).

### A committed baseline is not a proxy for main

Running the full perf gate after a change showed several scenarios comfortably
under their committed baselines, which reads as "this change improved them". An
interleaved A/B against the base commit — same preset build, same lane — showed
they measure **identically on both sides**: `editor_shaping_multi_caret` records
103,880 allocations and measures 57,362 on base *and* HEAD, and three more
scenarios are 40-80% loose the same way (TD-2026-08-05-135).

So a gate can drift loose without anyone noticing, and the drift then reads as
someone else's win. **A/B against the base commit before attributing any delta to
your change**, and rebaseline only what your change actually moved — folding
pre-existing drift into your numbers makes both unreadable.

The 2026-08-06 sweep that closed that entry found eleven allocation gates and six
wall gates carrying drift, and — the part worth carrying forward — **five gates
that had drifted the other way**, up to +9.4% allocations, all of them passing.
A sweep that rewrites every number with whatever the machine says today closes the
loose gates and quietly enshrines the tight ones' regressions. The rule:
**rebaseline down, investigate up.** A scenario measuring under its baseline is
drift and may be tightened without ceremony; a scenario measuring over it is a
finding, even when it is inside its envelope, and gets looked at before its number
is written. Put the drift table in the commit message either way — it is the only
record of which direction each gate moved.

### A baseline recorded at the wrong iteration count cannot be held

`--update-baseline --iterations=20` recorded `typing_small_file`'s
`p95_allocations` as 525.9. A default-length gate run failed it immediately at
2,194. The scenario has a ~3,700-allocation cold first iteration, so at ten
iterations (five samples) the p95 lands on the cold pass and at twenty it does not
— the same iteration-count sensitivity documented above for verdicts, now on the
recording side.

**Record a baseline the way the gate runs it**: `--update-baseline
--reference-runner=perf-runner-v1`, no `--iterations`.

### A bound that reads its input before rejecting it

The next level down from the above, and it is easy to miss precisely *because* the
bound is there and correct. Four separate long-line caps in the editor were applied
after the line had already been read:

```cpp
void ScanLine(std::string_view line, std::vector<CachedBracket>& out) const {
  if (line.size() > kMaxBracketScanLineBytes) return;   // correct, and too late
  ...
}
// caller:  table.ScanLine(lines[i], out);   // `lines[i]` copies a piece-tree line
```

So the very lines the cap exists to skip were the expensive ones — a
multi-megabyte copy per keystroke, discarded on the next statement
(TD-2026-08-05-133). `SignatureDetectHead` spelled it `lines[i].substr(0, 4096)`,
which *reads* bounded and *asks* unbounded.

**Ask the LENGTH, not the bytes.** `LineLength` is two offset lookups and reads no
text. Where a caller needs part of a line, `LineWindow(line, start, len, scratch)`
asks for exactly that. A `substr` on a whole-line accessor is the tell.

### A "fragmented" fixture that is not fragmented

Three tests written in that same pass made a piece-tree line span pieces with a
**zero-length splice** (`ReplaceTextRange(0, mid, 0, mid, "")`). That is a no-op:
the line stayed contiguous, the copying path each test named was never taken, and
every test passed. Insert a byte and delete it again — the tree never re-merges
pieces — and then assert the fixture actually materializes before relying on it.
This is the architecture-lint vacuity problem in fixture form: a fixture that
cannot reach the path it names is worth nothing, and it looks exactly like one that
can.

### A differential whose oracle is insensitive to the bug

Stronger than the "control shares the code path" trap above, because here the
oracle is genuinely independent — and still blind. The chunked indent scan was
tested against `FoldingReference.h`'s own single-pass measurement, on a document
whose lines all shared one indent string. Fold output only compares indents
*against each other*, so a consistently wrong measurement produces identical folds:
the test passed against a deliberately broken chunk carry.

**Check what the output is sensitive to, not just where the oracle comes from.**
The fix was a fixture where two lines land one column apart across the chunk
boundary, with a tab size that does not divide the chunk (so the boundary is not a
tab stop) — then a wrong carry changes the fold *tree*, which the output can see.

### A gate that measures the machine, because every metric it holds is a duration

`idle_soak_30s` failed the perf gate at `p50_cpu_ms +103%` — and passed the same
gate, same binary, on the runs either side of it. Wall, allocations, RSS and its
zero-wake assertion were all green, and **every application perf counter was
byte-identical between a 14 ms iteration and a 30 ms one**.

`cpu_ms` and `wall_ms` are durations, so both scale with the machine's effective
clock, and nothing in the report said what that clock was. `harness.cpu_calibration_ns`
now does: a fixed 400k-step dependent integer chain, timed just outside each
iteration's window so it is charged to neither metric. On the reproducing run it
stepped 671 → 857 us at exactly the iteration where `cpu_ms` stepped 14 → 30 ms.
The governor had walked the core down; nothing about the binary changed.

**Two things generalise:**

- **A scenario that sleeps is a scenario that lets the clock drop.** 27 of this
  scenario's 30 seconds are sleep, which parks the core at the 605 MHz floor —
  8.5x below its 5157 MHz ceiling. What is left to measure is a handful of frames
  rendered on the way back up. `repo_open_rss_idle` shows the same signature: its
  calibration swings 671–1352 us *between iterations of a single run*.
- **Check what the gated number is actually made of before rebaselining it.** This
  scenario's whole ~15 ms CPU budget was 18 *harness* frames at ~0.83 ms each; the
  idling it exists to measure was the ~2 ms residual underneath. No baseline and no
  envelope could fix that — the fix was to measure CPU across the soak window
  directly and assert it, which is stable at 3.85–10.69 ms across the same clock
  step that doubled the iteration number.

Ruled out along the way, each cheaply and each worth ruling out before reaching for
a thermal or scheduler story: the process was already pinned to the 8 fastest CPUs
(`--pin-cores=auto`), so it was not E-core placement; calibration over a 40-minute
gate run came out at 0.97x first-10 vs last-10 with temperature ending where it
started, so there is no thermal drift; a 10-scenario warm-process prefix reproduced
the baseline p50 exactly (14.69 vs 14.6955), so it was not cache or RSS pressure
from earlier scenarios; and the harness's own idle-poll count swings 530–5,606 per
iteration (10.6x) while moving CPU by 15%, so it was not the poll loop.

**Habit:** when a perf failure is CPU-or-wall-only, with allocations and
application counters unchanged, read `harness.cpu_calibration_ns` before reading
the diff.

### An "exactly deterministic" metric is only deterministic in what the harness controls

`repo_open_rss_idle` read **369 allocations** against its committed baseline of 369
on a machine that had never run microide, and **627** on the workstation the
baseline was recorded on. Both figures reproduced to the byte across runs, on
identical code. Allocation counts are the suite's oracle precisely because they do
not move — so a stable wrong number is worse than a noisy one, because nothing
about it looks like noise.

The harness does isolate: `EstablishIsolatedAppRoot` points
XDG_CONFIG/STATE/CACHE/DATA_HOME at a fresh `/tmp` tree, and there is a test
pinning that it exports all four. What it did not control was **when**.
`PerfHarness::Driver` holds a `workspace::WorkspaceShell` **by value**, so
`Driver driver;` runs the shell's constructor — which resolves the user state root
and loads `recents` from it — and the isolation was established one statement
later, inside `InitializeDriver`. Writes landed in the isolated root, so the
sandbox always looked right; only the reads leaked.

`strace -f -e trace=openat` settled it in one run: the scenario child's first
`openat` is `/home/<user>/.local/state/microide/recents`, and the next one is the
isolated root being created.

**What generalises:**

- **Ask what the measured code reads, not just what it writes.** A sandbox
  verified by "the artifacts are in the right place" is verified in the one
  direction that cannot fail here.
- **A by-value member is a constructor call at its declaration.** Any setup that
  must precede the object cannot live inside a function that takes it by pointer.
- **Reproducibility is not correctness.** "It measures the same number every time"
  and "it measures the thing it names" are independent claims; this metric had the
  first and not the second for as long as the harness has existed.
- The ordering now carries an architecture lint
  (`CheckPerfHarnessIsolatesBeforeConstructingTheShell`) with negative, positive,
  comment-masking and missing-anchor controls, plus a process-level isolation floor
  in `PerfMain` so a future mis-ordering degrades to a shared `/tmp` root instead
  of the operator's home directory. See TD-2026-08-07-165.
- The unit-test binaries isolate the same way, in `RunTestSuite`, before any process
  hook or test runs, so a hand run with a filter is as safe as ctest; every suite
  carries `TestRunner/AppDirectoriesAreIsolated`, which fails if an app directory
  resolves outside the run's own root or into the real `~/.config`, `~/.local` or
  `~/.cache`.

### A measured phase whose body is a wall-clock wait gates the runner, not the code

`linter_on_save`'s gated phase was:

```cpp
context.Measure("linter.wait_diagnostics", [&]() {
  (void)context.WaitForDiagnostics(source, std::chrono::milliseconds(120));
});
```

`WaitForDiagnostics` polls to a deadline and pumps a frame per iteration. Its
allocation count is therefore *how many times a wall-clock loop got round* — a
duration wearing an allocation's clothes, gated at the 10 % tolerance the suite
reserves for the metric whose entire justification is that it is byte-identical
run to run. One unchanged binary read **3,561 / 3,644 / 3,711** against a
committed baseline of 2,745 recorded on an idler machine.

Underneath that sat the larger fact: **the wait had never once succeeded.**
Nothing in this repository lints JavaScript — no linter service, no config in the
fixture, an empty `node_modules/` — so every run since the scenario was written
spun the full 120 ms, found nothing, and reported the poll loop as the result.
The `(void)` cast is what let it: a wait whose success is load-bearing must
`SkipScenario()` on failure, not be discarded.

**What generalises:**

- **Grep for it**: `rg -n 'Measure\(' -A4 tests/perf/*.cpp | rg 'WaitFor'`. Every
  hit is a candidate. `WaitForFileIndexPath` and `WaitForProjectSearchFinished`
  have the same shape and are unaudited (TD-2026-08-10-180).
- **The test for it is three runs, not one.** A phase whose `p50_allocations`
  moves by more than a few between runs of an unchanged binary is timing the
  runner. This is cheap and nobody was doing it.
- **Raising a timeout is a diagnostic.** Going 120 ms → 500 ms turned the pass
  into a SKIP, which is what finally said the wait had always failed. A phase that
  gets *cheaper* when you give it more time is measuring the timeout.
- **The fix is to drive the path, not to wait for it.** Publish the diagnostics
  through the store exactly as an LSP publish would, then measure the fixed number
  of frames that apply and paint them. Bump `measurement_revision`: the old and
  new numbers are not comparable (TD-2026-08-07-167).

See TD-2026-08-10-179.

### A lint whose regex was never run against a known positive is not a lint

`CheckFactoryResultsAreNotCapturedByValue` shipped in two broken drafts before the
one that works, and only one of them was caught by its own fixtures.

The first spelled the capture-list scan `\[[^]\n]*\bNAME\s*[,\]]`. ECMAScript
reads a **leading `[^]` as "any character"** — the `]` does not close the class —
so the pattern matched essentially everything, and the rule reported green on the
exact defect it was written for. Its negative-control fixture "passed" too, for the
same reason, so the fixture suite was green and meaningless. What caught it was
reintroducing the original defect *in the real tree* and observing that the rule
stayed silent.

The second flagged `[&name]`. A reference capture is free; the rule is about
by-value ones, and the distinguishing information is entirely in the surrounding
characters. The pattern now anchors on a capture-list opener or separator
(`[\[,]\s*NAME\s*[,\]]`) rather than scanning the interior. That one *was*
caught by a fixture — the third control, written specifically because a reference
capture is the obvious false positive.

**What generalises:**

- **Two verifications, not one.** Fixtures prove the rule's *logic* on synthetic
  input. Reintroducing the real defect in the real tree proves the rule's
  *pattern* against real source. A regex bug can pass the first and fail the
  second, because the same bug is present in both.
- **Write a fixture for the obvious false positive**, not just for the defect and
  the fix. `[&x]` vs `[x]`, a comment mention, a same-named unrelated local. This
  is where an over-broad pattern shows up.
- Repo precedent for the same lesson: `CheckDescriptorCreationIsCloseOnExec`
  shipped with `openat?` as its `open` pattern — which matches `opena`/`openat`
  and never plain `open(` — and passed green while blind.

See TD-2026-08-10-177.

### A tracer whose site table fills prints a ranking of the sites that got there first

The allocation tracer aggregates by call stack into a fixed open-addressed table.
When that table is full it drops each **new** site whole rather than merging it
anywhere — so the "most frequent first" listing it prints covers only the sites
seen before it filled, and the phase's largest site can be missing from it
entirely.

It was. `switch_and_idle.switch_and_settle` reported 6,188 allocations from 1,024
sites with 17,807 dropped (74 % of the phase). After enlarging the table the true
#1 is 720 allocations and the old table's "#1" — 192 — is #4.

**What generalises:** an aggregating instrument with a bounded key space has two
failure modes, and only one of them looks like a failure. Merging on collision
degrades gracefully and visibly (one row is too big). Dropping on overflow
produces a table that is internally consistent, correctly sorted, and wrong. If a
tool prints a top-N, check whether its N-selection saw everything — and make the
overflow message state the *consequence* ("this ranking is not a ranking"), not
the remedy ("raise kTraceBuckets"), because the remedy reads as an optimisation
note and gets skipped.

See TD-2026-08-10-178.

### A gate can be MINTED for a metric nobody measured

`SaveBaseline` guards cpu, calibration and net-heap behind their `has_*` flags —
a record that never measured them writes no field, and `LoadBaseline` reads the
absence as "not gated". The four resident fields were written unconditionally,
including as zeros. So an `--update-baseline=deterministic` over a baseline that
predated the resident metric — a mode whose entire contract is "I am not entitled
to take a machine-sensitive reading" — wrote `mean_rss_growth_bytes: 0`, and the
next load called that a recording and gated on it with only the 64 KiB floor for
slack.

The victim (`editor_moby_dick_workout`) then failed `baseline=65536
measured=1.57e6` for a month, and the failure read as a leak. It was a gate for a
number the file never contained.

**What generalises:** presence-keyed optionality has to be enforced on the WRITE
side as well as the read side. If a loader infers "not recorded" from a missing
field, every writer that emits a default value is quietly converting "unknown"
into "measured zero" — and zero is the tightest gate in the suite.

See TD-2026-08-15-250.

### A scenario can gate a path its own fixture prevents from running

`external_change_refresh_open_merge` gated 31 allocations for six pumped frames
around a refresh that never happened: its fixture primed the project by
**assigning** `current_project_state.root` rather than opening it, so there was no
file index and no watcher for the change to be observed through, and the forced
check returned false immediately. The gate was green, stable, and measuring a
no-op — the most durable kind of vacuity, because nothing about a no-op is noisy.

It surfaced only when an unrelated change (retiring the second project watcher)
moved the forced path's cost, which moved BOTH external-change scenarios: one down
2,073 -> 892, which would have been read as a win.

**What generalises:** a cheap fixture prime is right until the thing it skips is
the scenario's subject. When a scenario is named for a subsystem's response,
check the run's `perf_counters` block for evidence that the subsystem actually
ran — `watch.file_index_apply_batch_calls`, `compare.model_builds` — rather than
trusting the phase name. A phase whose counters are all frame plumbing is not
measuring what it says.

See TD-2026-08-15-253.

## Derived state that must follow an edit, swept over EVERY action

Six bugs on 2026-09-14, all the same shape, none reachable from a fixture test.

The shell keeps several things keyed on LINE NUMBERS into a buffer the user
edits: the compare tab's diff model, the merge tab's conflict spans, line
breakpoints, LSP diagnostics, and the find widget's match set. Each has a hook
that follows an edit. The bug is never in the hook -- it is that some edit path
does not call it, and each of these is a per-verb list somebody has to remember
to extend.

- **The merge conflict spans** were re-tracked at five call sites (typing, cut,
  paste, undo/redo, middle-click) because re-tracking took the caret and
  selection from BEFORE the edit and only a caller could capture them. The entire
  shaping block -- move-line, copy-line, delete-line, insert-line, indent, the
  comment toggles, sort -- went through a different path and re-tracked nothing,
  so accepting a side afterwards overwrote whatever text had inherited the old
  line numbers. The parameters turned out to be derivable from the applied-edit
  span the viewport already publishes, which is what let the call move into the
  shared post-edit hook.
- **The find widget's match set** was recomputed only when the query, the options
  or the navigation changed -- never when the buffer changed. Replace then took a
  stale range and rewrote the line that had inherited its coordinates, leaving the
  real match alone.
- **A snippet session's placeholders** are ranges only the snippet engine's own
  operations keep in step with the text. Any other edit moved the buffer under
  them and left the session active on stale coordinates: expand, Alt+Up, Tab, and
  the caret jumped into unrelated text that the next keystroke replaced.
- **A secondary caret on a wrap boundary** was painted by two rows and one at the
  end of a wrapped line by none, because the paint loop decided with a
  first-row-only heuristic instead of the affinity bit the caret already carries.
- **A keyboard column-select gesture** was ended by two hand-placed
  `ClearColumnSelection()` calls in the two KEY handlers -- a list with exactly one
  input kind on it. A mouse click, a `goto` from the palette, a control-channel
  caret move and a jump-to-definition all left the box armed at an anchor the
  caret had left, so the next Ctrl+Shift+Alt+Arrow selected a rectangle spanning
  from the old corner. It invalidates itself in `PlacePrimaryCaret` now.
- **A multi-caret set on a compare tab** was not painted at all beyond the
  primary. Ctrl+D resolves through `ActiveEditableViewport()`, which IS the
  compare right pane, so the set was reachable and edited every occurrence while
  showing one caret and one selection. The pane runs its own row loop rather than
  the editor's renderer, and that loop knew about neither.

The technique that found them, and that is cheap to repeat for any new
line-keyed state: **walk `WorkspaceCommandSpecs()` and assert a property over
every registered action**, in the form "IF this action changed the buffer, THEN
the derived state still describes it". No list of verbs, so a new edit action is
covered the day it is registered. Three of these now exist
(`CompareEveryActionKeepsTheDiffModelInSync`,
`MergeEveryActionKeepsConflictTrackingHonest`,
`EveryActionKeepsBreakpointsOnTheirLine`) and each cost one fixture and one
`ExecuteAction` loop.

Two things keep such a sweep from going vacuous, and both earned their place:

- **Count the actions that actually edited.** Most registered actions do nothing
  to a buffer, so the property holds trivially for them; the run fails unless at
  least eight of them moved a byte. A disabled capability or a caret with nothing
  to act on otherwise turns the whole sweep green while probing nothing.
- **Assert the state is consistent BEFORE each action.** Without it the first
  action after a pre-existing mismatch gets the blame.

And build the fixture ONCE. A `git init` + commit per action costs more than
everything else in the sweep put together.

**Two traps the sweeps themselves walked into**, both worth expecting in any test
that runs every action:

- **A reference into the tab vector does not survive an action.** The sweeps held
  `auto& viewport = ActiveEditor(shell)` and then ran verbs that open tabs, which
  `push_back`s onto the group's tab vector and reallocates it. ASAN and TSAN both
  caught the use-after-free on the first run. Re-resolve through a `*OrNull`
  accessor on every use; a sweep over every action is precisely the thing that
  will reach the one action that reshapes the container it is reading.
- **`open` and `project-open` with no path pop a NATIVE OS dialog.** Headless,
  SDL's XDG-portal chooser allocates per-call state that only its callback frees,
  and with no portal nothing ever answers — so the ASAN lane failed with a leak
  stack of nothing but `SDL_malloc`. `ASAN_OPTIONS=fast_unwind_on_malloc=0` is the
  difference between "an SDL leak somewhere" and a named call site. Skip both: a
  test must not open an OS dialog in the first place.

### The second seam: coordinates captured at PRESS, applied at RELEASE

Two more on the same day, from the same question asked of pointer gestures
instead of edits. A drag spans two events with the whole application running in
between, and the coordinates it carries were resolved against the document as it
was at press.

- **Drag-and-drop of selected text** applied its captured source range at release
  with no revalidation, so an async LSP workspace edit, a plugin edit, a reload
  from disk, or a Ctrl+PageDown to another tab all made it delete whatever had
  inherited those coordinates. The tab case is the worst: the release re-reads
  `active_editor_viewport()`, so file A's range was applied to file B.
- **The box selection and the plain selection drag** had the same tab exposure.
  Neither edits, so they are recoverable -- but the text-drag fix only covered the
  destructive third of the class.

A project switch already ended all three by resetting the transient state
(TD-2026-08-14-216), which is why the tab case survived: `active_tab_index` is
assigned at nine sites and none of them is that reset. The fix is the same shape
as the edit-side ones -- one check where the gesture is USED (the release, and the
motion handler) instead of a reset call at every site that could invalidate it.
The press records which viewport it was pressed in, and for the destructive one
which revision of it too.

**A refused gesture costs the user a repeat; a wrong one costs them the text.**
That is the tie-breaker whenever a stale gesture is ambiguous.

### The third seam: which ROW SPACE is this number in?

Five call sites, all wrong the same way, all found by asking one question of
every place that pairs a row total with a scroll position.

`TextViewport::scroll_line()` is a VISUAL row -- ClampScrollState bounds it
against `visual_line_count()` -- while `line_count()` is logical lines. Soft wrap
and collapsed folds are exactly when the two differ, and both
`ComputeScrollSurfaceLayout` and `ComputeTextGridInteractionLayout` CLAMP the
scroll they are handed against the total they are handed, so mixing the spaces
does not merely mis-scale something, it silently moves the scroll:

- the editor's vertical scrollbar reported **zero travel** for a twelve-line file
  wrapping to forty-one rows in a fourteen-row pane -- no scrollbar at all for a
  document that needed one -- and where it did appear, dragging it to the bottom
  left the end of the document unreachable;
- `selection_autoscroll::Step` stopped a drag-select at visual row
  (line_count - 1);
- hover hit-testing resolved against a scroll that had been clamped back down;
- two hand-copied merge result layouts disagreed with the shared one they were
  copied from.

Guarded now by `CheckGridRowTotalsAreVisualRows`. **That lint went green over an
injected regression on its first run**: it searched the raw call text, an argument
list can span a comment, and the comment explaining the fix contains the words
`visual_line_count()` -- so the rule found its own explanation and skipped the
violation three lines below it. A lint that reads comments as code is a lint that
can be talked out of firing by the fix it is guarding.

**The generalisation worth keeping.** Every one of the six is the same
sentence: *state derived from buffer positions, a hook that follows an edit or a
caret move, and a hand-maintained list of sites that call it.* The bug is never
in the hook. Three of the six were fixed by deleting the list -- moving the call
to the single chokepoint everything already passes through
(`NotifyEditorViewportChanged`, `RequestActiveEditableLastChangeRedraw`,
`PlacePrimaryCaret`) -- and in two of those the parameters that had forced the
call out to the callers turned out to be derivable from state the viewport
already published. When a hook takes "what things looked like BEFORE", check
whether the applied-edit span or the caret's own recorded revision already says
it; that is usually why the call could not live at the chokepoint.

### The fourth seam: which verbs are multi-caret aware?

A verb that acts on the primary caret and silently ignores the rest looks
identical to a working one in every single-caret test, and the caret set is the
one piece of editor state a fixture almost never varies.

Classify instead of read: put three cursors on three marked lines, run EVERY
registered action, and count how many of the three neighbourhoods changed. Of the
thirteen actions that edited the buffer, twelve came back 3 and one came back 1 --
`toggle-block-comment`, which read `selection_range()` and `cursor_line()` while
every other shaping verb unions the caret set through `ResolveLineRanges`.

Two things the probe needs to be readable:

- **Mark the lines.** Comparing whole buffers cannot tell "acted on one caret"
  from "acted on all three"; comparing the text of each caret's own marked line
  can.
- **Read the false negatives, do not fix them.** `move-line`, `copy-line` and
  `insert-line` all report 0 because they relocate or duplicate lines without
  changing the marked line's TEXT -- their line-count delta (7 -> 10 for three
  carets) is what says they worked. A probe that "fixed" those would have buried
  the one real finding among four invented ones.

**Classify on the CARET SET, not only on the buffer.** The first run of this
probe compared buffer text, so every selection and navigation verb was invisible
to it -- and Ctrl+L (expandLineSelection) turned out to expand the primary's line
and leave the other cursors holding EMPTY anchors, which the next keystroke then
turned into "replace one line, insert at two columns". Re-running the same
classification on the caret set found it immediately.

That one also needed a check OUTSIDE the registry loop, because Ctrl+L is a key
handler rather than a registered action. An "every registered action" sweep covers
exactly the actions in the registry; verbs bound directly in a key handler are a
second population, and they are the ones most likely to have grown their own
arithmetic instead of calling the viewport's.

**The same probe, run over a multi-line SELECTION instead of three cursors, found
a second bug in the same verb** -- and this time the useful column was not "how
many selected lines changed" but "how many lines OUTSIDE the selection changed".
A whole-line drag ends at column 0 of the line below its last content line, every
line op normalizes that away (`RangeForCaret`), and the block toggle did not: the
closing marker landed at the start of the next line and joined it to the comment.
Count both sides of the boundary; a verb reaching past its range is as much a
defect as one not reaching the end of it.

And the fix's own trap, caught by `tools/qa/run.py invariants` rather than
by any unit test: the multi-caret path must leave each region's inner text
SELECTED, because that is what the second press acts on. Restoring the carets as
bare positions made the toggle act on whole lines the second time and nest a
second pair of markers inside the first (`/* also /* short */ */`) -- a
self-inverse verb that was no longer its own inverse.

### Classify against the SENTENCE, not just against zero

Two of these sweeps assert an exact SET rather than "nothing differs", and that
turns out to be the more useful shape wherever a rule has deliberate exceptions.

`ResolveLineRanges` states its fold rule in prose -- the verbs that move,
duplicate, cut or delete "the line" treat a collapsed fold as one line; indent,
comment and sort act on the opener alone -- and carries it in one bool argument
passed at each call site. A per-site bool is a list, and a list drifts from the
sentence describing it. Running every action with the caret on a collapsed opener
and comparing against no fold produces the observed set directly, so the test can
require it to equal the documented one; dropping the flag from MoveLines now
reports "observed: copy-line-down, copy-line-up, cut, delete-line" against the
expected six and names what changed.

The same run also CONFIRMED the prose was accurate rather than aspirational,
which is not something a reader can tell by looking -- and is worth knowing
before trusting any comment that describes a policy spread over several sites.

### What came back clean on 2026-09-14, so it need not be redone

Negative results are cheap to repeat and expensive to rediscover, so: the
control-channel fuzzer under ASAN ran both profiles (`editor` and `mixed`, eight
seeds x 400 commands each) and all sixteen seeds survived. That matters
specifically because the tab-lifetime use-after-free the new action sweeps hit --
a reference into `open_tabs` that an action reallocates -- is exactly what that
fuzzer is good at, and it does not reach one in production code.

Also clean, from the 2026-09-15 continuation: the invariant sweep run with soft
wrap ON crossed with the dense `add-cursor-all-matches` caret set (every algebraic
property, 15 verbs x 12 fixtures x 8 caret shapes), the unfocused half of a SPLIT
(no action edits it), a background TAB (likewise), every action compared wrapped
against unwrapped, and read-only compare panes -- the last settled by reading
rather than by a sweep, because all three `ActiveNavigableViewport()` users turn
out to be navigation, folding and copy.

Also clean: a sweep of every `size() - 1` in `src/editor` and `src/workspace` for
an unguarded underflow on an empty container (all guarded, several by an
early-return several frames up), and a sweep for raw `path() ==` comparisons that
should have been `SameAsNormalizedPath` (both hits compare two paths from the
same source).

**A last one about the harness, not the product.** A shell poller written as
`until ! pgrep -f run-checks.sh; do sleep 10; done` never exits: its OWN command
line contains the pattern, so `pgrep` always matches it. Several of them piled up
waiting on each other while the lane they were watching had long since finished.
Watch for a marker the watcher cannot itself contain — a sentinel file, a `$!`
PID — not a string that is in the watcher's argv.

## Mechanical Sweeps That Found Real Bugs

**A no-op edit reads as a failure** (2026-11-06). `TextViewport::ReplaceRange`
and `ReplaceLines` return false for two reasons: a read-only buffer, and an edit
that reproduces the text already there (they refuse those so formatters and
identical LSP edits do not dirty the buffer). Grep every caller that branches on
the result -- `!viewport.ReplaceRange(` / `ReplaceLines(` -- and ask what it does
when the "failure" is the no-op. Four were wrong: accepting a completion over the
word already typed left the list up, a snippet that reproduced its trigger
inserted its raw body, Replace never moved past a match it would not change, and
choosing Base could never resolve a conflict that showed its base. The fix is to
refuse on `read_only()` and treat any other false as done.

**Wire frames are not the only steps a crash can fall between** (2026-11-06).
The mirror fault matrix killed the client at every frame and still missed a
crash between two disk writes with no frame between them. `util::CrashPoint` at
every durable-write boundary, a counting pass, and a helper that SIGKILLs itself
at each point found three recovery bugs in an afternoon (TD-2026-11-02-430);
journaling each point's pre-images turned the same axis into a power-cut model.
Any subsystem that writes state in more than one file should get the same axis.

**A watch added after a sample misses what happened in between.** The order is
watch, then read: a directory that appears is watched first and its contents
read after (the index watcher's walk does this), or, when the reader already
ran, read again once the watch exists. The git sampler sampled and then watched
a new `.git`, so `HEAD` written in between went unseen for an hour.

This tree is heavily reviewed, so reading files hunting for bugs has a poor hit
rate. These each found real defects, cost about one build, and are worth running
before any "find bugs everywhere" task.

**Extra GCC warnings** (scratch build dir, `-DMICROIDE_WERROR=OFF`):
`-Wduplicated-cond -Wduplicated-branches -Wlogical-op -Wnull-dereference
-Wshadow=local -Wsuggest-override -Wmissing-declarations`. Found TU-local helpers
with external linkage and dead `x==1 ? "a" : "a"` ternaries. `-Wlogical-op`
false-positives on `EAGAIN || EWOULDBLOCK` (same value on Linux). `-Wswitch-enum`
is pure noise here. `-Wduplicated-cond` and `-Wmissing-declarations` are now
permanent on the production targets via `MICROIDE_EXTRA_WARNINGS`.

**Build with the other compiler** (`-DCMAKE_CXX_COMPILER=clang++
-DMICROIDE_WARNINGS_AS_ERRORS=ON`). This found that the tree did not compile under
clang *at all*: a class nested in a still-incomplete enclosing class has its
NSDMIs unparsed, so clang evaluates `is_constructible_v<Nested>` as false while
instantiating the enclosing `std::optional<Nested>` and caches it — `opt.emplace()`
then fails, while GCC re-evaluates later and accepts. Fix was hoisting the nested
struct to namespace scope. Gate GCC-only flags on
`CMAKE_CXX_COMPILER_ID STREQUAL "GNU"`: clang turns an unknown `-W` flag into an
error under `-Werror`, and the sanitizer presets use clang.

**Hardened stdlib.** `-D_GLIBCXX_ASSERTIONS` bounds-checks every container/string
access and asserts library preconditions; `-D_GLIBCXX_DEBUG` additionally catches
iterator invalidation and invalid ranges. Both came back clean on the first
sweep (2026-07-27) — and the 2026-09-03 rerun, after a month of merge/compare/
split work, aborted on a real find: all four merge divider-fraction clamps call
`std::clamp` with a range that inverts by one float ulp at degenerate pane widths
(`1.0f - min_fraction * 2.0f` computes BELOW a `min_fraction` saturated at 1/3,
which is not representable). Library UB, not language UB — **UBSan does not check
it**, all three sanitizer lanes were green over it, and the degenerate-size render
test had covered those exact sizes all along; only the hardened build could turn
the latent UB into a failure. The ASSERTIONS half is a routine lane now
(`tools/run-checks.sh hardened`, also part of `all`); `_GLIBCXX_DEBUG` stays a
manual deep-audit tool. Budget ~5× wall clock for `_GLIBCXX_DEBUG`; two shards
will hit a 300 s ctest timeout, and one such timeout was a safe-iterator artifact
rather than a perf bug. Note the debug run surfaced a genuine **load-sensitive
test race** because the slowdown changed thread interleaving — treat unexplained
failures under a slow instrumented build as timing bugs worth chasing, not
instrumentation noise.

**Token-normalized clone detector.** A ~40-line script hashing sliding windows of
normalized non-trivial lines finds byte-identical blocks across files. Every hit
was a real drift risk, several security-relevant: duplicated subprocess sandbox
options, duplicated auth-session decoding, and four copies of a CLOEXEC pipe
helper where one had a fork race and two did not compile on macOS. The sweep is
committed now — `python3 tools/clone-scan.py` (exit 1 on any cross-file clone) —
and the 2026-09-03 rerun found three more live-path copies (`FileModificationTick`
×2, `ProjectLabelForRoot` ×2, `SidebarModeForViewId` ×2), all deduplicated. The
only remaining hits are the `#ifdef _WIN32` platform trio, deliberately left per
the platform WON'T-DO policy.

**N-of-N syscall-flag audit.** Enumerate every instance of a syscall family
(`socket|accept4|open|openat|pipe2|inotify_init1`) and check each for its
`*_CLOEXEC` flag. This found exactly one outlier in the whole tree —
`ControlSocketClient::Connect`, leaking the control-channel fd into every spawned
child. The shape generalizes: pick an invariant that should hold at *every*
instance, enumerate all instances, and look for the one that differs. An N-of-N
audit beats reading code because the outlier is self-evident. Now enforced by
`CheckDescriptorCreationIsCloseOnExec`.

**Count the syscalls, then ask which line makes them.** `strace -f -c -e
trace=newfstatat,statx,getdents64,openat` over a 4-second launch is one command
and answers "is this CPU or is this the kernel" without a profiler (this box has
no unprivileged `perf`). Launch on this repo read **103,064 `newfstatat` calls**
for ~55,000 filesystem entries — an obviously wrong ratio, and the second
`strace` (without `-c`, bucketing the paths) said which subtree. The cause
generalizes well beyond this tree: `std::filesystem::directory_entry::status()`
always calls the free function, one stat per entry, while `is_directory()` /
`is_regular_file()` answer from the `d_type` `readdir` already returned. A
20-line standalone program comparing the two over the same tree measured 712 ms
/ 50,844 syscalls against 127 ms / zero — write that program rather than reading
libstdc++, it takes two minutes and the answer is unambiguous. See
`platform::EntryPathType`.

**Randomized command sequences through the shipped binary**
(`tools/qa/run.py monkey --profile commands`, against the ASAN build; it was
`tools/fuzz-control-commands.py` until the GUI QA harness absorbed it, seeds,
generators and churn unchanged). The unit suites drive
coordinators and viewports directly, so a defect that needs the *whole shell* --
a real render loop, real background threads, a viewport that gets COPIED because a
pane was split -- is invisible to them. A few hundred random control-channel
commands reach those states. The first run found a heap-use-after-free in the
editor's visible-line layout cache (TD-2026-09-07-291): a copied cache kept an
intrusive recency list pointing into the SOURCE map's nodes, and the next repaint
wrote through it once the source died. Three things the sweep needed, each of
which is the difference between finding it and not:

- **Run it under ASAN.** Unsanitized, the same bug surfaced as
  `malloc(): unsorted double linked list corrupted` in two runs out of ten and as
  nothing at all in the other eight. Under ASAN it is the first write, with the
  freeing stack attached.
- **Leave a frame between commands** (`--delay`, default 50 ms). The states worth
  reaching are the ones a *repaint* reads. A back-to-back stream lands several
  commands in one event-loop turn and repaints once at the end; the identical
  command sequence found nothing at full speed.
- **Emit the interesting sequence as a burst, not as independent draws.** "Split,
  populate the new pane, focus back, close the original, keep drawing" is five
  commands in order; at one uniform draw each, a 200-command run essentially never
  lands them. As a unit (the `editor` profile) it happens several times a run.

Both halves of the vacuity check were done: with the fix reverted the sweep
reproduces in 2 of 2 seeds, and with it in place 4 of 4 seeds survive. Keep it
that way -- a sweep nobody has watched fail is a sweep that proves nothing.

**Algebraic invariants of the editing commands, against the shipped binary**
(`tools/qa/run.py invariants`). The unit suites assert what one command does
to one fixture, so they only cover what someone thought to write down. This asserts
properties that hold for EVERY command at EVERY caret position and need no model of
the expected output at all: a command followed by `undo` restores the file byte for
byte; a command that changed the file is undone exactly by its inverse
(move-line-down/up, indent/outdent, each comment toggle applied twice); sorting an
already-sorted buffer changes nothing; and a navigation, folding or view-setting
verb changes no byte of the buffer at all. Every comparison is against the bytes ON
DISK after a `save`, never the app's own account of its state.

The first run found two defects the suite was structurally blind to, both on the
selection path and both reachable with Ctrl+A and one keystroke:

- `delete-line` was the only line op that did not read the selection. Every sibling
  resolves its lines through `ResolveLineRanges`; `DeleteLine` called
  `TextViewport::DeleteCurrentLine`, which understands multiple carets but not a
  range — so Ctrl+A then Ctrl+Shift+K deleted the single phantom line after the
  final newline and left the whole buffer standing.
- A whole-line selection names its exclusive end as column 0 of the line AFTER the
  block. Move the block against the bottom of the buffer and there is no such line:
  the restore clamped the row and kept column 0, which `RangeForCaret` reads as one
  line short, so the NEXT line op moved less than the last one did. Alt+Down then
  Alt+Up over a select-all left a stray blank line and stranded the last line.

Four things make it work, and dropping any of them makes it prove nothing:

- **Condition the inverse property on the command having applied.** At a buffer
  edge a command correctly does nothing (`move-line-up` on line 1, `move-line-down`
  with the last line selected), and then the "inverse" is just a first move the
  other way. Asserting the pair unconditionally reports every edge as a failure and
  buries the one case that matters — it did, on the first run.
- **Count how many probes actually moved a byte, and fail when a command never
  did.** Every property here is trivially true of a command that did nothing, so a
  broken `open`, a `save` that never fires, or a renamed verb would make the whole
  sweep pass while testing nothing. The run prints `applied: <verb> n/m` per command
  and fails on any `0/m`.

- **Check that each `open` actually landed.** A case is one `open`, and a full run
  is well past `kMaxOpenTabsPerGroup` (512). Past the ceiling the group has no room,
  and `ActionId::Open` used to answer ok=true anyway and leave the previous tab
  active — so every later case edited and saved SOMEONE ELSE'S file while its own
  fixture sat untouched, and passed. The tell was a whole fixture reporting `0/70`
  applied while the same fixture alone reported `70/70`. The sweep now runs one
  instance per fixture (~105 opens, well under the cap) and aborts on a refused
  open; the silent-success half was a real defect and is fixed.
- **State the inverse contract precisely, or it reports its own imprecision.**
  `cut`/`paste` is an inverse only over a SELECTION: with nothing selected, cut
  takes the whole line and paste re-inserts it ABOVE the caret, so cutting the
  empty line after a file's final newline leaves the caret with nowhere to go back
  to. And `outdent`/`indent` is not a pair at all — outdent is not injective, so it
  cannot give back an indent a line never had. The pair that IS an inverse is
  indent-then-outdent, because indent adds exactly one unit to every line.

A fixture per case, freshly written and freshly opened, so the tab under test has
exactly one edit in its undo history and an `undo` cannot reach across cases.

**Read a stated invariant against the code that claims it.** Grep `src/` for
comments asserting a rule -- "must never", "can never", "always ... before" -- and
check every path the rule covers, not the one the comment sits on. Two of this
sweep's hits were real:

- `TerminalSessionInputEncoding.cpp` opens by saying every text key goes through
  `util::AppendUtf8` so "an invalid codepoint ... can never send malformed bytes
  to the child". The Ctrl branch's fallback was `char(codepoint)`, which truncates
  above U+007F.
- `SingleLineEditor` says in three places that a single-line surface must never
  hold CR/LF, and `Insert`/`Append`/`Paste` each sanitize. `SetText` -- the path
  EXTERNAL text arrives through (a debug adapter's variable value, a persisted
  commit subject, a stored setting) -- did not.

The shape to look for is a rule enforced at N-1 of its N entry points, and the
tell is often a CALLER compensating on its own: TerminalFindService truncates its
search seed at the first newline before calling `SetText`, which is a workaround
for the missing invariant rather than a feature of the seed.

The same lens applied to two functions in one file: `ControlChannelService::Start`
hardens the runtime directory with `EnsureSecurePrivateDirectory` before binding,
and documents why; the self-heal rebind in `ControlSocketServer` recreated that
directory from the I/O thread with a plain `create_directories` and skipped the
check entirely.

**Discarded bool results from an operation that can fail.** For each
`std::function<bool(...)>` operation field and each result-returning context
method, find the call sites that use it as a statement. Most are fine (a "did
anything change" flag feeding a redraw), so triage matters -- but two were the
same real defect: `WorkspaceActionContext::OpenPath` called the void-returning
`operations_.open_file` and then `return true` unconditionally, and
`ActionId::Tab` dropped `OpenUntitledTab`'s result while the path branch four
lines below already rejected on its own failure. Both meant an action reporting
SUCCESS while the editor stayed on the previously active tab -- so the caller's
next edit and save landed in a different file than the one it asked to open.
Reachable by filling an editor group to `kMaxOpenTabsPerGroup` (512).

**Verbs whose usage string declares an optional argument, run with no argument.**
`grep` the command registry for a usage containing `[`, then run each verb bare
against the shipped binary. A command-palette row dispatches its ActionId with NO
arguments, so a verb that rejects its own documented bare form is a row that can
only ever answer its usage error. Four did: `soft-tabs` (whose exact sibling
`wrap [on|off]` toggles), `tab-size`, `indent-width` and `ui-scale`. This is the
same dead-entry shape the bare `open` fix repaired for File > Open File.

**Test comments naming functions that do not exist.** Grep CamelCase identifiers
followed by `(` inside `//` comments in `tests/`, check each against the tree.
Found a test claiming to verify `ComputeIdleHint(...)` — a function that exists
nowhere — while actually asserting only that a counter increments. Fake coverage
reads as real coverage in a test list.

**A broad clang-tidy pass, beyond the two gated checks** (2026-10-28). `bugprone-*`
(minus the style-only ones), `performance-*`, `misc-redundant-expression` and the
`clang-analyzer` core/C++/dead-store families over every `src/` TU of
`build/microide-tidy`: 68 findings in ~930 TUs, and on triage no live bug -- the
widening casts and `+ 0.5` roundings all act on non-negative ranges, the
self-assignment and null-terminator reports are deliberate (a copy that starts
empty, a `memchr` over a sized buffer). The one actionable hit was dead code: a
render loop's `std::string primary_label` "reused across rows" that a `string_view`
of the same name inside the loop had shadowed since it was introduced. Run it again
after a large refactor (`--checks` on `tools/tidy.py`'s runner accepts the list);
it is not worth gating at this signal.

**Measuring what the process costs when nothing happens.** No unit test sees a loop
that wakes for nothing: it is correct, and only slow in aggregate. `tools/qa/remote.py`
scenario W samples every thread's `schedstat` and context switches on both sides of a
connected, idle remote project; on its first run it found a 500 ms poll that a side
map made permanent (`ProcessTable`), a listener waking every second while clients were
connected, a heartbeat ticking four times per ping and a port sampler costing 8 ms of
kernel time per `/proc/net/tcp` read (TD-2026-10-28-416, 418). Name every thread you
start (`util::NameCurrentThread`), or its cost reads as the process's.

## Stale Paint: A Green Pixel Test Is Not A Correct Frame

The app paints a retained scene: a frame repaints only its dirty clips over the
previous frame's pixels. A frame is correct only if every damage site named the
right rects, every `RenderClip` skip was right, AND every render of the frame
read the same state. Pixel tests check the cases their author thought of, by
painting the way their author thought the app paints.

**The oracle is the app itself.** `MICROIDE_QA_VERIFY_REDRAW=1` makes the app
render every partial frame a second time, in full, into another target and diff
the two (`src/app/RedrawVerifier`): any difference is a `QA-STALE` line naming the
region, the clips and the redraw reason, with no reference image. Its failing
half is pinned by `Application/RedrawVerifierReportsOnlyStaleFrames` (paint over
the retained scene behind the shell's back, expect exactly one report). Its first
day under `tools/qa` found fifteen distinct bugs in a codebase whose pixel tests
were green; the shapes, so the next one is recognized:

- **Paint read live state.** The caret blink read the clock at each paint site;
  inline blame read a cache a worker thread fills; the terminal read its session
  (written by the PTY reader) under three separate locks. Two renders of one frame
  painted differently -- and so did two clips of ONE partial frame: a torn frame.
  Paint reads what frame prep sampled (`render/PreparedFrameState.h`,
  `EditorOverlayForFrame`, `PrepareTerminalPanesForFrame`).
- **A transition with no damage of its own.** A menu opening over a terminal caret,
  Settings opening over a hovered status segment, focus leaving a field. Each
  transition used to carry its own damage request and several had none. Frame
  prep now compares what it paints (caret, hovered element, tooltip, each pane's
  document) with what the last frame painted and repaints both regions -- one
  rule instead of one request per transition.
- **Damage tracked a different thing than paint drew.** The menu painted the
  ACTIVE row and damaged the HOVERED one; the blink damaged the Settings field
  while the terminal caret was the one blinking; edits damaged the focused pane
  while another pane showed the same document.
- **A skip test that knew one instance of a repeated surface.** `RenderClip`
  skipped the chrome unless the clip touched the TOP split pane's tab strip.
- **Translucency re-blended.** An overlay background at alpha 0xf6 repainted over
  its own retained pixels on every hover; opaque surfaces are what makes a
  surface-local repaint exact.
- **A hidden surface still painted.** A zero-area editor under a maximized panel
  was skipped by hinted clips and painted by unhinted ones.

**A finding without its frames is a finding you cannot fix.** TD-2026-10-15-343
(a blank sidebar under the File menu, seen four times, never again) is filed with
one screenshot and no cause. `tools/qa` keeps the frame trace
(`MICROIDE_TRACE_REDRAW_VERBOSE`) since the previous action, the last three
screenshots, the verifier's retained and reference images of the stale frame
(`MICROIDE_QA_STALE_DUMP_DIR`) and the replay file with every finding. The
terminal-caret finding above was diagnosed from the two images in one look after
its bounding box had been stared at for half an hour.

**Reproduce in-process before fixing.** Several live findings passed their first
in-process test because the test painted a moment the live run never reached (a
blink phase pinned visible, a caret inside the menu's own repaint box, a first
frame that skipped the caret for unrelated reasons). Check that the test fails
without the fix -- every QA fix commit above did -- or it is not the test.

## Reachability Sweeps

Two mirror questions, both invisible to compilers, tests, and coverage — because
the tests are usually the only caller, which is exactly what makes the code look
healthy.

### "Handled but never produced"

*Enum values named only in `case` labels.* For each `Enum::Value`, count mentions
on lines that are not `case` labels. Zero producers means a branch nothing can
reach. Found four shipped-but-unreachable features, including
`WindowAction::ToggleFullscreen` (ran `SDL_SetWindowFullscreen`; no menu item,
command or keybinding produced it) and two `DebugBreakpointEdit*` modifiers
(hit-count breakpoints and logpoints implemented end to end, but the gutter menu
only offered "Set Condition…"). Now guarded for actions by
`CheckEveryActionIdIsReachable`; the other half, an action nothing handles, by the
test `ActionHandler/EveryActionHasExactlyOneHandler`, which asks the handler tables.

*Struct fields whose identifier appears only at the declaration.* Found
`GitRepositoryState::operation_state` (written by nothing — the merge resolver's
rebase/cherry-pick label was unreachable) and LSP
`CompletionItem::sort_text_priority` (a dead int where `sortText` should have been
parsed, so completion used raw server array order).

*Declared vs consumed across a registry boundary.* "Hover Delay (ms)" and
"Scrollbar Size" were declared in `WorkspaceSettingsRegistry`, rendered in the
Settings overlay, persisted on change, and read by nothing — controls that
visibly lie. Now guarded by `CheckRegisteredSettingsAreRead`, the mirror of
`CheckSettingsReadAreRegistered`.

### "Implemented but never invoked"

Does anything in `src/` populate or call this? A store whose only writers are its
own tests cannot run in the product, however complete its read side looks.

Found: `ReviewCommentsRegistry` (deleted — unreachable, and its render lookup used
a filesystem path against a URI-keyed map); `TerminalSession::SendKey` (a second
key encoder whose only users were two tests, so those tests guarded a path the
shell never ran); `MarkFileUnreviewed`/`MarkHunkUnreviewed` (implemented and
tested, no ActionId — branch review could be marked and never undone).

The worst: `CommitWorkflowService::AcknowledgeWarning` was the sole writer of
`acknowledged_warning_ids`, and `CommitPreChecksAllowExecution` refuses a commit
on any unacknowledged Warning-severity pre-check. With no caller the set was
always empty, so `UntrackedFiles` / `BranchBehind` / `UnstagedLeftovers` behaved
as hard blocks — a repo with any untracked file could not be committed from
microide at all.

A third variant: **an accessor written for a test that no test calls.**
`TextBuffer::materialized_line_count()` existed solely so a test could pin "this
render path stays zero-copy" — and nothing called it, while the per-row render
path was in fact reading every line through the copying `operator[]`. Grep for
accessors whose comment says "so a test can assert …" and check they have a
caller. A guard nobody armed is worse than no guard: it reads as coverage.

### Running them

- Index every `identifier(` occurrence across `src/` **once**, then compare
  against out-of-line definitions `Class::Method(`. Per-symbol `rg` times out.
- Include `.inc` files — this repo puts shell members and TestAccess there.
- **False positives to expect:** functions passed *by reference*
  (`std::sort(v, LessProjectFile)`) have no call parens and look dead; also C
  callbacks handed to SDL/Lua, and `Class::Static(` forms. Confirm any finding by
  grepping the symbol by hand before acting.

### Triage matters more than the sweep

Three outcomes, and picking wrong does damage:

1. **Retired** → delete, and re-point any tests at the live path first.
2. **Unreachable but wanted** → wire it up (or file it if it needs a new API).
3. **Output taxonomy with live display branches but no detector** → leave it and
   file the gap. Deleting `MergeFileConflictKind::Submodule` or
   `PatchApplyResultCategory::StaleDiff` would silently downgrade what the user is
   told, not remove waste.

Check wire-format back-compat before deleting: `ProjectSessionTag::ChatRegistry`
looks dead but must stay, because old session files still carry the tag and the
decoder has to skip it. Deleting a *duplicate* is only safe after proving
equivalence — for the terminal key encoders that meant checking every enum case
emitted identical bytes for an unmodified press.

## Sanitizer Notes

- **TSAN mis-models `std::timed_mutex::try_lock_for`**, reporting a spurious
  "unlock of unlocked mutex". Use a plain `std::mutex` with a `try_lock` poll
  instead where a timed acquire is needed under TSAN.
- **TSAN needs ASLR relaxed**, but not `sudo`: `tools/run-checks.sh tsan` wraps
  ctest in `setarch -R` and exports the suppression file itself. The machine-wide
  `sudo sysctl vm.mmap_rnd_bits=28` is only a fallback if `personality()` is
  blocked.
- TSAN warnings do not fail the process — check the log, not just the exit code.
- **`&*it` on a `end()` iterator is UB that only UBSan can see.** A binary search
  bounding a per-row scan built its span as `&*lower`, and on most rows `lower` is
  `end()`. The address is only ever used to form an EMPTY span and is never read,
  so there is no wrong answer for a test to catch: the whole suite was green, and
  so were ASAN and TSAN. UBSan named it across seven shards ("reference binding to
  null pointer"). Build such a span from `subspan` on the offset, and remember
  that a lane being clean says nothing about the class of defect it does not look
  for.

### Every timing guard and sanitizer branch, and the lane that reaches each

Audited 2026-11-08 (safety-plan W10), after the UBSan timing guard turned out to
have been wrong for its whole life: UBSan builds were not counted as sanitizer
builds (43fcca3ed). A branch no lane reaches is a branch nothing checks. GCC
defines `__SANITIZE_ADDRESS__` / `__SANITIZE_THREAD__`; clang does not (it answers
`__has_feature`), and no lane builds a clang sanitizer binary -- so a guard spelled
with the GCC macro alone is reached only in its GCC form.

| guard | where | branch | reached by |
|---|---|---|---|
| `kWaitTimeoutScale` / `IsSanitizerBuild()` (x4 deadlines) | `tests/TestSupport.cpp` | sanitizer | `asan`, `ubsan`, `tsan` (CMake defines `MICROIDE_TEST_SANITIZER_BUILD` for any `-fsanitize=`) |
| | | plain | `tests`, `hardened`, `clang-build`, coverage |
| `TimingWindow::Trustworthy()` | `tests/TestSupport.cpp`, used by `RemoteFrameTransportTests` | untrusted (sanitizer, oversubscribed or starved) | every sanitizer lane; any loaded run |
| | | trusted: the timing assertion runs | `tests` on an idle machine only -- a lane run beside six others skips it |
| `if (!IsSanitizerBuild())` around the 20 ms sleep budget | `tests/RemoteLauncherTests.cpp` | assert / skip | `tests` / the sanitizer lanes |
| `#if defined(__SANITIZE_THREAD__)` skip of the tooltip-dismiss pixel test | `tests/WorkspaceShellChromeTests.cpp` | skip | `tsan` (GCC); never a clang TSan build, which no lane makes |
| frame-token `SDL_assert` (was `#if defined(__SANITIZE_ADDRESS__)`) | `src/app/Application.cpp` | armed | was `qa-asan` only -- the unit `asan` lane never runs the app loop; now `#if !defined(NDEBUG)`, so `qa`, `qa-scale`, `qa-wayland` and the soak's default jobs arm it too |
| `MQA_SLOW_FACTOR` (every driver timeout x factor) | `tools/qa/microide_qa.py` | stretched | `qa-asan` (3), the soak's sanitizer jobs (2-5) |
| | | 1x | `qa`, `qa-scale`, `qa-wayland`, the soak's default and release jobs |
| `MQA_COMPUTE_FACTOR` (a slow frame's CPU time / factor; its waiting counts whole) | `tools/qa/monkey_oracles.py` `FrameLatency`, from the frame line's `cpu=` | stretched | the soak's unoptimised default build (5); 1 everywhere else |
| monkey liveness budget, 2.5 s x `MQA_SLOW_FACTOR` | `tools/qa/monkey_oracles.py` | finding (`latency`) | every monkey run; the soak re-checks a `latency` finding before calling it deterministic |

## The Test Environment's Default Configuration

A bug that only exists off the configuration the tests run in is not caught by
any number of green runs, and the two found on 2026-08-17 were both this shape.
The whole suite drives SDL under `SDL_VIDEODRIVER=dummy`, which reports a display
scale of exactly **1.0**; the perf harness does the same; and every launch sweep
before that one was run on a machine whose user config held nothing but defaults.

- **`SceneTexturePresenter::Ensure` compared a LOGICAL size against
  `SDL_GetRenderOutputSize`, which is PIXELS**, and gave up when they differed.
  They differ whenever the display scale or the UI scale is not 1.0 — so on every
  HiDPI desktop the retained scene texture was never created, every frame took
  the direct-to-window fallback, and the entire partial-redraw path was dead
  code. Under `dummy` the two numbers are equal, so the suite only ever exercised
  the case where the bug cannot appear. See TD-2026-08-17-254.
- **The first prepared frame re-applied `project.files_exclude`** because the
  last-applied memo it compares against started empty — which is also the
  setting's default, so with a default config the comparison happens to be
  correct. Set the setting and every launch pays a whole extra tree walk. It was
  found only because an unrelated A/B had left the setting in the developer's own
  config. See TD-2026-08-17-255.

What follows from it:

- when a value has a "same as default" initial state, ask what happens when the
  restored value is NOT the default — that is a different code path, and it is
  the one real users are on;
- a headless driver's answers (display scale, renderer name, output size,
  refresh rate) are that driver's answers, not the platform's. A number or a
  branch that depends on one has not been tested by the suite;
- when a fix lands for one of these, add the counter that would have shown it
  (`render.scene_fallback_frames` / `render.frames_retained`,
  `watch.file_index_watcher_starts`), because the next one will not be found by
  reading code either;
- and write the regression test in the shape the real path uses. The first
  version of the exclude-glob test set the setting through `SetSettingValue` on a
  live shell and passed with the fix reverted — that path ends in
  `ApplyLiveSettings`, which seeds the very memo the test was meant to catch. The
  working version persists the setting and restores it in a fresh shell, which is
  what a launch does.

## Things That Break Silently Elsewhere

- **Bench and fuzz targets list explicit sources** rather than linking
  `microide_core`. Adding a dependency to a shared `.cpp` breaks their link — and
  fuzz targets break **silently**, because no default flow builds them. Smoke them
  with `tools/run-checks.sh fuzz --list`. Fuzz corpora contents are gitignored, so
  curated seeds need `git add -f`.
- **`microide_tests` has a curated list too**, and its link errors can hide from
  the default build. It picks up a handful of `tests/perf/*.cpp` without
  `PerfHarness.cpp`, so a new file there that CALLS the harness is an undefined
  reference — which the default build drops on the floor, because `--gc-sections`
  removes the unreferenced function and its relocations with it. The ASAN lane
  does not, so the break surfaced there, twenty minutes into a sanitizer sweep.
  Keep the half a test needs in a translation unit that depends on the metric
  STRUCTS and nothing else (`tests/perf/ScenarioAggregateWire.cpp` is the shape).
- **Adding a `WorkspaceCommandSpecs` entry** needs a README bullet and a
  regenerated man page (rebuild the `microide` binary first) or two doc-sync tests
  fail.
- **Doc paths go stale on file moves.** The same drift that hollows a lint hollows
  a doc. After a rename or subsystem move, scan docs for `src/…` references that
  no longer resolve. Dated investigation records are the exception — they describe
  the tree as it was.

## Related

- `guidelines/testing.md` — test strategy and the validation loop
- `dev-docs/performance/perf-harness.md` § Reading A Measurement — the
  measurement-side equivalents of these traps
- `AGENTS.md` § Do-Not-Regress Patterns
