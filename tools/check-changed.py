#!/usr/bin/env python3
"""The checks to run after an edit, side by side: about a minute, before any lane.

What changed since a commit (HEAD by default, so what is not committed) decides
which sources clang and gcc 13 compile. The two test binaries are built, and then the tests
run: all their shards, or with --filter only the tests whose names hold one of the
words, plus the architecture rules. The scanners look at the whole tree.

This finds what most often turns a lane red. It replaces no lane: before handing
over a commit, tools/run-checks.sh local.

Usage: python3 tools/check-changed.py [--since REF] [--filter WORD]... [--jobs N]
"""

import argparse
import concurrent.futures
import os
import pathlib
import subprocess
import sys
import time

BUILD = pathlib.Path("build")
LOGS = BUILD / "check-changed"
SCANNERS = {
    "function size": ["tools/function-size-check.py"],
    "clones": ["tools/clone-scan.py"],
    "constants": ["tools/duplicate-constant-scan.py"],
    "fixed waits": ["tools/fixed-wait-check.py"],
    "negative controls": ["tools/check-negative-controls.py"],
}
RULE_SHARDS = 4
TEST_BINARIES = ["microide_tests", "microide_kernel_tests"]
USERS_OWN = ["MICROIDE_SERVER_SOCKET_DIR", "MICROIDE_TERMINAL_HANDLE", "BROWSER"]


def changed_since(ref):
    listed = subprocess.run(["git", "diff", "--name-only", "--diff-filter=d", ref], capture_output=True, text=True, check=True)
    new = subprocess.run(["git", "ls-files", "--others", "--exclude-standard"], capture_output=True, text=True, check=True)
    return [pathlib.Path(name) for name in (listed.stdout + new.stdout).splitlines()]


def sources_to_compile(changed):
    sources = {path for path in changed if path.suffix == ".cpp" and path.parts[0] in ("src", "tests")}
    sources |= {path.with_suffix(".cpp") for path in changed if path.suffix == ".h" and path.with_suffix(".cpp").exists()}
    return sorted(source for source in sources if "fixtures" not in source.parts)


class Checks:
    def __init__(self):
        self.failed = []
        self.environment = {name: value for name, value in os.environ.items() if name not in USERS_OWN}

    def run(self, name, command):
        log = LOGS / (name.replace(" ", "-") + ".log")
        started = time.monotonic()
        with log.open("w") as output:
            code = subprocess.run(["nice", "-n", "10", *map(str, command)], stdout=output, stderr=subprocess.STDOUT,
                                  env=self.environment).returncode
        print(f"{'ok    ' if code == 0 else 'FAILED'} {name} ({time.monotonic() - started:.0f} s)", flush=True)
        if code != 0:
            self.failed.append(log)
        return code == 0


def build_and_test(checks, args):
    lock = ["flock", BUILD / ".run-checks-build.lock"]
    if not checks.run("build", [*lock, "cmake", "--build", BUILD, "--target", *TEST_BINARIES, "-j", args.jobs]):
        return
    if not args.filter:
        checks.run("tests", ["ctest", "--test-dir", BUILD, "-R", "_tests_shard", "--output-on-failure", "-j", args.jobs * 2])
        return
    for binary in TEST_BINARIES:
        program = BUILD / "microide" / binary
        names = subprocess.run([program, "--list-tests", *args.filter], capture_output=True, text=True).stdout
        if any(word in names for word in args.filter):
            checks.run(f"{binary} filtered", [program, *args.filter])
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for shard in range(RULE_SHARDS):
            pool.submit(checks.run, f"architecture {shard + 1} of {RULE_SHARDS}",
                        [BUILD / "microide" / "microide_tests", f"--shard-count={RULE_SHARDS}", f"--shard-index={shard}",
                         "ArchitectureInvariants"])


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--since", default="HEAD")
    parser.add_argument("--filter", action="append", default=[])
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 8) // 2))
    args = parser.parse_args()
    if not (BUILD / "CMakeCache.txt").exists():
        sys.exit("no build here yet: cmake -S . -B build -G Ninja")
    LOGS.mkdir(exist_ok=True)
    checks = Checks()
    subprocess.run(["cmake", "-S", ".", "-B", str(BUILD)], stdout=subprocess.DEVNULL, check=True)
    sources = sources_to_compile(changed_since(args.since))
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for name, script in SCANNERS.items():
            pool.submit(checks.run, name, ["python3", *script])
        if sources:
            for compiler in ("clang", "gcc-13"):
                pool.submit(checks.run, compiler, ["python3", "tools/compiler-check.py", "--with", compiler, *sources])
        build_and_test(checks, args)
    if checks.failed:
        subprocess.run(["python3", "tools/failure-summary.py", *map(str, checks.failed)])
    return 1 if checks.failed else 0


sys.exit(main())
