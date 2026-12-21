"""What a process costs per thread between two samples of /proc: CPU, context
switches and RSS. remote.py measures the editor and the host's server with it;
the monkey's idle oracle names the busy threads with it."""
from __future__ import annotations

import subprocess
import time


# What an idle process costs, per thread: CPU time in ns (schedstat's first field:
# precise, where /proc/<pid>/stat counts 10 ms ticks) and context switches
# (voluntary + involuntary: each is a wakeup or a preemption, so their rate is
# what an idle process costs the machine besides CPU), plus the process's RSS.
# One script for both sides of the link -- run here for the editor and through one
# ssh call for the host's server -- printing "<tid> <ns> <switches> <comm>" per
# thread and a final "rss <kB>".
SAMPLE_SCRIPT = (
    'for t in /proc/$P/task/*; do '
    'n=$(cut -d" " -f1 "$t/schedstat" 2>/dev/null) || continue; '
    'c=$(awk \'/ctxt_switches/ {n += $2} END {print n}\' "$t/status" 2>/dev/null) || continue; '
    'echo "${t##*/} $n $c $(cat "$t/comm" 2>/dev/null)"; done; '
    'echo "rss $(awk \'/VmRSS/ {print $2}\' /proc/$P/status)"')


def parse_sample(text: str) -> tuple[dict[str, tuple[int, int, str]], int]:
    threads: dict[str, tuple[int, int, str]] = {}
    rss = 0
    for line in text.splitlines():
        parts = line.split(maxsplit=3)
        if len(parts) == 2 and parts[0] == "rss" and parts[1].isdigit():
            rss = int(parts[1])
        elif len(parts) >= 3 and parts[1].isdigit() and parts[2].isdigit():
            threads[parts[0]] = (int(parts[1]), int(parts[2]), parts[3] if len(parts) > 3 else "?")
    return threads, rss


def local_sample(pid: int) -> str:
    return subprocess.run(["sh", "-c", f"P={pid}; {SAMPLE_SCRIPT}"], capture_output=True, text=True).stdout


class IdleCost:
    """CPU %, wakeups per second and the busiest threads between two samples."""

    def __init__(self, before: str, after: str, seconds: float):
        (first, _), (last, self.rss) = parse_sample(before), parse_sample(after)
        self.seconds = max(seconds, 1e-3)
        by_name: dict[str, list[float]] = {}
        for tid, (ns, switches, name) in last.items():
            ns0, switches0, _ = first.get(tid, (0, 0, name))  # a thread born inside the window
            entry = by_name.setdefault(name, [0.0, 0.0])
            entry[0] += (ns - ns0) / 1e7 / self.seconds  # ns -> % of one core
            entry[1] += (switches - switches0) / self.seconds
        self.cpu = sum(v[0] for v in by_name.values())
        self.wakeups = sum(v[1] for v in by_name.values())
        # Mesa's software rasterizer threads: they wake only to draw a frame.
        self.render_wakeups = sum(v[1] for name, v in by_name.items() if name.startswith("llvmpipe"))
        # Without the driver's own instrument in the app: its stall watchdog ticks
        # ten times a second (MICROIDE_TRACE_STALL_MS) however idle the app is.
        self.app_wakeups = self.wakeups - by_name.get("stall-watchdog", [0.0, 0.0])[1]
        # The busiest threads, the render threads folded into one entry.
        folded: dict[str, list[float]] = {}
        for name, (cpu, wakeups) in by_name.items():
            entry = folded.setdefault("llvmpipe-*" if name.startswith("llvmpipe") else name, [0.0, 0.0])
            entry[0] += cpu
            entry[1] += wakeups
        self.top = sorted(folded.items(), key=lambda kv: -kv[1][1])[:5]

    def __str__(self) -> str:
        top = ", ".join(f"{name} {w:.1f}/s {c:.3f}%" for name, (c, w) in self.top if w >= 0.05)
        return (f"cpu={self.cpu:.3f}% wakeups={self.wakeups:.1f}/s (frames: {self.render_wakeups:.1f} render "
                f"wakeups/s) rss={self.rss} kB [{top}]")


def idle_cost_over(pid: int, seconds: float) -> IdleCost:
    before, t0 = local_sample(pid), time.monotonic()
    time.sleep(seconds)
    return IdleCost(before, local_sample(pid), time.monotonic() - t0)
