"""The per-thread cost between two /proc samples: which thread was busy."""
import os
import unittest

import thread_cost


class IdleCostTests(unittest.TestCase):
    def test_the_busiest_thread_is_named_with_its_rate(self) -> None:
        before = "10 1000000 5 microide\n11 2000000 7 mirror-sync\nrss 1000\n"
        after = "10 1000000 105 microide\n11 52000000 1407 mirror-sync\nrss 2000\n"
        cost = thread_cost.IdleCost(before, after, 2.0)
        self.assertEqual(cost.top[0][0], "mirror-sync")
        self.assertAlmostEqual(cost.top[0][1][1], 700.0)
        self.assertAlmostEqual(cost.wakeups, 750.0)
        self.assertEqual(cost.rss, 2000)
        self.assertIn("mirror-sync 700.0/s", str(cost))

    def test_a_thread_born_in_the_window_counts_from_zero(self) -> None:
        cost = thread_cost.IdleCost("10 0 0 microide\nrss 1\n", "10 0 0 microide\n12 10000000 40 task-pool\nrss 1\n", 1.0)
        self.assertEqual(cost.top[0][0], "task-pool")
        self.assertAlmostEqual(cost.top[0][1][1], 40.0)

    def test_the_render_threads_fold_into_one_entry(self) -> None:
        after = "20 0 30 llvmpipe-0\n21 0 50 llvmpipe-1\nrss 1\n"
        cost = thread_cost.IdleCost("rss 1\n", after, 1.0)
        self.assertEqual([name for name, _ in cost.top], ["llvmpipe-*"])
        self.assertAlmostEqual(cost.render_wakeups, 80.0)

    def test_a_live_process_samples_as_its_threads(self) -> None:
        threads, rss = thread_cost.parse_sample(thread_cost.local_sample(os.getpid()))
        self.assertIn(str(os.getpid()), threads)
        self.assertGreater(rss, 0)

    def test_a_process_that_is_gone_samples_as_nothing(self) -> None:
        cost = thread_cost.IdleCost("", "", 1.0)
        self.assertEqual((cost.top, cost.wakeups), ([], 0.0))

    def test_the_drivers_stall_watchdog_is_not_the_apps_wakeups(self):
        cost = thread_cost.IdleCost("10 0 0 microide\n11 0 0 stall-watchdog\nrss 1\n",
                                    "10 0 3 microide\n11 0 20 stall-watchdog\nrss 1\n", 2.0)
        self.assertEqual((cost.wakeups, cost.app_wakeups), (11.5, 1.5))
        without = thread_cost.IdleCost("10 0 0 microide\nrss 1\n", "10 0 3 microide\nrss 1\n", 2.0)
        self.assertEqual(without.app_wakeups, 1.5)


if __name__ == "__main__":
    unittest.main()
