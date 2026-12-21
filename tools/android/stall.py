"""Bounds that turn a silent device run into a failure that says why.

A run of the instrumentation tests once sat 13 hours on an emulator whose user was
never unlocked ("user not unlocked" in logcat): no test started and nothing failed.
UnlockedWithin bounds the time from boot to an unlocked user; TestEvents bounds the
time to the first test and between two test events, read from TestRunner's logcat
lines.
"""

import re
import time

from device import Failure

FIRST_TEST_SECONDS = 180
BETWEEN_EVENTS_SECONDS = 300
UNLOCK_SECONDS = 120

TEST_EVENT = re.compile(r"TestRunner\s*(?:\(\s*\d+\))?:\s*(run started|run finished|started|finished|failed): ?(.*)")
UNLOCKED = re.compile(r"UserInfo\{0:.*?\}.*?State: RUNNING_UNLOCKED", re.S)


def unlocked_within(read_users, seconds=UNLOCK_SECONDS, clock=time.monotonic, sleep=time.sleep):
    deadline = clock() + seconds
    while True:
        users = read_users()
        if UNLOCKED.search(users):
            return
        if clock() >= deadline:
            state = re.search(r"UserInfo\{0:.*?\}.*?State: (\w+)", users, re.S)
            raise Failure(f"the device's user was not unlocked {seconds} s after boot (state "
                          f"{state.group(1) if state else 'unknown'}); a lock screen credential left on the AVD "
                          "keeps its storage locked, and no test can start")
        sleep(2)


class TestEvents:
    def __init__(self, first=FIRST_TEST_SECONDS, between=BETWEEN_EVENTS_SECONDS, clock=time.monotonic):
        self.first = first
        self.between = between
        self.clock = clock
        self.since = clock()
        self.last = None

    def saw(self, line):
        event = TEST_EVENT.search(line)
        if event:
            self.last = f"{event.group(1)}: {event.group(2).strip()}".strip()
            self.since = self.clock()

    def stalled(self):
        waited = self.clock() - self.since
        if self.last is None and waited >= self.first:
            return f"no test started in {self.first} s"
        if self.last is not None and waited >= self.between:
            return f"no test event in {self.between} s; the last was \"{self.last}\""
        return None
