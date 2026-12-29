import configparser
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[2]
DROP_IN = ROOT / "runtime/guest/rootfs/usr/lib/systemd/user/steam.service.d/50-brinewell.conf"


def seconds(value):
    if value == "infinity":
        return float("inf")
    match = re.fullmatch(r"(\d+(?:\.\d+)?)\s*(s|min|m|h)?", value)
    if not match:
        raise ValueError(f"Unsupported systemd timeout: {value!r}")
    amount, unit = match.groups()
    return float(amount) * {None: 1, "s": 1, "min": 60, "m": 60, "h": 3600}[unit]


class SteamServiceTests(unittest.TestCase):
    def test_slow_bootstrap_does_not_extend_shutdown(self):
        unit = configparser.ConfigParser(strict=False, interpolation=None, delimiters=("=",))
        unit.optionxform = str
        unit.read_string(DROP_IN.read_text(encoding="utf-8"))
        service = unit["Service"]
        self.assertGreaterEqual(seconds(service["TimeoutStartSec"]), 600)
        stop = seconds(service["TimeoutStopSec"])
        self.assertGreaterEqual(stop, 1)
        self.assertLessEqual(stop, 20)


if __name__ == "__main__":
    unittest.main()
