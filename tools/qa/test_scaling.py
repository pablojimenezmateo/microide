"""The scaling probes: what they send is something the app has."""
import re
import tempfile
import unittest
from pathlib import Path

import scaling as sc

REGISTRY = Path(__file__).resolve().parents[2] / "src/workspace/registries/WorkspaceCommandRegistry.cpp"


def _commands() -> set[str]:
    names = set(re.findall(r'ActionSpec\{ActionId::\w+,\s*"([^"]+)"', REGISTRY.read_text()))
    assert len(names) > 100, "the command registry's table was not read"
    return names


class _App:
    """Answers every line as accepted and keeps it; shows the compare the probe waits for."""

    def __init__(self) -> None:
        self.lines: list[str] = []
        self.right = ""

    def send_line(self, line, timeout=15.0, record=True):
        assert record is False, f"a probe's own line is not the run's action: {line}"
        self.lines.append(line)
        if line.startswith("compare-files "):
            self.right = line.split('"')[-2] if '"' in line else line.split()[-1]
        return {"ok": True}

    def query(self, verb, args=None):
        return {"rightPath": self.right, "rows": [1, 2]}

    def key(self, chord) -> None:
        self.lines.append("key " + chord)

    def type(self, text) -> None:
        self.lines.append("type " + text)

    def settle_quiet(self, most=0.0) -> None:
        pass


class ProbeCommandTests(unittest.TestCase):
    def run_probe(self, probe: sc.Probe) -> _App:
        app = _App()
        with tempfile.TemporaryDirectory() as root:
            self.assertTrue(probe.setup(app, Path(root), 4), probe.name)
            probe.operation(app)
            probe.teardown(app)
        return app

    def test_every_line_a_probe_sends_is_a_command_the_app_has(self) -> None:
        # Soak 8ebbb35380a7: `close-tab` is no command, so no teardown closed a tab.
        commands = _commands()
        self.assertNotIn("close-tab", commands)
        for probe in sc.PROBES:
            for line in self.run_probe(probe).lines:
                self.assertIn(line.split()[0], commands, f"{probe.name} sends {line!r}")

    def test_a_probe_closes_every_tab_it_opened(self) -> None:
        for probe in sc.PROBES:
            lines = self.run_probe(probe).lines
            opened = sum(line.startswith(("open ", "compare-files ")) for line in lines)
            closed = lines.count(sc.CLOSE_TAB)
            self.assertGreaterEqual(closed, opened, f"{probe.name}: {opened} opened, {closed} closed")

    def test_the_find_widget_is_dismissed_before_the_tab_closes(self) -> None:
        search = next(probe for probe in sc.PROBES if probe.name == "search-matches")
        lines = self.run_probe(search).lines
        self.assertLess(lines.index(sc.DISMISS), lines.index(sc.CLOSE_TAB))
        self.assertGreater(lines.index(sc.DISMISS), lines.index("search alpha"))


if __name__ == "__main__":
    unittest.main()
