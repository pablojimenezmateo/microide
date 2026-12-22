#!/usr/bin/env python3
"""Run a heavy command in one of the computer's two places.

Several sessions build and test on one computer. Each heavy command used to take
every core, three at once made all of them slower, and tests that depend on time
failed. A command in a place gets half the cores; one that needs the computer to
itself takes both places and gets all of them. run-checks.sh and run-lanes.sh do
this on their own.

Usage: python3 tools/with-place.py [--both] [--first LOCK] COMMAND [ARG...]
       python3 tools/with-place.py --selftest

--first LOCK  wait for this named lock before a place, so that a command waiting
              for the one emulator holds no place

The command finds its cores in MICROIDE_BUILD_JOBS, unless the caller set it, and
MICROIDE_PLACE_HELD, which makes a nested call run at once. The places are locks
of this process, not of the command: they are free when it ends, whatever the
command leaves running. Everyone passes one gate, so two commands that need both
places cannot hold one each, and single ones cannot keep slipping past them.
"""

import argparse
import contextlib
import fcntl
import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import threading
import time

PLACES = ("place-1", "place-2")
LOOK_AGAIN_S = 0.2


def default_directory():
    git_dir = subprocess.run(["git", "-C", str(pathlib.Path(__file__).parent), "rev-parse", "--path-format=absolute",
                              "--git-common-dir"], capture_output=True, text=True, check=True).stdout.strip()
    return pathlib.Path(git_dir).parent / "build" / "slots"


class Lock:
    def __init__(self, directory, name):
        self.name = name
        self.holder = directory / f"{name}.holder"
        self.file = open(directory / f"{name}.lock", "a", encoding="utf-8")

    def try_take(self, what):
        try:
            fcntl.flock(self.file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return False
        self.holder.write_text(f"{what} (pid {os.getpid()}, since {time.strftime('%H:%M:%S')})\n", encoding="utf-8")
        return True

    def held_by(self):
        with contextlib.suppress(OSError):
            return self.holder.read_text(encoding="utf-8").strip()
        return "unknown"

    def free(self):
        self.file.close()


def take(locks, count, what, say):
    """Wait until `count` of the locks are ours; return them."""
    held, said = [], False
    while True:
        for lock in locks:
            if len(held) < count and lock not in held and lock.try_take(what):
                held.append(lock)
        if len(held) == count:
            return held
        if not said:
            said = True
            waiting_for = "; ".join(f"{lock.name}: {lock.held_by()}" for lock in locks if lock not in held)
            say(f"with-place: {what} waits for {waiting_for}")
        time.sleep(LOOK_AGAIN_S)


def run(command, directory, both=False, first=None, say=lambda text: print(text, file=sys.stderr, flush=True)):
    environment = dict(os.environ)
    if environment.get("MICROIDE_PLACE_HELD"):
        return subprocess.call(command)
    directory.mkdir(parents=True, exist_ok=True)
    what = " ".join([pathlib.Path(command[0]).name, *command[1:]])[:100]
    held = take([Lock(directory, first)], 1, what, say) if first else []
    gate = Lock(directory, "gate")
    take([gate], 1, what, say)
    places = [Lock(directory, name) for name in PLACES]
    held += take(places, len(PLACES) if both else 1, what, say)
    gate.free()
    cores = os.cpu_count() or 2
    environment.setdefault("MICROIDE_BUILD_JOBS", str(cores if both else max(1, cores // len(PLACES))))
    environment["MICROIDE_PLACE_HELD"] = "1"
    try:
        child = subprocess.Popen(command, env=environment)
        if threading.current_thread() is threading.main_thread():
            for number in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
                signal.signal(number, lambda received, _frame: child.send_signal(received))
        status = child.wait()
    finally:
        for lock in held:
            lock.free()
    return status if status >= 0 else 128 - status


def selftest():
    def until(condition):
        while not condition():
            time.sleep(0.01)

    class Held:
        """A command in a place, on a thread, that ends when told to."""

        def __init__(self, directory, name, **options):
            self.started, self.end = directory / f"{name}.started", directory / f"{name}.end"
            self.said, self.status = [], None
            script = f'echo "$MICROIDE_BUILD_JOBS" > {self.started}.new; mv {self.started}.new {self.started}; ' \
                     f'while [ ! -e {self.end} ]; do sleep 0.01; done; exit 7'

            def work():
                self.status = run(["sh", "-c", script], directory / "slots", say=self.said.append, **options)

            self.thread = threading.Thread(target=work)
            self.thread.start()

        def finish(self):
            self.end.touch()
            self.thread.join()
            return self.status

    for name in ("MICROIDE_PLACE_HELD", "MICROIDE_BUILD_JOBS"):
        os.environ.pop(name, None)
    cores = os.cpu_count() or 2
    with tempfile.TemporaryDirectory() as temporary:
        directory = pathlib.Path(temporary)
        one, two = Held(directory, "one"), Held(directory, "two")
        until(lambda: one.started.exists() and two.started.exists())
        assert one.started.read_text().strip() == str(max(1, cores // 2)), "a place is half the cores"

        landing = Held(directory, "landing", both=True)
        until(lambda: landing.said)
        assert "place-1: sh -c" in landing.said[0] and "since" in landing.said[0], landing.said
        late = Held(directory, "late")
        until(lambda: late.said)
        assert "gate" in late.said[0], late.said
        assert one.finish() == 7, "the command's status is ours"
        assert not landing.started.exists() and not late.started.exists(), "one free place is not both, and is not the late one's"
        two.finish()
        until(landing.started.exists)
        assert landing.started.read_text().strip() == str(cores), "both places are all the cores"
        assert not late.started.exists(), "nothing runs beside a landing"
        landing.finish()
        until(late.started.exists)
        late.finish()

        phone = Held(directory, "phone", first="emulator")
        until(phone.started.exists)
        second_phone = Held(directory, "second-phone", first="emulator")
        until(lambda: second_phone.said)
        beside = Held(directory, "beside")
        until(beside.started.exists)
        assert not second_phone.started.exists(), "one emulator at a time, and the one waiting holds no place"
        for held in (phone, second_phone, beside):
            held.finish()

        left_running = directory / "left-running"
        run(["sh", "-c", f"sleep 300 & echo $! > {left_running}"], directory / "slots")
        try:
            assert run(["true"], directory / "slots", both=True) == 0, "what a command leaves running holds no place"
        finally:
            os.kill(int(left_running.read_text()), signal.SIGTERM)

        nested = [sys.executable, __file__, "--both", "true"]
        assert run(nested, directory / "slots") == 0, "a nested call does not wait for the place it runs in"
    print("with-place selftest: ok")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--both", action="store_true")
    parser.add_argument("--first", metavar="LOCK")
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    options = parser.parse_args()
    if options.selftest:
        return selftest()
    if not options.command:
        parser.error("no command")
    return run(options.command, default_directory(), options.both, options.first)


if __name__ == "__main__":
    sys.exit(main())
