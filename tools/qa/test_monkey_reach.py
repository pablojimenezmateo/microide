"""The sources that take the monkey into code no run reached (soak coverage,
build/soak/code-coverage.md): the files they seed are what they say, and every
line and key they send is one the app has."""
from __future__ import annotations

import random
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import monkey as mk  # noqa: E402
import monkey_model as mm  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
REGISTRY = REPO / "src/workspace/registries/WorkspaceCommandRegistry.cpp"


def _commands() -> set[str]:
    names = set(re.findall(r'ActionSpec\{ActionId::\w+,\s*"([^"]+)"', REGISTRY.read_text()))
    assert len(names) > 100, "the command registry's table was not read"
    return names


class _App:
    def __init__(self, panel: list[int] | None = None) -> None:
        self.sent: list[tuple[str, object]] = []
        self.work = Path(tempfile.mkdtemp(prefix="reach-work-"))
        self.actions: list[dict] = []
        self.last_ui = None
        self.last_ui_actions = -1
        self.wayland = False
        self.panel = panel

    def ui(self):
        return {"focus": "panel", "panel": {"visible": True, "content": "terminal"}, "elements": [],
                "surfaces": {"bottomPanel": self.panel}}

    def record_external(self, row) -> None:
        self.sent.append(("external", row))

    def send_line(self, line, timeout=15.0, record=True):
        self.sent.append(("line", line))
        return {"ok": True}

    def key(self, chord) -> None:
        self.sent.append(("key", chord))

    def type(self, text) -> None:
        self.sent.append(("type", text))

    def move(self, x, y) -> None:
        self.sent.append(("pointer", (x, y)))

    def click(self, x, y, button=1, **_) -> None:
        self.sent.append(("pointer", (x, y)))

    def drag(self, x0, y0, x1, y1, steps=8, **_) -> None:
        self.sent += [("pointer", (x0, y0)), ("pointer", (x1, y1))]

    def wheel(self, x, y, notches, modifiers=()) -> None:
        self.sent.append(("pointer", (x, y)))

    def settle_quiet(self, most=0.0) -> None:
        pass


def _monkey(seed: int, project: Path | None, panel: list[int] | None = None) -> mk.Monkey:
    monkey = mk.Monkey.__new__(mk.Monkey)
    monkey.app = _App(panel)
    monkey.rng = random.Random(seed)
    monkey.project = project
    monkey.world = project
    monkey.host_journal = None
    monkey.profile = "plugins"
    monkey.counter = 0
    monkey.state = "s"
    monkey.coverage = mm.Coverage()
    monkey.files = ["README.md"]
    monkey.weird = []
    monkey._content_ready = False
    monkey._plugin_files_ready = False
    monkey._plugin_commands = ["qa.api.ping"]
    monkey._command_follow_up = None
    monkey._commands = ["notes-remind"]
    return monkey


class SeededFilesTests(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.project = Path(scratch.name)

    def test_the_content_folder_holds_every_file_the_source_opens(self) -> None:
        mk.apply_external(self.project, "qa-content", "", 1)
        root = self.project / mk.CONTENT_DIR
        for name in mk.CONTENT_OPENABLE:
            self.assertTrue((root / name).is_file(), name)
        self.assertIn("root = true", (root / ".editorconfig").read_text())
        self.assertNotIn("root =", (root / "sub" / ".editorconfig").read_text())

    def test_seeding_again_keeps_what_the_run_wrote(self) -> None:
        mk.apply_external(self.project, "qa-content", "", 1)
        edited = self.project / mk.CONTENT_DIR / "ec-2.txt"
        edited.write_text("the run's own text\n")
        mk.apply_external(self.project, "qa-content", "", 2)
        mk.apply_external(self.project, "plugin-files", "", 3)
        (self.project / "notes.qaapi").write_text("typed\n")
        mk.apply_external(self.project, "plugin-files", "", 4)
        self.assertEqual(edited.read_text(), "the run's own text\n")
        self.assertEqual((self.project / "notes.qaapi").read_text(), "typed\n")

    def test_every_editorconfig_section_form_is_there(self) -> None:
        sections = re.findall(r"^\[(.+)\]$", mk.EDITORCONFIG + mk.EDITORCONFIG_NESTED, re.MULTILINE)
        for form, what in ((r"\{\w+,", "a brace list"), (r"\{\d+\.\.\d+\}", "a numeric range"),
                           (r"\{0\d\.\.", "a range with leading zeros"), (r"\{-\d", "a range below zero"),
                           (r"\[!", "a negated class"), (r"\*\*", "a double star"), (r"\{[^}]*\{", "nested braces")):
            self.assertTrue(any(re.search(form, section) for section in sections), f"{what} in {sections}")

    def test_the_seeded_names_meet_the_sections_written_for_them(self) -> None:
        names = {Path(name).name for name in mk.CONTENT_OPENABLE}
        self.assertLessEqual({"ec-tabs.txt", "ec-2.txt", "ec-09.txt", "ec-0.txt", "ec-bad.txt", "Makefile"}, names)

    def test_every_plugin_file_is_claimed_by_a_plugin_of_the_profile(self) -> None:
        plugins = mk.PROFILE_PLUGINS["plugins"]
        claimed = {".cpp"}
        for plugin in plugins:
            source = REPO / "plugins" / plugin
            if not source.is_dir():
                source = REPO / "tools" / "qa" / "plugins" / plugin
            self.assertTrue(source.is_dir(), f"no plugin {plugin}")
            claimed |= {"." + match for lua in source.rglob("*.lua")
                        for match in re.findall(r'"\.?(qa[a-z]+)"', lua.read_text())}
        for name in mk.PLUGIN_FILES:
            self.assertIn(Path(name).suffix, claimed, name)

    def test_the_snippet_prefixes_are_the_plugins(self) -> None:
        source = (REPO / "tools/qa/plugins/qa-snippets/init.lua").read_text()
        self.assertIn("qa-snippets", mk.PROFILE_PLUGINS["plugins"])
        known = [prefix for prefix in mk.SNIPPET_PREFIXES if f'"{prefix}"' in source or f'"{prefix}call"' in source]
        self.assertEqual(len(known), len(mk.SNIPPET_PREFIXES) - 1, "every prefix but the one no snippet has")
        self.assertIn(mk.SNIPPET_FILE, mk.PLUGIN_FILES)


class ReachSourceTests(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.project = Path(scratch.name)
        self.commands = _commands()

    def lines(self, monkey: mk.Monkey) -> list[str]:
        return [str(what) for kind, what in monkey.app.sent if kind == "line"]

    def expect_known_lines(self, monkey: mk.Monkey, context: str) -> None:
        for line in self.lines(monkey):
            self.assertIn(line.split()[0], self.commands, f"{context}: {line!r}")

    def test_the_first_content_action_seeds_the_folder_as_a_recorded_step(self) -> None:
        monkey = _monkey(1, self.project)
        monkey.content_action()
        self.assertEqual(monkey.app.sent[:3], [("external", {"external": "qa-content", "target": "", "counter": 1}),
                                               ("external", {"external": "user-themes", "target": "", "counter": 2}),
                                               ("line", "theme-reload")])
        monkey.content_action()
        self.assertEqual(sum(kind == "external" for kind, _ in monkey.app.sent), 2, "seeded once a run")

    def test_a_replay_seeds_what_the_run_seeded(self) -> None:
        monkey = _monkey(1, self.project)
        for op in ("qa-content", "plugin-files", "user-themes"):
            monkey.replay_external({"external": op, "target": "", "counter": 1})
        self.assertTrue((self.project / mk.CONTENT_DIR / mk.MARKDOWN_FILE).is_file())
        self.assertTrue((self.project / mk.SNIPPET_FILE).is_file())
        content = self.project / mk.CONTENT_DIR
        named = re.findall(r"!\[[^\]]*\]\(([^) ]+)", mk.MARKDOWN_BLOCKS)
        self.assertEqual({name: (content / name).is_file() for name in named if "://" not in name},
                         {"missing.png": False, "picture.png": True, "sub/wide.png": True, "cut-short.png": True,
                          "header-only.png": True, "huge.png": True, "ec-tabs.txt": True},
                         "every picture the markdown file names is seeded, but the one that is to be missing")
        whole = (content / "picture.png").read_bytes()
        self.assertEqual(whole, mk.png_bytes(320, 120))
        self.assertEqual((content / "cut-short.png").read_bytes(), whole[:len(whole) // 2])
        self.assertEqual(len((content / "header-only.png").read_bytes()), 33, "the signature and the header chunk")
        themes = monkey.app.work / "config" / "microide" / "themes"
        self.assertEqual(sorted(path.stem for path in themes.glob("*.theme")), sorted(mk.USER_THEMES))

    def test_the_user_themes_are_one_that_passes_and_three_that_do_not(self) -> None:
        folder = self.project / "themes"
        mk.seed_user_themes(folder)
        bundled = (REPO / "assets/themes/dark-contrast.theme").read_text()
        self.assertEqual((folder / "qa-fine.theme").read_text(), bundled)
        low = [line for line in (folder / "qa-low.theme").read_text().splitlines() if not line.startswith("#")]
        self.assertEqual(set(re.findall(r"#[0-9a-f]{6,8}", "\n".join(low))), {"#7f7f7f"})
        self.assertLess(len((folder / "qa-half.theme").read_text()), len(bundled) / 2)

    def test_a_content_action_opens_a_seeded_file_and_sends_commands_the_app_has(self) -> None:
        followed = set()
        for seed in range(200):
            monkey = _monkey(seed, self.project)
            key = monkey.content_action()
            lines = [line for line in self.lines(monkey) if line != "theme-reload"]
            if key.startswith("content:theme:"):
                followed.add("theme")
                continue
            opened = lines[0].split(" ", 1)[1].strip('"')
            self.assertTrue(Path(opened).is_file(), opened)
            self.expect_known_lines(monkey, f"seed {seed}")
            followed.add(key.rsplit(":", 1)[-1])
        self.assertLessEqual({"save", "markdown-view-toggle", "toggle-task", "format-document", "theme"}, followed)

    def test_a_snippet_session_starts_in_the_seeded_file_and_walks_with_keys(self) -> None:
        kinds = set()
        for seed in range(300):
            monkey = _monkey(seed, self.project)
            first = monkey.snippet_action()
            self.assertEqual(monkey.app.sent[0][0], "external", "the files are seeded before the first session")
            self.assertTrue(first.startswith(("snippet:expand-", "snippet:list")), first)
            self.assertIn(mk.SNIPPET_FILE, self.lines(monkey)[0])
            for _ in range(6):
                kinds.add(monkey.snippet_action())
            self.expect_known_lines(monkey, f"seed {seed}")
        self.assertLessEqual({f"snippet:{name}" for name in mk.SNIPPET_STEPS}, kinds, "every step is reachable")

    def test_a_plugin_action_puts_a_plugins_file_in_front_first(self) -> None:
        monkey = _monkey(3, self.project)
        key = monkey.plugin_action()
        self.assertTrue(key.startswith("plugin:open-"), key)
        self.assertEqual(monkey.app.sent[0][1], {"external": "plugin-files", "target": "", "counter": 1})
        self.assertTrue((self.project / "notes.qaapi").is_file())
        opened = self.lines(monkey)[0].split(" ", 1)[1].strip('"')
        self.assertIn(str(Path(opened).relative_to(self.project)), mk.PLUGIN_FILES)

    def test_a_scripted_servers_file_is_asked_for_a_workspace_edit(self) -> None:
        asked = set()
        for seed in range(300):
            monkey = _monkey(seed, self.project)
            key = monkey.plugin_action()
            if key.startswith("plugin:qalsp-"):
                asked.add(key)
                lines = self.lines(monkey)
                self.assertTrue(lines[0].endswith('.qalsp"') or lines[0].endswith(".qalsp"), lines[0])
                self.assertEqual(lines[1], "goto 2:6")
            self.expect_known_lines(monkey, f"seed {seed}")
        self.assertLessEqual({"plugin:qalsp-rename-symbol", "plugin:qalsp-code-actions"}, asked)

    def test_a_reminder_is_asked_for_with_a_note_in_front(self) -> None:
        whens = set()
        for seed in range(400):
            monkey = _monkey(seed, self.project)
            monkey.command_action()
            monkey.command_action()
            first, second = self.lines(monkey)
            self.assertEqual(first, "quick-note")
            self.assertTrue(second.startswith("notes-remind"), second)
            whens.add(second[len("notes-remind"):].strip())
        self.assertEqual(whens, set(mk.REMINDER_WHENS))

    def test_a_reminder_set_is_followed_by_the_clock_moved_to_it(self) -> None:
        monkey = _monkey(3, self.project)
        ran: list[str] = []
        monkey.step_index = 5
        monkey.reminder_clock = type("Clock", (), {"run": lambda self: ran.append("run") or [("state", "late")]})()
        monkey._report = lambda label, found: ran.append((label, found))
        keys = [monkey.command_action() for _ in range(3)]
        self.assertEqual(keys[1:], ["cmd:notes-remind", "cmd:note-clock"])
        self.assertEqual(monkey.app.sent[-1], ("external", {"external": "note-clock"}))
        self.assertEqual(ran, ["run", ("the note clock moved at step 5", [("state", "late")])])
        self.assertIsNone(monkey._command_follow_up)
        monkey.replay_external({"external": "note-clock"})
        self.assertEqual(ran[-1], ("the note clock moved (replayed)", [("state", "late")]))

    def test_a_program_holding_the_mouse_gets_the_pointer_inside_the_terminal(self) -> None:
        panel = [0, 500, 1000, 300]
        modes = set()
        for seed in range(200):
            monkey = _monkey(seed, self.project, panel)
            key = monkey._terminal_mouse()
            modes.add(key.rsplit("-", 1)[-1])
            typed = [str(what) for kind, what in monkey.app.sent if kind == "type"]
            self.assertEqual(len(typed), 1)
            on = re.search(r"\\033\[\?([\d;]+)h", typed[0]).group(1).split(";")
            off = re.findall(r"\\033\[\?(\d+)l", typed[0])
            self.assertEqual(on, off, f"every mode asked for is given back: {typed[0]!r}")
            for kind, at in monkey.app.sent:
                if kind == "pointer":
                    self.assertTrue(panel[0] <= at[0] < panel[0] + panel[2] and panel[1] <= at[1] < panel[1] + panel[3], at)
        self.assertEqual(modes, set(mk.TERMINAL_MOUSE_MODES))

    def test_with_no_terminal_shown_the_pointer_is_left_alone(self) -> None:
        monkey = _monkey(1, self.project, None)
        monkey._terminal_mouse()
        self.assertFalse(any(kind == "pointer" for kind, _ in monkey.app.sent))

    def test_the_screen_lines_are_shell_a_terminal_takes(self) -> None:
        for line in mk.TERMINAL_SCREEN:
            checked = subprocess.run(["bash", "-n", "-c", line], capture_output=True, text=True)
            self.assertEqual(checked.returncode, 0, f"{line!r}: {checked.stderr}")
            self.assertIn(line + "\n", mk.TERMINAL_LINES)
        typed = "".join(mk.TERMINAL_SCREEN)
        for form in ("\\033[>1u", "\\033[?u", "\\033[=5;1u", "\\033[=2;2u", "\\033[=1;3u", "\\033[<u", "\\033[<20u"):
            self.assertIn(form, typed, "every form of the kitty keyboard protocol is typed")

    def test_every_source_a_profile_weighs_is_one_the_monkey_has(self) -> None:
        names = set(re.findall(r'"(\w+)": self\.\w+_action', Path(mk.__file__).read_text()))
        for profile, weights in mk.PROFILES.items():
            self.assertLessEqual(set(weights), names, profile)
        self.assertIn("content", mk.PROFILES["default"])
        self.assertIn("snippet", mk.PROFILES["plugins"])


if __name__ == "__main__":
    unittest.main()
