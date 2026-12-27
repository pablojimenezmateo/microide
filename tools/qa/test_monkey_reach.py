"""The sources that take the monkey into code no run reached (soak coverage,
build/soak/code-coverage.md): the files they seed are what they say, and every
line and key they send is one the app has."""
from __future__ import annotations

import os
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


class _ShownApp(_App):
    """An app whose ui answer holds the given elements."""

    def __init__(self, elements: list[dict]) -> None:
        super().__init__()
        self.elements = elements
        self.drags: list[tuple[float, float, float, float]] = []

    def ui(self):
        return {**super().ui(), "elements": self.elements}

    def center(self, element):
        x, y, w, h = element["rect"]
        return x + w / 2, y + h / 2

    def current_size(self):
        return 1280, 800

    def drag(self, x0, y0, x1, y1, steps=8, **_) -> None:
        self.drags.append((x0, y0, x1, y1))


def _shown(monkey: mk.Monkey, elements: list[dict]) -> _ShownApp:
    monkey.app = _ShownApp(elements)
    monkey._ui = monkey.app.ui
    monkey._forbidden = lambda element: False
    monkey.host = None
    return monkey.app


class MergeSourceTests(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.project = Path(scratch.name)

    def test_the_merge_set_is_what_a_merge_tool_is_handed(self) -> None:
        for counter in range(1, 9):
            files = mk.merge_set(counter)
            conflicts = 2 + counter % 4
            self.assertEqual(sorted(files), sorted(mk.MERGE_NAMES))
            out = files["out.txt"].splitlines()
            self.assertEqual([out.count("<<<<<<< ours"), out.count("======="), out.count(">>>>>>> theirs")],
                             [conflicts] * 3)
            # The output with every conflict resolved to a side is that side.
            for side, keep in (("local.txt", "ours"), ("remote.txt", "theirs")):
                resolved, taking = [], None
                for line in out:
                    if line == "<<<<<<< ours":
                        taking = "ours"
                    elif line == "=======":
                        taking = "theirs"
                    elif line == ">>>>>>> theirs":
                        taking = None
                    elif taking in (None, keep):
                        resolved.append(line)
                self.assertEqual("\n".join(resolved) + "\n", files[side], (counter, side))
            self.assertNotIn(f"local {counter}.1\n", files["local.txt"], "one side deleted what the other changed")
            self.assertGreater(max(len(line) for line in out), 300, "a line wider than a pane")
            self.assertGreater(len(out), 40, "more rows than a pane shows")
        self.assertNotEqual(mk.merge_set(1), mk.merge_set(5), "the same shape, other text")

    def test_a_merge_is_opened_when_none_is_in_front_and_recorded_first(self) -> None:
        monkey = _monkey(1, self.project)
        monkey.host = None
        self.assertEqual(monkey.merge_action(), "merge:open")
        folder = self.project / mk.MERGE_DIR
        self.assertEqual(monkey.app.sent, [
            ("external", {"external": "merge-set", "target": "", "counter": 1}),
            ("line", "merge " + " ".join(str(folder / name) for name in mk.MERGE_NAMES))])
        self.assertEqual({name: (folder / name).read_text() for name in mk.MERGE_NAMES}, mk.merge_set(1))
        replayed = Path(tempfile.mkdtemp(dir=self.project))
        mk.apply_external(replayed, "merge-set", "", 1)
        self.assertEqual((replayed / mk.MERGE_DIR / "out.txt").read_text(), mk.merge_set(1)["out.txt"])

    def test_with_a_merge_in_front_every_step_is_played_as_written(self) -> None:
        seen: dict[str, list] = {}
        for seed in range(400):
            monkey = _monkey(seed, self.project)
            monkey.host = None
            monkey.state = "f=editor|t=merge"
            seen.setdefault(monkey.merge_action(), monkey.app.sent)
        self.assertEqual(set(seen), {f"merge:{name}" for name in mk.MERGE_STEPS} | {"merge:open"})
        self.assertEqual(seen["merge:take-remote"], [("key", "alt+i")])
        self.assertEqual(seen["merge:type"], [("type", "merged by hand\n")])
        self.assertEqual(seen["merge:mark-with-conflicts-open"], [("line", "merge-mark-resolved"), ("key", "Return")])
        self.assertEqual(seen["merge:resolve-all-and-mark"],
                         [("key", "alt+i"), ("line", "merge-next-unresolved")] * 5 + [("line", "merge-mark-resolved")])
        commands = _commands()
        for name, steps in mk.MERGE_STEPS.items():
            for step in steps:
                how, _, what = step.partition(":")
                self.assertIn(how, ("key", "type", "line"), name)
                if how == "line":
                    self.assertIn(what, commands, f"{name}: the app has no such command")
        self.assertIn("merge", commands)

    def test_without_a_project_it_is_a_command(self) -> None:
        monkey = _monkey(1, None)
        monkey.command_action = lambda: "cmd:stand-in"
        self.assertEqual((monkey.merge_action(), monkey.find_action()), ("cmd:stand-in", "cmd:stand-in"))

    def test_the_sources_are_drawn_where_their_surface_is(self) -> None:
        self.assertGreater(mk.PROFILES["diff"]["merge"], 0)
        self.assertGreater(mk.PROFILES["diff"]["drag"], 0)
        self.assertGreater(mk.PROFILES["editing"]["find"], 0)


class FindSourceTests(unittest.TestCase):
    BUTTONS = [{"kind": "button", "name": f"button:{name}", "rect": [100 + 30 * index, 40, 20, 20]}
               for index, name in enumerate(mk.FIND_BUTTONS)]

    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.project = Path(scratch.name)

    def test_a_closed_widget_is_opened_and_a_needle_typed(self) -> None:
        seen: dict[str, list] = {}
        for seed in range(60):
            monkey = _monkey(seed, self.project)
            _shown(monkey, [{"kind": "button", "name": "button:tab/close", "rect": [0, 0, 10, 10]}])
            seen.setdefault(monkey.find_action(), monkey.app.sent)
        self.assertEqual(set(seen), {"find:open", "find:replace"})
        opened = [entry for entry in seen["find:open"] if entry[0] != "line"]
        self.assertEqual(opened[0], ("key", "ctrl+f"))
        self.assertIn(opened[1][1], mk.FIND_NEEDLES)
        self.assertEqual(len(opened), 2)
        replacing = [entry for entry in seen["find:replace"] if entry[0] != "line"]
        self.assertEqual([entry[0] for entry in replacing], ["key", "type", "key", "type"])
        self.assertEqual((replacing[0], replacing[2]), (("key", "ctrl+h"), ("key", "Tab")))
        lines = [entry[1] for found in seen.values() for entry in found if entry[0] == "line"]
        self.assertTrue(all(line == f"open {self.project / 'README.md'}" for line in lines))

    def test_a_shown_widget_takes_toggles_keys_and_its_buttons(self) -> None:
        seen: dict[str, list] = {}
        for seed in range(600):
            monkey = _monkey(seed, self.project)
            _shown(monkey, self.BUTTONS + [{"kind": "button", "name": "button:tab/close", "rect": [0, 0, 10, 10]},
                                           {"kind": "field", "name": "field:find/replace", "rect": [0, 0, 9, 9]}])
            seen.setdefault(monkey.find_action(), monkey.app.sent)
        self.assertLessEqual({f"find:{key}" for key in mk.FIND_KEYS} | {"find:toggle"}, set(seen))
        self.assertLessEqual({"find:replace-all", "find:next", "find:previous", "find:toggle-replace"}, set(seen))
        self.assertEqual(seen["find:replace-all"], [("pointer", (110.0, 50.0))], "the button's middle, not the field's")
        self.assertEqual(seen["find:alt+Return"], [("key", "alt+Return")])
        self.assertIn(seen["find:toggle"][0][1], mk.FIND_TOGGLES)
        self.assertNotIn("find:close", set(seen), "a button of another surface is not the widget's")

    def test_the_needles_include_the_patterns_that_match_nothing_wide(self) -> None:
        import re as regex
        for needle in ("x*", "^", "$"):
            self.assertIn(needle, mk.FIND_NEEDLES)
            self.assertIsNotNone(regex.search(needle.replace("\\\\", "\\"), ""), "matches the empty string")


class PaletteCompletionTests(unittest.TestCase):
    def test_a_prefix_is_typed_into_the_palette_and_completed(self) -> None:
        seen: dict[str, list] = {}
        tabs, ends = set(), set()
        for seed in range(500):
            monkey = _monkey(seed, None)
            key = monkey.complete_action()
            sent = monkey.app.sent
            seen.setdefault(key, sent)
            self.assertEqual(sent[0], ("line", "command-palette"))
            self.assertEqual(sent[1][0], "type")
            self.assertIn(sent[1][1], mk.PALETTE_PREFIXES)
            self.assertEqual(key, f"complete:{sent[1][1].split(' ', 1)[0] or 'empty'}")
            pressed = [what for how, what in sent[2:] if how == "key"]
            self.assertEqual(len(pressed), len(sent) - 2, "nothing but keys after the text")
            tabs.add(pressed.count("Tab"))
            ends.add(pressed[-1])
            self.assertEqual(pressed[:-1], ["Tab"] * (len(pressed) - 1))
        self.assertEqual((tabs, ends), ({1, 2, 3}, {"Return", "Escape"}))
        self.assertIn("complete:empty", seen)

    def test_every_completed_command_is_one_the_app_has_and_the_palette_completes(self) -> None:
        completer = (REPO / "src/workspace/coordinators/WorkspaceCommandLineCoordinator.cpp").read_text()
        completed = set(re.findall(r'command == "([a-z-]+)"', completer))
        self.assertGreater(len(completed), 10, "the completer's commands were not read")
        typed = {prefix.split(" ", 1)[0] for prefix in mk.PALETTE_PREFIXES if " " in prefix}
        self.assertLessEqual(typed, completed, "an argument is typed for a command the palette completes none for")
        self.assertLessEqual(typed, _commands())
        self.assertLessEqual(completed - {"tab", "compare", "tree", "files", "project-open"}, typed | {"tab", "compare"},
                             "a command whose arguments complete has no prefix here")
        self.assertGreater(mk.PROFILES["editing"]["complete"], 0)


class ScrollbarDragTests(unittest.TestCase):
    def drags(self, bar: dict) -> list[tuple[float, float, float, float]]:
        out = []
        for seed in range(80):
            monkey = _monkey(seed, None)
            app = _shown(monkey, [bar])
            self.assertEqual(monkey.drag_action(), "drag:scrollbar")
            out += app.drags
        return out

    def test_a_thumb_is_taken_at_its_middle_and_moved_along_its_track(self) -> None:
        vertical = self.drags({"kind": "scrollbar", "name": "scrollbar:merge", "rect": [1200, 100, 12, 500],
                               "thumb": [1200, 150, 12, 60]})
        self.assertEqual({(x0, y0, x1) for x0, y0, x1, _ in vertical}, {(1206.0, 180.0, 1206.0)})
        ends = [y1 for *_, y1 in vertical]
        self.assertLess(min(ends), 100, "past the top")
        self.assertGreater(max(ends), 600, "past the bottom")
        self.assertTrue(any(100 < y < 600 for y in ends))
        self.assertGreaterEqual(min(ends), 1.0, "never off the window")
        horizontal = self.drags({"kind": "scrollbar", "name": "scrollbar:merge/h", "rect": [100, 700, 800, 12],
                                 "thumb": [300, 700, 80, 12]})
        self.assertEqual({(x0, y0, y1) for x0, y0, _, y1 in horizontal}, {(340.0, 706.0, 706.0)})
        self.assertGreater(max(x1 for _, _, x1, _ in horizontal) - min(x1 for _, _, x1, _ in horizontal), 600)

    def test_a_scrollbar_without_a_thumb_is_not_a_handle(self) -> None:
        monkey = _monkey(1, None)
        _shown(monkey, [{"kind": "scrollbar", "name": "scrollbar:merge", "rect": [1200, 100, 12, 500]}])
        monkey.wheel_action = lambda: "wheel:stand-in"
        self.assertEqual(monkey.drag_action(), "wheel:stand-in")


class ScriptedServerTests(unittest.TestCase):
    """tools/qa/plugins/qa-lsp's server, spoken to as the app speaks to it."""

    def ask(self, messages: list[dict]) -> dict[int, object]:
        import json
        source = (REPO / "tools/qa/plugins/qa-lsp/init.lua").read_text()
        server = source[source.index("[==[") + 4:source.index("]==]")]
        sent = b""
        for message in messages:
            body = json.dumps({"jsonrpc": "2.0", **message}).encode()
            sent += b"Content-Length: %d\r\n\r\n" % len(body) + body
        ran = subprocess.run([sys.executable, "-c", server], input=sent, capture_output=True, timeout=30)
        self.assertEqual((ran.returncode, ran.stderr), (0, b""))
        answers, rest = {}, ran.stdout
        while rest:
            head, _, rest = rest.partition(b"\r\n\r\n")
            length = int(head.split(b":")[1])
            answer = json.loads(rest[:length])
            rest = rest[length:]
            if "method" not in answer:
                answers[answer["id"]] = answer.get("result")
        return answers

    def test_call_hierarchy_is_advertised_prepared_and_answered_both_ways(self) -> None:
        uri = "file:///p/main.qalsp"
        at = {"textDocument": {"uri": uri}, "position": {"line": 1, "character": 5}}
        item = {"name": "qa_name", "kind": 12, "uri": uri,
                "range": {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 7}},
                "selectionRange": {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 7}}}
        answers = self.ask([
            {"id": 1, "method": "initialize", "params": {}},
            {"method": "textDocument/didOpen",
             "params": {"textDocument": {"uri": uri, "text": mk.PLUGIN_FILES["qa-plugins/main.qalsp"]}}},
            {"id": 2, "method": "textDocument/prepareCallHierarchy", "params": at},
            {"id": 3, "method": "callHierarchy/incomingCalls", "params": {"item": item}},
            {"id": 4, "method": "callHierarchy/outgoingCalls", "params": {"item": item}},
            {"id": 5, "method": "textDocument/prepareCallHierarchy",
             "params": {**at, "position": {"line": 0, "character": 8}}},
            {"method": "exit"}])
        self.assertIs(answers[1]["capabilities"]["callHierarchyProvider"], True)
        self.assertEqual([(found["name"], found["uri"], found["range"]["start"]["line"]) for found in answers[2]],
                         [("qa_name", uri, 1)], "the monkey's goto 2:6 is on the symbol")
        self.assertEqual([call["from"]["name"] for call in answers[3]], ["qa_name_from_0", "qa_name_from_1"])
        self.assertEqual([call["to"]["name"] for call in answers[4]], ["qa_name_to_0", "qa_name_to_1"])
        for call in answers[3] + answers[4]:
            self.assertEqual(len(call["fromRanges"]), 1)
            self.assertEqual(set(call.get("from", call.get("to"))), {"name", "kind", "detail", "uri", "range",
                                                                    "selectionRange"})
        self.assertIsNone(answers[5], "no symbol there, nothing prepared")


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
        opened = set()
        for seed in range(200):
            monkey = _monkey(seed, self.project)
            key = monkey.plugin_action()
            self.assertEqual(monkey.app.sent[0][1], {"external": "plugin-files", "target": "", "counter": 1})
            path = Path(self.lines(monkey)[0].split(" ", 1)[1].strip('"'))
            self.assertTrue(path.is_file(), path)
            opened.add(str(path.relative_to(self.project)))
            if path.suffix != ".qalsp":
                self.assertEqual(key, f"plugin:open-{path.suffix}")
        self.assertEqual(opened, set(mk.PLUGIN_FILES))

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

    def test_the_host_helper_lines_run_only_the_hosts_own_helpers(self) -> None:
        with tempfile.TemporaryDirectory() as scratch:
            ran = Path(scratch) / "ran"
            for name in ("microide-edit", "microide-browser", "vim"):
                helper = Path(scratch) / name
                helper.write_text(f'#!/bin/sh\necho "{name} $*" >> "{ran}"\n')
                helper.chmod(0o755)
            for line in mk.TERMINAL_HOST_HELPERS:
                self.assertIn(line + "\n", mk.TERMINAL_LINES)
                for editor, browser in (("microide-edit", "microide-browser"), ("vim", "vim"), ("", "")):
                    env = {"PATH": os.environ["PATH"], "RANDOM": "7",
                           "EDITOR": f"{scratch}/{editor}" if editor else "",
                           "BROWSER": f"{scratch}/{browser}" if browser else ""}
                    checked = subprocess.run(["bash", "-c", line], env=env, capture_output=True, text=True)
                    self.assertEqual((checked.returncode, checked.stderr), (0, ""), line)
            said = ran.read_text().splitlines()
        self.assertEqual(said[0], "microide-edit +3 README.md")
        self.assertRegex(said[1], r"^microide-edit --wait qa-host-edit-\d+\.txt$")
        self.assertEqual(said[2:], [f"microide-browser {url}" for url in (
            "http://127.0.0.1:9/qa", "http://localhost:9/a?b=1", "https://[::1]:9/#c", "http://0.0.0.0:9",
            "http://localhost/none")], "and nothing of the machine's own")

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

    def test_every_file_the_qa_plugins_write_is_known_to_the_oracles(self) -> None:
        written = {name for source in (Path(mk.__file__).parent / "plugins").glob("*/init.lua")
                   for name in re.findall(r'files\.write_text\("([^"]+)"', source.read_text())}
        self.assertEqual(mk.mo.PLUGIN_WRITTEN_FILES, written)


if __name__ == "__main__":
    unittest.main()
