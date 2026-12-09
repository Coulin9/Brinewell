import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch


SCRIPTS = Path(__file__).resolve().parents[2] / "runtime/guest/rootfs/usr/lib/brinewell"
loader = importlib.machinery.SourceFileLoader("title_defaults", str(SCRIPTS / "steam-title-defaults"))
spec = importlib.util.spec_from_loader(loader.name, loader)
title_defaults = importlib.util.module_from_spec(spec)
with patch.object(sys, "path", [str(SCRIPTS), *sys.path]):
    loader.exec_module(title_defaults)
    import brinewell_vdf as vdf

TOOL = "proton-experimental-arm64"


def _config(entries):
    lines = ['"InstallConfigStore"', '{', '\t"Software"', '\t{', '\t\t"Valve"',
             '\t\t{', '\t\t\t"Steam"', '\t\t\t{', '\t\t\t\t"CompatToolMapping"',
             '\t\t\t\t{']
    for appid, fields in entries:
        lines.append(f'\t\t\t\t\t"{appid}"')
        lines.append('\t\t\t\t\t{')
        for key, value in fields.items():
            lines.append(f'\t\t\t\t\t\t"{key}"\t\t"{value}"')
        lines.append('\t\t\t\t\t}')
    lines += ['\t\t\t\t}', '\t\t\t}', '\t\t}', '\t}', '}', '']
    return "\n".join(lines)


def _localconfig():
    return ('"UserLocalConfigStore"\n{\n\t"Software"\n\t{\n\t\t"Valve"\n\t\t{\n'
            '\t\t\t"Steam"\n\t\t\t{\n\t\t\t}\n\t\t}\n\t}\n}\n')


def _rules(games):
    return json.dumps({"v": 1, "games": games})


class PackagedRulesTests(unittest.TestCase):
    def test_packaged_rules_load(self):
        rules = title_defaults.load_rules(title_defaults.RULES_PATH)
        self.assertEqual(rules["2054970"][2], None)
        self.assertIn("VKD3D_FEATURE_LEVEL=12_1", rules["2054970"][0])
        self.assertIn("shaderImageInt64Atomics", rules["2054970"][1])
        for appid in ("2358720", "3132990"):
            self.assertEqual(rules[appid], ((), (), TOOL))

    def test_rules_validation_rejects_malformed(self):
        cases = {
            "unknown key": {"env": ["A=1"], "vulkan_features": [], "other": 1},
            "env without features": {"env": ["A=1"]},
            "features without env": {"vulkan_features": ["x"]},
            "features without env (with tool)": {"vulkan_features": ["x"], "compat_tool": TOOL},
            "empty tool": {"compat_tool": ""},
            "bad tool name": {"compat_tool": "bad tool!"},
            "non-string tool": {"compat_tool": 7},
            "empty env": {"env": [], "vulkan_features": ["x"]},
        }
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rules.json"
            for name, entry in cases.items():
                path.write_text(_rules({"123": entry}))
                with self.subTest(name), self.assertRaises(ValueError):
                    title_defaults.load_rules(path)

    def test_compat_tool_and_env_may_combine(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rules.json"
            path.write_text(_rules({"123": {"env": ["A=1"], "vulkan_features": ["x"],
                                            "compat_tool": TOOL}}))
            rules = title_defaults.load_rules(path)
            self.assertEqual(rules["123"], (("A=1",), ("x",), TOOL))


class CompatToolTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name).resolve()
        self.steam = self.home / ".local/share/Steam"
        (self.steam / "config").mkdir(parents=True)
        self.config = self.steam / "config/config.vdf"
        self.marker = self.home / ".config/brinewell/title-defaults.json"
        self.rules_file = self.home / "game-rules.json"
        self.rules_file.write_text(_rules({"123": {"compat_tool": TOOL}}))
        self.addCleanup(patch.stopall)
        patch.object(title_defaults, "RULES_PATH", self.rules_file).start()

    def _run(self):
        with patch.dict(os.environ, {"HOME": str(self.home),
                                     "XDG_RUNTIME_DIR": str(self.home / "xdg")}):
            title_defaults.main()

    def _mapping(self):
        return vdf.mappings(self.config.read_text())

    def _markers(self):
        return json.loads(self.marker.read_text()).get("compat_tools", {})

    def test_applied_when_absent(self):
        self.config.write_text(_config([("999", {"name": "proton_11", "config": "",
                                                  "priority": "250"})]))
        self._run()
        mapping = self._mapping()
        self.assertEqual(mapping["123"], {"name": TOOL, "config": "", "priority": "250"})
        self.assertEqual(mapping["999"]["name"], "proton_11")
        self.assertEqual(self._markers()["123"], {"last": TOOL, "active": True})

    def test_idempotent(self):
        self.config.write_text(_config([]))
        self._run()
        first = self.config.read_text()
        self._run()
        self.assertEqual(self.config.read_text(), first)
        self.assertEqual(self._markers()["123"], {"last": TOOL, "active": True})

    def test_preexisting_user_mapping_respected(self):
        self.config.write_text(_config([("123", {"name": "proton_11", "config": "",
                                                  "priority": "250"})]))
        self._run()
        self.assertEqual(self._mapping()["123"]["name"], "proton_11")
        self.assertNotIn("last", self._markers().get("123", {}))

    def test_adopt_same_tool_then_user_switch_wins(self):
        self.config.write_text(_config([("123", {"name": TOOL, "config": "",
                                                  "priority": "250"})]))
        self._run()
        self.assertEqual(self._markers()["123"], {"last": TOOL, "active": True})
        text = self.config.read_text()
        self.config.write_text(text.replace(TOOL, "proton_11"))
        self._run()
        self.assertEqual(self._mapping()["123"]["name"], "proton_11")
        self.assertTrue(self._markers()["123"]["user"])
        self._run()
        self.assertEqual(self._mapping()["123"]["name"], "proton_11")

    def test_user_removal_wins(self):
        self.config.write_text(_config([]))
        self._run()
        self.assertIn("123", self._mapping())
        self.config.write_text(_config([]))
        self._run()
        self.assertNotIn("123", self._mapping())
        self.assertTrue(self._markers()["123"]["user"])

    def test_profile_env_override_preserves_compat_tool(self):
        self.rules_file.write_text(_rules({"3132990": {"compat_tool": TOOL}}))
        self.config.write_text(_config([]))
        profiles = self.home / "xdg/brinewell"
        profiles.mkdir(parents=True)
        (profiles / "game-profiles.json").write_text(json.dumps(
            {"games": {"3132990": {"env": "TEST_WORD=1"}}}))
        account = self.steam / "userdata/777/config"
        account.mkdir(parents=True)
        (account / "localconfig.vdf").write_text(_localconfig())
        with patch.object(title_defaults, "device_backs", lambda needs: True):
            self._run()
        # The packaged tool survives the profile's env override...
        self.assertEqual(self._mapping()["3132990"]["name"], TOOL)
        self.assertEqual(self._markers()["3132990"], {"last": TOOL, "active": True})
        # ...and the profile's env words are still applied as launch options.
        values, _ = title_defaults.vdf_entries((account / "localconfig.vdf").read_text())
        stored = values.get(("userlocalconfigstore", "software", "valve", "steam",
                             "apps", "3132990", "launchoptions"))
        self.assertEqual(stored[0], "TEST_WORD=1 %command%")

    def test_missing_config_vdf_skipped(self):
        self._run()
        self.assertFalse(self.config.exists())
        self.assertEqual(self._markers(), {})

    def test_launch_options_behavior_preserved(self):
        self.rules_file.write_text(_rules({
            "2054970": {"env": ["TEST_WORD=1"], "vulkan_features": ["x"]},
            "123": {"compat_tool": TOOL},
        }))
        self.config.write_text(_config([]))
        account = self.steam / "userdata/777/config"
        account.mkdir(parents=True)
        (account / "localconfig.vdf").write_text(_localconfig())
        with patch.object(title_defaults, "device_backs", lambda needs: True):
            self._run()
        values, _ = title_defaults.vdf_entries((account / "localconfig.vdf").read_text())
        stored = values.get(("userlocalconfigstore", "software", "valve", "steam",
                             "apps", "2054970", "launchoptions"))
        self.assertEqual(stored[0], "TEST_WORD=1 %command%")
        self.assertNotIn(("userlocalconfigstore", "software", "valve", "steam",
                          "apps", "123", "launchoptions"), values)
        self.assertEqual(self._mapping()["123"]["name"], TOOL)


if __name__ == "__main__":
    unittest.main()