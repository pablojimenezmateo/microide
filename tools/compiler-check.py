#!/usr/bin/env python3
"""Compile sources with another compiler, without building anything.

The build uses the machine's own gcc. Two others read the same sources: clang, with
warnings as errors in the clang-build lane, and gcc 13, the oldest one supported, which
CI and the .deb are built with. This runs their front end alone, with the flags the
build recorded, and says what those would.

The sources are the ones named, or with --since every one that is, or includes, a file
changed since a commit; that needs a build which has compiled them once.

What compiled is remembered by content -- the compiler, the flags and every file the
source reads -- beside the main checkout's builds, for every worktree: a source whose
every file is the same again is not compiled again.

Usage: python3 tools/compiler-check.py [--with clang|gcc-13] [--build DIR] [--since REF | SOURCE...]
       python3 tools/compiler-check.py --selftest
"""

import argparse
import concurrent.futures
import functools
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib

WITH_A_VALUE = {"-o", "-MF", "-MT", "-MQ"}
NOT_FOR_A_FRONT_END = ("-fmodule-mapper=", "-fdeps-", "-fmodules-ts", "-MD", "-MMD", "-c", "-Werror")
GCC_13_PACKAGES = ["cpp-13", "cpp-13-x86-64-linux-gnu", "g++-13", "g++-13-x86-64-linux-gnu", "gcc-13",
                   "gcc-13-x86-64-linux-gnu", "libgcc-13-dev", "libstdc++-13-dev"]


def front_end_arguments(command):
    """The recorded gcc command as arguments for another compiler's front end.

    >>> front_end_arguments("env A=1 /usr/bin/ccache /usr/bin/c++ -DX=1 -Isrc -MD -MT a.o -MF a.d -o a.o -c /w/a.cpp")
    ['-DX=1', '-Isrc', '/w/a.cpp']
    """
    words = shlex.split(command)
    compiler = next(index for index, word in enumerate(words) if word.endswith(("c++", "g++", "cc", "gcc")))
    kept, skip = [], False
    for word in words[compiler + 1:]:
        if skip or word in WITH_A_VALUE:
            skip = not skip
        elif not word.startswith(NOT_FOR_A_FRONT_END):
            kept.append(word)
    return kept


def read_together(recorded):
    """The files of each object in a `ninja -t deps` listing or a depfile.

    >>> read_together("a.o: #deps 2, deps mtime 1 (VALID)\\n    ../src/a.cpp\\n    ../src/shared.h\\n\\n")
    [['../src/a.cpp', '../src/shared.h']]
    >>> read_together("a.o: /w/src/a.cpp \\\\\\n /w/src/shared.h\\n")
    [['/w/src/a.cpp', '/w/src/shared.h']]
    """
    if "#deps" in recorded:
        return [[line.strip() for line in block.splitlines() if line.startswith("    ")]
                for block in recorded.split("\n\n") if block.strip()]
    return [recorded.partition(": ")[2].replace("\\\n", " ").split()]


def sources_that_read(changed, objects):
    """The sources of the objects made from a changed file.

    >>> sources_that_read({"shared.h"}, [["a.cpp", "shared.h"], ["b.cpp"]])
    ['a.cpp']
    >>> sources_that_read({"b.cpp"}, [["a.cpp", "shared.h"], ["b.cpp"]])
    ['b.cpp']
    """
    return sorted({name for files in objects if changed.intersection(files) for name in files if name.endswith(".cpp")})


def recorded_objects(tree):
    if (tree / "build.ninja").exists():
        listing = subprocess.run(["ninja", "-C", tree, "-t", "deps"], capture_output=True, text=True, check=True)
        objects = read_together(listing.stdout)
    else:
        objects = [files for path in tree.rglob("*.cpp.o.d") for files in read_together(path.read_text())]
    if not objects:
        sys.exit(f"{tree} has no record of what its sources include; build it first")
    return objects


def build_trees(build):
    """The build, and those inside it that hold what only the phone app or the perf harness is made of."""
    trees = (build, build / "microide-mobile", build / "microide-perf-make")
    return [tree for tree in trees if (tree / "compile_commands.json").exists()]


def changed_since(ref, build):
    names = subprocess.run(["git", "diff", "--name-only", "--diff-filter=d", ref], capture_output=True, text=True,
                           check=True).stdout.splitlines()
    names += subprocess.run(["git", "ls-files", "--others", "--exclude-standard"], capture_output=True, text=True,
                            check=True).stdout.splitlines()
    sources = {}
    for tree in build_trees(build):
        changed = {os.path.relpath(name, tree) for name in names} | {os.path.abspath(name) for name in names}
        for source in sources_that_read(changed, recorded_objects(tree)):
            sources[(tree / source).resolve()] = None
    return still_there(sources)


def still_there(sources):
    """Without the sources a build tree still records and the change deleted.

    >>> still_there([pathlib.Path(__file__), pathlib.Path(__file__).with_name("deleted-by-the-change.cpp")]) == [pathlib.Path(__file__)]
    True
    """
    return [source for source in sources if source.exists()]


def android_only(text):
    """Whether a source can only be compiled for the phone: it reads the JNI header, which no host compiler has.

    >>> android_only('#include "mobile/MobileBridge.h"\\n\\n#include <jni.h>\\n')
    True
    >>> android_only('#include "mobile/MobileBridge.h"\\nconst char* kHeader = "<jni.h>";\\n')
    False
    """
    return any(line.split() == ["#include", "<jni.h>"] for line in text.splitlines())


def shared_builds():
    """The main checkout's build directory, which every worktree shares."""
    common = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"], capture_output=True,
                            text=True, check=True).stdout.strip()
    return pathlib.Path(common).parent / "build"


@functools.lru_cache(maxsize=None)
def content_of(path):
    """What a file holds, as a short hash; None when it is not there."""
    try:
        return hashlib.blake2b(pathlib.Path(path).read_bytes(), digest_size=16).hexdigest()
    except OSError:
        return None


class Passes:
    """What compiled before. For each compiler, set of flags and source: the files the
    source read, and for each time it compiled one hash of all their contents. Paths
    inside the worktree are kept relative to it, so a pass counts in every worktree.

    >>> import tempfile
    >>> with tempfile.TemporaryDirectory() as scratch:
    ...     tree = pathlib.Path(scratch)
    ...     header, source = tree / "a.h", tree / "a.cpp"
    ...     _ = header.write_text("one"), source.write_text("source")
    ...     passes = Passes(tree / "passes", tree)
    ...     before = passes.has(["cc", str(source)])
    ...     passes.add(["cc", str(source)], [str(source), str(header)])
    ...     same, other_flags = passes.has(["cc", str(source)]), passes.has(["cc", "-O2", str(source)])
    ...     _ = header.write_text("two"), content_of.cache_clear()
    ...     changed = passes.has(["cc", str(source)])
    ...     _ = header.write_text("one"), content_of.cache_clear()
    ...     (before, same, other_flags, changed, passes.has(["cc", str(source)]))
    (False, True, False, False, True)
    """

    KEPT = 40

    def __init__(self, directory, worktree):
        self.directory, self.worktree = directory, str(worktree)
        directory.mkdir(parents=True, exist_ok=True)

    def _record(self, command):
        named = "\0".join(command).replace(self.worktree, "<worktree>")
        return self.directory / hashlib.blake2b(named.encode(), digest_size=16).hexdigest()

    def _read(self, record):
        try:
            files, _, passed = zlib.decompress(record.read_bytes()).decode().partition("\n\n")
        except (OSError, zlib.error):
            return [], []
        return files.split("\n"), passed.split("\n")

    def _contents(self, files):
        contents = [f"{name} {content_of(name.replace('<worktree>', self.worktree, 1))}" for name in files]
        return hashlib.blake2b("\n".join(contents).encode(), digest_size=16).hexdigest()

    def has(self, command):
        files, passed = self._read(self._record(command))
        return bool(files) and self._contents(files) in passed

    def add(self, command, files):
        record = self._record(command)
        files = sorted({os.path.normpath(name).replace(self.worktree, "<worktree>", 1) for name in files})
        known, passed = self._read(record)
        passed = passed if known == files else []
        text = "\n".join(files) + "\n\n" + "\n".join([self._contents(files), *passed][:self.KEPT])
        fresh = record.with_name(f"{record.name}.{os.getpid()}")
        fresh.write_bytes(zlib.compress(text.encode()))
        fresh.replace(record)


def gcc_13():
    """The machine's own, or one unpacked beside the main checkout's builds; nothing is installed."""
    if installed := shutil.which("g++-13"):
        return installed
    kept = shared_builds() / "gcc-13"
    compiler = kept / "usr" / "bin" / "x86_64-linux-gnu-g++-13"
    if not compiler.exists():
        fresh = kept.with_name(f"gcc-13.{os.getpid()}")
        packages = fresh / "packages"
        packages.mkdir(parents=True)
        subprocess.run(["apt-get", "download", "-qq", *GCC_13_PACKAGES], cwd=packages, check=True)
        for package in packages.glob("*.deb"):
            subprocess.run(["dpkg-deb", "-x", package, fresh], check=True)
        shutil.rmtree(packages)
        try:
            fresh.rename(kept)
        except OSError:
            shutil.rmtree(fresh)
    return str(compiler)


def compiler_command(name):
    if name == "clang":
        return ["clang++", "-Werror", "-Wno-unknown-warning-option", "-fno-sized-deallocation"]
    return [gcc_13(), "-w"]


def commands_of(build):
    if not (build / "compile_commands.json").exists():
        sys.exit(f"{build} has no compile_commands.json; configure it once: cmake -S . -B {build}")
    commands = {}
    for tree in build_trees(build):
        for entry in json.loads((tree / "compile_commands.json").read_text()):
            path = (pathlib.Path(entry["directory"]) / entry["file"]).resolve()
            commands.setdefault(path, entry)
    return commands


def main():
    if sys.argv[1:] == ["--selftest"]:
        import doctest

        failed, attempted = doctest.testmod()
        return 1 if failed or not attempted else 0
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--with", dest="compiler", choices=["clang", "gcc-13"], default="clang")
    parser.add_argument("--build", type=pathlib.Path, default=pathlib.Path("build"))
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--since")
    parser.add_argument("sources", nargs="*", type=pathlib.Path)
    args = parser.parse_args()
    commands = commands_of(args.build)
    sources = args.sources
    if args.since:
        sources = [source for source in changed_since(args.since, args.build) if source.resolve() in commands]
    unlisted = [source for source in sources if source.resolve() not in commands]
    phone_only = [source for source in unlisted if source.exists() and android_only(source.read_text(errors="replace"))]
    for source in phone_only:
        print(f"{source}: not checked, it is built for Android only (the gradle build compiles it with the NDK)")
    unknown = [source for source in unlisted if source not in phone_only]
    for source in unknown:
        print(f"{source}: no compile command in {args.build}; is it in CMakeLists.txt?"
              " (src/mobile: tools/run-checks.sh mobile-tests configures it; tests/perf: perf-tests)")
    known = [source for source in sources if source not in unlisted]
    compiler = compiler_command(args.compiler)

    version = subprocess.run([compiler[0], "--version"], capture_output=True, text=True, check=True).stdout
    worktree = subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True, text=True,
                              check=True).stdout.strip()
    passes = Passes(shared_builds() / "compiler-check", worktree)

    def check(source):
        """What the compiler said, or None for a source it need not read again."""
        entry = commands[source.resolve()]
        command = [*compiler, *front_end_arguments(entry["command"]), "-fsyntax-only"]
        identity = [version, entry["directory"], *command]
        if passes.has(identity):
            return None
        with tempfile.NamedTemporaryFile(suffix=".d") as listed:
            result = subprocess.run([*command, "-MD", "-MF", listed.name], cwd=entry["directory"], capture_output=True,
                                    text=True)
            if result.returncode == 0:
                [files] = read_together(pathlib.Path(listed.name).read_text())
                passes.add(identity, [os.path.join(entry["directory"], name) for name in files])
        return result

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(check, known))
    failed = [result for result in results if result is not None and result.returncode != 0]
    for result in failed:
        print(result.stderr, end="")
    print(f"{args.compiler}: {len(known) - len(failed)} of {len(sources) - len(phone_only)} sources compile"
          f" ({results.count(None)} had compiled before, unchanged; {len(phone_only)} for Android only, not checked)")
    return 1 if failed or unknown else 0


sys.exit(main())
