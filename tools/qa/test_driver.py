"""Driver regression tests; no window, subprocess or real sleeping required."""
import unittest
import subprocess
import contextlib
import io
import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

import microide_qa as q
from flows_common import expect_text


class PollingTimeoutTests(unittest.TestCase):
    def test_state_wait_uses_slow_factor(self):
        app = SimpleNamespace(expect=Mock())
        predicate = Mock(side_effect=(False, False, True))
        with patch.object(q, "SLOW_FACTOR", 3), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 1, 2)), \
             patch.object(q.time, "sleep"):
            self.assertTrue(q.App.wait_until(app, predicate, 1, "ready"))
        app.expect.assert_not_called()
        self.assertEqual(predicate.call_count, 3)

    def test_text_wait_uses_slow_factor(self):
        app = SimpleNamespace(text=Mock(side_effect=("old", "old", "ready")), expect=Mock())
        with patch.object(q, "SLOW_FACTOR", 3), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 1, 2)), \
             patch.object(q.time, "sleep"):
            self.assertTrue(expect_text(app, "ready", "loaded", 1))
        app.expect.assert_not_called()
        self.assertEqual(app.text.call_count, 3)

    def test_a_look_that_took_all_the_time_is_not_the_last(self):
        for wait in (lambda app, predicate: q.App.wait_until(app, predicate, 1, "ready"),
                     lambda app, predicate: q._wait(predicate, 1, "ready") is None):
            app, clock = SimpleNamespace(expect=Mock()), [0.0]

            def slow_look(clock=clock, looks=iter((False, True))):
                clock[0] += 23
                return next(looks)
            with patch.object(q.time, "monotonic", side_effect=lambda clock=clock: clock[0]), \
                 patch.object(q.time, "sleep"):
                self.assertTrue(wait(app, slow_look))
            app.expect.assert_not_called()

    def test_a_late_answer_resolves_no_stack_while_it_is_waited_for(self):
        stall = ("microide stall: the main loop has not turned for 1296 ms; the main thread is at:\n"
                 "/b/microide(+0x9b589b) [0x5581dfd0a89b]\nmicroide stall: end of backtrace\n")
        app = SimpleNamespace(slowest_answer=("", 0.0), log_since=lambda _: stall, binary=Path("/b/microide"))
        with patch.object(q, "symbolize_backtrace", return_value="#0 Frame()\n") as resolve:
            q.App.note_latency(app, "query 'ui'", 9.0, None, 0)
            resolve.assert_not_called()
            self.assertEqual(app.slowest_stall, stall)
            self.assertEqual(q.App.resolve_stalls(app, app.slowest_stall), "#0 Frame()\n")

    def test_scaled_timeout_still_reports_failure(self):
        app = SimpleNamespace(expect=Mock())
        with patch.object(q, "SLOW_FACTOR", 3), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 3)), \
             patch.object(q.time, "sleep"):
            self.assertFalse(q.App.wait_until(app, lambda: False, 1, "ready"))
        app.expect.assert_called_once_with(False, "timed out waiting for ready")

    def test_startup_wait_uses_slow_factor(self):
        predicate = Mock(side_effect=(False, False, True))
        with patch.object(q, "SLOW_FACTOR", 3), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 1, 2)), \
             patch.object(q.time, "sleep"):
            q._wait(predicate, 1, "ready")
        self.assertEqual(predicate.call_count, 3)

    def test_text_timeout_reports_the_difference(self):
        app = SimpleNamespace(text=Mock(return_value="old"), expect=Mock())
        with patch.object(q, "SLOW_FACTOR", 3), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 3)), \
             patch.object(q.time, "sleep"):
            self.assertFalse(expect_text(app, "new", "loaded", 1))
        app.expect.assert_called_once()
        self.assertFalse(app.expect.call_args.args[0])
        self.assertIn("loaded: buffer differs", app.expect.call_args.args[1])

    def test_transient_control_failure_can_recover(self):
        app = SimpleNamespace(expect=Mock())
        predicate = Mock(side_effect=(q.QaFailure("not ready"), True))
        with patch.object(q, "SLOW_FACTOR", 1), \
             patch.object(q.time, "monotonic", side_effect=(0, 0, 0.5)), \
             patch.object(q.time, "sleep"):
            self.assertTrue(q.App.wait_until(app, predicate, 1, "ready"))
        app.expect.assert_not_called()


class StartupFailureTests(unittest.TestCase):
    def test_launch_preserves_logs_before_cleaning_work(self):
        work_dirs = []

        def fail_start(app, project, extra_args):
            work_dirs.append(app.work)
            (app.work / "microide.log").write_text("startup diagnostic")
            raise q.QaFailure("startup failed")

        with tempfile.TemporaryDirectory() as scratch:
            shots = Path(scratch) / "evidence"
            with patch.object(q.App, "_start", fail_start), \
                 patch.dict(q.os.environ, {"MQA_KEEP_WORK": "0"}):
                with self.assertRaisesRegex(q.QaFailure, "startup failed"):
                    with q.App.launch(binary=Path(__file__), shots=shots):
                        self.fail("a failed startup must never yield an app")
            self.assertEqual((shots / "startup/microide.log").read_text(), "startup diagnostic")
            self.assertFalse(work_dirs[0].exists())

    def test_startup_timeout_is_a_nonretryable_scenario_failure(self):
        import run as runner
        with tempfile.TemporaryDirectory() as scratch:
            args = SimpleNamespace(out=Path(scratch), binary=Path("microide"))
            error = subprocess.TimeoutExpired(["microide", "control-list"], 9)
            with patch.object(runner, "fixture", return_value=Path(scratch)), \
                 patch.object(q.App, "launch", side_effect=error):
                name, lines, count, kinds, coverage = runner.run_scenario("menus", args)
            self.assertEqual((name, count, kinds, coverage), ("menus", 1, {"driver"}, {}))
            self.assertIn("TimeoutExpired", "\n".join(lines))
            self.assertIn("control-list", (Path(scratch) / "menus/driver-error.txt").read_text())

    def test_suite_continues_after_driver_error_without_retrying_it(self):
        import run as runner

        def scenario(name, args, out=None):
            if name == "menus":
                return name, ["driver failed"], 1, {"driver"}, {}
            return name, ["chrome passed"], 0, set(), {"catalogue": ["test"], "commands": {"test": 1}}

        with tempfile.TemporaryDirectory() as scratch:
            args = SimpleNamespace(out=Path(scratch), names=[], jobs=2, retries=1, list=False)
            with patch.object(runner, "select_scenarios", return_value=["menus", "chrome"]), \
                 patch.object(runner, "run_scenario", side_effect=scenario) as run, \
                 patch.object(runner, "write_command_coverage", return_value="coverage") as ledger, \
                 contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(runner.cmd_suite(args), 1)
            self.assertEqual(run.call_count, 2)
            self.assertEqual(set(ledger.call_args.args[2]), {"menus", "chrome"})


class AppEnvironmentTests(unittest.TestCase):
    def test_the_desktop_input_method_is_not_inherited(self):
        # TD-2026-10-27-395: a desktop's XMODIFIERS=@im=ibus reached the app on
        # Xvfb and its IBus double-encoded typed Latin-1 text.
        env = q.app_base_env({"XMODIFIERS": "@im=ibus", "GTK_IM_MODULE": "ibus",
                              "QT_IM_MODULE": "ibus", "SDL_IM_MODULE": "fcitx",
                              "LANG": "en_US.UTF-8", "PATH": "/usr/bin"})
        self.assertEqual(env, {"LANG": "en_US.UTF-8", "PATH": "/usr/bin"})

    def test_the_host_terminal_the_run_was_started_from_is_not_inherited(self):
        # A run started from a shell in a microide host terminal carried that
        # terminal's server into the app: its shells' $BROWSER opened pages on the
        # developer's own client, and any microide-server they ran was the
        # developer's (2026-11-16: one was stopped, with every terminal it held).
        env = q.app_base_env({"MICROIDE_SERVER_SOCKET_DIR": "/home/dev/.local/state/microide/server",
                              "MICROIDE_TERMINAL_HANDLE": "3",
                              "BROWSER": "/home/dev/.local/state/microide/server/microide-browser",
                              "MICROIDE_BIN": "build/microide/microide", "PATH": "/usr/bin"})
        self.assertEqual(env, {"MICROIDE_BIN": "build/microide/microide", "PATH": "/usr/bin"})


class RegistrySourceTests(unittest.TestCase):
    def test_duplicate_flow_keys_are_detected_before_import_loses_them(self):
        import scenarios
        with tempfile.TemporaryDirectory() as scratch:
            source = Path(scratch) / "flows_example.py"
            source.write_text('FLOWS = {"one": first, "one": second}\n')
            self.assertEqual(scenarios._duplicate_literal_keys(source), [("one", 1)])

    def test_equal_keys_in_separate_dictionaries_are_valid(self):
        import scenarios
        with tempfile.TemporaryDirectory() as scratch:
            source = Path(scratch) / "flows_example.py"
            source.write_text('FLOWS = {"one": first}\nENV = {"one": {"KEY": "value"}}\n')
            self.assertEqual(scenarios._duplicate_literal_keys(source), [])


class SearchRowReaderTests(unittest.TestCase):
    def test_match_reader_excludes_headers_and_keeps_colons_in_paths(self):
        from flows_common import search_hit_names, search_rows
        rows = [{"name": name} for name in ("row:search/file.txt", "row:search/file.txt:2",
                                           "row:search/a:b.txt:17", "row:search/123")]
        app = SimpleNamespace(elements=Mock(return_value=rows))
        self.assertEqual(search_rows(app), rows)
        self.assertEqual(search_hit_names(app), ["row:search/file.txt:2", "row:search/a:b.txt:17"])
        app.elements.assert_called_with("row", prefix="row:search/")


class PointerInputBarrierTests(unittest.TestCase):
    """A control command waits for the pointer input sent before it, as it does
    for keys: a query right after a click was answered before the click was
    handled on the slow ASan build (journey-rename-refactor's Discard All)."""

    def setUp(self):
        backend = patch.object(q, "BACKEND", "x11")
        backend.start()
        self.addCleanup(backend.stop)

    def _app(self, log: Path) -> q.App:
        app = q.App.__new__(q.App)  # the X11 backend: q.BACKEND is pinned in setUp
        app.log_path = log
        app.size = (1440, 900)
        app.origin = (0, 0)
        app.actions = []
        app._typed_pending = ""
        app._keys_pending = 0
        app._buttons_pending = 0
        app._wheels_pending = 0
        app._motion_pending = None
        app._pointer_at = (5, 5)
        app._keys_sent = []
        app._typed_log_offset = 0
        return app

    def test_a_click_waits_for_its_press_and_release(self):
        with tempfile.TemporaryDirectory() as scratch:
            log = Path(scratch) / "microide.log"
            log.write_bytes(b"earlier output\n")
            app = self._app(log)
            app._expect_pointer_input(buttons=2, at=(100, 200))
            with open(log, "ab") as out:
                out.write(b"microide input: button=1 down=1 clicks=1 x=100 y=200 focus=editor->editor handled=1\n"
                          b"microide input: button=1 down=0 clicks=1 x=100 y=200 focus=editor->editor handled=1\n")
            app._await_typed_input()
            self.assertEqual(app.actions, [], "both events seen: no timeout note")
            self.assertFalse(app._input_pending())

    def test_a_release_not_yet_handled_is_reported(self):
        with tempfile.TemporaryDirectory() as scratch:
            log = Path(scratch) / "microide.log"
            log.write_bytes(b"")
            app = self._app(log)
            app._expect_pointer_input(buttons=2, at=(100, 200))
            log.write_bytes(b"microide input: button=1 down=1 clicks=1 x=100 y=200 focus=editor->editor handled=1\n")
            with patch.object(q, "SLOW_FACTOR", 1), \
                 patch.object(q.time, "monotonic", side_effect=(0, 0, 5, 5, 5)), \
                 patch.object(q.time, "sleep"), \
                 contextlib.redirect_stdout(io.StringIO()):
                app._await_typed_input()
            self.assertIn("1 of 2 button events", app.actions[-1]["note"])

    def test_a_move_waits_for_its_motion_unless_the_pointer_is_there(self):
        with tempfile.TemporaryDirectory() as scratch:
            log = Path(scratch) / "microide.log"
            log.write_bytes(b"")
            app = self._app(log)
            app._expect_pointer_input(motion=(5, 5))
            self.assertFalse(app._input_pending(), "X sends no motion for a move to where the pointer is")
            app._expect_pointer_input(motion=(40.4, 60.6))
            self.assertEqual(app._motion_pending, (40, 61))
            log.write_bytes(b"microide input: motion x=12 y=13\nmicroide input: motion x=40 y=60\n")
            app._await_typed_input()
            self.assertEqual(app.actions, [], "a motion within a pixel of the target counts")
            self.assertEqual(app._pointer_at, (40, 61))


    def test_a_press_near_a_multi_click_waits_from_when_the_app_took_it(self):
        """SDL folds presses into one multi-click by the times it stamped them, which
        on a loaded machine is when it took them, not when they were sent: a
        triple-click taken late, then a drag pressed 613 ms after the triple was
        SENT, became its fourth click -- a line selected instead of the dragged
        word (QA edit-selection-clipboard at load 20). The window is waited out
        from when the app took the last press."""
        with tempfile.TemporaryDirectory() as scratch:
            log = Path(scratch) / "microide.log"
            log.write_bytes(b"")
            app = self._app(log)
            app._expect_pointer_input(buttons=6, at=(100, 100))  # a triple-click
            app._last_click = (10.0, 100.0, 100.0)  # sent at t=10
            press = b"microide input: button=1 down=1 clicks=1 x=100 y=100 focus=editor->editor handled=1\n"
            release = b"microide input: button=1 down=0 clicks=1 x=100 y=100 focus=editor->editor handled=1\n"
            log.write_bytes((press + release) * 3)  # taken late, all six at once
            clock = [10.6]  # the app took it just now, 0.6 s after it was sent
            slept: list[float] = []
            with patch.object(q, "SLOW_FACTOR", 1), \
                 patch.object(q.time, "monotonic", side_effect=lambda: clock[0]), \
                 patch.object(q.time, "sleep", side_effect=slept.append):
                app._await_click_gap(104.0, 98.0)
            self.assertEqual(app._buttons_pending, 0, "the press waits for the app to take the triple-click")
            self.assertGreaterEqual(sum(slept), q.DOUBLE_CLICK_SECONDS - 0.01,
                                    "and then the whole double-click window, from that moment")

    def test_a_press_the_window_manager_takes_expects_nothing(self):
        """A press on a resize edge or the title bar's drag area, or past the
        window's current size, never reaches the app; waiting for it cost a 3 s
        timeout per click (9 s under ASan) in the monkey."""
        with tempfile.TemporaryDirectory() as scratch:
            app = self._app(Path(scratch) / "microide.log")
            app._last_click = (0.0, -100.0, -100.0)
            regions = {(0, 0): "resize", (400, 10): "draggable", (2000, 300): "outside",
                       (400, 300): "normal"}

            def hit_test(payload, timeout, what):
                x, y = payload["args"]["x"], payload["args"]["y"]
                return {"ok": True, "result": {"region": regions[(x, y)]}}
            with patch.object(q.App, "_socket_request", side_effect=hit_test), \
                 patch.object(q.App, "_xdotool"):
                for point in ((0, 0), (400, 10), (2000, 300)):
                    app.click(*point)
                    self.assertEqual(app._buttons_pending, 0, f"no button events expected at {point}")
                app.click(400, 300)
                self.assertEqual(app._buttons_pending, 2, "a press inside reaches the app")


class GitSettleTests(unittest.TestCase):
    """The git view's rows move when a refresh lands, so a git element is read
    once it has settled; a refresh is asked for only after an outside change
    (`git-refresh` also reloads clean buffers, standing in for the watcher)."""

    def _app(self, settled_after: int) -> q.App:
        app = q.App.__new__(q.App)
        app.outside_change_pending = False
        app.send = Mock(return_value={"ok": True})
        app.expect = Mock()
        answers = iter([False] * settled_after + [True] * 10)
        app.ui = Mock(side_effect=lambda: {"git": {"settled": next(answers)}})
        return app

    def test_settling_asks_for_a_refresh_only_after_an_outside_change(self):
        with patch.object(q.time, "sleep"):
            app = self._app(settled_after=2)
            self.assertTrue(app.wait_git_settled())
            app.send.assert_not_called()
            self.assertEqual(app.ui.call_count, 3, "it waits through the unsettled answers")

            app.outside_change_pending = True
            self.assertTrue(app.wait_git_settled())
            app.send.assert_called_once_with("git-refresh")
            self.assertFalse(app.outside_change_pending)

class OrphanedWorkTreeTests(unittest.TestCase):
    """A killed driver's /tmp/mqa-* tree is removed by the next launch; a live
    driver's, a fresh unrecorded one and a non-match are left alone."""

    def test_sweep_removes_only_dead_drivers_trees(self):
        import os
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            dead, live, fresh, other = (root / "mqa-dead", root / "mqa-live", root / "mqa-fresh", root / "keep-me")
            for tree in (dead, live, fresh, other):
                (tree / "data").mkdir(parents=True)
            child = subprocess.Popen(["true"]); child.wait()  # a pid that is gone now
            (dead / q.WORK_OWNER_FILE).write_text(str(child.pid))
            (live / q.WORK_OWNER_FILE).write_text(str(os.getpid()))
            with patch.object(q, "_swept_orphans", False), patch.dict(os.environ, {"MQA_KEEP_WORK": "0"}):
                removed = q.sweep_orphaned_work_trees(root)
            self.assertEqual(removed, [dead])
            self.assertTrue(live.exists() and fresh.exists() and other.exists())

    def test_an_old_unrecorded_tree_goes(self):
        import os
        with tempfile.TemporaryDirectory() as root:
            old = Path(root) / "mqa-old"
            old.mkdir()
            os.utime(old, (0, 0))
            with patch.object(q, "_swept_orphans", False), patch.dict(os.environ, {"MQA_KEEP_WORK": "0"}):
                self.assertEqual(q.sweep_orphaned_work_trees(Path(root)), [old])


if __name__ == "__main__":
    unittest.main()


class PressGuardTests(unittest.TestCase):
    """A monkey press is refused where it would end the run: on a window control,
    whatever layout the source that chose it had read (soak 7ab9a5476905)."""

    UI = {"elements": [{"name": "button:window/maximize", "rect": [770, 3, 19, 19]},
                       {"name": "button:window/close", "rect": [793, 3, 19, 19]},
                       {"name": "tab:0/a.txt", "rect": [300, 27, 60, 32]}]}

    def test_a_guarded_click_or_drag_sends_and_records_nothing(self):
        app = SimpleNamespace(press_guard=lambda x, y: True, _await_click_gap=Mock(), _record=Mock())
        q.App.click(app, 796, 18)
        q.App.drag(app, 796, 18, 400, 300)
        app._record.assert_not_called()
        app._await_click_gap.assert_not_called()

    def test_the_monkey_refuses_a_press_on_close_or_maximize_from_a_fresh_layout(self):
        import monkey as m
        monkey = SimpleNamespace(app=SimpleNamespace(ui=Mock(return_value=self.UI)),
                                 _forbidden_rects=m.Monkey._forbidden_rects, _inside=m.Monkey._inside)
        guard = m.Monkey._press_lands_on_forbidden
        self.assertTrue(guard(monkey, 796, 18))
        self.assertTrue(guard(monkey, 779, 12))
        self.assertFalse(guard(monkey, 330, 40))
        self.assertEqual(monkey.app.ui.call_count, 3)


class TerminalTabNamesTests(unittest.TestCase):
    """The panel's tabs name their terminals (App._terminal_tab_findings)."""

    def _findings(self, shown: list[str], label: str = "bash", title: str | None = None, **ui_extra) -> list:
        app = q.App.__new__(q.App)
        tab = {"tab": 0, "active": True, "panes": [{"active": True, "labelPrefix": "qa-local · ", "label": label}]}
        if title is not None:
            tab["title"] = title
        app.query = Mock(return_value=[tab])
        ui = {"panel": {"visible": True},
              "elements": [{"kind": "panel-tab", "label": text, "active": i == 0} for i, text in enumerate(shown)],
              **ui_extra}
        return app._terminal_tab_findings(ui)

    def _debug_console_findings(self, output_detail: str | None) -> list:
        # Soak 6edc99ddc525: the debug session's console "taskflow" is the lit
        # panel tab, beside a shell in taskflow/; the active terminal is another.
        app = q.App.__new__(q.App)
        app.query = Mock(return_value=[
            {"tab": 0, "active": False, "title": "taskflow", "panes": [{"active": True, "label": "taskflow"}]},
            {"tab": 1, "active": True, "title": "unreadable.txt", "panes": [{"active": True, "label": "unreadable.txt"}]},
        ])
        console = {"kind": "panel-tab", "label": "taskflow", "active": True}
        if output_detail is not None:
            console["detail"] = output_detail
        ui = {"panel": {"visible": True}, "elements": [
            {"kind": "panel-tab", "label": "taskflow", "active": False, "detail": "terminal"},
            {"kind": "panel-tab", "label": "unreadable.txt", "active": False, "detail": "terminal"},
            console]}
        return app._terminal_tab_findings(ui)

    def test_an_output_tab_named_like_a_terminal_is_not_a_terminal(self):
        self.assertEqual(self._debug_console_findings("output"), [])

    def test_without_the_kind_the_lit_output_tab_reads_as_a_terminal(self):
        self.assertEqual(len(self._debug_console_findings(None)), 1)

    def test_a_tab_under_the_floating_panel_is_not_owed(self):
        # qa-scale at ui.scale 1.75: Compact mode's Tests panel floats over the
        # first terminal tabs, and the ui query lists no control it covers.
        floating = {"sidebar": {"floating": True},
                    "surfaces": {"sidebar": [40, 28, 130, 770], "bottomPanel": [41, 636, 1639, 160]}}
        self.assertEqual(self._findings(["Git"], **floating), [])

    def test_a_floating_panel_clear_of_the_strip_still_owes_every_tab(self):
        clear = {"sidebar": {"floating": True},
                 "surfaces": {"sidebar": [40, 28, 130, 500], "bottomPanel": [41, 636, 1639, 160]}}
        self.assertEqual(len(self._findings(["Git"], **clear)), 1)
        docked = {"sidebar": {"floating": False},
                  "surfaces": {"sidebar": [40, 28, 130, 770], "bottomPanel": [171, 636, 1509, 160]}}
        self.assertEqual(len(self._findings(["Git"], **docked)), 1)

    def test_the_agents_dock_under_a_floating_sidebar_covers_the_strip_too(self):
        # soak-try 6b325bfef716: the sidebar's card stops above the panel, its
        # agents dock reaches down over the first terminal tabs.
        dock = {"sidebar": {"floating": True, "floatingRect": [40, 60, 246, 870]},
                "surfaces": {"sidebar": [40, 60, 245, 525], "bottomPanel": [41, 784, 1639, 150]}}
        self.assertEqual(self._findings(["Git"], **dock), [])
        card_only = {"sidebar": {"floating": True, "floatingRect": [40, 60, 246, 525]},
                     "surfaces": {"sidebar": [40, 60, 245, 525], "bottomPanel": [41, 784, 1639, 150]}}
        self.assertEqual(len(self._findings(["Git"], **card_only)), 1)

    def test_a_detached_host_terminal_is_still_named_by_its_tab(self):
        # A disconnected remote project's terminals: the strip says " · detached"
        # after the label, and each was reported as named by no tab.
        self.assertEqual(self._findings(["qa-local · bash · detached", "local · bash"]), [])

    def test_a_tab_naming_another_program_is_still_reported(self):
        self.assertEqual(len(self._findings(["qa-local · vim · detached"])), 1)

    def test_a_renamed_tab_is_named_by_its_title(self):
        # terminal-rename qa-weird/many-lines.txt: the strip reads the name, the
        # pane still the shell's title (soak 0dfc70347c9e, 381 sightings).
        self.assertEqual(self._findings(["qa-local · qa-weird/many-lines.txt"], title="qa-weird/many-lines.txt"), [])
        self.assertEqual(len(self._findings(["qa-local · bash"], title="qa-weird/many-lines.txt")), 1)


class RecordingTests(unittest.TestCase):
    """MQA_RR: the app runs under rr, so `proc` is the recorder and the app its child."""

    def test_the_mode_is_checked(self):
        with patch.dict(q.os.environ, {"MQA_RR": "chaos"}):
            self.assertEqual(q.rr_mode(), "chaos")
        with patch.dict(q.os.environ, {"MQA_RR": "0"}):
            self.assertEqual(q.rr_mode(), "")
        with patch.dict(q.os.environ, {"MQA_RR": "yes"}), self.assertRaises(ValueError):
            q.rr_mode()

    def test_rrs_own_failure_is_not_the_apps(self):
        log = ("microide redraw frame: frame=418\n"
               "[FATAL src/record_syscall.cc:7416:rec_process_syscall_arch()] \n"
               " (task 1720870 (rec:1720870) at time 192635)\n"
               " -> Assertion `t->regs().syscall_result_signed() == -syscall_state.expect_errno' failed to hold. "
               "Expected ENOSYS for 'tee' but got result 1048576; execution of syscall unsupported by rr\n")
        self.assertFalse(any(q.is_finding_line(line) for line in log.splitlines()))
        self.assertIn("unsupported by rr", q.rr_failure(log))
        # The app's own assertion still is a finding, and no recorder failure.
        own = "microide: src/editor/TextViewport.cpp:12: void f(): Assertion `line < count' failed."
        self.assertTrue(q.is_finding_line(own))
        self.assertIsNone(q.rr_failure(own))

    def test_the_timeline_puts_each_frame_after_the_action_before_it(self):
        actions = [{"key": "a", "t": 10.0}, {"line": "save", "t": 10.5}, {"key": "b"}]
        log = ["microide redraw frame: frame=1 reason=x elapsed=1.0 ms bounds=0,0,0,0 mono=10.200",
               "microide something else mono=10.3",
               "microide redraw frame: frame=2 reason=y elapsed=1.0 ms bounds=0,0,0,0 mono=10.500",
               "microide redraw frame: frame=0 reason=old elapsed=1.0 ms bounds=0,0,0,0"]
        self.assertEqual(q.interleave_timeline(actions, log),
                         '10.000  action 0: {"key": "a"}\n'
                         "10.200  microide redraw frame: frame=1 reason=x elapsed=1.0 ms bounds=0,0,0,0 mono=10.200\n"
                         '10.500  action 1: {"line": "save"}\n'
                         "10.500  microide redraw frame: frame=2 reason=y elapsed=1.0 ms bounds=0,0,0,0 mono=10.500\n")
        self.assertEqual(q.interleave_timeline(actions, log, keep=1).count("\n"), 1)
        self.assertEqual(q.interleave_timeline([], []), "")

    def test_a_state_write_the_driver_failed_is_not_a_finding(self):
        injected = ("microide crash-point: failed durable.writing "
                    "(/x/state/projects/p/.session.microide-staging.42.7) with errno 28, pass 1")
        failed = "persistence: could not write /x/state/projects/p/session (write: No space left on device)"
        other = "persistence: could not write /x/state/config (write: No space left on device)"
        self.assertEqual(q.finding_lines([failed]), [failed])
        self.assertEqual(q.finding_lines([injected, failed, other]), [other])
        carried: set[str] = set()
        self.assertEqual(q.finding_lines([injected], carried), [])
        self.assertEqual(q.finding_lines([failed], carried), [])

    def test_an_app_that_died_with_its_recorder_is_not_a_crash(self):
        app = SimpleNamespace(new_log_lines=lambda: [], injected_write_failures=set(), alive=lambda: False, proc=SimpleNamespace(returncode=134),
                              recording=True, findings=[], recent_log=[],
                              log_tail=lambda size=0: "[FATAL src/record_syscall.cc:1:f()] \n -> Assertion `x' failed to hold. tee\n",
                              display_ended=lambda: None, _write_finding=lambda label, found: None)
        app.recorder_loss = lambda: q.App.recorder_loss(app)
        (finding,) = q.App.check(app, "monkey step 3")
        self.assertEqual(finding.kind, "recorder")
        app.recording = False
        (finding,) = q.App.check(app, "monkey step 3")
        self.assertEqual(finding.kind, "crash")

    def test_an_app_that_left_with_its_display_is_not_a_crash(self):
        app = SimpleNamespace(new_log_lines=lambda: [], injected_write_failures=set(), alive=lambda: False, proc=SimpleNamespace(returncode=0),
                              recording=False, findings=[], recent_log=[], crash_stack="", log_tail=lambda size=0: "",
                              xvfb=SimpleNamespace(poll=lambda: -11), _write_finding=lambda label, found: None)
        app.display_ended = lambda: q.App.display_ended(app)
        app.recorder_loss = lambda: q.App.recorder_loss(app)
        (finding,) = q.App.check(app, "end")
        self.assertEqual((finding.kind, finding.detail),
                         ("recorder", "the display server exited (-11: SIGSEGV), and the app with it, after end"))
        app.xvfb.poll = lambda: None
        (finding,) = q.App.check(app, "end")
        self.assertEqual(finding.kind, "crash")

    def test_every_launch_on_wayland_gets_a_compositor_of_its_own(self):
        with tempfile.TemporaryDirectory() as runtime:
            socket = Path(runtime) / "mqa-wl"
            started: list[Mock] = []

            def start(w, h):
                self.assertFalse(socket.exists(), "the socket waited for is the new compositor's")
                socket.touch()
                started.append(Mock(poll=Mock(return_value=None)))
                app.xvfb = started[-1]

            app = SimpleNamespace(xvfb=None, size=(1440, 900), env={"XDG_RUNTIME_DIR": runtime},
                                  findings=[], _start_weston=start)
            app.display_ended = lambda: q.App.display_ended(app)
            q.App._replace_weston(app)
            q.App._replace_weston(app)
            started[0].terminate.assert_called_once()
            started[0].wait.assert_called_once()
            self.assertEqual((len(started), app.findings), (2, []))
            started[1].poll.return_value = -11
            q.App._replace_weston(app)
            self.assertEqual([(found.kind, found.detail) for found in app.findings],
                             [("recorder", "the display server exited (-11: SIGSEGV)")])
            started[1].terminate.assert_not_called()

    def test_the_apps_pid_is_the_recorders_child_running_the_binary(self):
        app = SimpleNamespace(proc=SimpleNamespace(pid=100), recording=True, _app_pid=None, binary="/bin/microide")
        exes = {"/proc/101/exe": "/usr/bin/rr", "/proc/102/exe": "/bin/microide"}
        with patch.object(q, "process_children", return_value=[101, 102]), \
             patch.object(q.os.path, "realpath", side_effect=lambda path: exes.get(str(path), str(path))):
            self.assertEqual(q.App.pid.fget(app), 102)
        # Unrecorded, the process the driver started IS the app.
        plain = SimpleNamespace(proc=SimpleNamespace(pid=100), recording=False, _app_pid=None, binary="/bin/microide")
        self.assertEqual(q.App.pid.fget(plain), 100)

    def test_a_recorded_kill_goes_to_the_app_so_the_trace_is_closed(self):
        proc = Mock(pid=100)
        proc.poll.return_value = 0  # rr is gone once its tracee is
        app = SimpleNamespace(proc=proc, recording=True, pid=102, alive=lambda: True)
        with patch.object(q.os, "kill") as kill, patch.object(q.os, "killpg") as killpg:
            q.App._sigkill(app)
        kill.assert_called_once_with(102, q.signal.SIGKILL)
        # The group is swept only after rr has had its chance to finish the trace.
        self.assertEqual(proc.wait.call_count, 2)
        killpg.assert_called_once_with(100, q.signal.SIGKILL)

    def test_a_recorder_that_lingers_is_asked_to_close_its_trace(self):
        proc = Mock(pid=100)
        proc.poll.return_value = None  # a tracee of the app's kept rr alive
        app = SimpleNamespace(proc=proc, recording=True, pid=102, alive=lambda: True)
        with patch.object(q.os, "kill") as kill, patch.object(q.os, "killpg"):
            q.App._sigkill(app)
        self.assertEqual([call.args for call in kill.call_args_list],
                         [(102, q.signal.SIGKILL), (100, q.signal.SIGTERM)])

    def test_a_command_sent_for_a_recorded_row_is_not_recorded_again(self):
        # An oracle's restart is one row of the run (its external row), which a
        # replay redoes: a `quit` recorded beside it was replayed after it and
        # ended the app the replay had just started ("microide exited").
        recorded, sent = [], []
        app = SimpleNamespace(_record=recorded.append,
                              _control=lambda argv: sent.append(argv) or SimpleNamespace(stdout='{"ok":true}', stderr=""))
        self.assertEqual(q.App.send(app, "quit", record=False), {"ok": True})
        self.assertEqual((recorded, [argv[-1] for argv in sent]), ([], ["quit"]))
        q.App.send(app, "focus", "editor")
        self.assertEqual(recorded, [{"send": ["focus", "editor"]}])

    def test_the_control_client_waits_as_long_as_a_slow_build_needs(self):
        sent = []
        app = SimpleNamespace(_record=lambda row: None,
                              _control=lambda argv: sent.append(argv) or SimpleNamespace(stdout='{"ok":true}', stderr=""))
        with patch.object(q, "SLOW_FACTOR", 2.5):
            q.App.send(app, "focus", "editor")
        self.assertEqual(sent, [["control-send", "--timeout", "13", "focus", "editor"]])

    def test_a_coverage_builds_counters_are_written_before_the_kill(self):
        # A source-coverage build writes its counters at exit, and a SIGKILL has
        # none: the first measured run kept the control clients' counters alone.
        asked = []
        proc = Mock(pid=100)
        app = SimpleNamespace(proc=proc, recording=False, pid=100, alive=lambda: True,
                              env={"LLVM_PROFILE_FILE": "/out/cov-%4m.profraw"},
                              _socket_request=lambda payload, timeout, what: asked.append(payload))
        with patch.object(q.os, "kill"), patch.object(q.os, "killpg") as killpg:
            q.App._sigkill(app)
        self.assertEqual(asked, [{"query": "code-coverage", "args": {"flush": True}}])
        killpg.assert_called_once_with(100, q.signal.SIGKILL)
        # Any other build is not asked: one query less before every kill.
        asked.clear()
        app.env = {}
        with patch.object(q.os, "kill"), patch.object(q.os, "killpg"):
            q.App._sigkill(app)
        self.assertEqual(asked, [])

    def test_an_unrecorded_kill_is_the_groups(self):
        proc = Mock(pid=100)
        app = SimpleNamespace(proc=proc, recording=False, pid=100, alive=lambda: True)
        with patch.object(q.os, "kill") as kill, patch.object(q.os, "killpg") as killpg:
            q.App._sigkill(app)
        kill.assert_not_called()
        killpg.assert_called_once_with(100, q.signal.SIGKILL)

    def test_traces_are_kept_only_with_findings(self):
        with tempfile.TemporaryDirectory() as scratch:
            traces = Path(scratch) / "rr"
            for name in ("launch-0", "launch-1"):
                (traces / name).mkdir(parents=True)
            self.assertEqual([p.name for p in q.finish_recordings(traces, keep=True)], ["launch-0", "launch-1"])
            self.assertEqual(q.finish_recordings(traces, keep=False), [])
            self.assertFalse(traces.exists())

    def test_the_whole_log_of_every_launch_is_kept(self):
        import gzip
        with tempfile.TemporaryDirectory() as scratch:
            work = Path(scratch) / "work"
            work.mkdir()
            (work / "microide.log").write_text("first launch\n")
            (work / "microide-1.log").write_text("second launch\n")
            q.App.save_run_logs(SimpleNamespace(work=work), Path(scratch) / "logs")
            self.assertEqual(gzip.open(Path(scratch) / "logs" / "microide-1.log.gz", "rt").read(), "second launch\n")
            self.assertTrue((Path(scratch) / "logs" / "microide.log.gz").is_file())



class WindowOriginTests(unittest.TestCase):
    """A window manager moves the window after launch -- a maximize undone, a
    fullscreen left, the app's own resize after a scale change -- and a press
    aimed at a window point lands where the window is now, not where it was:
    a double-click aimed at the empty title bar 70 px right of where the window
    had gone hit its Close button and quit the app (soak 7ab9a5476905)."""

    class _MovedWindow:
        def available(self):
            return True

        def origin(self, window):
            return (-70, 0)

    class _WindowDraggedOffScreen:
        """Openbox moved the window by an alt-drag until only its right edge,
        the title bar's Close, showed at the screen's left (soak 7ab9a5476905
        again): a press aimed further left on the window went to x 0 of the
        screen, X's nearest point, and quit the app."""

        def __init__(self):
            self.at = (-1022, 672)
            self.placed = []
            self.moves = []

        def available(self):
            return True

        def origin(self, window):
            return self.at

        def place(self, window, x, y):
            self.placed.append((window, x, y))
            self.at = (x, y)

        def move(self, x, y):
            self.moves.append((x, y))

    def _dragged_off(self):
        app = q.App.__new__(q.App)
        app.window = "4242"
        app.origin = (0, 0)
        app.size = (1440, 900)
        app._xt = self._WindowDraggedOffScreen()
        return app

    def test_a_press_off_the_screen_brings_the_window_back_first(self):
        app = self._dragged_off()
        app._x_move(358, 14)
        self.assertEqual(app._xt.placed, [(4242, 0, 0)])
        self.assertEqual(app._xt.moves, [(358, 14)])

    def test_a_press_on_the_screen_leaves_the_window_where_it_is(self):
        app = self._dragged_off()
        app._xt.at = (100, 50)
        app._x_move(358, 14)
        self.assertEqual(app._xt.placed, [])
        self.assertEqual(app._xt.moves, [(458, 64)])

    def test_a_window_point_maps_to_where_the_window_is_now(self):
        app = q.App.__new__(q.App)
        app.window = "4242"
        app.origin = (0, 0)
        app._xt = self._MovedWindow()
        self.assertEqual(app._root(725, 12), ("655", "12"))


class Latin1KeycodeTests(unittest.TestCase):
    """_map_latin1: each Latin-1 character gets one of the display's free keycodes."""

    FREE = "keycode  97 = \nkeycode  38 = a A a A\nkeycode 103 = \n"

    def app(self, *listings: str) -> q.App:
        app = q.App.__new__(q.App)
        app._latin1_keycodes, app._free_keycodes = {}, []
        app._xt_or_none = lambda: None
        app._await_typed_input = Mock()
        app.listings = list(listings)
        return app

    def typed(self, app: q.App, characters: str) -> list[bool]:
        def xmodmap(command, **_):
            return SimpleNamespace(stdout=app.listings.pop(0) if "-pke" in command else "")
        with patch.object(q.App, "tool_env", {}), patch.object(q.subprocess, "run", side_effect=xmodmap):
            return [app._map_latin1(char) for char in characters]

    def test_a_listing_that_came_back_empty_is_asked_for_again(self):
        app = self.app("", self.FREE)
        self.assertEqual(self.typed(app, "éé"), [False, True], "soak 0eb483aae74c: the empty answer was kept")
        self.assertEqual(app._latin1_keycodes, {"é": 103})

    def test_the_oldest_character_gives_up_its_keycode_once_they_are_all_taken(self):
        app = self.app(self.FREE)
        self.assertEqual(self.typed(app, "éàéü"), [True] * 4)
        self.assertEqual(app._latin1_keycodes, {"é": 103, "ü": 97})
        app._await_typed_input.assert_called_once_with()
