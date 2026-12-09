#!/usr/bin/env bash
# Mutation testing of the soak's oracles (TD-2026-11-08-435 item 8): mutmut
# mutates tools/qa/monkey_oracles.py and runs test_monkey_oracles.py against
# each mutant; a mutant the tests do not fail is an oracle change nothing
# would notice. Runs on a scratch copy of tools/ (mutmut writes a mutants/
# tree beside the module), prints the per-function summary, and leaves the
# copy for `mutmut show <name>`. Exits 1 when a mutant survives or no test runs
# it (the `mutation` lane of tools/run-checks.sh).
#
# Usage: tools/qa/mutation-test.sh [scratch-dir] [children]
#        tools/qa/mutation-test.sh --only <Class.method|function> [scratch-dir]
# --only reruns one function's mutants against the checkout's current module and
# tests in an existing scratch copy, and prints each survivor's change.
# A mutant that changes nothing observable (an equivalent mutant) is marked
# `# pragma: no mutate` on its line, which mutmut then leaves alone.
# Needs mutmut with pytest and pillow in its environment:
#   pipx install mutmut && pipx inject mutmut pytest pillow
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
only=""
if [[ "${1:-}" == "--only" ]]; then
  only="${2:?--only needs a function, e.g. FrameLatency.check}"
  shift 2
fi
scratch="$(realpath -m "${1:-$repo/build/mutation}")"
children="${2:-8}"
command -v mutmut >/dev/null || { echo "mutation-test: no mutmut (pipx install mutmut)" >&2; exit 2; }
qa="$scratch/tools/qa"

place_tests() {
  mkdir -p "$qa/tests"
  cp "$repo/tools/qa/test_monkey_oracles.py" "$qa/tests/test_monkey_oracles.py"
  # The test imports its siblings from its own directory; under tests/ the mutated
  # module comes from mutants/ first and the rest from the copy's tools/qa.
  sed -i "s|^sys.path.insert(0, str(Path(__file__).resolve().parent))|sys.path.insert(0, str(Path(__file__).resolve().parent.parent))\nsys.path.append('$qa')|" \
    "$qa/tests/test_monkey_oracles.py"
}

if [[ -n "$only" ]]; then
  [[ -d "$qa/mutants" ]] || { echo "mutation-test: no scratch run at $scratch; run without --only first" >&2; exit 2; }
  # The oracles' siblings as the checkout has them: a copy left by an older full
  # run failed the unmutated tests, mutmut checked nothing, and every function
  # read "0 surviving".
  cp -r "$repo/tools/." "$scratch/tools/"
  rm "$qa/test_monkey_oracles.py"
  place_tests
  mkdir -p "$qa/mutants/tests"
  cp "$qa/tests/test_monkey_oracles.py" "$qa/mutants/tests/test_monkey_oracles.py"
  # mutmut runs only the tests its stats tie to a function; a test added since
  # the stats were taken would never be run against the mutants.
  rm -f "$qa/mutants/mutmut-stats.json"
  key="${only//./ǁ}"
  [[ "$key" == *ǁ* ]] && pattern="monkey_oracles.xǁ${key}__mutmut_*" || pattern="monkey_oracles.x_${key}__mutmut_*"
  cd "$qa"
  mutmut run --max-children "$children" "$pattern" >only.log 2>&1 || true
  if grep -q "failed to collect stats" only.log; then
    echo "mutation-test: the unmutated tests fail, so no mutant was checked; see $qa/only.log" >&2
    exit 1
  fi
  checked=$(mutmut results --all true 2>/dev/null | grep -F "${pattern%\*}" | grep -vc ": not checked$" || true)
  [[ "$checked" -gt 0 ]] || { echo "mutation-test: no mutant of $only was checked; see $qa/only.log" >&2; exit 1; }
  survivors=$(mutmut results 2>/dev/null | grep -F "${pattern%\*}" | grep -E ": (survived|no tests)$" | sed 's/^ *//; s/:.*//' || true)
  echo "$only: $(echo -n "$survivors" | grep -c . || true) surviving or untested"
  for mutant in $survivors; do
    echo "--- $mutant"
    mutmut show "$mutant" 2>/dev/null | grep -E '^[-+] ' || true
  done
  exit 0
fi

rm -rf "$scratch"
mkdir -p "$scratch"
cp -r "$repo/tools" "$scratch/"
rm "$qa/test_monkey_oracles.py"
place_tests
printf '[mutmut]\npaths_to_mutate=monkey_oracles.py\ntests_dir=tests/\n' > "$qa/setup.cfg"

cd "$qa"
mutmut run --max-children "$children" >mutmut.log 2>&1 || true
mutmut results --all true >results.txt 2>/dev/null || mutmut results >results.txt
python3 - results.txt <<'EOF'
import collections, re, sys
counts = collections.defaultdict(collections.Counter)
for line in open(sys.argv[1]):
    m = re.match(r"\s*monkey_oracles\.(?:x[ǁ_]?)?(.+?)__mutmut_\d+:\s*(.+?)\s*$", line)
    if m:
        counts[m.group(1).replace("ǁ", ".")][m.group(2)] += 1
total = collections.Counter()
for c in counts.values():
    total.update(c)
print(f"mutants: {sum(total.values())}  killed {total['killed']}  survived {total['survived']}  "
      f"untested {total['no tests']}  timeout {total['timeout']}")
rows = sorted(counts.items(), key=lambda kv: -(kv[1]["survived"] + kv[1]["no tests"]))
for name, c in rows:
    if c["survived"] or c["no tests"]:
        print(f"  {name:50s} survived {c['survived']:4d}  untested {c['no tests']:4d}  killed {c['killed']:4d}")
if not total or total["survived"] or total["no tests"] or total["not checked"]:
    sys.exit(1)
EOF
