"""The flows profile: scenarios of the suite played as a soak job, their findings
booked and replayed as a monkey run's."""
import argparse
import ast
import contextlib
import json
import os
import re
import signal
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import findings as fnd
import flows_lsp_debug
import flows_resilience
import microide_qa as q
import remote
import run
import scenarios as s


class _App:
    """What fnd.book reads of an app."""

    def __init__(self, found: list[q.Finding]) -> None:
        self.findings = list(found)
        self.last_ui: dict = {}
        self.actions = [{"key": "a"}] * 3
        self.crash_stack = ""

    def log_tail(self) -> str:
        return ""


def _args(out: Path, steps: int, budget: float | None = None, profile: str = run.FLOWS_PROFILE) -> argparse.Namespace:
    return argparse.Namespace(profile=profile, seeds="", seed=5, steps=steps, out=out, project=None,
                              binary=Path("/nonexistent/microide"), time_budget=budget)


class BookTest(unittest.TestCase):
    def test_a_repeated_finding_is_counted_and_gives_up_its_directory(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            first, again, other = (Path(tmp) / f"finding-0{n}" for n in (1, 2, 3))
            for folder in (first, again, other):
                folder.mkdir()
            app = _App([q.Finding("expect", "the tab is open", str(first / "now.png")),
                        q.Finding("expect", "the tab is open", str(again / "now.png")),
                        q.Finding("expect", "the caret moved", str(other / "now.png"))])
            signatures: dict[str, dict] = {}
            fnd.book(app, 0, signatures, step=4, state="tab-reopen")
            self.assertEqual(sorted(entry["count"] for entry in signatures.values()), [1, 2])
            self.assertEqual(len(app.findings), 2)
            self.assertTrue(first.exists() and other.exists() and not again.exists())
            entry = next(e for e in signatures.values() if e["count"] == 2)
            self.assertEqual((entry["step"], entry["state"], entry["evidence"], entry["actions"]),
                             (4, "tab-reopen", str(first), 3))
            self.assertEqual(entry["signature"], fnd.signature("expect", "the tab is open"))

    def test_what_a_scenario_missed_after_the_recorder_was_lost_is_not_booked(self) -> None:
        app = _App([q.Finding("expect", "before this scenario"), q.Finding("log", "QA-STALE frame=3"),
                    q.Finding("expect", "timed out waiting for the stop"), q.Finding("recorder", "rr stopped recording")])
        signatures: dict[str, dict] = {}
        fnd.book(app, 1, signatures, step=0, state="dbg")
        self.assertEqual([entry["kind"] for entry in signatures.values()], ["log", "recorder"])
        self.assertEqual([finding.kind for finding in app.findings], ["expect", "log", "recorder"])

    def test_findings_before_since_are_kept_and_not_booked(self) -> None:
        app = _App([q.Finding("expect", "old"), q.Finding("expect", "new")])
        signatures: dict[str, dict] = {}
        fnd.book(app, 1, signatures, step=0, state="")
        self.assertEqual([entry["detail"] for entry in signatures.values()], ["new"])
        self.assertEqual([finding.detail for finding in app.findings], ["old", "new"])


class RecordedFlowTest(unittest.TestCase):
    def test_no_debugger_runs_under_the_recorder(self) -> None:
        with mock.patch.object(flows_lsp_debug.shutil, "which", return_value="/usr/bin/tool"):
            for recording, tool, runs in ((True, "gdb", False), (True, "clangd", True), (False, "gdb", True)):
                app = mock.Mock(recording=recording)
                self.assertIs(flows_lsp_debug._require(app, tool), runs, (recording, tool))
                app.expect.assert_not_called()

    def test_a_signal_goes_to_the_app_and_not_to_its_recorder(self) -> None:
        app = mock.Mock(pid=200)
        app.proc.pid, app.proc.returncode = 100, 0
        with mock.patch.object(os, "kill") as kill:
            flows_resilience._signal_and_relaunch(app, signal.SIGHUP, "SIGHUP")
        kill.assert_called_once_with(200, signal.SIGHUP)
        app.proc.send_signal.assert_not_called()


class FlowsRunTest(unittest.TestCase):
    def run_flows(self, tmp: str, steps: int, failing: set[str], budget: float | None = None,
                  profile: str = run.FLOWS_PROFILE):
        played: list[str] = []
        self.profiles: set[str] = set()

        def play(name, binary, shots, fixtures, signatures, step, profile, repository):
            played.append(name)
            self.profiles.add(profile)
            found = [q.Finding("expect", f"{name}: it did not")] if name in failing else []
            app = _App(found)
            fnd.book(app, 0, signatures, step=step, state=name)
            return app, {"commands": {"save": 2}}
        out = Path(tmp)
        with mock.patch.object(run, "play_scenario", play), \
                mock.patch.object(run.q, "finish_recordings", lambda *a, **k: []), \
                mock.patch("builtins.print"):
            status = run.cmd_flows(_args(out, steps, budget, profile))
        return status, played, json.loads((out / "seed-5" / "findings.json").read_text())

    def test_a_seed_plays_its_scenarios_and_leaves_a_monkey_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            names = run.flow_names(5, 4)
            status, played, summary = self.run_flows(tmp, 4, {names[1], names[3]})
        self.assertEqual(played, names)
        self.assertEqual(status, 1)
        self.assertEqual((summary["steps"], summary["profile"], summary["seed"]), (4, "flows", 5))
        self.assertEqual(summary["header"]["scenarios"], names)
        self.assertEqual(summary["commands"], {"save": 8})
        self.assertEqual([(f["state"], f["step"], f["kind"]) for f in summary["findings"]],
                         [(names[1], 1, "expect"), (names[3], 3, "expect")])
        for key in ("states", "new_states", "new_transitions", "relaunches", "resources"):
            self.assertIn(key, summary)

    def test_a_clean_seed_is_status_zero_and_a_spent_budget_starts_no_scenario(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            status, played, summary = self.run_flows(tmp, 3, set())
            self.assertEqual((status, len(played), summary["findings"]), (0, 3, []))
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(run.time, "monotonic", side_effect=[0, 5, 50, 500]):
            status, played, summary = self.run_flows(tmp, 3, set(), budget=10)
            self.assertEqual((len(played), summary["steps"]), (1, 1))

    def test_every_scenario_is_drawn_before_any_repeats(self) -> None:
        everything = run.flow_names(3, 10**6)
        self.assertEqual(sorted(everything), sorted(n for n in s.SCENARIOS if n not in s.UNSUPPORTED.get(q.BACKEND, {})))
        self.assertNotEqual(run.flow_names(3, 20), run.flow_names(4, 20))

    def test_a_scenario_that_reads_the_screen_is_not_played_on_wayland(self) -> None:
        """A headless weston gives a black picture (App.grab): a flow that reads pixels,
        itself or through a helper, looks at `app.wayland` or is listed as unsupported.
        plugin-paint and plugin-drawings each failed a landing's Wayland lane instead."""
        functions, imported = {}, set()
        for path in Path(s.__file__).resolve().parent.glob("flows_*.py"):
            for node in ast.parse(path.read_text(encoding="utf-8")).body:
                if isinstance(node, ast.ImportFrom):
                    imported |= {(path.stem, node.module, alias.name) for alias in node.names}
                if isinstance(node, ast.FunctionDef):
                    functions[path.stem, node.name] = {
                        found.attr if isinstance(found, ast.Attribute) else found.id
                        for found in ast.walk(node) if isinstance(found, (ast.Attribute, ast.Name))}
        unguarded = {key: used for key, used in functions.items() if "wayland" not in used}
        readers = {key for key, used in unguarded.items() if "grab" in used}
        while more := {(module, name) for (module, name), used in unguarded.items()
                       if any(reader in used and (home == module or (module, home, reader) in imported)
                              for home, reader in readers)} - readers:
            readers |= more
        flows = {name.removeprefix("flow_").replace("_", "-") for _, name in readers if name.startswith("flow_")}
        self.assertIn("plugin-paint", flows)
        self.assertEqual(flows - set(s.SCENARIOS), set())
        self.assertEqual(flows - set(s.UNSUPPORTED["wayland"]), set())

    def test_the_cli_profile_plays_the_command_line_scenarios_whatever_the_steps(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            status, played, summary = self.run_flows(tmp, 1, set(), profile=run.CLI_PROFILE)
        self.assertEqual((status, played), (0, list(run.CLI_SCENARIOS)))
        self.assertIn("cli-modes", played)
        self.assertEqual((summary["profile"], summary["header"]["profile"], self.profiles),
                         (run.CLI_PROFILE, run.CLI_PROFILE, {run.CLI_PROFILE}))


class RemoteGroupTest(unittest.TestCase):
    def play(self, name: str, repository: Path, group_findings: list[list[q.Finding]]):
        self.calls: list[tuple] = []
        apps = [_App(found) for found in group_findings]

        @contextlib.contextmanager
        def host(project, binary, out):
            self.calls.append(("host", project, out.name))
            yield (argparse.Namespace(name="qa-local", root=Path("/host/project"), ssh_config=Path("/s/ssh_config")),
                   [], {"MICROIDE_SERVER_BINARY": "/b/microide-server"})
            self.calls.append(("stopped",))

        def suite(where, selection, out, server, binary, keep_home, header):
            self.calls.append(("play", where.name, where.root, where.ssh_config, server, keep_home,
                               selection.runs(name.removeprefix(run.REMOTE_GROUP)), selection.runs("other"), header))
            return remote.Played([], apps)
        signatures: dict[str, dict] = {}
        with mock.patch.object(run, "fixture", lambda kind, scratch: Path("/copy/of") / Path(kind).name), \
                mock.patch.object(run, "remote_project", host), mock.patch.object(remote, "play", suite), \
                mock.patch.object(remote.Host, "ssh", lambda *a, **k: "base\n"):
            app, coverage = run.play_scenario(name, Path("/b/microide"), Path("/out/shots"), Path("/out/fixtures"),
                                              signatures, 3, repository=repository)
        self.assertIs(app, apps[-1])
        self.assertEqual(coverage, {})
        return signatures

    def test_a_group_plays_alone_on_a_host_with_a_copy_of_the_repository(self) -> None:
        signatures = self.play("remote:Y", Path("/work/repo"), [[q.Finding("expect", "Y.kept")],
                                                                [q.Finding("expect", "Y.again")]])
        header = {"fixture": "/work/repo", "scenario": "remote:Y", "profile": run.REMOTE_FLOWS_PROFILE}
        self.assertEqual(self.calls, [
            ("host", Path("/copy/of/repo"), "shots"),
            ("play", "qa-local", "/host/project", "/s/ssh_config", "/b/microide-server", False, True, False, header),
            ("stopped",)])
        self.assertEqual(sorted((e["detail"], e["state"], e["step"]) for e in signatures.values()),
                         [("Y.again", "remote:Y", 3), ("Y.kept", "remote:Y", 3)])

    def test_every_group_the_suite_has_is_a_flow_or_a_cost_group(self) -> None:
        source = Path(remote.__file__).read_text()
        asked = set(re.findall(r'(?:self|selection)\.runs\("(\w+)"\)', source))
        self.assertEqual(set(remote.FLOW_GROUPS) | set(remote.COST_GROUPS), asked)
        self.assertFalse(set(remote.FLOW_GROUPS) & set(remote.COST_GROUPS))


class ScenarioReplayTest(unittest.TestCase):
    def test_a_record_of_a_scenario_is_replayed_by_playing_it(self) -> None:
        calls = []

        def play(name, binary, shots, fixtures, signatures, step, repository):
            calls.append((name, shots.name, fixtures.name))
            app = _App([q.Finding("expect", "it did not")])
            fnd.book(app, 0, signatures, step=step, state=name)
            return app, {}
        with mock.patch.object(run, "play_scenario", play):
            app, signatures = run.replay_record({"scenario": "control-spec", "fixture": "taskflow", "actions": [{"key": "x"}]},
                                                Path("/nonexistent/microide"), Path("/nonexistent/out"))
        self.assertEqual(calls, [("control-spec", "replay", "fixtures")])
        self.assertEqual([entry["state"] for entry in signatures], ["control-spec"])
        self.assertTrue(app.replay_completed)
        self.assertEqual(app.divergence.summary()["verdict"], "unknown")

    def test_the_monkey_mode_hands_the_scenario_profiles_to_the_flows_runner(self) -> None:
        for profile in run.SCENARIO_PROFILES:
            with mock.patch.object(run, "cmd_flows", return_value=7) as flows:
                self.assertEqual(run.cmd_monkey(argparse.Namespace(profile=profile)), 7)
            flows.assert_called_once()


if __name__ == "__main__":
    unittest.main()
