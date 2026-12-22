#!/usr/bin/env bash
# The remote suite (tools/qa/remote.py) in parts that run side by side.
#
#   tools/qa/remote-parts.sh OUT_DIR
#
# A run resets and edits its host's repository, so two on one host fail each
# other's checks. Every part here has a loopback host of its own: its sshd, port,
# home, repository and microide-server. The suite runs against the host directly
# (`loopback`) and behind a 60 ms each-way link (`slow-link`: what only a far host
# reaches; its checks go over the undelayed alias, so the latencies it reports are
# the editor's).
#
# The idle and live cost groups (W, X, WN) hold budgets on an app nothing disturbs, so
# they run first, one part per link and nothing else beside them.
#
# The last part of each link is "everything the others leave out", so a scenario
# group added to remote.py runs without being named here. MQA_REMOTE_PARTS_JOBS
# caps how many of those run at once (default 10).
set -uo pipefail

OUT="$(mkdir -p "${1:?usage: remote-parts.sh OUT_DIR}" && cd "$1" && pwd)"
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SSHD_SCRIPT="$REPO/tools/qa/local-sshd.sh"
STATE="${MQA_SSHD_DIR:-$HOME/.cache/microide-qa/sshd}"
PORT="${MQA_SSHD_PORT:-22220}"
JOBS="${MQA_REMOTE_PARTS_JOBS:-10}"

COST_GROUPS="W X WN"
GROUPS_APART=("faults:Z" "notes-faults:ZN" "notes-clients:NC" "notes-first-link:WL")

export MQA_SSHD_ROOT="${MQA_SSHD_ROOT:-$STATE/root}"
MQA_SSHD_DIR="$STATE" "$SSHD_SCRIPT" unpack >/dev/null || exit 1

names=("loopback/costs" "slow-link/costs") links=(loopback slow-link) selections=("$COST_GROUPS" "$COST_GROUPS")
for link in loopback slow-link; do
  apart=("$COST_GROUPS")
  for entry in "${GROUPS_APART[@]}"; do
    names+=("$link/${entry%%:*}") links+=("$link") selections+=("${entry#*:}")
    apart+=("${entry#*:}")
  done
  names+=("$link/rest") links+=("$link") selections+=("--except ${apart[*]}")
done

host_dir() { echo "$STATE-p$1"; }

run_part() {
  local index="$1" started=$SECONDS status sshd_env selection
  export MQA_SSHD_DIR MQA_SSHD_PORT
  MQA_SSHD_DIR="$(host_dir "$index")"
  MQA_SSHD_PORT=$(( PORT + 1 + index ))
  # In a variable: `eval "$(...)"` takes eval's status, so a failed start read as
  # success and remote.py "not run" exited 0: a green part that checked nothing.
  if ! sshd_env="$("$SSHD_SCRIPT" start)"; then
    echo "remote-parts: the host of ${names[$index]} did not come up" >&2
    return 1
  fi
  eval "$sshd_env"
  if [[ -z "${MQA_REMOTE_HOST:-}" || -z "${MQA_REMOTE_ROOT:-}" ]]; then
    echo "remote-parts: no host for ${names[$index]}; it would run nothing" >&2
    return 1
  fi
  if [[ "${links[$index]}" == slow-link ]]; then
    export MQA_REMOTE_HOST=qa-slow MQA_REMOTE_CHECK_HOST=qa-local
  fi
  read -r -a selection <<< "${selections[$index]}"
  python3 "$REPO/tools/qa/remote.py" "${selection[@]}" --out "$OUT/${names[$index]}"
  status=$?
  "$SSHD_SCRIPT" stop
  echo "remote-parts: ${names[$index]} exit $status after $(( SECONDS - started )) s"
  return $status
}

pids=()
stop_hosts() {
  local index
  for index in "${!pids[@]}"; do
    kill "${pids[$index]}" 2>/dev/null
    MQA_SSHD_DIR="$(host_dir "$index")" MQA_SSHD_PORT=$(( PORT + 1 + index )) "$SSHD_SCRIPT" stop
  done
}
trap stop_hosts EXIT
trap 'exit 130' INT TERM

start_part() {
  mkdir -p "$OUT/${names[$1]}"
  run_part "$1" > "$OUT/${names[$1]}/part.log" 2>&1 &
  pids[$1]=$!
}

start_part 0
start_part 1
while (( $(jobs -rp | wc -l) > 0 )); do wait -n; done
for (( index = 2; index < ${#names[@]}; ++index )); do
  while (( $(jobs -rp | wc -l) >= JOBS )); do wait -n; done
  start_part "$index"
done

failed=0
for index in "${!pids[@]}"; do
  wait "${pids[$index]}"; status=$?
  echo "======== ${names[$index]}"
  cat "$OUT/${names[$index]}/part.log"
  (( status == 0 )) || { failed=1; echo "remote-parts: ${names[$index]} FAILED (exit $status)"; }
done
echo "======== parts"
grep -h '^remote-parts: ' "$OUT"/*/*/part.log
exit $failed
