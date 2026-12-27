#!/usr/bin/env python3
"""A test waits for a condition, never for a duration.

A test that sleeps and then looks passes or fails by how busy the machine is. The
fixed waits there were when this check came are recorded per file in
tools/fixed-waits.tsv, and a file's number only goes down. A short sleep inside a
loop that polls a condition is not a fixed wait.

A wait with a deadline (WaitUntil, WaitFor, wait_for, wait_until) passes or fails by
the same measure: the deadline is a guess at how slow the machine may be. A test
waits with Await, which has none and whose watchdog names what was awaited. The
deadline waits there were are recorded per file in tools/deadline-waits.tsv, and
that number only goes down too; a file not recorded there has none.

What to do instead: guidelines/testing.md, Cross-Thread And Timing.

Usage: python3 tools/fixed-wait-check.py             fails when a file has more than recorded
       python3 tools/fixed-wait-check.py --update    records the files that have fewer now
       python3 tools/fixed-wait-check.py --selftest
"""

import pathlib
import re
import sys

RECORD = pathlib.Path("tools/fixed-waits.tsv")
DEADLINE_RECORD = pathlib.Path("tools/deadline-waits.tsv")
DEADLINE = re.compile(r"\b(WaitUntil|WaitFor|wait_for|wait_until)\s*\(")
SLEEP = re.compile(r"\b(sleep_for|sleep_until|SDL_Delay|usleep|nanosleep)\s*\(")
STRING = re.compile(r'"(\\.|[^"\\])*"')
LOOP = re.compile(r"\b(while|for)\s*\(|\bdo\s*\{")
ELSEWHERE = {"perf", "fixtures", "architecture"}


def indent_of(line):
    return len(line) - len(line.lstrip())


def is_in_a_loop(lines, index):
    level = indent_of(lines[index])
    for line in reversed(lines[:index]):
        if line.strip() and indent_of(line) < level:
            level = indent_of(line)
            if LOOP.search(line):
                return True
            if level == 0:
                return False
    return False


def fixed_waits(text):
    """The line numbers of the sleeps no loop surrounds.

    >>> fixed_waits("void T() {\\n  sleep_for(1s);\\n  Expect(done);\\n}")
    [2]
    >>> fixed_waits("void T() {\\n  while (!done) {\\n    sleep_for(1ms);\\n  }\\n}")
    []
    >>> fixed_waits("void T() {\\n  while (!done) {\\n    Pump();\\n  }\\n  sleep_for(1ms);\\n}")
    [5]
    >>> fixed_waits('void T() {\\n  Write("usleep(2000);");\\n}')
    []
    """
    lines = [STRING.sub('""', line) for line in text.splitlines()]
    return [index + 1 for index, line in enumerate(lines) if SLEEP.search(line) and not is_in_a_loop(lines, index)]


def deadline_waits(text):
    """The line numbers of the waits that give up after a time.

    >>> deadline_waits("void T() {\\n  Expect(WaitUntil([&] { return done; }, 30s), m);\\n}")
    [2]
    >>> deadline_waits("void T() {\\n  Await([&] { return done; }, m);\\n  future.wait();\\n}")
    []
    >>> deadline_waits("void T() {\\n  if (done.wait_for(200ms) == timeout) {\\n  }\\n  cv.wait_until (lock, due);\\n}")
    [2, 4]
    >>> deadline_waits('void T() {\\n  Write("WaitUntil(x)");\\n}')
    []
    """
    lines = [STRING.sub('""', line) for line in text.splitlines()]
    return [index + 1 for index, line in enumerate(lines) if DEADLINE.search(line)]


KINDS = [("fixed waits", RECORD, fixed_waits, "wait for a condition"),
         ("deadline waits", DEADLINE_RECORD, deadline_waits, "wait with Await, which has no deadline")]


def current(find):
    found = {}
    for path in sorted(pathlib.Path("tests").rglob("*")):
        if path.suffix in (".cpp", ".h") and not ELSEWHERE & set(path.parts):
            if waits := find(path.read_text(errors="replace")):
                found[path.as_posix()] = waits
    return found


def recorded_in(record):
    rows = [line.split("\t") for line in record.read_text().splitlines() if line and not line.startswith("#")]
    return {path: int(count) for path, count in rows}


def main():
    if sys.argv[1:] == ["--selftest"]:
        import doctest

        failed, attempted = doctest.testmod()
        return 1 if failed or not attempted else 0
    if not list(pathlib.Path("tests").glob("*.cpp")):
        print("no tests found; run this from the repository root")
        return 1
    problems = []
    left = []
    for noun, record, find, instead in KINDS:
        recorded = recorded_in(record)
        found = current(find)
        if sys.argv[1:] == ["--update"]:
            kept = {path: min(count, len(found[path])) for path, count in recorded.items() if path in found}
            record.write_text(f"# file\t{noun}; only tools/fixed-wait-check.py --update writes this\n" +
                              "".join(f"{path}\t{count}\n" for path, count in sorted(kept.items())))
            continue
        problems += [f"{path}: {len(waits)} {noun}, {recorded.get(path, 0)} recorded (lines {', '.join(map(str, waits))}); "
                     f"{instead} (guidelines/testing.md)"
                     for path, waits in found.items() if len(waits) > recorded.get(path, 0)]
        problems += [f"{path}: {count} {noun} recorded, {len(found.get(path, []))} now; "
                     "run tools/fixed-wait-check.py --update"
                     for path, count in recorded.items() if len(found.get(path, [])) < count]
        left.append(f"{sum(recorded.values())} {noun} left")
    if sys.argv[1:] == ["--update"]:
        return 0
    print("\n".join(problems) or ", ".join(left) + ", none new")
    return 1 if problems else 0


sys.exit(main())
