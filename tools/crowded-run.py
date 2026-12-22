#!/usr/bin/env python3
"""Does a test depend on how busy the machine is? Run it many times on one CPU.

Many copies of the test binary share one CPU, so every thread is stopped at places
an idle machine never stops it. A deterministic test passes every time. Run this on
a test that was changed to wait for a condition, and on one that failed "under load".

Usage: python3 tools/crowded-run.py [--kernel] [--runs N] [--at-once N] FILTER...
"""

import argparse
import collections
import concurrent.futures
import os
import pathlib
import re
import subprocess
import sys

USERS_OWN = {"MICROIDE_SERVER_SOCKET_DIR", "MICROIDE_TERMINAL_HANDLE", "BROWSER"}
REASON = re.compile(r"^microide\w* failed in .*", re.MULTILINE)

WATCHERS_OF_ONE_COPY = 4
WATCHERS_LEFT_TO_OTHERS = 16


def file_watchers_in_use():
    in_use = 0
    for process in pathlib.Path("/proc").glob("[0-9]*"):
        try:
            if process.stat().st_uid == os.getuid():
                in_use += sum(os.readlink(fd) == "anon_inode:inotify" for fd in (process / "fd").iterdir())
        except OSError:
            continue
    return in_use


def copies_with_enough_watchers():
    """The kernel allows a user so many file watchers in all; a test without one fails for no fault of its own."""
    allowed = int(pathlib.Path("/proc/sys/fs/inotify/max_user_instances").read_text())
    return max(1, (allowed - file_watchers_in_use() - WATCHERS_LEFT_TO_OTHERS) // WATCHERS_OF_ONE_COPY)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--kernel", action="store_true", help="microide_kernel_tests instead of microide_tests")
    parser.add_argument("--runs", type=int, default=400)
    parser.add_argument("--at-once", type=int, default=24)
    parser.add_argument("filters", nargs="+")
    args = parser.parse_args()
    binary = pathlib.Path("build/microide") / ("microide_kernel_tests" if args.kernel else "microide_tests")
    if not subprocess.run([binary, "--list-tests", *args.filters], capture_output=True, text=True).stdout.strip():
        sys.exit(f"{binary} has no test named like {' or '.join(args.filters)}")
    at_once = min(args.at_once, copies_with_enough_watchers())
    if at_once < args.at_once:
        print(f"{at_once} at once, not {args.at_once}: this user's file watchers do not reach further")
    cpu = max(os.sched_getaffinity(0))
    environment = {name: value for name, value in os.environ.items() if name not in USERS_OWN}

    def run(_):
        done = subprocess.run(["taskset", "-c", str(cpu), binary, *args.filters], capture_output=True, text=True,
                              errors="replace", env=environment)
        if done.returncode == 0:
            return None
        said = REASON.search(done.stdout + done.stderr)
        return said[0] if said else f"exit {done.returncode}: {(done.stderr or done.stdout)[-300:]}"

    with concurrent.futures.ThreadPoolExecutor(at_once) as pool:
        failures = collections.Counter(reason for reason in pool.map(run, range(args.runs)) if reason)
    for reason, count in failures.most_common():
        print(f"{count} of {args.runs}: {reason}")
    if not failures:
        print(f"{args.runs} runs on one CPU, {at_once} at once: all passed")
    return 1 if failures else 0


sys.exit(main())
