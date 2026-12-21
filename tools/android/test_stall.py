import subprocess
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import qa
from device import Failure
from stall import TestEvents, unlocked_within

LOCKED = "Users:\n  UserInfo{0:Owner:c13} running\n    State: RUNNING_LOCKED\n"
UNLOCKED = "Users:\n  UserInfo{0:Owner:c13} running\n    State: RUNNING_UNLOCKED\n"


class Clock:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class ASilentRunFailsWithItsReasonTests(unittest.TestCase):
    def test_no_test_started_is_a_stall_after_the_first_bound(self):
        clock = Clock()
        events = TestEvents(first=180, between=300, clock=clock)
        clock.sleep(179)
        self.assertIsNone(events.stalled())
        clock.sleep(1)
        self.assertEqual(events.stalled(), "no test started in 180 s")

    def test_each_test_event_restarts_the_bound_and_the_reason_names_the_last(self):
        clock = Clock()
        events = TestEvents(first=180, between=300, clock=clock)
        clock.sleep(100)
        events.saw("I/TestRunner( 4242): started: aBellBurstOnTheTerminalIsOneBell(dev.pjimenez.microide.T)")
        events.saw("D/OtherTag( 1): started: not a test event")
        clock.sleep(299)
        self.assertIsNone(events.stalled())
        clock.sleep(1)
        self.assertEqual(events.stalled(),
                         'no test event in 300 s; the last was "started: '
                         'aBellBurstOnTheTerminalIsOneBell(dev.pjimenez.microide.T)"')

    def test_a_user_never_unlocked_after_boot_fails_naming_its_state(self):
        clock = Clock()
        with self.assertRaises(Failure) as raised:
            unlocked_within(lambda: LOCKED, seconds=120, clock=clock, sleep=clock.sleep)
        self.assertIn("not unlocked 120 s after boot (state RUNNING_LOCKED)", str(raised.exception))
        self.assertLessEqual(clock.now - 1000.0, 122)

    def test_an_unlocked_user_passes_at_once(self):
        clock = Clock()
        unlocked_within(lambda: UNLOCKED, seconds=120, clock=clock, sleep=clock.sleep)
        self.assertEqual(clock.now, 1000.0)


class AWatchedRunStopsWhenItGoesSilentTests(unittest.TestCase):
    def run_silent(self, follow, first, between):
        started = time.monotonic()
        with self.assertRaises(Failure) as raised:
            qa.watched(["sleep", "617"], Path.cwd(), None, TestEvents(first=first, between=between), follow)
        self.assertLess(time.monotonic() - started, 30)
        return str(raised.exception)

    def test_a_run_whose_log_shows_no_test_is_stopped(self):
        reason = self.run_silent(["sleep", "600"], first=2, between=60)
        self.assertEqual(reason, "the instrumentation tests stalled: no test started in 2 s")
        leftover = subprocess.run(["pgrep", "-f", "^sleep 617$"], capture_output=True, text=True).stdout
        self.assertEqual(leftover, "")

    def test_a_run_that_goes_quiet_after_a_test_is_stopped_naming_it(self):
        follow = ["sh", "-c", "echo 'I/TestRunner( 7): started: hangs(dev.pjimenez.microide.T)'; exec sleep 600"]
        reason = self.run_silent(follow, first=60, between=2)
        self.assertEqual(reason, 'the instrumentation tests stalled: no test event in 2 s; '
                                 'the last was "started: hangs(dev.pjimenez.microide.T)"')


if __name__ == "__main__":
    unittest.main()
