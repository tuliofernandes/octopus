import sys
import unittest

from process_harness import ProcessGroup


class HarnessTest(unittest.TestCase):
    def test_timeout_reaps_child(self):
        with ProcessGroup() as group:
            child = group.spawn([sys.executable, "-c", "import time; time.sleep(30)"])
            with self.assertRaisesRegex(TimeoutError, "condition"):
                group.wait_for(child, lambda: False, timeout=0.1)
        self.assertIsNotNone(child.poll())

    def test_early_exit_exposes_stderr(self):
        with ProcessGroup() as group:
            child = group.spawn([sys.executable, "-c", "raise SystemExit('known failure')"])
            with self.assertRaisesRegex(RuntimeError, "known failure"):
                group.wait_for(child, lambda: False, timeout=3)


if __name__ == "__main__":
    unittest.main()
