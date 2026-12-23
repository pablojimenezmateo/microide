# Development Workflow — the full guide

The short form agents read is `CLAUDE.md` § Development Workflow. This is the full
text it had, moved here verbatim on 2026-11-14: why the narrow inner loop is honest,
what each `tools/run-checks.sh` lane covers and why it exists, the sanitizer and
fuzz recipes.

Configure and build with the repo's CMake flow:

```bash
cmake -S . -B build
cmake --build build -j8
```

For the inner test loop, build only the two test binaries and run only their
shards. The narrow build skips the production `microide` executable and the bench
binaries (roughly halves the build), and the narrow test selection is what keeps it
HONEST:

```bash
cmake --build build --target microide_tests microide_kernel_tests -j8
ctest --test-dir build -R _tests_shard --output-on-failure -j$(nproc)
```

There are TWO test binaries. `microide_kernel_tests` holds the tests of the
SDL-free kernel (util, platform, project, compare, persistence, terminal) and
links `microide_kernel` alone — the link unit `microide-server` is built from — so
a test there that reaches for SDL or the shell fails to compile or link; move such
a test to `microide_tests` rather than adding the dependency. Focused filters work
the same on both (`./build/microide/microide_kernel_tests TerminalSession`).
`-R microide_tests_shard` on its own silently skips every kernel test.

`ctest` with no `-R` does **not** invoke just `microide_tests`. It also runs
`microide_perf_tests` (the `--smoke` perf gate), `microide_kernel_link_probe` and
the perf-fixture generators — none of which the narrow build rebuilds. Running
the full `ctest` after a narrow build therefore validates your change against
STALE copies of those binaries and reports green: `validation-traps.md` § "A lane
that narrows the build target but not the test selection" is the same trap, and
it was found in `run-checks.sh` before it was found here. A whole session's worth
of "31/31 passed" can mean the perf gate never ran.

So: the two lines above for the fast loop, and `tools/run-checks.sh tests` —
which builds every target `ctest` invokes — before concluding anything.

The build auto-uses **ccache** (compiler cache) and **ld.lld** (fast linker)
when installed; both are no-ops if absent. For the best inner-loop speed install
`ccache` once (`sudo apt install ccache`, then `ccache --max-size=10G`); the
shared `microide_core` object library means core compiles once across the
`microide`/`microide_tests`/`microide_perf` targets. A file compiled in one
worktree is a cache hit in every other one with the same flags and the same build
directory name; an absolute path in a compile definition would end that, so the two
the tests need are given to `tests/support/TestPaths.cpp` alone.

Run the full automated test suite with:

```bash
ctest --test-dir build --output-on-failure -j$(nproc)
```

The suite is registered as `MICROIDE_CTEST_SHARDS` ctest tests (default 48), each
a `microide_tests --shard-index=I --shard-count=N` process running a
deterministic round-robin slice, so `ctest -jN` uses every core instead of
running the whole suite in one serial process. This is the dominant win for the
sanitizers, which used to run 18–30 min single-threaded. `run-checks.sh` passes
`-j` automatically: twice the lane's cores, since a shard mostly waits for servers,
shells and git, and for the sanitizers at most one shard for each 2 GB of free
memory (override with `MICROIDE_CTEST_JOBS` / `MICROIDE_CTEST_SAN_JOBS`). Set `-DMICROIDE_CTEST_SHARDS=1` to get the old single
`microide_tests` test back. Run one shard directly with
`./build/microide/microide_tests --shard-index=0 --shard-count=48`.

Prefer the logging wrapper, which tees all build+test output to a deterministic
file under `/tmp` so results can be read back without rerunning:

```bash
tools/run-checks.sh tests   # -> /tmp/microide-tests.log
tools/run-checks.sh asan    # -> /tmp/microide-asan.log  (address and undefined behavior; the phone's bridge too: microide_mobile_tests)
tools/run-checks.sh tsan    # -> /tmp/microide-tsan.log  (no sudo needed; see below; bridge as asan)
tools/run-checks.sh perf-tests  # -> /tmp/microide-perf-tests.log (allocation counting armed)
tools/run-checks.sh perf-canary # -> /tmp/microide-perf-canary.log (proves the perf gate can fail)
tools/run-checks.sh clang-build # -> /tmp/microide-clang-build.log (2nd compiler, warnings-as-errors)
tools/run-checks.sh gcc-13     # -> /tmp/microide-gcc-13.log (what the change touches, by the gcc CI and the .deb are built with)
tools/run-checks.sh fuzz-build # -> /tmp/microide-fuzz.log (links every fuzz target; their source lists are written by hand)
tools/run-checks.sh hardened    # -> /tmp/microide-hardened.log (_GLIBCXX_ASSERTIONS; catches library-precondition UB the sanitizers cannot)
tools/run-checks.sh tidy        # -> /tmp/microide-tidy.log (clang-tidy use-after-move + unchecked-optional-access; reviewed findings ratchet in tools/tidy-baseline.txt)
tools/run-checks.sh qa          # -> /tmp/microide-qa.log (GUI QA on Xvfb: scenario suite + 300-step monkey, redraw verifier on; see tools/qa/README.md)
tools/run-checks.sh qa-asan     # -> /tmp/microide-qa-asan.log (the GUI QA suite on the ASan build: a slow binary under a memory checker)
tools/run-checks.sh qa-remote   # -> /tmp/microide-qa-remote.log (remote-project scenarios against loopback-only sshds run as you, directly and over a 60 ms each-way link, in parts side by side; tools/qa/remote-parts.sh)
tools/run-checks.sh qa-wayland  # -> /tmp/microide-qa-wayland.log (the GUI QA suite on headless weston at scale 2; input over the control channel's pointer/key)
tools/run-checks.sh qa-scale    # -> /tmp/microide-qa-scale.log (scale-sensitive scenarios + a layout monkey at ui.scale 1.25 and 1.75)
tools/run-checks.sh wake-race   # -> /tmp/microide-wake-race.log (SDL's lost wake under contention, with and without LostWakeRelay)
tools/run-checks.sh mobile-tests   # -> /tmp/microide-mobile-tests.log (the phone bridge's tests on Linux; the default build's ctest does not run them)
tools/run-checks.sh local          # tests + mobile-tests + perf-tests: every test binary a lane turn runs, unsanitized; run it before handing over a sha
tools/run-lanes.sh COMMIT "why"      # a lane turn: every lane a landing needs, on one commit in build/wt-lanes, with the soak paused; logs in build/lanes/
tools/run-checks.sh android-build  # -> /tmp/microide-android-build.log (the phone bridge's ssh tests on Linux, then the Android app assembled and linted; not in `all`; dev-docs/platform/android-dev-setup.md)
tools/run-checks.sh mutation    # -> /tmp/microide-mutation.log (every mutant of the soak's oracles killed; tools/qa/mutation-test.sh --only <Class.method> for one function)
tools/function-size-check.py      # no function passes 150 lines, no listed one grows (a ctest; --update after a split)
tools/clone-scan.py; tools/duplicate-constant-scan.py  # no copied body, no constant defined twice (ctests)
tools/check-negative-controls.py  # every control still applies and names a test that exists (a ctest, seconds)
tools/check-invariants-bite.sh  # every recorded negative control (tools/negative-controls/) must make its check fail
tools/run-checks.sh all     # all four in sequence
```

`clang-build` is the only lane that compiles the whole tree with clang and the only
one that sets `MICROIDE_WARNINGS_AS_ERRORS=ON`. Every other lane is GCC (the
sanitizer presets set no compiler), and `coverage` builds only `microide_tests` —
so `src/app/main.cpp`, `microide_perf` and the three bench binaries are covered by
nothing else. Run it after adding a source to a curated target list. It also
compiles as CI does with respect to SDL: it runs under `bwrap` with the dev PC's
`/usr/include/SDL3` and `SDL3_ttf` hidden, so a target that includes SDL without
linking an SDL target fails here, not first in CI. Without a working `bwrap` it
prints a NOTE saying the pass is not CI's view of an SDL include.

`perf-canary` is a vacuity probe for the perf gate: it runs `perf_gate_canary`
clean (must pass) and inflated 4x (must **fail**), so a gate that has stopped
gating is loud instead of green. See `dev-docs/project/validation-traps.md`
§ Perf-Gate Vacuity.

The default `tests` target leaves `MICROIDE_PERF_HARNESS_BUILD` OFF, which is what
arms the counting `operator new`/`delete`. Every `#if MICROIDE_PERF_HARNESS_BUILD`
assertion — all of `PluginPresentationAllocationTests` and
`EditorRenderViewModelAllocationTests`, plus parts of `TextViewportTests` — therefore
compiles to nothing there. Run `perf-tests` after touching a render, view-model, or
presentation hot path, or those "must not allocate" contracts go unchecked.

After a run, READ `/tmp/microide-<target>.log` instead of rebuilding and rerunning.

The QA monkey also runs continuously on the dev PC: `tools/soak/soak.py run` (a
`systemd --user` unit, `tools/soak/microide-soak.service`) follows `main` in
`build/wt-soak`, rotates jobs over builds, profiles, sizes and scales, and keeps a
findings ledger with a `FINDING.md` per finding. `tools/soak/soak.py status` /
`report` read it, `soak.py health` says whether every cell is taking steps, and
`tools/soak/AGENT.md` is the brief for fixing what it finds
(`dev-docs/project/safety-plan.md`). A third of its default-build jobs record the
app under `rr`; any monkey run or replay does with `--rr` (`MQA_RR=1`), and
`rr replay <out>/seed-N/rr/launch-0` then re-runs that exact execution.

Run focused tests with one or more substring filters:

```bash
./build/microide/microide_tests TextRenderer
./build/microide/microide_tests "WorkspaceShell/EditorDirty"
```

Several sessions share the computer, so a lane runs in one of its two places
(`tools/with-place.py`): it gets half the cores, waits when both places are taken and
says who holds them. `tools/run-lanes.sh` takes both places for one lane at a
time, with every core, and gives them back in between, so queued work waits for a lane
and not for a landing; the phone's emulator has a lock of its own, taken before the place. `local` and `all` keep
one place throughout. CI takes none. A heavy command that is not a lane, such as a
sanitizer build with a test filter, runs as `python3 tools/with-place.py COMMAND`.

When a change affects performance-sensitive code, run relevant `dev-docs/performance/perf-harness.md` scenarios first, then use startup/runtime tracing docs for deeper diagnosis.

Sanitizer and fuzz workflows expected for risky changes:

```bash
cmake --preset microide-asan && cmake --build build/microide-asan -j8 && LSAN_OPTIONS=suppressions=$PWD/tests/lsan.supp ctest --test-dir build/microide-asan --output-on-failure
cmake --preset microide-tsan && cmake --build build/microide-tsan -j8
# LSan reads tests/lsan.supp (system-library leaks only); run-checks.sh fails a lane on ANY
# sanitizer report in its log, including one from a spawned microide-server.
# The presets keep line numbers only (-g1): full reports, no local variables in gdb.
# For those, configure with -DCMAKE_CXX_FLAGS_DEBUG=-g.
# No sudo: setarch -R clears ASLR for this process only. `sudo sysctl
# vm.mmap_rnd_bits=28` is the machine-wide fallback if personality() is blocked.
setarch -R env TSAN_OPTIONS=suppressions=tests/tsan.supp \
  ctest --test-dir build/microide-tsan --output-on-failure
cmake -S . -B build/microide-fuzz -DMICROIDE_FUZZ=ON -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build/microide-fuzz -j8
./build/microide-fuzz/microide/PersistedRecordReaderFuzz -max_total_time=60 tests/fuzz/corpora/PersistedRecordReaderFuzz
# The Markdown block and inline passes (reading view and hovers), under ASan and UBSan:
cmake -S . -B build/microide-fuzz -DMICROIDE_FUZZ=ON -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  "-DCMAKE_CXX_FLAGS=-fsanitize=undefined -fno-sanitize-recover=undefined" "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=undefined"
cmake --build build/microide-fuzz --target MarkdownBlocksFuzz -j8
./build/microide-fuzz/microide/MarkdownBlocksFuzz -max_total_time=600 -max_len=8192 tests/fuzz/corpora/MarkdownBlocksFuzz
```
