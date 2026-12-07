import os
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
SYSTEMD = ROOT / "runtime/guest/rootfs/usr/lib/systemd/system"


class GuestFstrimUnitTest(unittest.TestCase):
    def test_fstrim_service_and_timer_installed_and_enabled(self):
        service = SYSTEMD / "brinewell-fstrim.service"
        timer = SYSTEMD / "brinewell-fstrim.timer"
        wants = SYSTEMD / "timers.target.wants/brinewell-fstrim.timer"

        self.assertTrue(service.is_file())
        self.assertTrue(timer.is_file())
        self.assertTrue(wants.is_symlink())
        self.assertEqual(os.readlink(wants), "../brinewell-fstrim.timer")

        service_text = service.read_text()
        self.assertIn("ExecStart=-/usr/bin/fstrim -v /home", service_text)
        self.assertIn("ExecStart=-/usr/bin/fstrim -v /var", service_text)
        self.assertIn("IOSchedulingClass=idle", service_text)
        # libkrun arm64 does not advertise SMBIOS/DMI virtualization flags to systemd-detect-virt.
        self.assertNotIn("ConditionVirtualization=", service_text)

        timer_text = timer.read_text()
        self.assertIn("OnBootSec=", timer_text)
        self.assertIn("OnUnitActiveSec=", timer_text)
        self.assertIn("WantedBy=timers.target", timer_text)


if __name__ == "__main__":
    unittest.main()
