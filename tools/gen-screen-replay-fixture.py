#!/usr/bin/env python3
"""Record GNU screen redrawing a Claude Code-like program, for the C++ test
TerminalSession/GnuScreenIncrementalUpdatesMatchItsRedraw.

Run:    python3 tools/gen-screen-replay-fixture.py [rows] [cols] [seed] [frames]
Writes: tests/fixtures/terminal/gnu-screen-<version>-<rows>x<cols>.incremental.raw
        tests/fixtures/terminal/gnu-screen-<version>-<rows>x<cols>.redraw.raw

The oracle needs no reference emulator. screen keeps its own model of the window
and repaints the outer terminal with cheap incremental motions (a bare LF as
cursor-down, CUB, partial rewrites). `screen -X redisplay` then repaints the
whole window from that model. Fed both, an emulator must end with the same
grid after the incremental stream as after the redraw; any difference is the
emulator misreading an incremental motion.

The workload mimics Claude Code's renderer: each frame erases its live area
(EL + CUU), appends finished lines, then redraws a spinner, a prompt box and a
status line under synchronized output, using the glyphs Claude Code draws.
"""
import os
import pty
import random
import select
import subprocess
import sys
import tempfile
import time
import fcntl
import struct
import termios

GLYPHS = ["⏺", "⎿", "✻", "✶", "✳", "✢", "·", "─",
          "❯", "│", "╭", "╮", "╰", "╯"]
SPINNER = ["·", "✢", "✳", "✶", "✻", "✽"]
FRAME_SECONDS = 0.03


def workload(seed, frames, cols):
    rng = random.Random(seed)
    out = sys.stdout

    def words(limit):
        parts = []
        for _ in range(rng.randrange(1, 8)):
            word = "".join(rng.choice("abcdefghijklmnop") for _ in range(rng.randrange(1, 7)))
            if rng.random() < 0.2:
                word = rng.choice(GLYPHS) + word
            parts.append(word)
        text = " ".join(parts)[:limit]
        if rng.random() < 0.3:
            text = "\x1b[38;5;%dm%s\x1b[39m" % (rng.randrange(256), text)
        if rng.random() < 0.15:
            text = "\x1b[48;2;40;40;60m%s\x1b[49m" % text
        return text

    rule = "\x1b[2m" + "─" * (cols - 1) + "\x1b[22m"
    live_rows = 0
    for frame in range(frames):
        buf = "\x1b[?2026h"
        if live_rows:
            buf += "\x1b[2K\x1b[1A" * (live_rows - 1) + "\x1b[2K\x1b[G"
        for _ in range(rng.randrange(0, 3)):
            buf += "⏺ " + words(cols - 4) + "\n"
            for _ in range(rng.randrange(0, 2)):
                buf += "  ⎿  " + words(cols - 7) + "\n"
        live = ["\x1b[38;2;215;119;87m%s\x1b[39m Thinking… (%ds)" % (SPINNER[frame % len(SPINNER)], frame),
                rule,
                "❯ " + words(cols - 4),
                rule,
                "  ⏵⏵ auto mode on · esc"]
        for _ in range(rng.randrange(0, 3)):
            live.insert(1, "  " + words(cols - 4))
        buf += "\n".join(live) + "\x1b[?2026l"
        live_rows = len(live)
        out.write(buf)
        out.flush()
        time.sleep(FRAME_SECONDS)
    time.sleep(600)


def screen_version():
    text = subprocess.run(["screen", "--version"], capture_output=True, text=True).stdout
    return text.split()[2] if len(text.split()) > 2 else "unknown"


def record(rows, cols, seed, frames):
    name = "microide-fixture-%d" % os.getpid()
    with tempfile.NamedTemporaryFile("w", suffix=".screenrc", delete=False) as rc:
        rc.write("startup_message off\n")
        rc_path = rc.name
    pid, fd = pty.fork()
    if pid == 0:
        env = {k: v for k, v in os.environ.items() if not k.startswith(("MICROIDE", "STY", "TMUX"))}
        env.update(TERM="xterm-256color", LANG="C.UTF-8", SCREENRC=rc_path)
        os.execvpe("screen", ["screen", "-c", rc_path, "-S", name, sys.executable, "-I",
                              os.path.abspath(__file__), "--workload", str(seed), str(frames),
                              str(cols)], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    data = bytearray()

    def pump(seconds):
        end = time.time() + seconds
        while time.time() < end:
            ready, _, _ = select.select([fd], [], [], 0.05)
            if ready:
                try:
                    chunk = os.read(fd, 65536)
                except OSError:
                    return
                if not chunk:
                    return
                data.extend(chunk)

    pump(frames * FRAME_SECONDS * 2 + 1.5)
    split = len(data)
    subprocess.run(["screen", "-S", name, "-X", "redisplay"], check=True)
    pump(0.7)
    recorded = bytes(data)
    subprocess.run(["screen", "-S", name, "-X", "quit"])
    pump(0.3)
    os.unlink(rc_path)
    return recorded[:split], recorded[split:]


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--workload":
        workload(int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]))
        return
    rows = int(sys.argv[1]) if len(sys.argv) > 1 else 12
    cols = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 7
    frames = int(sys.argv[4]) if len(sys.argv) > 4 else 30
    incremental, redraw = record(rows, cols, seed, frames)
    if not redraw.startswith(b"\x1b[H\x1b[2J"):
        sys.exit("the redraw does not start with a home + clear; screen's output changed shape")
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "fixtures", "terminal")
    stem = os.path.join(root, "gnu-screen-%s-%dx%d" % (screen_version(), rows, cols))
    with open(stem + ".incremental.raw", "wb") as f:
        f.write(incremental)
    with open(stem + ".redraw.raw", "wb") as f:
        f.write(redraw)
    print("%s: %d incremental bytes, %d redraw bytes" % (stem, len(incremental), len(redraw)))


if __name__ == "__main__":
    main()
