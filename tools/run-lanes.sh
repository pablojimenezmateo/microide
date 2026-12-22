#!/usr/bin/env bash
# A lane turn: tools/run-checks.sh lanes on one commit, in the shared lanes
# worktree, with the soak paused.
#
#   tools/run-lanes.sh COMMIT "REASON" [lane ...]
#
# Without lanes it runs every one a landing needs on this machine. One turn at a
# time, and it waits until no other session runs a lane (tools/with-place.py); a
# soak someone else paused is theirs, and the turn does not start. The
# lanes run one after another, each at full width: two sanitizers side by side
# only took each other's cores, and perf-tests and qa-remote hold budgets on a
# machine nothing else uses. Every lane runs, whatever failed before it.
# android-qa joins them when the commit changes the phone app or what it is built
# from: its flows once failed on main for a day because no landing ran them.
#
# Logs: build/lanes/<commit>-<time>/, results.txt first. Exits 1 if a lane failed.
set -uo pipefail

usage() { sed -n '2,/^set /p' "$0" | sed '$d; s/^# \{0,1\}//' >&2; exit 2; }
(( $# >= 2 )) || usage
# Both of the computer's places, so that no other session's lane runs beside it.
[[ -n "${MICROIDE_PLACE_HELD:-}" ]] || exec python3 "$(dirname "$0")/with-place.py" --both "$0" "$@"
COMMIT="$1" REASON="$2"
shift 2
LANES=("$@")

MAIN="$(dirname "$(git -C "$(dirname "$0")" rev-parse --path-format=absolute --git-common-dir)")"
WORKTREE="$MAIN/build/wt-lanes"
SHA="$(git -C "$MAIN" rev-parse --verify --quiet "$COMMIT^{commit}")" || { echo "run-lanes: no commit $COMMIT" >&2; exit 2; }
if (( ! ${#LANES[@]} )); then
  # The short ones first: a landing once learned after an hour that the phone app no longer linked.
  LANES=(tests mobile-tests fuzz-build android-build gcc-13 perf-tests clang-build qa qa-remote tsan asan)
  git -C "$MAIN" diff --quiet "origin/main...$SHA" -- android tools/android src/mobile || LANES+=(android-qa)
fi
LOGS="$MAIN/build/lanes/${SHA:0:9}-$(date +%m%d-%H%M%S)"
soak() { python3 "$MAIN/tools/soak/soak.py" "$@"; }

mkdir -p "$MAIN/build/lanes"
exec {turn}> "$MAIN/build/lanes/.turn.lock"
flock -n "$turn" || { echo "run-lanes: another lane turn is running" >&2; exit 3; }
if [[ -e "$MAIN/build/soak/PAUSE" ]]; then
  echo "run-lanes: the soak is already paused: $(head -1 "$MAIN/build/soak/PAUSE")" >&2
  exit 3
fi
if [[ -n "$(git -C "$WORKTREE" status --short --untracked-files=no)" ]]; then
  echo "run-lanes: $WORKTREE has tracked changes; not touching it" >&2
  exit 4
fi
UNIT="microide-lane-$$"
finish() {
  systemctl --user stop "$UNIT" 2>/dev/null   # an interrupted turn's lane outlives its --wait
  soak resume
}
trap finish EXIT
trap 'exit 130' INT TERM
soak pause --wait 900 "lanes on ${SHA:0:9}: $REASON" || exit 5

mkdir -p "$LOGS"
git -C "$WORKTREE" checkout --quiet --detach "$SHA" || exit 6
echo "run-lanes: ${SHA:0:9}; logs in $LOGS"

failed=0
for lane in "${LANES[@]}"; do
  started=$SECONDS
  # A unit of its own: a lane must not see this shell's terminal, server or limits.
  systemd-run --user --unit="$UNIT" --quiet --wait --pipe --collect -p WorkingDirectory="$WORKTREE" \
    --setenv=MICROIDE_PLACE_HELD=1 --setenv=MICROIDE_BUILD_JOBS="${MICROIDE_BUILD_JOBS:-$(nproc)}" \
    --setenv=PATH="$PATH" --setenv=HOME="$HOME" --setenv=DOTNET_ROOT="${DOTNET_ROOT:-}" \
    --setenv=MICROIDE_LOG_DIR="$LOGS" --setenv=MQA_SSHD_DIR="${MQA_SSHD_DIR:-$HOME/.cache/mqa-lanes}" \
    --setenv=MQA_SSHD_PORT="${MQA_SSHD_PORT:-22393}" \
    "$WORKTREE/tools/run-checks.sh" "$lane" > "$LOGS/$lane.stdout" 2>&1
  status=$?
  (( status == 0 )) || failed=1
  printf '%-14s exit=%d %4d s\n' "$lane" "$status" "$(( SECONDS - started ))" | tee -a "$LOGS/results.txt"
done
exit $failed
