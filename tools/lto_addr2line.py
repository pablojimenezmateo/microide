"""Function and line of addresses in a binary built with link-time optimisation.

GNU addr2line 2.46 gives no line for the first address of every run on such a
binary, so a caller that asked one address per run got none at all. LLVM's gives
them all, and reads the debug info 35 times faster.
"""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

TOOL = "llvm-addr2line"


def resolve(binary: Path, offsets: list[str]) -> dict[str, list[str]]:
    """{offset: ["function at file:line", its inlining callers...]}, innermost first."""
    if not offsets:
        return {}
    if shutil.which(TOOL) is None:
        raise SystemExit(f"{TOOL} is not installed (package llvm)")
    out = subprocess.run([TOOL, "-e", str(binary), "-a", "-f", "-C", "-p", "-i", *offsets],
                         capture_output=True, text=True, check=True).stdout
    chains: list[list[str]] = []
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("0x"):
            chains.append([])
            line = line.partition(": ")[2]
        if line:
            chains[-1].append(line.removeprefix("(inlined by) "))
    if len(chains) != len(offsets):
        raise RuntimeError(f"{TOOL} answered {len(chains)} of {len(offsets)} addresses of {binary}")
    return dict(zip(offsets, chains))
