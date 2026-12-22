#!/usr/bin/env python3
"""Functions do not grow without a decision: a ratchet on function length.

A function in src/ may have at most MAX_LINES lines between its braces, blank
lines left out. The ones that are longer are listed in tools/long-functions.tsv
with the length they have today. The check fails when

  - a function over the limit is not listed: split it;
  - a listed one grew past its length: split it, or take out what was added;
  - a listed one shrank by a tenth or more, or is gone: record it, so the room it
    left is not used again.

Usage: python3 tools/function-size-check.py [--update]

--update rewrites the list with today's lengths, but refuses to add a function or
to raise one. A table that is one long initializer (keybindings, settings) is not
a smell; it is listed like the rest and may grow (marked `table`).
"""

import pathlib
import re
import sys

MAX_LINES = 150
LIST = pathlib.Path("tools/long-functions.tsv")
NOT_A_FUNCTION = re.compile(r"^(namespace|struct|class|enum|union|extern|static_assert|constexpr\s+\w+\s+k|template\s*<[^()]*$)")
NAME = re.compile(r"([A-Za-z_~][\w:~]*(?:<[^<>()]*>)?(?:::)?(?:operator\s*\S+)?)\s*\(")


def functions(path):
    lines = path.read_text(errors="replace").splitlines()
    start = None
    for number, line in enumerate(lines):
        if line and not line[0].isspace() and line[0] not in "}#/)":
            start = number
        if line.rstrip() == "}" and start is not None:
            head = []
            opened = start
            for opened in range(start, number + 1):
                head.append(lines[opened].strip())
                if lines[opened].rstrip().endswith("{"):
                    break
            signature = " ".join(head)
            match = NAME.search(signature)
            if match and not NOT_A_FUNCTION.match(signature) and "=" not in signature.split("(")[0]:
                yield match.group(1), sum(1 for text in lines[opened + 1 : number] if text.strip())
            start = None


def measure():
    found = {}
    for path in sorted(pathlib.Path("src").rglob("*")):
        if path.suffix not in (".cpp", ".h", ".inc") or "Generated" in path.name:
            continue
        for name, length in functions(path):
            key = f"{path.as_posix()}\t{name}"
            found[key] = max(found.get(key, 0), length)
    return found


def read_list():
    listed = {}
    for line in LIST.read_text().splitlines():
        if line and not line.startswith("#"):
            path, name, length, *kind = line.split("\t")
            listed[f"{path}\t{name}"] = (int(length), "table" in kind)
    return listed


def main():
    found = measure()
    if len(found) < 5000:
        print(f"only {len(found)} functions recognised in src; the pattern no longer matches the code")
        return 1
    listed = read_list()
    problems, stale = [], []
    for key, length in sorted(found.items(), key=lambda item: -item[1]):
        name = key.replace("\t", " ")
        if key not in listed:
            if length > MAX_LINES:
                problems.append(f"{name}: {length} lines, over the limit of {MAX_LINES}; split it")
        elif not listed[key][1] and length > listed[key][0]:
            problems.append(f"{name}: grew from {listed[key][0]} to {length} lines; split it or take out what was added")
    for key, (length, table) in listed.items():
        now = found.get(key, 0)
        if now <= MAX_LINES or (not table and now <= length * 0.9):
            stale.append(f"{key.replace(chr(9), ' ')}: {length} lines recorded, {now or 'no such function'} now")
    if "--update" in sys.argv[1:] and not problems:
        head = [line for line in LIST.read_text().splitlines() if line.startswith("#")]
        rows = [
            f"{key}\t{found[key]}" + ("\ttable" if table else "")
            for key, (_, table) in sorted(listed.items(), key=lambda item: -found.get(item[0], 0))
            if found.get(key, 0) > MAX_LINES
        ]
        LIST.write_text("\n".join(head + rows) + "\n")
        return 0
    for line in problems:
        print(line)
    for line in stale:
        print(line + "; run tools/function-size-check.py --update")
    return 1 if problems or stale else 0


sys.exit(main())
