"""A flow that sets a setting the app does not have changes nothing and goes on:
two did, and one of them passed only because a first start wrote the settings
file anyway."""
import re
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REGISTRY = HERE.parents[1] / "src/workspace/registries/WorkspaceSettingsRegistry.cpp"


def known_settings() -> set[str]:
    return set(re.findall(r'\.id = "([^"]+)"', REGISTRY.read_text()))


def named_settings(source: str) -> set[str]:
    return set(re.findall(r'"set-setting",\s*"([^"]+\.[^"]+)"', source))


class SettingNameTests(unittest.TestCase):
    def test_every_setting_a_flow_sets_is_one_of_the_app(self):
        known = known_settings()
        self.assertGreater(len(known), 50, "the registry is no longer read: update this test")
        named = {(path.name, name) for path in HERE.glob("*.py") if not path.name.startswith("test_")
                 for name in named_settings(path.read_text())}
        self.assertGreater(len(named), 15)
        self.assertEqual(sorted(pair for pair in named if pair[1] not in known), [])


if __name__ == "__main__":
    unittest.main()
