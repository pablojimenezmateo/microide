"""Two scenario threads never open or close a display at the same moment."""
import threading
import time
import unittest

import xtest


class _OneAtATime:
    """Stands in for libX11: counts the threads inside XOpenDisplay/XCloseDisplay."""

    def __init__(self):
        self.inside = 0
        self.most = 0
        self._guard = threading.Lock()

    def _enter(self):
        with self._guard:
            self.inside += 1
            self.most = max(self.most, self.inside)
        time.sleep(0.02)
        with self._guard:
            self.inside -= 1

    def XOpenDisplay(self, name):
        self._enter()
        return 1

    def XCloseDisplay(self, display):
        self._enter()


class DisplayLifetimeTests(unittest.TestCase):
    def setUp(self):
        self._saved = (xtest._x11, xtest._xtst)
        self.x11 = _OneAtATime()
        xtest._x11, xtest._xtst = self.x11, object()

    def tearDown(self):
        xtest._x11, xtest._xtst = self._saved

    def test_displays_are_opened_and_closed_one_at_a_time(self):
        def lifetime():
            for _ in range(3):
                display = xtest.XTest(":99")
                self.assertTrue(display.available())
                display.close()
        threads = [threading.Thread(target=lifetime) for _ in range(4)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(self.x11.most, 1)

    def test_a_closed_display_is_not_closed_again(self):
        display = xtest.XTest(":99")
        display.close()
        display.close()
        self.assertFalse(display.available())


if __name__ == "__main__":
    unittest.main()
