#!/usr/bin/env python3
"""A compile says nothing about where the checkout is, so every checkout shares it.

The compiler cache keys an object by its command, and makes only the paths of
sources and include directories relative. A definition with an absolute path, or a
precompiled header (gcc's differs on every build), makes the object this
checkout's alone: every other worktree, the lanes and the soak compile it again,
and nothing fails (2026-12-22: 7.5% cache hits over 571,000 compiles).

Usage: python3 tools/shared-compile-check.py BUILD_DIR    (a Ninja build)
       python3 tools/shared-compile-check.py --selftest
"""

import json
import pathlib
import shlex
import subprocess
import sys

KNOWS_THE_CHECKOUT = {"tests/support/TestPaths.cpp"}


def problems_of(command, source, checkout):
    """What ties one compile to its checkout.

    >>> problems_of("c++ -DROOT='\\"/w/a/tests\\"' -I/w/a/src -c /w/a/src/x.cpp", "src/x.cpp", "/w/a")
    ['src/x.cpp: -DROOT="/w/a/tests" names the checkout; move the value to tests/support/TestPaths.cpp']
    >>> problems_of("c++ -DROOT='\\"/w/a/tests\\"' -c x.cpp", "tests/support/TestPaths.cpp", "/w/a")
    []
    >>> problems_of("env CCACHE_BASEDIR=/w/a ccache c++ -DV=3 -I/w/a/src -c /w/a/src/x.cpp", "src/x.cpp", "/w/a")
    []
    >>> problems_of("c++ -include /w/a/build/cmake_pch.hxx -c /w/a/src/x.cpp", "src/x.cpp", "/w/a")
    ['src/x.cpp: compiled through a precompiled header']
    """
    found = []
    words = shlex.split(command)
    for index, word in enumerate(words):
        definition = word if word.startswith("-D") and word != "-D" else (
            "-D" + words[index + 1] if word == "-D" and index + 1 < len(words) else "")
        if checkout in definition and source not in KNOWS_THE_CHECKOUT:
            found.append(f"{source}: {definition} names the checkout; move the value to tests/support/TestPaths.cpp")
    if "cmake_pch" in command:
        found.append(f"{source}: compiled through a precompiled header")
    return found


def compiles_of(build):
    answer = subprocess.run(["ninja", "-C", str(build), "-t", "compdb"], capture_output=True, text=True, check=True)
    return [entry for entry in json.loads(answer.stdout) if entry["file"].endswith((".cpp", ".c", ".cc", ".cxx"))
            and " -c " in entry["command"]]


def main():
    if sys.argv[1:] == ["--selftest"]:
        import doctest

        failed, attempted = doctest.testmod()
        return 1 if failed or not attempted else 0
    checkout = pathlib.Path.cwd()
    build = pathlib.Path(sys.argv[1]).resolve()
    ours, problems = 0, []
    for entry in compiles_of(build):
        path = (pathlib.Path(entry["directory"]) / entry["file"]).resolve()
        if not path.is_relative_to(checkout) or path.is_relative_to(build):
            continue
        ours += 1
        problems += problems_of(entry["command"], path.relative_to(checkout).as_posix(), str(checkout))
    if ours < 500:
        print(f"only {ours} compiles of this checkout's sources found in {build}")
        return 1
    print("\n".join(sorted(set(problems))) or f"{ours} compiles, none tied to this checkout")
    return 1 if problems else 0


sys.exit(main())
