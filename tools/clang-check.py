#!/usr/bin/env python3
"""Compile sources with clang, warnings as errors, without building anything.

The build uses gcc; the clang-build lane compiles the whole tree with clang and
takes minutes. This runs the front end alone on the files named, with the flags
the build recorded for them, and says what that lane would.

Usage: python3 tools/clang-check.py [--build DIR] SOURCE...
       python3 tools/clang-check.py --selftest
"""

import argparse
import concurrent.futures
import json
import pathlib
import shlex
import subprocess
import sys

WITH_A_VALUE = {"-o", "-MF", "-MT", "-MQ"}
GCC_ONLY = ("-fmodule-mapper=", "-fdeps-", "-fmodules-ts", "-MD", "-MMD", "-c")


def clang_arguments(command):
    """The recorded gcc command as arguments for clang's front end.

    >>> clang_arguments("env A=1 /usr/bin/ccache /usr/bin/c++ -DX=1 -Isrc -MD -MT a.o -MF a.d -o a.o -c /w/a.cpp")
    ['-DX=1', '-Isrc', '/w/a.cpp']
    """
    words = shlex.split(command)
    compiler = next(index for index, word in enumerate(words) if word.endswith(("c++", "g++", "cc", "gcc")))
    kept, skip = [], False
    for word in words[compiler + 1:]:
        if skip or word in WITH_A_VALUE:
            skip = not skip
        elif not word.startswith(GCC_ONLY):
            kept.append(word)
    return kept


def commands_of(build):
    database = build / "compile_commands.json"
    if not database.exists():
        sys.exit(f"{database} is missing; configure the build once: cmake -S . -B {build}")
    commands = {}
    for entry in json.loads(database.read_text()):
        path = (pathlib.Path(entry["directory"]) / entry["file"]).resolve()
        commands.setdefault(path, entry)
    return commands


def check(entry):
    command = ["clang++", "-fsyntax-only", "-Werror", "-Wno-unknown-warning-option", *clang_arguments(entry["command"])]
    return subprocess.run(command, cwd=entry["directory"], capture_output=True, text=True)


def main():
    if sys.argv[1:] == ["--selftest"]:
        import doctest

        failed, attempted = doctest.testmod()
        return 1 if failed or not attempted else 0
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=pathlib.Path, default=pathlib.Path("build"))
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("sources", nargs="+", type=pathlib.Path)
    args = parser.parse_args()
    commands = commands_of(args.build)
    unknown = [source for source in args.sources if source.resolve() not in commands]
    for source in unknown:
        print(f"{source}: no compile command in {args.build}; is it in CMakeLists.txt?")
    known = [source for source in args.sources if source not in unknown]
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(lambda source: check(commands[source.resolve()]), known))
    failed = [result for result in results if result.returncode != 0]
    for result in failed:
        print(result.stderr, end="")
    print(f"clang: {len(known) - len(failed)} of {len(args.sources)} sources compile without a warning")
    return 1 if failed or unknown else 0


sys.exit(main())
