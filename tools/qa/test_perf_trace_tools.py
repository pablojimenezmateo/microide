"""The allocation tools name the code of every frame the perf harness prints."""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(TOOLS))
import lto_addr2line  # noqa: E402

_SPEC = importlib.util.spec_from_file_location("audit", TOOLS / "audit-perf-phase-scaffolding.py")
audit = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(audit)

TRACE = """[alloctrace] 5 allocations in [1, 100000000] bytes from 2 distinct sites
[alloctrace] #1: 4 allocations, 64 bytes
build/perf/microide_perf(+0x4f4c18) [0x641576a39c18]
/usr/lib/libc.so.6(+0x2a601) [0x7d228822a601]
[alloctrace] #2: 1 allocations, 8 bytes
/abs/microide_perf(+0x22ad4e)[0x64157676fd4e]
"""


class PerfTraceTools(unittest.TestCase):
    def test_the_binarys_frames_are_read_with_and_without_a_space(self) -> None:
        self.assertEqual(audit.parse_trace(TRACE), (5, [(4, 64, ["4f4c18"]), (1, 8, ["22ad4e"])]))

    def test_stacks_without_a_frame_are_an_error_not_an_unattributed_phase(self) -> None:
        unread = mock.Mock(stderr=TRACE.replace("(+", "[+"))
        with mock.patch.object(audit.subprocess, "run", return_value=unread):
            result = audit.audit_phase(Path("microide_perf"), "s", "p", 1, audit.Resolver(Path("microide_perf")), 1)
        self.assertIn("no frame", result["error"])

    def test_every_address_gets_its_own_inline_chain(self) -> None:
        out = ("0x10: a::Inner() at /w/src/a.h:1\n (inlined by) a::Outer<b at c>() at /w/src/a.cpp:2\n"
               "0x20: ?? at ??:0\n")
        with mock.patch.object(lto_addr2line.subprocess, "run", return_value=mock.Mock(stdout=out)), \
                mock.patch.object(lto_addr2line.shutil, "which", return_value="/usr/bin/llvm-addr2line"):
            resolver = audit.Resolver(Path("microide_perf"))
            resolver.resolve(["10", "20"])
        self.assertEqual(resolver.cache, {"10": [("a::Inner()", "/w/src/a.h"), ("a::Outer<b at c>()", "/w/src/a.cpp")],
                                          "20": [("??", "??")]})


if __name__ == "__main__":
    unittest.main()
