from pathlib import Path
import unittest


SLEEP_CONF = (
    Path(__file__).resolve().parents[2]
    / "runtime/guest/rootfs/usr/lib/systemd/sleep.conf.d/50-brinewell.conf"
)


class SleepConfigTests(unittest.TestCase):
    def test_kernel_sleep_states_are_disabled(self):
        lines = [
            line.strip()
            for line in SLEEP_CONF.read_text(encoding="utf-8").splitlines()
            if line.strip() and not line.strip().startswith("#")
        ]
        self.assertIn("[Sleep]", lines)
        for key in (
            "AllowSuspend=no",
            "AllowHibernation=no",
            "AllowHybridSleep=no",
            "AllowSuspendThenHibernate=no",
        ):
            self.assertIn(key, lines)


if __name__ == "__main__":
    unittest.main()
