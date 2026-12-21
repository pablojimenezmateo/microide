"""Write the notes scene's quick note, the diagram it links to and a few folders of notes.

Usage: notes-scene.py <path of notes.md>. The diagram is a PNG drawn here with
zlib alone, so the scene needs nothing beyond Python's standard library.
"""

import struct
import sys
import zlib
from pathlib import Path

NOTE = """# Scheduler rewrite

Notes for the **taskflow** scheduler, kept beside the code and never committed.

## Plan

- [x] Split the run queue by priority
- [x] Move timers onto a min-heap
- [ ] Steal work from idle workers
- [ ] Benchmark against the old `Scheduler::tick`

## Where things live

| Piece | File | Notes |
| --- | --- | --- |
| Queue | [scheduler.cpp](src/scheduler.cpp) | one lock per priority |
| Interface | [scheduler.hpp](include/scheduler.hpp) | *heap*, not a list |
| Entry | [main.cpp](src/main.cpp:12) | wires the workers |

## Shape

![run queue](attachments/run-queue.png)

> A task never moves between priorities once queued; a higher one
> preempts at the next tick.

```cpp
void Scheduler::tick() {
  for (auto& queue : queues_) {
    if (auto task = queue.pop()) { run(*task); return; }
  }
}
```

See the [design notes](#plan) and the [issue](https://example.com/taskflow/42).
"""


def chunk(kind: bytes, data: bytes) -> bytes:
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


def diagram(width: int = 560, height: int = 150) -> bytes:
    background = (30, 34, 42)
    lanes = [(86, 156, 214), (78, 201, 176), (220, 170, 90)]
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        lane = min(y * len(lanes) // height, len(lanes) - 1)
        lane_top = lane * height // len(lanes)
        inside_lane = 10 <= y - lane_top <= height // len(lanes) - 10
        for x in range(width):
            block = (x // 70) % 2 == 0 and x < width - 40 * (lane + 1)
            rows.extend(lanes[lane] if inside_lane and block and x % 70 < 62 else background)
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(bytes(rows), 9))
            + chunk(b"IEND", b""))


FOLDER_NOTES = {
    "taskflow/benchmarks.md": "# Benchmarks\n\n- tick: 1.8 µs → 0.9 µs\n",
    "taskflow/design/timers.md": "# Timers\n\nA min-heap keyed by deadline.\n",
    "General/reading.md": "# Reading\n\n- *Is Parallel Programming Hard*\n",
    "General/ideas.md": "# Ideas\n\n- a flame graph per task\n",
}


def main() -> None:
    note = Path(sys.argv[1])
    note.parent.joinpath("attachments").mkdir(parents=True, exist_ok=True)
    note.parent.joinpath("attachments", "run-queue.png").write_bytes(diagram())
    note.write_text(NOTE)
    for relative, text in FOLDER_NOTES.items():
        path = note.parent.joinpath(relative)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)


if __name__ == "__main__":
    main()
