#!/usr/bin/env bash
#
# run-checks.sh — build and run microide tests / sanitizers, persisting all
# output to a deterministic file under /tmp (override with MICROIDE_LOG_DIR) so
# it can be read back later WITHOUT rebuilding and rerunning the whole suite.
#
# Usage:
#   tools/run-checks.sh tests   # plain Debug build + ctest     -> /tmp/microide-tests.log
#   tools/run-checks.sh asan    # Address + UndefinedBehavior build + ctest -> /tmp/microide-asan.log
#   tools/run-checks.sh ubsan   # UndefinedBehavior alone (the soak's build) -> /tmp/microide-ubsan.log
#   tools/run-checks.sh tsan    # ThreadSanitizer build + ctest  -> /tmp/microide-tsan.log
#   tools/run-checks.sh perf-tests # tests with allocation counting -> /tmp/microide-perf-tests.log
#   tools/run-checks.sh perf-gate  # full gate + dated drift record -> /tmp/microide-perf-gate.log
#   tools/run-checks.sh hardened # _GLIBCXX_ASSERTIONS build + ctest -> /tmp/microide-hardened.log
#   tools/run-checks.sh tidy     # clang-tidy use-after-move / unchecked-optional over src/ -> /tmp/microide-tidy.log
#   tools/run-checks.sh all     # tests, clang-build, perf-canary, hardened, tidy, asan, tsan in sequence
#
# The full console output (build + test) is copied to the log file (log_tee); the script's
# exit status is the real status of the underlying command (via PIPESTATUS), so
# CI and callers still see pass/fail while the file captures the details.
#
# IMPORTANT for agents: after a run, READ /tmp/microide-<target>.log instead of
# rerunning. Each log starts with a header naming the build it came from.

set -uo pipefail

# The QA flows and test fixtures `git init` temporary repositories. A GIT_DIR
# inherited from a git hook or `git bisect run` would point every one of those
# git calls at THIS repository instead (re-initialising it as bare and
# committing fixtures onto its HEAD), so drop the repository-locating variables.
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR GIT_OBJECT_DIRECTORY \
  GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_NAMESPACE GIT_PREFIX

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_ROOT"

# Default build parallelism to the full core count (was a hardcoded 8, which
# left cores idle on a 12-thread box). tools/with-place.py sets MICROIDE_BUILD_JOBS
# to a lane's share of the cores; set it yourself to override.
JOBS="${MICROIDE_BUILD_JOBS:-$(nproc 2>/dev/null || echo 8)}"

# ctest parallelism. The suite is registered as MICROIDE_CTEST_SHARDS ctest
# tests (see CMakeLists.txt), so `ctest -jN` runs N shard processes at once —
# the change that turns an 18-30 min serial sanitizer run into a few minutes.
# Twice as many shards as cores: a third of a shard is computing, the rest waits for
# servers, shells and git (all 96 on ten cores: 65 s with 10 at once, 41 s with 20).
# A sanitizer shard holds well under 1 GB (ASan, 16 at once: 10 GB, 2026-12-22), so
# those run as many at once where the memory that is free now has 2 GB for each.
CTEST_JOBS="${MICROIDE_CTEST_JOBS:-$(( JOBS * 2 ))}"
sanitizer_ctest_jobs() {
  local free_gb
  free_gb="$(awk '/^MemAvailable:/ { print int($2 / 1048576) }' /proc/meminfo 2>/dev/null)"
  local fitting=$(( ${free_gb:-12} / 2 ))
  (( fitting >= 1 )) || fitting=1
  echo $(( fitting < CTEST_JOBS ? fitting : CTEST_JOBS ))
}
CTEST_SAN_JOBS="${MICROIDE_CTEST_SAN_JOBS:-$(sanitizer_ctest_jobs)}"

# Where build/test/sanitizer logs land. Defaults to /tmp (the documented
# location agents read back from); override with MICROIDE_LOG_DIR when /tmp is a
# small tmpfs or logs must survive a reboot.
LOG_DIR="${MICROIDE_LOG_DIR:-/tmp}"
mkdir -p "$LOG_DIR"
# The component gallery (tests/ComponentGalleryTests.cpp) writes its contact
# sheets, microide-gallery-<scale>.bmp, into the directory this names.
export MICROIDE_LOG_DIR="$LOG_DIR"

# Configure-and-build a tree that another lane may be building at the same time:
# `qa`, `qa-remote`, `qa-wayland` and `tests` all build `build/`, `asan` and
# `qa-asan` both build `build/microide-asan`. Two ninjas in one tree at once
# linked the app against half-written objects ("undefined symbol
# Application::Run") and failed a lane that had nothing wrong with it. The lock
# serializes only the build step: the second lane's build is then a no-op, and
# the lanes' tests still run side by side. $1 = the tree, the rest = the command.
locked_build() {
  local dir="$1"; shift
  mkdir -p "$dir"
  flock "$dir/.run-checks-build.lock" bash -c 'repair_empty_deps "$0" && "$@"' "$dir" "$@"
}

# A builder that bypassed the lock can still have raced one that held it, and two
# ninjas writing .ninja_deps at once can leave an object's dependency record EMPTY.
# ninja reads that as "depends on nothing" and never rebuilds the object again,
# whatever header changes: Application.cpp.o kept a stale WorkspaceShell layout and
# the app segfaulted at startup while every test shard was green (validation-traps
# § "Two builds in the same directory"). Every TU includes a header, so an empty
# record is always corruption: delete those objects so this build recompiles them.
# Runs under the tree's lock, before the build.
repair_empty_deps() {
  local dir="$1"
  [[ -f "$dir/.ninja_deps" ]] || return 0
  local object
  while IFS= read -r object; do
    [[ -n "$object" ]] || continue
    echo "run-checks: $dir/$object has an empty dependency record; rebuilding it"
    rm -f -- "$dir/$object"
  done < <(cd "$dir" && ninja -t deps 2>/dev/null | sed -n 's/^\(.*\): #deps 0,.*/\1/p')
}
export -f locked_build repair_empty_deps

# The logger: GNU tee where it is installed (Ubuntu's default tee is uutils', which
# aborted under lanes -- SIGABRT, no message -- on 2026-11-22 and 2026-11-23).
LOG_TEE="$(command -v gnutee || command -v tee)"
export LOG_TEE

# `log_tee [-a] FILE`: copy stdin to stdout and to FILE, and return 0. A check's
# status is the check's, never the logger's: when the tee dies mid-stream, this
# function still holds the pipe open and drains the rest into FILE, so the check
# writing into it never meets a broken pipe. Before, a dead tee turned the next
# write into EPIPE, and a green qa-remote exited 1 with its summary lost.
log_tee() {
  local append=()
  if [[ "${1:-}" == "-a" ]]; then
    append=(-a); shift
  fi
  local log="$1" status=0
  "$LOG_TEE" "${append[@]}" -- "$log" || status=$?
  if (( status != 0 )); then
    echo "run-checks: the logger ($LOG_TEE) exited with status $status; the rest goes to $log only" >&2
    cat >> "$log"
  fi
  return 0
}
export -f log_tee

LOGS_OF_THIS_RUN=()

# Run a command, log combined stdout+stderr to $1, and return the command's
# real exit status (not the logger's).
run_logged() {
  local log="$1"; shift
  LOGS_OF_THIS_RUN+=("$log")
  {
    echo "=== run-checks.sh: $* ==="
    echo "=== date:   $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
    echo "=== commit: $(git rev-parse --short HEAD 2>/dev/null || echo unknown) ==="
    echo "=== branch: $(git rev-parse --abbrev-ref HEAD 2>/dev/null || echo unknown) ==="
    echo
    "$@"
  } 2>&1 | log_tee "$log"
  return "${PIPESTATUS[0]}"
}

# A remote-server test fixture (`tests/RemoteServerTestSupport.h`, a $TMPDIR/mip.*
# directory) records its test process's pid in owner.pid and stops its server in
# its destructor. After ctest every test process has exited, so a fixture whose
# owner is gone and whose directory still exists is a teardown leak — usually a
# server kept alive by a host process or terminal the test never ended
# (TD-2026-10-08-332). $TMPDIR is the lane's own (use_lane_temp_dir), so only
# this lane's fixtures are scanned: a test run by hand in another session that
# leaks one cannot fail this lane. Reports, cleans up, fails.
check_leaked_fixtures() {
  local log="$1" leaked=0 dir owner
  shopt -s nullglob
  for dir in "${TMPDIR:-/tmp}"/mip.??????; do
    owner="$(cat "$dir/owner.pid" 2>/dev/null)"
    [[ -n "$owner" ]] || continue
    kill -0 "$owner" 2>/dev/null && continue
    leaked=1
    echo "run-checks: leaked remote-server fixture $dir (owner pid $owner exited):" | log_tee -a "$log"
    pgrep -af -- "$dir/" | grep -v pgrep | log_tee -a "$log"
    pkill -KILL -f -- "$dir/" 2>/dev/null
    rm -rf "$dir"
  done
  shopt -u nullglob
  return $leaked
}

check_ci_driver() {
  run_logged "${LOG_DIR}/microide-ci-driver.log" python3 -m unittest discover -s scripts/ci -p "test_*.py"
}

check_tests() {
  local log="${LOG_DIR}/microide-tests.log"
  # Fast, build-free pre-check: every public doc must state the CMakeLists
  # version. Catches a manual version bump that forgot a doc surface before it
  # ships — see tools/check-doc-versions.sh. Cheap grep, so run it up front.
  bash tools/check-doc-versions.sh || {
    echo "run-checks: doc/version drift — fix before building (tests not run)" >&2
    return 1
  }
  check_ci_driver || return 1
  # ctest in the default build invokes exactly two binaries: the microide_tests
  # shards and `microide_perf --smoke` (see add_test in CMakeLists.txt). Build
  # both. Scoping to microide_tests alone — which this lane did until 2026-08-10
  # — left microide_perf at whatever revision last built it, so `microide_perf_tests`
  # either failed for a source change it had never seen (a scenario registered
  # after the last perf build reads as a "stale baseline") or, the dangerous
  # direction, passed a smoke run of yesterday's harness. The production microide
  # executable and the bench binaries are still skipped; ctest does not run them.
  #
  # microide_perf only EXISTS when the build dir was configured with
  # MICROIDE_PERF_HARNESS_BUILD=ON, and so does the ctest entry that runs it.
  # Naming it unconditionally made this lane fail outright ("No rule to make
  # target 'microide_perf'") on the default configuration the lane itself
  # creates, i.e. on any fresh checkout — the target list has to follow the same
  # switch the add_test() does.
  run_logged "$log" bash -c '
    set -e
    locked_build build bash -c "
      set -e
      cmake -S . -B build
      targets=\"microide_tests microide_kernel_tests microide_kernel_link_probe microide_sdl_vulkan_probe\"
      if grep -q \"^MICROIDE_PERF_HARNESS_BUILD:BOOL=ON\" build/CMakeCache.txt; then
        targets=\"\$targets microide_perf\"
      fi
      cmake --build build --target \$targets -j'"$JOBS"'
    "
    ctest --test-dir build --output-on-failure -j'"$CTEST_JOBS"'
  '
  local rc=$?
  check_leaked_fixtures "$log" || rc=1
  echo "run-checks: tests finished (exit $rc); log at $log"
  return $rc
}

# Both kinds of bug end a process of the asan build and leave a report in the files
# check_sanitizer reads. Without this a runtime that writes elsewhere turns the lane
# green over the bugs of every process the tests start.
sanitizers_report() {
  local flags probe="$TMPDIR/sanitizer-probe" kind
  flags="$(sed -n 's/^CMAKE_\(CXX\|EXE_LINKER\)_FLAGS:[A-Z]*=//p' build/microide-asan/CMakeCache.txt | tr '\n' ' ')"
  # shellcheck disable=SC2086
  c++ $flags -o "$probe" tests/fixtures/sanitizer_probe.cpp || return 1
  for kind in address undefined; do
    if "$probe" "$kind" >/dev/null 2>&1 || ! grep -qsE "ERROR: AddressSanitizer|runtime error:" "$SANITIZER_REPORTS"/*; then
      echo "run-checks: asan: a seeded $kind bug left no report; the lane would prove nothing"
      return 1
    fi
    rm -f "$SANITIZER_REPORTS"/*
  done
  echo "run-checks: asan: seeded address and undefined bugs are reported"
}
export -f sanitizers_report

# $1 = sanitizer name (asan, which also finds undefined behavior | ubsan | tsan)
check_sanitizer() {
  local san="$1"
  local preset="microide-${san}"
  local build_dir="build/${preset}"
  local log="${LOG_DIR}/microide-${san}.log"

  # The runtimes write their reports to files of this run alone (".<pid>" appended):
  # two sanitizer lanes run side by side, and a lane must not take the other's.
  SANITIZER_REPORTS="$(mktemp -d "${LOG_DIR}/microide-${san}-reports.XXXXXX")"
  export SANITIZER_REPORTS
  export ASAN_OPTIONS="halt_on_error=1:log_path=${SANITIZER_REPORTS}/asan"
  export LSAN_OPTIONS="suppressions=${REPO_ROOT}/tests/lsan.supp:print_suppressions=0"
  export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:log_path=${SANITIZER_REPORTS}/ubsan"
  export TSAN_OPTIONS="halt_on_error=1:suppressions=${REPO_ROOT}/tests/tsan.supp:log_path=${SANITIZER_REPORTS}/tsan"

  # TSAN aborts at startup ("unexpected memory mapping") when the kernel's ASLR
  # entropy is higher than its shadow-mapping assumptions. The documented fix is
  # `sudo sysctl vm.mmap_rnd_bits=28`, which needs root and changes the setting
  # machine-wide for every process.
  #
  # `setarch -R` gets the same result with neither: it clears ASLR for one child
  # via personality(ADDR_NO_RANDOMIZE), so only the ctest process tree is
  # affected and nothing needs elevating. Some sandboxes block that personality
  # bit, so probe it and fall back to the sysctl advice rather than failing.
  local test_prefix=""
  if [[ "$san" == "tsan" ]]; then
    if command -v setarch >/dev/null 2>&1 && setarch -R true >/dev/null 2>&1; then
      test_prefix="setarch -R "
      echo "run-checks: TSAN running under 'setarch -R' (per-process ASLR off; no sudo needed)." >&2
    else
      echo "run-checks: 'setarch -R' unavailable here, so TSAN needs the machine-wide" >&2
      echo "            'sudo sysctl vm.mmap_rnd_bits=28'. If TSAN aborts at startup, run that." >&2
    fi
  fi

  # asan and tsan also build the phone's bridge (libssh, its pump threads) and so run
  # microide_mobile_tests under ctest; they need the sshd those tests run.
  local bridge=""
  if [[ "$san" == "asan" || "$san" == "tsan" ]]; then
    bridge="-DMICROIDE_MOBILE_BRIDGE=ON -DMICROIDE_MOBILE_SSH_JOBS=${JOBS}"
    MICROIDE_TEST_SSHD="${MICROIDE_TEST_SSHD:-$(tools/qa/local-sshd.sh unpack | tail -n1)}"
    export MICROIDE_TEST_SSHD
  fi

  local prove=true
  [[ "$san" == "asan" ]] && prove=sanitizers_report

  run_logged "$log" bash -c '
    set -e
    locked_build '"$build_dir"' bash -c "cmake --preset '"$preset"' '"$bridge"' && cmake --build '"$build_dir"' -j'"$JOBS"'"
    '"$prove"'
    '"$test_prefix"'ctest --test-dir '"$build_dir"' --output-on-failure -j'"$CTEST_SAN_JOBS"'
  '
  local rc=$?

  # The sanitizer runtime writes its report (the stack-use-after-scope / leak /
  # data-race dump) to the log_path file, NOT to stderr, so the tee'd log above
  # never sees it. Fold every per-pid report into the main log so a single file
  # has the full failure, then clean the scratch files up.
  shopt -s nullglob
  local rt_files=("$SANITIZER_REPORTS"/*)
  if (( ${#rt_files[@]} )); then
    {
      echo
      echo "=== ${san} sanitizer runtime reports (${#rt_files[@]} file(s)) ==="
      cat "${rt_files[@]}"
    } >> "$log"
  fi
  shopt -u nullglob
  rm -rf "${SANITIZER_REPORTS:?}"

  # A report from a process the tests SPAWN (microide-server, a helper) does not
  # fail the test that spawned it: the child dies, the test may well pass, and
  # ctest reports green over a race. Any report in the log fails the lane.
  if (( rc == 0 )) && grep -qE "WARNING: ThreadSanitizer|ERROR: (Address|Leak)Sanitizer|runtime error:" "$log"; then
    echo "run-checks: ${san}: sanitizer reports found in $log (from a spawned process?) — failing the lane"
    rc=1
  fi

  check_leaked_fixtures "$log" || rc=1
  echo "run-checks: ${san} finished (exit $rc); log at $log"
  return $rc
}

# Release test gate: run ctest against an ALREADY-CONFIGURED-AND-BUILT release tree
# (tools/release.sh builds Release+LTO in $MICROIDE_RELEASE_BUILD_DIR, default "build").
# Unlike check_tests this does NOT reconfigure the tree (that would clobber the Release
# config with a Debug one); it only builds the test target and runs ctest, preserving
# the wrapper's deterministic /tmp log so the release gate produces the same artifact
# agents/reviewers are told to read. (TD-2026-07-16-28.)
check_release() {
  local build_dir="${MICROIDE_RELEASE_BUILD_DIR:-build}"
  local log="${LOG_DIR}/microide-release.log"
  run_logged "$log" bash -c '
    set -e
    cmake --build '"$build_dir"' --target microide_tests microide_kernel_tests microide_kernel_link_probe microide_sdl_vulkan_probe -j'"$JOBS"'
    ctest --test-dir '"$build_dir"' --output-on-failure -j'"$CTEST_JOBS"'
  '
  local rc=$?
  echo "run-checks: release test gate finished (exit $rc); log at $log"
  return $rc
}

# libFuzzer gate for parser/decoder-adjacent changes. Configures a dedicated
# clang + MICROIDE_FUZZ=ON tree and runs each fuzz target for a bounded time
# against its committed corpus. `tools/run-checks.sh fuzz --list` configures and
# lists the targets without running them (a cheap smoke check). Any crash or
# sanitizer error fails the run. (TD-2026-07-17-049.)
check_fuzz() {
  local mode="${1:-run}"
  local build_dir="build/microide-fuzz"
  local log="${LOG_DIR}/microide-fuzz.log"
  # Per-target wall-clock budget (seconds). Keep small so the gate stays cheap;
  # override with MICROIDE_FUZZ_SECONDS for a deeper local campaign.
  local seconds="${MICROIDE_FUZZ_SECONDS:-30}"
  # Every libFuzzer executable in the tree, read from CMakeLists.txt's
  # add_executable(*Fuzz). A hand-kept list here drifted: ProjectSessionRecordFuzz
  # and RemoteManifestDecodeFuzz were built by nothing and run by nothing while
  # the lane reported green. check_fuzz --list prints exactly what was built.
  local targets=()
  mapfile -t targets < <(grep -o 'add_executable([A-Za-z0-9_]*Fuzz\b' CMakeLists.txt |
                         sed 's/add_executable(//' | sort -u)
  if (( ${#targets[@]} == 0 )); then
    echo "run-checks: no add_executable(*Fuzz) found in CMakeLists.txt; the fuzz lane would run nothing" >&2
    return 1
  fi

  run_logged "$log" bash -c '
    set -e
    cmake -S . -B '"$build_dir"' -DMICROIDE_FUZZ=ON \
      -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
    targets="'"${targets[*]}"'"
    cmake --build '"$build_dir"' -j'"$JOBS"' --target $targets
    mode="'"$mode"'"
    seconds="'"$seconds"'"
    if [[ "$mode" == "--list" ]]; then
      echo "=== fuzz targets built (list mode; no runs) ==="
      for t in $targets; do
        bin=$(find '"$build_dir"' -name "$t" -type f -perm -u+x | head -n1)
        echo "  $t -> ${bin:-<not found>}"
      done
      exit 0
    fi
    for t in $targets; do
      bin=$(find '"$build_dir"' -name "$t" -type f -perm -u+x | head -n1)
      corpus="tests/fuzz/corpora/$t"
      echo "=== fuzzing $t for ${seconds}s (corpus: $corpus) ==="
      mkdir -p "$corpus"
      "$bin" -max_total_time="$seconds" "$corpus"
    done
  '
  local rc=$?
  echo "run-checks: fuzz finished (exit $rc); log at $log"
  return $rc
}

# Android: the bridge's ssh tests on Linux in their own tree (MICROIDE_MOBILE_BRIDGE=ON,
# against private sshds and the real server), the signing script's tests
# (tools/android/test_sign_apk.py, a throwaway keystore), then Gradle assembles the app and its
# instrumentation APK, lints it and runs its JVM tests; Gradle builds libmicroide_mobile
# for both ABIs from this CMakeLists.txt. Needs the toolchain of
# dev-docs/platform/android-dev-setup.md (ANDROID_HOME and JAVA_HOME default to it)
# and an sshd: MICROIDE_TEST_SSHD, else the one `tools/qa/local-sshd.sh unpack`
# unpacks. Not part of `all` yet; the emulator flows are `android-qa`.
# The phone bridge's own tests on Linux: libmicroide_mobile with its pinned libssh
# and OpenSSL against a private sshd. The default build leaves the bridge out
# (MICROIDE_MOBILE_BRIDGE is OFF), so its ctest never runs them: a change to the
# terminal or remote kernel the phone shares can break them with `tests` green.
# One script for the `mobile-tests` lane and for `android-build`, which goes on to
# assemble the app.
mobile_tests_script() {
  local build_dir="build/microide-mobile"
  printf '%s\n' \
    'sshd="${MICROIDE_TEST_SSHD:-$(tools/qa/local-sshd.sh unpack | tail -n1)}"' \
    "cmake -S . -B $build_dir -DMICROIDE_MOBILE_BRIDGE=ON -DMICROIDE_MOBILE_SSH_JOBS=$JOBS" \
    "cmake --build $build_dir -j$JOBS --target microide_mobile_tests" \
    "env -u MICROIDE_SERVER_SOCKET_DIR -u MICROIDE_TERMINAL_HANDLE MICROIDE_TEST_SSHD=\"\$sshd\" $build_dir/microide/microide_mobile_tests"
}

check_mobile_tests() {
  local log="${LOG_DIR}/microide-mobile-tests.log"
  run_logged "$log" bash -c "set -e
$(mobile_tests_script)"
  local rc=$?
  echo "run-checks: mobile-tests finished (exit $rc); log at $log"
  return $rc
}

check_android_build() {
  local log="${LOG_DIR}/microide-android-build.log"
  local android_home="${ANDROID_HOME:-$HOME/Android/sdk}"
  local java_home="${JAVA_HOME:-$HOME/Android/jdk-21}"
  run_logged "$log" bash -c '
    set -e
    '"$(mobile_tests_script)"'
    ANDROID_HOME='"$android_home"' JAVA_HOME='"$java_home"' python3 -m unittest discover -s tools/android -p "test_*.py"
    cd android
    ANDROID_HOME='"$android_home"' JAVA_HOME='"$java_home"' ./gradlew --no-daemon --max-workers='"$JOBS"' \
      -Pmicroide.sshJobs='"$JOBS"' assembleDebug assembleDebugAndroidTest lintDebug testDebugUnitTest
  '
  local rc=$?
  echo "run-checks: android-build finished (exit $rc); log at $log"
  return $rc
}

# Android on an emulator (tools/android/qa.py): boots the AVD headless with its data
# wiped, runs the instrumentation tests, then the hosts, keys and connection flows
# (add, trust, changed key, forget, re-trust; make keys, a window change behind the
# prompt, a check after the window; connect, a drop, a host that is down, no server,
# a changed host key) against a private sshd it starts on a free loopback port
# with this tree's microide-server installed in its HOME, then the notes flows with
# this tree's desktop app as a PC on the same hub (both edit, a merge, a conflict
# copy, a delete each way, offline edits, a sync with the app closed). The emulator
# and the sshd are stopped whatever happens. Refuses to start while another emulator runs.
check_android_qa() {
  local build_dir="build/microide-mobile"
  local log="${LOG_DIR}/microide-android-qa.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-android-qa-out}"
  local android_home="${ANDROID_HOME:-$HOME/Android/sdk}"
  local java_home="${JAVA_HOME:-$HOME/Android/jdk-21}"
  run_logged "$log" bash -c '
    set -e
    sshd="${MICROIDE_TEST_SSHD:-$(tools/qa/local-sshd.sh unpack | tail -n1)}"
    cmake -S . -B '"$build_dir"' -DMICROIDE_MOBILE_BRIDGE=ON -DMICROIDE_MOBILE_SSH_JOBS='"$JOBS"' >/dev/null
    cmake --build '"$build_dir"' -j'"$JOBS"' --target microide-server microide
    ANDROID_HOME='"$android_home"' JAVA_HOME='"$java_home"' python3 tools/android/qa.py \
      --server '"$build_dir"'/microide/microide-server --desktop '"$build_dir"'/microide/microide \
      --sshd "$sshd" --out '"$out"'
  '
  local rc=$?
  echo "run-checks: android-qa finished (exit $rc); log at $log, failure screenshots under $out"
  return $rc
}

# Allocation-discipline gate. A large body of assertions -- all of
# PluginPresentationAllocationTests and EditorRenderViewModelAllocationTests, plus
# parts of TextViewportTests -- is wrapped in `#if MICROIDE_PERF_HARNESS_BUILD`,
# because that define is what arms the counting operator new/delete in
# tests/perf/AllocationCounter.cpp. The default `tests` target leaves it OFF, so
# those blocks compile to nothing and every "this path must not allocate"
# assertion is silently skipped. Nothing else in the documented flow turned it on,
# which meant the allocation contracts were never actually checked anywhere.
#
# The microide-perf preset sets it tree-wide, and that tree registers the same
# 24 test shards. Run them here. `-R microide_tests_shard` deliberately excludes
# the microide_perf_tests scenario run -- that is the separate perf-baseline gate
# with its own fixtures, not part of this check. NOTE: RelWithDebInfo + LTO, so
# the first build is slow (several minutes); the ccache-warm rebuild is not.
check_perf_tests() {
  local build_dir="build/microide-perf-make"
  local log="${LOG_DIR}/microide-perf-tests.log"
  run_logged "$log" bash -c '
    set -e
    # Build microide_perf too: NOTHING in the default flow compiles it, so a perf
    # scenario can stop building (a removed #if, a source dropped from its curated
    # list) and every other check stays green. Building it here is the cheap guard.
    # Under the tree lock: perf-canary configures and builds this same directory,
    # and the two run side by side clobbered one configure with the other (2026-11-03:
    # CheckIPOSupported "No such file or directory").
    locked_build '"$build_dir"' bash -c "cmake --preset microide-perf && cmake --build '"$build_dir"' --target microide_tests microide_perf -j'"$JOBS"'"
    ctest --test-dir '"$build_dir"' -R microide_tests_shard --output-on-failure -j'"$CTEST_JOBS"'
    # The harness has ctest entries of its own (its fixtures, the remote scenarios
    # teardown, and a smoke run of every scenario against its committed baseline)
    # and they exist only in this configuration. Until 2026-12-21 no lane ran them:
    # a gated scenario with no baseline failed them on a branch and nothing was red.
    # After the shards and one at a time, since the smoke run is a timing gate.
    ctest --test-dir '"$build_dir"' -R "^microide_perf" --output-on-failure
  '
  local rc=$?
  echo "run-checks: perf-tests finished (exit $rc); log at $log"
  return $rc
}

# Second-compiler build gate.
#
# Two blind spots met here, and both were real:
#
# 1. No CI lane compiled the production tree with clang. The `tests`, `sanitizers`
#    (all three presets) and `perf-tests` lanes all use the default /usr/bin/c++,
#    i.e. GCC — the presets set no compiler, despite a comment in CMakeLists.txt
#    claiming otherwise. `coverage` does use clang++, but it builds only
#    microide_tests, and `fuzz-smoke` installs clang to build twelve fuzz targets
#    that list explicit sources instead of linking microide_core. So nothing built
#    src/app/main.cpp, microide_perf, or the three bench binaries with clang, and a
#    whole-tree clang compile break has reached main before.
#
# 2. MICROIDE_WARNINGS_AS_ERRORS defaults to OFF and every preset pins it OFF, so
#    no automated lane treated a warning as an error. The extra-warning ratchet in
#    CMakeLists.txt (-Wmissing-declarations, -Wduplicated-cond) documents that each
#    flag found a real defect and that the tree is clean of them — but nothing
#    enforced staying clean. A ratchet with no pawl.
#
# This lane closes both: clang, warnings-as-errors, and the DEFAULT target so the
# curated-source binaries (microide_perf and the benches, which no other flow
# compiles) are covered. PERF_HARNESS_BUILD=ON is what pulls microide_perf in.
#
# Compile and link only — GCC already runs the tests, and running them twice buys
# nothing this lane is for.
# The dev PC has libsdl3-dev, so /usr/include/SDL3 is on every compiler's default
# path; CI builds SDL from source and has no system copy. A target that includes an
# SDL header without linking an SDL target therefore built in every local lane and
# failed only in CI (microide_theme_check on 96371e92e; validation-traps.md). This
# lane hides the system copies so it compiles as CI does. Where there are none (CI)
# nothing is hidden; where bwrap is missing or refused, the note says this pass is
# not CI's view.
clang_build_ci_view() {
  local hidden=() dir
  for dir in /usr/include/SDL3 /usr/include/SDL3_ttf; do
    [ -d "$dir" ] && hidden+=(--tmpfs "$dir")
  done
  CLANG_BUILD_WRAPPER=()
  [ ${#hidden[@]} -eq 0 ] && return 0
  if command -v bwrap >/dev/null 2>&1 && bwrap --dev-bind / / "${hidden[@]}" true 2>/dev/null; then
    CLANG_BUILD_WRAPPER=(bwrap --dev-bind / / "${hidden[@]}")
    echo "run-checks: clang-build hides the system SDL headers, as CI has none"
  else
    echo "run-checks: NOTE: bwrap is missing or refused, so clang-build sees the system SDL headers CI does not have; a pass here is not CI's view of an SDL include" >&2
  fi
}

# What the change touches, read by the gcc that CI and the .deb are built with: gcc 15
# accepted a table that it rejects, and main did not compile there. Needs `tests` first.
check_gcc_13() {
  run_logged "${LOG_DIR}/microide-gcc-13.log" python3 tools/compiler-check.py --with gcc-13 --since "$(git merge-base origin/main HEAD)" --jobs "$JOBS"
}

check_clang_build() {
  local build_dir="build/microide-clang"
  local log="${LOG_DIR}/microide-clang-build.log"

  if ! command -v clang++ >/dev/null 2>&1; then
    echo "run-checks: clang++ not found; install it (apt install clang) to run this lane" >&2
    return 1
  fi

  # CMAKE_CXX_SCAN_FOR_MODULES=OFF for the same reason the coverage lane sets it:
  # Ninja otherwise wants clang-scan-deps, which is not in the apt set CI installs.
  clang_build_ci_view
  run_logged "$log" "${CLANG_BUILD_WRAPPER[@]}" bash -c '
    set -e
    # The build is piped through log_tee, whose status is always 0: without pipefail
    # the lane reports green on a build that failed.
    set -o pipefail
    configure_and_build() {
      cmake -S . -B '"$build_dir"' -G Ninja \
        -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG=-g1 -DCMAKE_CXX_FLAGS_DEBUG=-g1 \
        -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
        -DMICROIDE_PERF_HARNESS_BUILD=ON \
        -DMICROIDE_WARNINGS_AS_ERRORS=ON
      cmake --build '"$build_dir"' -j'"$JOBS"'
    }
    build_log=$(mktemp)
    if configure_and_build 2>&1 | log_tee "$build_log"; then
      rm -f "$build_log"
      exit 0
    fi
    # TD-2026-10-27-408: a header that read back as NUL bytes, once, while six
    # lanes built at once, and was fine on disk and on the rerun. Keep what can
    # tell a corrupt read (filesystem, memory pressure) from a corrupt cache
    # entry before it is gone -- and still fail: a retry would hide it.
    if grep -q "null character ignored" "$build_log"; then
      evidence='"${LOG_DIR}"'/microide-clang-build-evidence
      rm -rf "$evidence"; mkdir -p "$evidence"
      cp "$build_log" "$evidence/build.log"
      grep -o "^[^ :]*\.\(h\|hpp\|inc\|cpp\):[0-9]*:[0-9]*: \(warning\|error\): null character" \
        "$build_log" | cut -d: -f1 | sort -u > "$evidence/headers.txt"
      while read -r header; do
        [ -f "$header" ] || continue
        { echo "== $header"; sha256sum "$header"; echo "NUL bytes now: $(tr -cd "\000" < "$header" | wc -c)"; } \
          >> "$evidence/headers-now.txt"
      done < "$evidence/headers.txt"
      command -v ccache >/dev/null 2>&1 && ccache -s -v > "$evidence/ccache-stats.txt" 2>&1
      { free -m; echo; uptime; echo; dmesg 2>/dev/null | tail -50; } > "$evidence/machine.txt" 2>&1
      echo "run-checks: a source read back as NUL bytes (TD-2026-10-27-408); evidence in $evidence"
    fi
    rm -f "$build_log"
    exit 1
  '
  local rc=$?
  echo "run-checks: clang-build finished (exit $rc); log at $log"
  return $rc
}

# Vacuity probe for the perf gate itself.
#
# Everything else in the perf lane answers "is the product still fast?". This
# answers the prior question: if the product got slower, would the harness say so?
# Nothing checked that. PerfBaselineTests exercises CompareToBaseline with
# hand-written numbers, which proves the arithmetic and nothing about the pipeline
# that feeds it — if measurement, aggregation, baseline loading or the exit code
# breaks, every scenario reports a clean run and a clean run looks exactly like a
# real pass. The suite's wall numbers have already been silently wrong twice (the
# xvfb video lane, hybrid-CPU placement), so this is a demonstrated failure mode,
# not a hypothetical one.
#
# The probe runs tests/perf/PerfGateCanaryScenario.cpp twice and asserts BOTH
# directions:
#   1. clean     -> must PASS. A failure here means the committed baseline does not
#                   describe this machine, so the probe cannot conclude anything.
#   2. inflated  -> must FAIL. A pass here means the gate has stopped gating.
#
# Direction 2 is the whole point: a check that can only go green proves nothing.
# The canary's allocation count is fixed by its own source (one vector per block),
# so inflating by N multiplies it by exactly N against a 10% tolerance — the
# assertion holds on any machine, including a CI runner that is not perf-runner-v1.
check_perf_canary() {
  local build_dir="build/microide-perf-make"
  local log="${LOG_DIR}/microide-perf-canary.log"
  local iterations="${MICROIDE_PERF_CANARY_ITERATIONS:-10}"
  # Any factor >= 2 trips the 10% allocation tolerance; 4 leaves no doubt.
  local inflate="${MICROIDE_PERF_CANARY_FACTOR:-4}"

  run_logged "$log" bash -c '
    set -e
    # Under the tree lock: perf-tests builds this same directory (see there).
    locked_build '"$build_dir"' bash -c "cmake --preset microide-perf && cmake --build '"$build_dir"' --target microide_perf -j'"$JOBS"'"
    bin='"$build_dir"'/microide/microide_perf

    echo
    echo "=== 1/2: clean run of perf_gate_canary (must PASS) ==="
    if ! "$bin" --scenarios=perf_gate_canary --iterations='"$iterations"'; then
      echo
      echo "run-checks: the perf canary FAILED ITS CLEAN RUN." >&2
      echo "            The committed baseline does not describe this machine, so this" >&2
      echo "            probe cannot tell you whether the gate works. Re-record with:" >&2
      echo "              microide_perf --scenarios=perf_gate_canary --update-baseline \\" >&2
      echo "                --reference-runner=perf-runner-v1" >&2
      echo "            (only on the reference runner — see dev-docs/performance/)." >&2
      exit 1
    fi

    echo
    echo "=== 2/2: inflated run at '"$inflate"'x (must FAIL) ==="
    if MICROIDE_PERF_CANARY_INFLATE='"$inflate"' \
         "$bin" --scenarios=perf_gate_canary --iterations='"$iterations"'; then
      echo
      echo "run-checks: THE PERF GATE IS VACUOUS." >&2
      echo "            perf_gate_canary was inflated '"$inflate"'x — that is '"$inflate"'x the" >&2
      echo "            allocations, against a 10% tolerance — and the gate still passed." >&2
      echo "            Every perf baseline in tests/perf/baselines/ is currently" >&2
      echo "            unenforced: a green perf run is not evidence until this is fixed." >&2
      echo "            Look at measurement, aggregation, baseline loading, and the" >&2
      echo "            exit code in tests/perf/PerfMain.cpp." >&2
      exit 1
    fi

    echo
    echo "=== perf gate canary: clean run passed, inflated run was caught ==="
  '
  local rc=$?
  echo "run-checks: perf-canary finished (exit $rc); log at $log"
  return $rc
}

# Line-coverage gate with per-area floors.
#
# This is the one measurement discipline the repo did not have. Wall time,
# allocation counts, three sanitizers, twelve fuzz targets and a vacuity-probed
# architecture lint were all gated; nothing measured whether a line ever ran. The
# cost showed up as WorkspaceShellRenderMerge.cpp — 568 lines, 0 of 11 functions
# executed by 2611 tests, on the surface the product is built around. Sanitizers
# cannot find a defect in code that never executes.
#
# clang source-based coverage (-fcoverage-mapping), not gcov: it gives exact
# region counts and llvm-cov ships in the same apt package set CI already installs.
# CMAKE_CXX_SCAN_FOR_MODULES=OFF because Ninja otherwise wants clang-scan-deps,
# which is not part of that set.
check_coverage() {
  local build_dir="build/microide-coverage"
  local log="${LOG_DIR}/microide-coverage.log"
  local update="${1:-}"
  run_logged "$log" bash -c '
    set -e
    cmake -S . -B '"$build_dir"' -G Ninja \
      -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG=-g1 -DCMAKE_CXX_FLAGS_DEBUG=-g1 \
      -DCMAKE_C_COMPILER=clang \
      -DCMAKE_CXX_COMPILER=clang++ \
      -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
      -DMICROIDE_CTEST_SHARDS=1 \
      -DCMAKE_CXX_FLAGS="-fprofile-instr-generate -fcoverage-mapping -O0 -g0" \
      -DCMAKE_EXE_LINKER_FLAGS="-fprofile-instr-generate"
    cmake --build '"$build_dir"' --target microide_tests microide_kernel_tests -j'"$JOBS"'

    # One process per binary, not the shards: a merged multi-shard profile is fine
    # for the numbers but slower to produce, and coverage is not a latency-sensitive
    # lane. BOTH binaries, merged: the kernel tests moved to microide_kernel_tests
    # (TD-2026-09-22-303), so a report over microide_tests alone would read every
    # kernel file as newly uncovered.
    cd '"$build_dir"'
    # The unversioned names where the toolchain installs them, else the newest
    # versioned ones (Ubuntu ships llvm-cov-17, ...); they must match clang.
    llvm_tool() { command -v "$1" || ls /usr/bin/"$1"-[0-9]* 2>/dev/null | sort -V | tail -1; }
    profdata=$(llvm_tool llvm-profdata); cov=$(llvm_tool llvm-cov)
    if [[ -z "$profdata" || -z "$cov" ]]; then
      echo "run-checks: coverage needs llvm-profdata and llvm-cov matching clang (apt install llvm)" >&2
      exit 1
    fi
    # %m, not one fixed name: the tests start instrumented children (forks of the
    # test binary, the server they build) that inherit LLVM_PROFILE_FILE, and
    # several writers to one file corrupted it -- the CI merge failed with "failed to
    # uncompress data (zlib) / no profile can be merged". %m merges writers of the
    # same binary under a lock and gives each binary its own file.
    rm -f coverage-*.profraw
    LLVM_PROFILE_FILE=coverage-shell-%m.profraw ./microide/microide_tests
    LLVM_PROFILE_FILE=coverage-kernel-%m.profraw ./microide/microide_kernel_tests
    "$profdata" merge -sparse coverage-*.profraw -o coverage.profdata
    # llvm-cov names each file relative to the common prefix of all of them, and
    # check-coverage.py reads the area from the first part of that name. A file
    # outside src/ -- the theme table the build generates under build/generated/
    # -- moves the prefix up to the repo, every row then reads src/..., and every
    # area comes out empty. Generated tables are build output, not code to cover.
    "$cov" report ./microide/microide_tests \
      -object ./microide/microide_kernel_tests \
      -instr-profile=coverage.profdata \
      -ignore-filename-regex="(tests/|third_party/|_deps/|/usr/|/generated/)" > coverage-report.txt
    cd - >/dev/null

    tools/check-coverage.py '"$build_dir"'/coverage-report.txt '"$update"'
  '
  local rc=$?
  echo "run-checks: coverage finished (exit $rc); log at $log"
  return $rc
}

# Hardened-libstdc++ gate: the whole suite with _GLIBCXX_ASSERTIONS armed.
#
# Cheap library preconditions (std::clamp's hi >= lo, operator[] bounds, iterator
# validity in the common containers) become aborts instead of silent UB, at near
# release speed. Each manual run of this sweep has found a real defect the three
# sanitizers missed — most recently four merge divider clamps whose float range
# inverts by one ulp at degenerate pane widths, sitting under a test that had
# covered those exact sizes all along (2026-09-03; earlier finds in
# dev-docs/project/validation-traps.md § Mechanical Sweeps). UBSan does not check
# these: an inverted std::clamp is library UB, not language UB, so this lane and
# the sanitizers are complements, not substitutes. The heavier _GLIBCXX_DEBUG
# (checked iterators, O(n) invariants) stays a manual deep-audit tool; this one is
# cheap enough to be routine.
# Every lane that runs ctest must build every binary ctest invokes. That is not a
# style point: `microide_kernel_link_probe` is registered as a test, so a lane that
# builds only `microide_tests` reports it as "Not Run" and FAILS — which is how this
# comment got written, on the hardened lane, the first time the probe existed.
check_hardened() {
  local build_dir="build/microide-hardened"
  local log="${LOG_DIR}/microide-hardened.log"
  run_logged "$log" bash -c '
    set -e
    cmake -S . -B '"$build_dir"' \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_FLAGS="-D_GLIBCXX_ASSERTIONS"
    cmake --build '"$build_dir"' --target microide_tests microide_kernel_tests microide_kernel_link_probe microide_sdl_vulkan_probe -j'"$JOBS"'
    ctest --test-dir '"$build_dir"' --output-on-failure -j'"$CTEST_JOBS"'
  '
  local rc=$?
  check_leaked_fixtures "$log" || rc=1
  echo "run-checks: hardened finished (exit $rc); log at $log"
  return $rc
}

# clang-tidy for the checks no compiler warning replaces (TD-2026-10-16-351):
# bugprone-use-after-move -- the outline asked clangd about "file://" because a
# sibling argument moved first -- and bugprone-unchecked-optional-access, whose
# reviewed findings ratchet through tools/tidy-baseline.txt. A clang compile
# database of its own (no precompiled headers: clang-tidy would need clang's PCH
# built; no module scanning: GCC's flags are not clang's); only configured, never
# built. The self-test runs first: a planted case each check must report.
check_tidy() {
  local build_dir="build/microide-tidy"
  local log="${LOG_DIR}/microide-tidy.log"
  run_logged "$log" bash -c '
    set -e
    cmake -S . -B '"$build_dir"' -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON \
      -DCMAKE_CXX_SCAN_FOR_MODULES=OFF >/dev/null
    python3 tools/tidy.py --self-test
    python3 tools/tidy.py --build '"$build_dir"' --jobs '"$JOBS"'
  '
  local rc=$?
  echo "run-checks: tidy finished (exit $rc); log at $log"
  return $rc
}

# The full perf gate, recorded into the dated drift series.
#
# Delegates to tools/perf-gate.sh, which owns the record: this lane exists so the
# gate is reachable the same way every other check is, rather than being a command
# line somebody has to remember. Reference-runner only — see the script's header
# and TD-2026-08-06-141.
check_perf_gate() {
  local log="${LOG_DIR}/microide-perf-gate.log"
  run_logged "$log" tools/perf-gate.sh "${@}"
  local rc=$?
  echo "run-checks: perf-gate finished (exit $rc); log at $log"
  echo "run-checks: the durable record is under \${MICROIDE_PERF_DRIFT_DIR:-~/.local/state/microide/perf-drift}"
  return $rc
}

# GUI QA lane (tools/qa): build the app, run the local scenario suite (in
# parallel, MICROIDE_QA_JOBS at a time) and a
# 300-step monkey (seed 1) on private Xvfb displays with the redraw verifier and
# the frame trace on. Any finding fails the lane; its directory (frames, trace,
# screenshots, replay.json) is named in the log. A missing Xvfb/xdotool/xwd fails
# it too -- not running is not a pass. The remote suite needs a host and runs on
# demand only (tools/qa/run.py remote).
# The window the lanes' monkeys keep, in layout units (pixels / ui.scale), as the
# soak's real-size cells do (tools/soak/soak.py TINY_LOGICAL). A seeded monkey is
# a gate: any finding fails its lane. Without this a walk that zooms to ui.scale
# 3 runs the rest of its steps in a 480x300 window, where every panel sits at its
# minimum and what it finds is the squeezed-layout class the soak ranks last --
# and which seed does that changes with every change to what the monkey can do.
QA_MONKEY_MIN_LOGICAL="${MICROIDE_QA_MONKEY_MIN_LOGICAL:-800x500}"

# Commands that run beside the lane's main one: `beside LOG COMMAND...` starts one,
# `gather` waits for them all, prints what each said and fails if any did.
beside() {
  local log="$1"; shift
  "$@" > "$log" 2>&1 &
  BESIDE_PIDS+=("$!") BESIDE_LOGS+=("$log")
}

gather() {
  local index status=0
  for index in "${!BESIDE_PIDS[@]}"; do
    wait "${BESIDE_PIDS[$index]}" || status=1
    cat "${BESIDE_LOGS[$index]}"
  done
  BESIDE_PIDS=() BESIDE_LOGS=()
  return $status
}
export -f beside gather

check_qa_driver() {
  local rc=0
  run_logged "${LOG_DIR}/microide-qa-driver.log" python3 -m unittest discover -s tools/qa -p "test_*.py" || rc=1
  # The soak runner's own decisions (what it runs, what it drains for, what it
  # keeps on disk): nothing else exercises them before the service does.
  run_logged "${LOG_DIR}/microide-soak-driver.log" python3 -m unittest discover -s tools/soak -p "test_*.py" || rc=1
  return $rc
}

check_mutation() {
  # Mutation testing of the soak's oracles: every mutant of monkey_oracles.py
  # must be killed by test_monkey_oracles.py (or marked equivalent in place).
  run_logged "${LOG_DIR}/microide-mutation.log" tools/qa/mutation-test.sh "${MICROIDE_MUTATION_DIR:-build/mutation}"
}

check_qa() {
  local log="${LOG_DIR}/microide-qa.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-qa-out}"
  local steps="${MICROIDE_QA_MONKEY_STEPS:-300}"
  # Scenarios run in parallel, each on its own Xvfb, fixture and XDG tree; the
  # LSP/debugger flows need clangd and gdb (MQA_ALLOW_MISSING_TOOLS=1 to skip them).
  local qa_jobs="${MICROIDE_QA_JOBS:-$(( JOBS < 12 ? JOBS : 12 ))}"
  run_logged "$log" bash -c '
    set -e
    for tool in Xvfb xdotool xwd xdpyinfo xmodmap; do
      if ! command -v "$tool" >/dev/null 2>&1; then
        echo "run-checks: qa needs $tool (apt install xvfb xdotool x11-apps x11-utils x11-xserver-utils)" >&2
        exit 1
      fi
    done
    rm -rf '"$out"'
    mkdir -p '"$out"'
    # The driver unit tests gate the lane: unchecked under this `bash -c`
    # without -e, a failing one used to print FAILED and leave the lane green.
    # They need no app, so they run while it builds.
    beside '"$out"'/qa-driver.log python3 -m unittest discover -s tools/qa -p "test_*.py"
    beside '"$out"'/soak-driver.log python3 -m unittest discover -s tools/soak -p "test_*.py"
    locked_build build bash -c "cmake -S . -B build >/dev/null && cmake --build build --target microide microide-server -j'"$JOBS"'"
    status=0
    beside '"$out"'/monkey.log python3 tools/qa/run.py --out '"$out"'/monkey monkey --seed 1 --steps '"$steps"' \
      --min-logical '"$QA_MONKEY_MIN_LOGICAL"'
    python3 tools/qa/run.py --out '"$out"'/suite suite --jobs '"$qa_jobs"' || status=1
    gather || status=1
    exit $status
  '
  local rc=$?
  echo "run-checks: qa finished (exit $rc); log at $log, findings under $out"
  return $rc
}

# The GUI QA suite against the ASan build: a slow binary under a memory checker. The
# fast build hid a use-after-free (Alt+O from a diff read its own freed path) that
# this ran into every time; the scenario oracles report any sanitizer line.
# Then the seeded monkey over MICROIDE_QA_ASAN_SEEDS (default 1-4) on the same
# binary: the monkey's value is breadth over seeds, and a memory checker is what
# turns a wrong read it provokes into a report instead of a frame nobody notices.
# MQA_SLOW_FACTOR stretches the harness's control timeouts for the slow binary.
check_qa_asan() {
  local log="${LOG_DIR}/microide-qa-asan.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-qa-asan-out}"
  local qa_jobs="${MICROIDE_QA_JOBS:-$(( JOBS < 6 ? JOBS : 6 ))}"
  local seeds="${MICROIDE_QA_ASAN_SEEDS:-1-4}"
  local steps="${MICROIDE_QA_MONKEY_STEPS:-300}"
  run_logged "$log" bash -c '
    set -e
    rm -rf '"$out"'
    locked_build build/microide-asan bash -c "cmake --preset microide-asan >/dev/null && cmake --build build/microide-asan --target microide microide-server -j'"$JOBS"'"
    export MQA_SLOW_FACTOR="${MQA_SLOW_FACTOR:-3}"
    status=0
    python3 -m unittest discover -s tools/qa -p "test_*.py" || status=1
    python3 tools/qa/run.py --out '"$out"'/suite suite --jobs '"$qa_jobs"' \
      --binary build/microide-asan/microide/microide || status=1
    python3 tools/qa/run.py --out '"$out"'/monkey monkey --seeds '"$seeds"' --steps '"$steps"' \
      --min-logical '"$QA_MONKEY_MIN_LOGICAL"' --binary build/microide-asan/microide/microide || status=1
    exit $status
  '
  local rc=$?
  echo "run-checks: qa-asan finished (exit $rc); log at $log, findings under $out"
  return $rc
}

# The remote-project scenarios (tools/qa/remote.py) against a loopback-only sshd
# run as the current user (tools/qa/local-sshd.sh): no real host, no system
# service. Builds the app and the static x86_64 server the editor installs.
check_qa_remote() {
  local log="${LOG_DIR}/microide-qa-remote.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-qa-remote-out}"
  run_logged "$log" bash -c '
    set -e
    rm -rf '"$out"'
    locked_build build bash -c "cmake -S . -B build >/dev/null && cmake --build build --target microide microide-server -j'"$JOBS"'"
    bash tools/build-server.sh x86_64
    bash tools/qa/remote-parts.sh '"$out"'
  '
  local rc=$?
  echo "run-checks: qa-remote finished (exit $rc); log at $log, findings under $out"
  return $rc
}

# The scenario suite on a headless Wayland compositor at output scale 2: the
# window system and the HiDPI path Xvfb never runs. tools/qa/weston.sh unpacks
# weston when it is not installed; input goes through the control channel.
check_qa_wayland() {
  local log="${LOG_DIR}/microide-qa-wayland.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-qa-wayland-out}"
  local qa_jobs="${MICROIDE_QA_JOBS:-$(( JOBS < 6 ? JOBS : 6 ))}"
  run_logged "$log" bash -c '
    set -e
    rm -rf '"$out"'
    command -v weston >/dev/null || tools/qa/weston.sh >/dev/null
    locked_build build bash -c "cmake -S . -B build >/dev/null && cmake --build build --target microide microide-server -j'"$JOBS"'"
    python3 -m unittest discover -s tools/qa -p "test_*.py"
    MQA_BACKEND=wayland MQA_WAYLAND_SCALE=2 \
      python3 tools/qa/run.py --out '"$out"' suite --jobs '"$qa_jobs"'
  '
  local rc=$?
  echo "run-checks: qa-wayland finished (exit $rc); log at $log, findings under $out"
  return $rc
}

# The GUI suite's scale-sensitive scenarios and a monkey wave at the fractional
# ui.scale values whose device grid is not the layout's (1.25, 1.75), redraw
# verifier on (safety-plan W7). Seeds 602 and 605 of the 2026-11-08 hunt both
# came after a monkey zoom; every other lane runs at 1x or 2x. A last pass runs the
# redesigned surfaces' scenarios at 2.0 and saves the window after every check
# (MQA_CAPTURE) under suite-2/, to be read for stroke widths.
check_qa_scale() {
  local log="${LOG_DIR}/microide-qa-scale.log"
  local out="${MICROIDE_QA_OUT:-${LOG_DIR}/microide-qa-scale-out}"
  local qa_jobs="${MICROIDE_QA_JOBS:-$(( JOBS < 12 ? JOBS : 12 ))}"
  local steps="${MICROIDE_QA_MONKEY_STEPS:-300}"
  run_logged "$log" bash -c '
    set -e
    rm -rf '"$out"'
    locked_build build bash -c "cmake -S . -B build >/dev/null && cmake --build build --target microide microide-server -j'"$JOBS"'"
    status=0
    for scale in 1.25 1.75; do
      MQA_UI_SCALE=$scale python3 tools/qa/run.py --out '"$out"'/suite-$scale suite --jobs '"$qa_jobs"' \
        "menu*" "split*" "scroll*" "sticky-scroll" "tab-*" "wb-*" "resize-overlays" "panel-mouse" \
        "chrome*" "sidebar-*" "context-menus" "edit-wrap-scroll" "window-minimum" || status=1
      MQA_UI_SCALE=$scale python3 tools/qa/run.py --out '"$out"'/monkey-$scale monkey --profile layout \
        --seeds 1-2 --steps '"$steps"' --min-logical '"$QA_MONKEY_MIN_LOGICAL"' || status=1
    done
    MQA_UI_SCALE=2 MQA_CAPTURE=1 python3 tools/qa/run.py --out '"$out"'/suite-2 suite --jobs '"$qa_jobs"' \
      "sidebar-views" "agents-view" "debug-pane-mouse" "merge-toolbar" "wb-quick-open" "overlays" \
      "wb-settings" "completion-keys" "menus" "notifications" "notification-banner-commands" "wb-tabs" \
      "tab-overflow" "edit-find-replace" "find-options" "problems-tests-views" "welcome" || status=1
    exit $status
  '
  local rc=$?
  echo "run-checks: qa-scale finished (exit $rc); log at $log, findings under $out"
  return $rc
}

# SDL's lost cross-thread wake under contention (safety-plan W6): a dozen copies of
# the stress probe on Xvfb and on headless weston, with the app's LostWakeRelay
# (zero stalls, or the lane fails) and without it (SDL alone, informational).
check_wake_race() {
  local log="${LOG_DIR}/microide-wake-race.log"
  run_logged "$log" bash -c '
    set -e
    command -v weston >/dev/null || tools/qa/weston.sh >/dev/null || true
    locked_build build bash -c "cmake -S . -B build >/dev/null && cmake --build build --target microide_sdl_wake_race -j'"$JOBS"'"
    python3 tools/qa/stress/wake_race.py --binary build/microide/microide_sdl_wake_race \
      --copies "${MICROIDE_WAKE_RACE_COPIES:-12}" --rounds "${MICROIDE_WAKE_RACE_ROUNDS:-40000}"
  '
  local rc=$?
  echo "run-checks: wake-race finished (exit $rc); log at $log"
  return $rc
}

usage() {
  echo "usage: tools/run-checks.sh {tests|local|mobile-tests|asan|ubsan|tsan|release|fuzz|fuzz-build|perf-tests|perf-canary|perf-gate|clang-build|gcc-13|coverage|hardened|tidy|ci-driver|qa|qa-driver|mutation|qa-asan|qa-remote|qa-wayland|qa-scale|wake-race|android-build|android-qa|all}" >&2
  echo "       tools/run-checks.sh qa            # GUI QA: scenario suite + 300-step monkey on Xvfb" >&2
  echo "       tools/run-checks.sh qa-asan       # the GUI QA suite + the monkey over seeds on the ASan build" >&2
  echo "       tools/run-checks.sh qa-remote     # remote-project scenarios against a loopback sshd, fast and slow link" >&2
  echo "       tools/run-checks.sh qa-wayland    # the GUI QA suite on headless weston at scale 2" >&2
  echo "       tools/run-checks.sh qa-scale      # scale-sensitive QA scenarios + a layout monkey at ui.scale 1.25/1.75, redesign captures at 2.0" >&2
  echo "       tools/run-checks.sh wake-race     # SDL lost-wake stress probe, with and without the relay" >&2
  echo "       tools/run-checks.sh hardened      # whole suite with _GLIBCXX_ASSERTIONS armed" >&2
  echo "       tools/run-checks.sh clang-build   # whole tree, clang, warnings-as-errors" >&2
  echo "       tools/run-checks.sh gcc-13        # what the change touches, by the gcc CI builds with; after tests" >&2
  echo "       tools/run-checks.sh perf-canary   # prove the perf gate can still fail" >&2
  echo "       tools/run-checks.sh perf-gate     # run the gate, record it, report drift" >&2
  echo "       tools/run-checks.sh perf-gate --status  # what the last recorded run said" >&2
  echo "       tools/run-checks.sh coverage      # line coverage + per-area floors" >&2
  echo "       tools/run-checks.sh coverage --update-floors  # re-record the floors" >&2
  echo "       tools/run-checks.sh perf-tests    # tests with allocation counting armed" >&2
  echo "       tools/run-checks.sh fuzz --list   # configure+build fuzz targets, list them, no runs" >&2
  echo "       tools/run-checks.sh local         # tests, mobile-tests and perf-tests: every test binary a lane turn runs, unsanitized" >&2
  echo "       tools/run-checks.sh mobile-tests  # the phone bridge's tests on Linux against a private sshd" >&2
  echo "       tools/run-checks.sh android-build # the bridge's ssh tests on Linux, then the app assembled and linted" >&2
  echo "       tools/run-checks.sh android-qa    # the app on an emulator: instrumentation tests, then the hosts and keys flows" >&2
  exit 2
}

# The test binaries and the QA driver make their temporary trees under $TMPDIR
# (default /tmp: a tmpfs shared with every other tool on the machine). When
# something else filled it, every test failed with EDQUOT/ENOSPC for reasons
# outside the product (TD-2026-11-02-429 item 8). Say so up front instead.
# Not moved under build/ -- measured: a disk-backed TMPDIR made a kernel shard 26%
# slower (fsync is free on tmpfs), and a long worktree path pushes the fake-ssh
# daemon's socket past AF_UNIX's 107 bytes.
check_temp_space() {
  local dir="${TMPDIR:-/tmp}"
  local need_kb=$(( 2 * 1024 * 1024 ))  # 2 GiB: a conservative floor, not a measured peak
  local free_kb
  free_kb="$(df -Pk "$dir" 2>/dev/null | awk 'NR==2 {print $4}')"
  if [[ -n "$free_kb" && "$free_kb" -lt "$need_kb" ]]; then
    echo "run-checks: only $(( free_kb / 1024 )) MiB free in $dir; the suites need ~2 GiB of temporary space." >&2
    echo "run-checks: free it (du -sh $dir/* | sort -h) or point TMPDIR at a directory with room." >&2
    return 1
  fi
}

# Each run gets a TMPDIR of its own inside the shared one (still tmpfs, still a
# short path for the AF_UNIX sockets the fixtures make), removed when the run
# ends. Without it the leaked-fixture check scanned every mip.* on the machine,
# and a fixture's ReapOrphanedFixtures reaped other sessions' directories.
use_lane_temp_dir() {
  LANE_TMPDIR="$(mktemp -d "${TMPDIR:-/tmp}/mil.XXXXXX")" || return 1
  export TMPDIR="$LANE_TMPDIR"
  trap 'summarize_failure $?; remove_lane_temp_dir' EXIT
}

# A red run ends with what failed in its logs, so nobody has to search them.
summarize_failure() {
  (( $1 != 0 && ${#LOGS_OF_THIS_RUN[@]} > 0 )) || return 0
  echo "run-checks: what failed:"
  python3 "$REPO_ROOT/tools/failure-summary.py" "${LOGS_OF_THIS_RUN[@]}"
}

remove_lane_temp_dir() {
  if [[ "${LANE_TMPDIR:-}" == */mil.?????? && -d "$LANE_TMPDIR" ]]; then
    rm -rf -- "$LANE_TMPDIR"
  fi
}

main() {
  [[ $# -ge 1 ]] || usage
  check_temp_space || exit 1
  use_lane_temp_dir || exit 1
  case "$1" in
    tests) check_tests ;;
    asan)  check_sanitizer asan ;;
    ubsan) check_sanitizer ubsan ;;
    tsan)  check_sanitizer tsan ;;
    release) check_release ;;
    fuzz)  check_fuzz "${2:-run}" ;;
    fuzz-build) check_fuzz --list ;;
    mobile-tests) check_mobile_tests ;;
    android-build) check_android_build ;;
    local)
      local overall=0
      check_tests        || overall=1
      check_mobile_tests || overall=1
      check_perf_tests   || overall=1
      echo "run-checks: local finished (overall exit $overall)"
      return $overall
      ;;
    android-qa) check_android_qa ;;
    perf-tests) check_perf_tests ;;
    perf-canary) check_perf_canary ;;
    perf-gate) shift; check_perf_gate "$@" ;;
    clang-build) check_clang_build ;;
    gcc-13) check_gcc_13 ;;
    coverage) check_coverage "${2:-}" ;;
    hardened) check_hardened ;;
    tidy) check_tidy ;;
    ci-driver) check_ci_driver ;;
    qa-driver) check_qa_driver ;;
    mutation) check_mutation ;;
    qa) check_qa ;;
    qa-asan) check_qa_asan ;;
    qa-remote) check_qa_remote ;;
    qa-wayland) check_qa_wayland ;;
    qa-scale) check_qa_scale ;;
    wake-race) check_wake_race ;;
    all)
      local overall=0
      check_tests            || overall=1
      # Before the sanitizers, which are the expensive part: a warning or a
      # clang-only compile break should surface in minutes, not after the
      # sanitizer builds.
      check_clang_build      || overall=1
      check_perf_canary      || overall=1
      # Near release speed and it catches the library-precondition UB the
      # sanitizers cannot (an inverted std::clamp is library UB, not language UB).
      check_hardened         || overall=1
      check_tidy             || overall=1
      check_sanitizer asan   || overall=1
      check_sanitizer tsan   || overall=1
      echo "run-checks: all finished (overall exit $overall)"
      return $overall
      ;;
    *) usage ;;
  esac
}


# A lane runs in one of the computer's two places (tools/with-place.py), and one
# place serves the whole call: `local` does not queue again between its lanes. A
# CI runner has the machine to itself.
run_in_a_place() {
  [[ $# -ge 1 && -z "${MICROIDE_PLACE_HELD:-}${CI:-}" ]] || return 0
  local first=()
  case "$*" in
    "perf-gate --status") return 0 ;;
    android-qa) first=(--first emulator) ;;
  esac
  exec python3 "$REPO_ROOT/tools/with-place.py" "${first[@]}" "$REPO_ROOT/tools/run-checks.sh" "$@"
}

# Sourced (tools/qa/test_run_logged.py), it only defines its functions.
if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
  run_in_a_place "$@"
  main "$@"
fi
