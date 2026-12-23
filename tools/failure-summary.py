#!/usr/bin/env python3
"""What failed in a lane's log: each failure once, with the line it stands on.

A lane's log is tens of thousands of lines, and the reason for a red one is in a
few of them. run-checks.sh prints this when a lane fails.

Usage: python3 tools/failure-summary.py LOG...
       python3 tools/failure-summary.py --selftest
"""

import pathlib
import re
import sys

MOST_SHOWN = 25
MOST_LINES_OF_ONE = 12
FAILED_TEST = re.compile(r"^microide\w* failed in ")
VIOLATION = re.compile(r"^  \S+:\d+: ")
NOT_BUILT = re.compile(r": (fatal )?error: |error: undefined symbol|^CMake Error|multiple definition of")
SANITIZER = re.compile(r"runtime error: |ERROR: (Address|Leak)Sanitizer|WARNING: ThreadSanitizer")
PYTHON = re.compile(r"^(\w+\.)*\w*(Error|Exception): ")
RED_IN_CTEST = re.compile(r"Test +#\d+: (\S+) .*\*\*\*(\w+)")
NEXT_IN_CTEST = re.compile(r"^ *(\d+/\d+ Test|Start +\d+:)|% tests passed")


def failures_of(lines):
    """Every failure as (line number, text), in the log's order.

    >>> failures_of(["ok", "a rule warning: x", "  src/a.cpp:3: says why", "microide_tests failed in Rules/A: broken", "ok"])
    [(4, 'microide_tests failed in Rules/A: broken\\n  src/a.cpp:3: says why')]
    >>> failures_of(["a.cpp:1:2: error: no x", "a.cpp:1:2: error: no x"])
    [(1, 'a.cpp:1:2: error: no x')]
    >>> failures_of(["3/9 Test #5: sizes ....***Failed  0.2 sec", "f grew", "", "4/9 Test #6: b Passed"])
    [(1, 'sizes: Failed\\nf grew')]
    >>> failures_of(["3/9 Test #5: s ....***Failed  0.2 sec", "microide_tests failed in A/B: no", "4/9 Test #6: b Passed"])
    [(2, 'microide_tests failed in A/B: no')]
    >>> failures_of(["1/2 Test #1: a .... Passed", "100% tests passed"])
    []
    """
    found, seen = [], set()

    def add(index, text):
        if text not in seen:
            seen.add(text)
            found.append((index + 1, text))

    for index, line in enumerate(lines):
        if FAILED_TEST.search(line):
            first = index
            while first > 0 and VIOLATION.search(lines[first - 1]):
                first -= 1
            add(index, "\n".join([line, *lines[first:index][:MOST_LINES_OF_ONE]]))
        elif NOT_BUILT.search(line) or SANITIZER.search(line) or PYTHON.search(line):
            add(index, line.strip())
        elif red := RED_IN_CTEST.search(line):
            output = []
            for said in lines[index + 1:]:
                if NEXT_IN_CTEST.search(said):
                    break
                output.append(said)
            if not any(FAILED_TEST.search(said) or SANITIZER.search(said) for said in output):
                tail = [said for said in output if said.strip()][-MOST_LINES_OF_ONE:]
                add(index, "\n".join([f"{red[1]}: {red[2]}", *tail]))
    return found


def main():
    if sys.argv[1:] == ["--selftest"]:
        import doctest

        failed, attempted = doctest.testmod()
        return 1 if failed or not attempted else 0
    logs = {name: failures_of(pathlib.Path(name).read_text(errors="replace").splitlines()) for name in sys.argv[1:]}
    for name, failures in logs.items():
        for number, text in failures[:MOST_SHOWN]:
            print(f"{name}:{number}: {text}")
        if len(failures) > MOST_SHOWN:
            print(f"{name}: and {len(failures) - MOST_SHOWN} more")
    if not any(logs.values()):
        print("no known kind of failure found; read the end of " + ", ".join(logs))
    return 0


sys.exit(main())
