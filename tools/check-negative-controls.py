#!/usr/bin/env python3
"""Fail when a recorded negative control can no longer prove its check.

A control is a patch that must make one check fail (tools/check-invariants-bite.sh
runs them, which takes a build per control). This is the part that costs nothing:
every patch still applies to this tree, is listed in the manifest, and names a test
that exists.
"""

import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONTROLS = ROOT / "tools" / "negative-controls"


def manifest_rows():
    for line in (CONTROLS / "manifest.tsv").read_text().splitlines():
        if line and not line.startswith("#"):
            patch, _targets, check = line.split("\t")
            yield patch, check


def apply_problem(patch):
    env = {name: value for name, value in os.environ.items() if not name.startswith("GIT_")}
    done = subprocess.run(["git", "apply", "--check", str(CONTROLS / patch)], cwd=ROOT, env=env,
                          capture_output=True, text=True)
    return "" if done.returncode == 0 else f"{patch}: no longer applies, re-record it\n  {done.stderr.strip()}"


def missing_test(check, test_text):
    named = re.search(r"_tests ([\w/]+)$", check)
    if named is None:
        return ""
    test = named.group(1)
    leaf = test.rsplit("/", 1)[-1]
    return "" if re.search(rf"\b{leaf}\b", test_text) else f"no test is named {test}"


def problems():
    rows = list(manifest_rows())
    if not rows:
        return ["the manifest lists no negative control"]
    test_text = "\n".join(path.read_text(errors="replace") for path in (ROOT / "tests").rglob("*.cpp"))
    listed = {patch for patch, _check in rows}
    recorded = {path.name for path in CONTROLS.glob("*.patch")}
    found = [f"{patch}: not in manifest.tsv, so nothing runs it" for patch in sorted(recorded - listed)]
    found += [f"{patch}: in manifest.tsv, but there is no such patch" for patch in sorted(listed - recorded)]
    for patch, check in rows:
        if patch in recorded:
            found += [problem for problem in (apply_problem(patch), missing_test(check, test_text)) if problem]
    return found


def main():
    found = problems()
    for problem in found:
        print(problem)
    print(f"{len(found)} problem(s) in the negative controls" if found else "every negative control applies")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
