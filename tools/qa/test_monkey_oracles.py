#!/usr/bin/env python3
"""Unit tests for monkey_oracles that need no app: a fake answers the control
queries the oracle asks."""
from __future__ import annotations

import collections
import contextlib
import hashlib
import json
import os
import random
import re
import shlex
import time
import sys
import shutil
import tempfile
import functools
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import monkey_oracles  # noqa: E402
from monkey import project_git  # noqa: E402


class _RelaunchingApp:
    """Two projects; the second, the active one, holds an unsaved buffer. The
    relaunch behaves as the app's startup does: `microide <project>` opens THAT
    project instead of the saved workspace (WorkspaceLifecycleCoordinator), and a
    launch with no project restores every project of the workspace, the saved
    active one active and the others loading their tabs on first activation."""

    ROOTS = ("/p/a", "/p/b")

    def __init__(self) -> None:
        self.work = None
        self.project = "/p/a"
        self.actions: list[dict] = []
        self.lines: list[str] = []
        self.relaunched = False
        self.catalog = [0, 1]  # indices into ROOTS, in catalog order
        self.active = 1
        self.loaded = {0: True, 1: True}
        self.docs = {
            0: [{"path": "/p/a/x.txt", "dirty": False, "sha256": "aa", "project": "/p/a"}],
            1: [{"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "project": "/p/b"}],
        }
        # `editor.autosave`: with on_focus_change, leaving a project saves its
        # dirty buffers -- the save's transforms (a final newline) change them.
        self.autosave = "off"
        self.dies_on_relaunch = False

    def alive(self) -> bool:
        return not (self.relaunched and self.dies_on_relaunch)

    def query(self, verb, args=None):
        if not self.alive():
            raise q.QaFailure("the app is gone")
        if verb == "persistence":
            return {"staged": True}
        if verb == "projects":
            return [{"root": self.ROOTS[p], "index": i, "active": p == self.active, "loaded": self.loaded[p]}
                    for i, p in enumerate(self.catalog)]
        if verb == "settings":
            return [{"id": "editor.autosave", "value": self.autosave}]
        if verb == "status":
            return {"projectRoot": self.ROOTS[self.active]}
        if verb == "documents":
            shown = [p for p in self.catalog if self.loaded[p] and (p == self.active or (args or {}).get("all"))]
            return [dict(doc) for p in shown for doc in self.docs[p]]
        raise AssertionError(verb)

    def send_line(self, line, timeout=15.0, record=True):
        self.lines.append(line)
        if line == "project-next":
            if self.autosave == "on_focus_change":
                for doc in self.docs[self.active]:
                    if doc["dirty"]:
                        doc.update(dirty=False, sha256=doc["sha256"] + "-saved")
            at = self.catalog.index(self.active)
            self.active = self.catalog[(at + 1) % len(self.catalog)]
            self.loaded[self.active] = True
        return {}

    def record_external(self, row) -> None:
        # As App.record_external: the row itself. Wrapped in {"external": ...} it
        # read as an external step to `_churned`, which then excused every file
        # the disk check compares -- and no test here could see that check fire.
        self.actions.append(row)

    def crash_and_relaunch(self, project=None, between=None, restore_workspace=False) -> None:
        if between is not None:
            between()
        self.relaunched = True
        if restore_workspace:
            # The saved workspace: every project, the one active at the kill active.
            self.loaded = {p: p == self.active for p in self.catalog}
        else:
            # The command line's project alone; the other is not in the catalog.
            self.catalog = [self.ROOTS.index(project or self.project)]
            self.active = self.catalog[0]
            self.loaded = {p: p == self.active for p in (0, 1)}


class ForgetFilesOfTests(unittest.TestCase):
    def test_a_file_reached_through_a_link_is_forgotten_with_the_link(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "crlf.txt"
            target.write_text("x\r\n")
            link = Path(folder) / "link-to-crlf.txt"
            link.symlink_to("crlf.txt")
            other = Path(folder) / "other.txt"
            other.write_text("y\n")
            disk = {str(target): "a", str(link): "a", str(other): "b"}
            monkey_oracles._forget_files_of(disk, {str(link)})
            self.assertEqual(disk, {str(other): "b"},
                             "crlf.txt is the file the save through its link wrote; other.txt is not")


class TerminalOriginsTests(unittest.TestCase):
    def test_alive_shells_are_grouped_by_the_code_that_started_them(self) -> None:
        # Soak 2d33d0bc377e: 70 interactive shells alive under five panes, and the
        # evidence counted them without saying which path made them or whether
        # their sessions were ever stopped.
        log = "\n".join([
            "microide terminal-life: start pid=10",
            "  #1 microide(+0x10) [0x1]",
            "  #2 microide(+0x20) [0x2]",
            "microide terminal-life: start pid=11",
            "  #1 microide(+0x10) [0x1]",
            "  #2 microide(+0x20) [0x2]",
            "microide terminal-life: start pid=12",
            "  #1 microide(+0x30) [0x3]",
            "microide terminal-life: stop pid=12",
            "microide terminal-life: start pid=13",
            "  #1 microide(+0x30) [0x3]",
            "microide terminal-life: stop pid=13",
            "microide redraw frame: frame=1",
        ])
        text = monkey_oracles.terminal_origins(log, {10, 11, 12, 99})
        lines = text.splitlines()
        self.assertEqual(lines[0], "2 alive shell(s) started here: 10 (never stopped) 11 (never stopped)")
        self.assertEqual(lines[1:3], ["  #1 microide(+0x10) [0x1]", "  #2 microide(+0x20) [0x2]"])
        self.assertEqual(lines[3], "1 alive shell(s) started here: 12 (stopped, still alive)")
        self.assertEqual(lines[-1], "1 alive child(ren) with no traced start: 99")

    def test_no_trace_says_nothing(self) -> None:
        self.assertEqual(monkey_oracles.terminal_origins("microide redraw frame: frame=1\n", {5}),
                         "1 alive child(ren) with no traced start: 5\n")


class RemoteSideEvidenceTests(unittest.TestCase):
    def test_a_differing_file_carries_what_the_sync_engine_decided_about_it(self) -> None:
        # Soak 37ec61829b08: the evidence said "host: No such file or directory"
        # and the mirror's bytes, and nothing of which push, delete or resolution
        # left the user's file on one side only.
        with tempfile.TemporaryDirectory() as tmp:
            work, host, mirror = Path(tmp) / "work", Path(tmp) / "host", Path(tmp) / "mirror"
            for folder in (work, host / "qa-weird", mirror / "qa-weird"):
                folder.mkdir(parents=True)
            (mirror / "qa-weird" / "unreadable.txt").write_text("mine\n")
            (work / "microide.log").write_text(
                "microide mirror-sync: push path=qa-weird/unreadable.txt base=- status=error refused=1\n"
                "microide mirror-sync: push path=qa-weird/other.txt base=- status=ok\n"
                "microide buffer-io: write path=qa-weird/unreadable.txt bytes=5\n"
                "microide mirror-sync: host-delete path=qa-weird/unreadable.txt before\n")

            class _App:
                pass
            app = _App()
            app.work = str(work)
            oracle = monkey_oracles.RemoteConvergence(app, mirror, host, "remote-open qa-local:/h")
            evidence = oracle._side_evidence("qa-weird/unreadable.txt")
            self.assertEqual(evidence["diff-qa-weird__unreadable.txt.sync.txt"].decode().splitlines(), [
                "microide.log: microide mirror-sync: push path=qa-weird/unreadable.txt base=- status=error refused=1",
                "microide.log: microide mirror-sync: host-delete path=qa-weird/unreadable.txt before",
            ])


    def test_the_lines_of_a_kind_are_the_newest_across_the_runs_launches(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "microide.log").write_text(
                "microide mirror-sync: listing manifest=3 rows=9 gone=0\n"
                "microide mirror-sync: pull path=a.txt base=-\n"
                "microide remote: manifest=4 unrelated\n"
                "microide mirror-sync: delta manifest=4 rows=0 gone=2\n"
                "microide mirror-sync: delta-older-than-the-listing manifest=2 stored_manifest=4\n")

            class _App:
                pass
            app = _App()
            app.work = str(work)
            self.assertEqual(monkey_oracles._logged_lines(app, "microide mirror-sync:", " manifest=", 2), [
                "microide.log: microide mirror-sync: delta manifest=4 rows=0 gone=2",
                "microide.log: microide mirror-sync: delta-older-than-the-listing manifest=2 stored_manifest=4",
            ])
            app.work = None
            self.assertEqual(monkey_oracles._logged_lines(app, "microide mirror-sync:", " manifest=", 2), [])


class Kill9OracleTests(unittest.TestCase):
    def test_the_first_wait_is_for_the_active_projects_buffers_alone(self) -> None:
        # A background project's buffer can only come back through the lap; the
        # wait before it waited for that one too and ran to its 10 s deadline
        # on every such kill.
        app = _RelaunchingApp()
        app.active = 0  # the dirty buffer is in the background project
        oracle = monkey_oracles.DataOracle(app)
        clock = _FaultClock(mock.Mock())
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual(found, [], found)
        self.assertLess(clock.now, 3.0, "no wait for a buffer the lap has not loaded")

    def _merge_result_beside_the_files_buffer(self, result_back: bool) -> list:
        """A merge's typed result and the file's own unsaved buffer (a diff's
        side), one path, two texts. The relaunch brings the file's buffer back on
        the file and, when `result_back`, the result in an Untitled tab."""
        app = _RelaunchingApp()
        path = "/p/b/scheduler.cpp"
        app.docs[1] = [{"path": path, "dirty": True, "sha256": "file", "bytes": 910, "project": "/p/b",
                        "title": "compare: scheduler.cpp", "surface": "compare"},
                       {"path": path, "dirty": True, "sha256": "result", "bytes": 669, "project": "/p/b",
                        "title": "merge: scheduler.cpp", "surface": "merge"}]
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = [{"path": path, "dirty": True, "sha256": "file", "bytes": 910, "project": "/p/b",
                            "title": "compare: scheduler.cpp", "surface": "compare"}]
            if result_back:
                app.docs[1].append({"path": "", "dirty": True, "sha256": "result", "bytes": 669,
                                    "project": "/p/b", "title": "Untitled-1", "surface": "editor"})
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            return [f[1] for f in oracle.kill9_and_check(random.Random(1), waited=True)]

    def test_a_merge_result_beside_the_files_unsaved_buffer_comes_back_untitled(self) -> None:
        # Soak 02922e8eed90: both texts were keyed by the one path; the result
        # now comes back in an Untitled tab, and the file's buffer on the file.
        self.assertEqual(self._merge_result_beside_the_files_buffer(result_back=True), [])

    def test_a_merge_result_beside_the_files_buffer_that_is_lost_is_reported(self) -> None:
        found = self._merge_result_beside_the_files_buffer(result_back=False)
        self.assertEqual(len(found), 1, found)
        self.assertIn("the unsaved merge result for scheduler.cpp did not come back", found[0])

    def _merge_tab_beside_the_files_buffer(self, back: list[tuple[str, str]],
                                           before: tuple = (("editor", "file"), ("merge", "result"))) -> list:
        """A merge opened on its four files, which the session brings back as
        the merge it was, beside the file's own unsaved buffer. `back`: the
        (surface, sha) of the unsaved buffers on the file after the relaunch."""
        def docs(texts):
            return [{"path": "/p/b/out.txt", "dirty": True, "sha256": sha, "bytes": 2826 if sha == "file" else 2163,
                     "project": "/p/b", "title": "out.txt", "surface": surface} for surface, sha in texts]
        app = _RelaunchingApp()
        app.docs[1] = docs(before)
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = docs(back)
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        clock = _FaultClock(mock.Mock())
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep):
            return [f[1] for f in oracle.kill9_and_check(random.Random(1), waited=True)]

    def test_a_merge_that_comes_back_as_itself_beside_the_files_buffer_is_clean(self) -> None:
        # Both were keyed by the one path: the merge read as the file's buffer
        # with other content, and as a result that had not come back.
        self.assertEqual(self._merge_tab_beside_the_files_buffer([("editor", "file"), ("merge", "result")]), [])
        self.assertEqual(self._merge_tab_beside_the_files_buffer([("merge", "result"), ("editor", "file")]), [])

    def test_a_lone_merge_comes_back_as_itself_or_as_its_files_buffer(self) -> None:
        for surface in ("merge", "editor"):
            self.assertEqual(self._merge_tab_beside_the_files_buffer([(surface, "result")], (("merge", "result"),)), [])

    def test_a_merge_is_told_from_an_unedited_merge_of_the_same_file(self) -> None:
        # Two panes, each with a merge into out.txt, one of them edited: the edited
        # one came back, and the other, listed after it, was taken for it (soak
        # 42af1f5db2df).
        edited = (("merge", "result"),)
        for back in ([("merge", "result"), ("merge", "other")], [("merge", "other"), ("merge", "result")]):
            self.assertEqual(self._merge_tab_beside_the_files_buffer(back, edited), [], back)
        found = self._merge_tab_beside_the_files_buffer([("merge", "other")], edited)
        self.assertEqual(len(found), 1, found)
        self.assertIn("out.txt came back after a kill -9 with different content", found[0])

    def test_either_text_lost_or_changed_beside_a_merge_that_comes_back_is_reported(self) -> None:
        lost = self._merge_tab_beside_the_files_buffer([("merge", "result")])
        self.assertEqual(len(lost), 1, lost)
        self.assertIn("the unsaved buffer out.txt did not come back after a kill -9", lost[0])
        for back in ([("editor", "file")], [("editor", "file"), ("merge", "other")]):
            self.assertEqual(self._merge_tab_beside_the_files_buffer(back),
                             ["the unsaved merge result for out.txt did not come back after a kill -9 (its file's own "
                              "buffer holds other unsaved text)"], back)
        self.assertEqual(self._merge_tab_beside_the_files_buffer([("editor", "other"), ("merge", "result")]),
                         ["the unsaved buffer out.txt came back after a kill -9 with different content (2826 -> 2163 "
                          "bytes)"])

    def _two_merge_results_for_one_file(self, back: tuple) -> list:
        """Two merges of one conflict, each with its own typed result and no
        unsaved buffer of the file. `back` is what the relaunch restores: (the
        sha on the file, the sha in an Untitled tab or None)."""
        app = _RelaunchingApp()
        path = "/p/b/scheduler.cpp"
        app.docs[1] = [{"path": path, "dirty": True, "sha256": "left", "bytes": 656, "project": "/p/b",
                        "title": "merge: scheduler.cpp", "surface": "merge"},
                       {"path": path, "dirty": True, "sha256": "right", "bytes": 658, "project": "/p/b",
                        "title": "merge: scheduler.cpp", "surface": "merge"}]
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            on_the_file, untitled = back
            app.docs[1] = [{"path": path, "dirty": True, "sha256": on_the_file, "bytes": 656, "project": "/p/b",
                            "title": "scheduler.cpp", "surface": "editor"}]
            if untitled is not None:
                app.docs[1].append({"path": "", "dirty": True, "sha256": untitled, "bytes": 658,
                                    "project": "/p/b", "title": "Untitled-1", "surface": "editor"})
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            return [f[1] for f in oracle.kill9_and_check(random.Random(1), waited=True)]

    def test_two_merge_results_for_one_file_come_back_one_on_the_file_one_untitled(self) -> None:
        # Soak 02922e8eed90 again: both results were keyed by the one path, and
        # the one that came back Untitled read as the file's with other content.
        self.assertEqual(self._two_merge_results_for_one_file(("left", "right")), [])
        self.assertEqual(self._two_merge_results_for_one_file(("right", "left")), [])

    def test_a_merge_result_lost_to_another_merge_of_its_file_is_reported(self) -> None:
        self.assertEqual(self._two_merge_results_for_one_file(("left", None)),
                         ["the unsaved merge result for scheduler.cpp did not come back after a kill -9 "
                          "(another merge of the file holds another unsaved result)"])
        self.assertEqual(self._two_merge_results_for_one_file(("left", "left")),
                         ["the unsaved merge result for scheduler.cpp did not come back after a kill -9 "
                          "(another merge of the file holds another unsaved result)"])

    def test_two_merges_of_one_file_that_both_come_back_as_merges_are_two_buffers(self) -> None:
        # Soak b611fde5c7a5: what was read before the lap over the projects was
        # kept by path and surface, so the second merge stood in for the first.
        app = _RelaunchingApp()
        app.docs[1] = [{"path": "/p/b/out.txt", "dirty": True, "sha256": sha, "bytes": 656, "project": "/p/b",
                        "title": "merge: out.txt", "surface": "merge", "group": group}
                       for group, sha in enumerate(("left", "right"))]
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            self.assertEqual(oracle.kill9_and_check(random.Random(1), waited=True), [])
        self.assertEqual([d["sha256"] for d in oracle.last_kill["after"]
                          if d["path"] == "/p/b/out.txt"], ["left", "right"])

    def test_a_lone_merge_result_that_comes_back_changed_is_the_files_changed_buffer(self) -> None:
        app = _RelaunchingApp()
        path = "/p/b/scheduler.cpp"
        app.docs[1] = [{"path": path, "dirty": True, "sha256": "result", "bytes": 669, "project": "/p/b",
                        "title": "merge: scheduler.cpp", "surface": "merge"}]
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = [{"path": path, "dirty": True, "sha256": "other", "bytes": 70, "project": "/p/b",
                            "title": "scheduler.cpp", "surface": "editor"}]
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = [f[1] for f in oracle.kill9_and_check(random.Random(1), waited=True)]
        self.assertEqual(found, ["the unsaved buffer scheduler.cpp came back after a kill -9 with different content "
                                 "(669 -> 70 bytes)"])

    def test_a_result_on_the_file_is_not_the_result_beside_the_files_buffer(self) -> None:
        # The file's buffer came back holding the result's text: the result is
        # not back beside it, whatever the path's buffer says.
        app = _RelaunchingApp()
        path = "/p/b/scheduler.cpp"
        app.docs[1] = [{"path": path, "dirty": True, "sha256": "file", "bytes": 910, "project": "/p/b",
                        "title": "scheduler.cpp", "surface": "editor"},
                       {"path": path, "dirty": True, "sha256": "result", "bytes": 669, "project": "/p/b",
                        "title": "merge: scheduler.cpp", "surface": "merge"}]
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = [{"path": path, "dirty": True, "sha256": "result", "bytes": 669, "project": "/p/b",
                            "title": "scheduler.cpp", "surface": "editor"}]
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = [f[1] for f in oracle.kill9_and_check(random.Random(1), waited=True)]
        self.assertIn("the unsaved merge result for scheduler.cpp did not come back after a kill -9 "
                      "(its file's own buffer holds other unsaved text)", found)

    def _merge_result_its_autosave_wrote_last(self, also_unsaved: tuple = ()) -> list:
        """The autosave wrote the file's own buffer, then the merge result,
        before the kill; `also_unsaved` are buffers the relaunch loses."""
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "scheduler.cpp"
            path.write_bytes(b"base\n")
            buffer, result = b"buffer text\n", b"result text\n"

            def sha(text: bytes) -> str:
                return hashlib.sha256(text).hexdigest()
            app = _RelaunchingApp()
            app.docs[1] = [{"path": str(path), "dirty": True, "sha256": sha(buffer), "bytes": len(buffer),
                            "project": "/p/b", "title": "scheduler.cpp", "surface": "editor"},
                           {"path": str(path), "dirty": True, "sha256": sha(result), "bytes": len(result),
                            "project": "/p/b", "title": "merge: scheduler.cpp", "surface": "merge"},
                           *also_unsaved]
            log = [b""]
            app._log_size = lambda: len(log[0])
            app.log_since = lambda offset, max_bytes=0: log[0][offset:].decode()
            relaunch = app.crash_and_relaunch

            def autosave_then_relaunch(*args, **kwargs):
                for text in (buffer, result):
                    path.write_bytes(text)
                    log[0] += (f"microide buffer-io: write path={path} doc=0x1 rev=2 dirty=0 bytes={len(text)} "
                               f"sha={sha(text)[:12]} disk_exists=1 disk_size={len(text)} disk_mtime=1 "
                               f"disk_racy=0\n").encode()
                relaunch(*args, **kwargs)
                app.docs[1] = []
            app.crash_and_relaunch = autosave_then_relaunch
            oracle = monkey_oracles.DataOracle(app)
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None), \
                    mock.patch.object(monkey_oracles.time, "monotonic", side_effect=range(0, 10**6, 100)):
                return [message for _, message in oracle.kill9_and_check(random.Random(1), waited=True)]

    def test_a_merge_result_its_autosave_wrote_last_is_on_its_file(self) -> None:
        # Soak 3caa19fc36c2: the file holds the result: it was saved, not lost,
        # and the relaunch reopened the path clean.
        self.assertEqual(self._merge_result_its_autosave_wrote_last(), [])

    def test_a_buffer_lost_beside_a_saved_merge_result_is_still_reported(self) -> None:
        lost = {"path": "", "dirty": True, "sha256": "typed", "bytes": 5, "project": "/p/b",
                "title": "Untitled-3", "surface": "editor"}
        found = self._merge_result_its_autosave_wrote_last(also_unsaved=(lost,))
        self.assertEqual(len(found), 1, found)
        self.assertIn("the unsaved buffer Untitled-3 did not come back", found[0])

    def test_a_restored_project_that_has_not_loaded_is_loaded_before_the_compare(self) -> None:
        app = _RelaunchingApp()
        app.active = 0  # the buffer's project is a background one at the kill
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual(found, [], found)
        self.assertEqual(app.active, 0, "the lap ends on the project the relaunch made active")

    def test_the_relaunch_restores_the_workspace_not_only_the_run_project(self) -> None:
        # Soak e946ec9333d7: the relaunch named the run's project on its command
        # line, which opens that project INSTEAD of the saved workspace, so every
        # unsaved buffer of a second project read as lost -- though its session
        # record held them and reopening the project brought them back.
        app = _RelaunchingApp()
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual(found, [], found)
        self.assertEqual([app.ROOTS[p] for p in app.catalog], ["/p/a", "/p/b"])


    def _deferred_after_a_save(self, disk: bytes) -> list:
        """The unsaved buffer was written by an autosave just before the kill, so
        the relaunch reopens its tab clean and deferred -- not read until shown,
        and so absent from `documents` -- with `disk` in its file."""
        import hashlib
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "README.md"
            path.write_bytes(disk)
            app = _RelaunchingApp()
            app.active = 1
            app.docs[1] = [{"path": str(path), "dirty": True, "project": "/p/b",
                            "sha256": hashlib.sha256(b"unsaved text").hexdigest()}]
            relaunch = app.crash_and_relaunch

            def relaunch_deferred(*args, **kwargs):
                relaunch(*args, **kwargs)
                app.docs[1] = []  # the tab is back, its content still pending
            app.crash_and_relaunch = relaunch_deferred
            oracle = monkey_oracles.DataOracle(app)
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None), \
                    mock.patch.object(monkey_oracles.time, "monotonic", side_effect=range(0, 10**6, 100)):
                return oracle.kill9_and_check(random.Random(1), waited=True)

    def test_a_buffer_saved_before_the_kill_is_not_lost_though_its_tab_is_deferred(self) -> None:
        # Soak 93826423aa06: autosave wrote README.md, the kill landed in that
        # write's durable sequence, and the relaunch reopened the tab clean and
        # deferred -- the file holds the buffer -- which `documents` does not list.
        self.assertEqual(self._deferred_after_a_save(b"unsaved text"), [])

    def test_a_buffer_absent_after_the_kill_whose_file_does_not_hold_it_is_lost(self) -> None:
        # The negative control: the file has other bytes, so the buffer is gone.
        found = self._deferred_after_a_save(b"older text")
        self.assertEqual(len(found), 1, found)
        self.assertIn("did not come back", found[0][1])

    def test_a_relaunch_that_dies_is_the_crash_oracles_not_lost_buffers(self) -> None:
        # Soak 44f627613868 / 19ae56e0efeb on 9c39ef987: the compositor closed the
        # relaunched app's display, it quit, and every query answered nothing --
        # each unsaved buffer was reported lost though the app had restored them.
        app = _RelaunchingApp()
        app.dies_on_relaunch = True
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None), \
                mock.patch.object(monkey_oracles.time, "monotonic", side_effect=range(0, 10**6, 100)):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual([f for f in found if f[0] == "data"], [], found)

    def test_a_save_the_oracles_own_lap_made_is_not_a_changed_buffer(self) -> None:
        # Soak 0afa15c55c0f: with autosave on focus change, the lap that loads the
        # other projects is the user leaving each one, and saves its buffers.
        app = _RelaunchingApp()
        app.active = 0  # the buffer's project loads only through the lap
        app.autosave = "on_focus_change"
        oracle = monkey_oracles.DataOracle(app)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual(found, [], found)

    def test_a_restored_buffer_read_before_the_lap_is_still_compared(self) -> None:
        # The active project's buffers are read before any lap: one that came back
        # different is reported, autosave or not.
        app = _RelaunchingApp()
        app.autosave = "on_focus_change"
        oracle = monkey_oracles.DataOracle(app)
        original_relaunch = app.crash_and_relaunch

        def relaunch_changing(*args, **kwargs):
            original_relaunch(*args, **kwargs)
            app.docs[1][0] = {**app.docs[1][0], "sha256": "changed"}
        app.crash_and_relaunch = relaunch_changing
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            found = oracle.kill9_and_check(random.Random(1), waited=True)
        self.assertEqual(len(found), 1, found)
        self.assertIn("different content", found[0][1])


    def test_a_lap_save_through_a_symlinked_folder_is_not_an_unsaved_change(self) -> None:
        # Soak ce9c3a0386c3: qa-weird/loop links to qa-weird, and a second project
        # rooted at the link held a dirty buffer of a file the first project had
        # open clean under its own path. The lap's autosave wrote that buffer, and
        # the clean tab's file -- the same file -- read as changed by nothing.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "a"
            root.mkdir()
            (root / "x.txt").write_text("before\n")
            (root / "loop").symlink_to(".")
            clean, alias = root / "x.txt", root / "loop" / "x.txt"

            class _AliasingApp(_RelaunchingApp):
                ROOTS = (str(root), str(root / "loop"))

                def __init__(self) -> None:
                    super().__init__()
                    self.project = self.ROOTS[0]
                    self.docs = {
                        0: [{"path": str(clean), "dirty": False, "project": self.ROOTS[0],
                             "sha256": monkey_oracles._sha256_file(clean)}],
                        1: [{"path": str(alias), "dirty": True, "sha256": "edited",
                             "project": self.ROOTS[1]}],
                    }

                def send_line(self, line, timeout=15.0, record=True):
                    if line == "project-next" and self.autosave == "on_focus_change":
                        for doc in self.docs[self.active]:
                            if doc["dirty"]:
                                Path(doc["path"]).write_text("edited and saved\n")
                    return super().send_line(line, timeout, record)

            app = _AliasingApp()
            app.active = 0  # the buffer's project loads, and is left, through the lap
            app.autosave = "on_focus_change"
            oracle = monkey_oracles.DataOracle(app)
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
                found = oracle.kill9_and_check(random.Random(1), waited=True)
            self.assertEqual(clean.read_text(), "edited and saved\n", "the lap saved through the link")
            self.assertEqual(found, [], found)

    def _autosaved_before_the_kill(self, holds: bool) -> list:
        """`editor.autosave = after_delay` wrote the dirty buffer between the
        oracle's snapshot and the kill; a clean tab shows the same file through a
        link. The relaunch brings the buffer back clean; `holds` says whether its
        file holds what it came back with."""
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "a"
            root.mkdir()
            target = root / "names.txt"
            target.write_text("before\n")
            link = root / "link0"
            link.symlink_to("names.txt")
            edited = b"edited\n"

            class _AutosavingApp(_RelaunchingApp):
                ROOTS = (str(root), "/p/b")

                def __init__(self) -> None:
                    super().__init__()
                    self.project = self.ROOTS[0]
                    self.active = 0
                    self.docs = {
                        0: [{"path": str(target), "dirty": True, "project": self.ROOTS[0],
                             "sha256": hashlib.sha256(edited).hexdigest()},
                            {"path": str(link), "dirty": False, "project": self.ROOTS[0],
                             "sha256": monkey_oracles._sha256_file(link)}],
                        1: [],
                    }

                def crash_and_relaunch(self, *args, **kwargs) -> None:
                    target.write_bytes(edited if holds else b"a different save\n")
                    self.docs[0][0] = {**self.docs[0][0], "dirty": False}
                    self.docs[0][1] = {**self.docs[0][1], "sha256": monkey_oracles._sha256_file(link)}
                    super().crash_and_relaunch(*args, **kwargs)

            oracle = monkey_oracles.DataOracle(_AutosavingApp())
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
                return oracle.kill9_and_check(random.Random(1), waited=True)

    def test_an_autosave_before_the_kill_is_not_a_lost_save_or_a_changed_link(self) -> None:
        # Soak 1bee2822b458 / fd10a1441e1d: the buffer was reported "marked saved;
        # its file does not hold it" without the file being read, and the link to
        # the file the autosave wrote as "changed on disk, and nothing saved it".
        self.assertEqual(self._autosaved_before_the_kill(holds=True), [])

    def test_a_buffer_back_clean_whose_file_does_not_hold_it_is_still_reported(self) -> None:
        found = [f[1] for f in self._autosaved_before_the_kill(holds=False)]
        self.assertIn("the unsaved buffer names.txt came back after a kill -9 marked saved; "
                      "its file does not hold it", found)

    def _transformed_by_the_autosave(self, logged: bytes) -> list:
        """The autosave wrote the dirty buffer before the kill with a final newline
        added, and the relaunch reopened its tab clean and deferred (absent from
        `documents`). The killed process logged writing `logged`."""
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "no-final-newline.txt"
            path.write_bytes(b"text")
            app = _RelaunchingApp()
            app.docs[1] = [{"path": str(path), "dirty": True, "project": "/p/b",
                            "sha256": hashlib.sha256(b"text edited").hexdigest()}]
            log = [b""]
            app._log_size = lambda: len(log[0])
            app.log_since = lambda offset, max_bytes=0: log[0][offset:].decode()
            relaunch = app.crash_and_relaunch

            def autosave_then_relaunch(*args, **kwargs):
                path.write_bytes(b"text edited\n")
                sha = hashlib.sha256(logged).hexdigest()[:12]
                log[0] += (f"microide buffer-io: write path={path} doc=0x1 rev=2 dirty=0 bytes={len(logged)} "
                           f"sha={sha} disk_exists=1 disk_size=12 disk_mtime=1 disk_racy=0\n").encode()
                relaunch(*args, **kwargs)
                app.docs[1] = []  # back clean and deferred
            app.crash_and_relaunch = autosave_then_relaunch
            oracle = monkey_oracles.DataOracle(app)
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None), \
                    mock.patch.object(monkey_oracles.time, "monotonic", side_effect=range(0, 10**6, 100)):
                return oracle.kill9_and_check(random.Random(1), waited=True)

    def test_a_save_with_transforms_before_the_kill_is_not_a_lost_buffer(self) -> None:
        # 1bee2822b458's run: autosave wrote rtl.txt, code.py and
        # no-final-newline.txt -- trailing whitespace trimmed, a final newline
        # added -- and the relaunch reopened them clean and deferred; the file was
        # not the snapshot's text, so all three read as "did not come back".
        self.assertEqual(self._transformed_by_the_autosave(b"text edited\n"), [])

    def test_a_logged_save_the_file_does_not_hold_does_not_excuse_a_lost_buffer(self) -> None:
        found = self._transformed_by_the_autosave(b"something else\n")
        self.assertEqual(len(found), 1, found)
        self.assertIn("did not come back", found[0][1])

    def test_a_buffer_back_clean_through_the_saves_transforms_is_not_changed(self) -> None:
        # fd10a1441e1d's verify: rtl.txt, dirty at 4103 bytes, came back CLEAN at
        # 4104 -- the autosave added the final newline -- and read as "came back
        # with different content", though the app logged writing those 4104 bytes.
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "rtl.txt"
            path.write_bytes(b"text")
            saved = b"text edited\n"
            app = _RelaunchingApp()
            app.docs[1] = [{"path": str(path), "dirty": True, "project": "/p/b",
                            "sha256": hashlib.sha256(b"text edited").hexdigest()}]
            log = [b""]
            app._log_size = lambda: len(log[0])
            app.log_since = lambda offset, max_bytes=0: log[0][offset:].decode()
            relaunch = app.crash_and_relaunch

            def autosave_then_relaunch(*args, **kwargs):
                path.write_bytes(saved)
                sha = hashlib.sha256(saved).hexdigest()
                log[0] += (f"microide buffer-io: write path={path} doc=0x1 rev=2 dirty=0 bytes={len(saved)} "
                           f"sha={sha[:12]} disk_exists=1 disk_size=12 disk_mtime=1 disk_racy=0\n").encode()
                relaunch(*args, **kwargs)
                app.docs[1] = [{**app.docs[1][0], "dirty": False, "sha256": sha}]
            app.crash_and_relaunch = autosave_then_relaunch
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
                found = monkey_oracles.DataOracle(app).kill9_and_check(random.Random(1), waited=True)
            self.assertEqual(found, [], found)

    def test_a_link_to_a_file_the_app_rewrote_unchanged_is_not_reported(self) -> None:
        # fd10a1441e1d's verify: the autosave rewrote "名前 with spaces.txt" with the
        # text it already held (its buffer dirty, its content not), so that buffer
        # took the "file holds the snapshot" branch -- which excused nothing -- and
        # link0, a link to it whose clean tab predates the save, read as changed.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "a"
            root.mkdir()
            target = root / "names.txt"
            target.write_text("old\n")
            link = root / "link0"
            link.symlink_to("names.txt")

            class _App(_RelaunchingApp):
                ROOTS = (str(root), "/p/b")

                def __init__(self) -> None:
                    super().__init__()
                    self.project = self.ROOTS[0]
                    self.active = 0
                    self.docs = {0: [{"path": str(link), "dirty": False, "project": self.ROOTS[0],
                                      "sha256": monkey_oracles._sha256_file(link)}], 1: []}

            app = _App()
            log = [b""]
            app._log_size = lambda: len(log[0])
            app.log_since = lambda offset, max_bytes=0: log[0][offset:].decode()
            relaunch = app.crash_and_relaunch

            def save_then_relaunch(*args, **kwargs):
                target.write_text("new\n")
                sha = monkey_oracles._sha256_file(target)
                log[0] += (f"microide buffer-io: write path={target} doc=0x1 rev=2 dirty=0 bytes=4 "
                           f"sha={sha[:12]} disk_exists=1 disk_size=4 disk_mtime=1 disk_racy=0\n").encode()
                relaunch(*args, **kwargs)
            app.crash_and_relaunch = save_then_relaunch
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
                found = monkey_oracles.DataOracle(app).kill9_and_check(random.Random(1), waited=True)
            self.assertEqual(found, [], found)

    def test_the_write_lines_name_paths_with_spaces(self) -> None:
        log = ("microide buffer-io: write path=/a/ünï cødé/名前 with spaces.txt doc=0x7 rev=103 dirty=0 "
               "bytes=16 sha=ce68aabc783e disk_exists=1 disk_size=16 disk_mtime=1 disk_racy=1\n"
               "microide buffer-io: session-stage path=/a/b.txt doc=0x8 rev=1 dirty=1 bytes=1 sha=aa\n")
        self.assertEqual(monkey_oracles._writes_logged(log), {"/a/ünï cødé/名前 with spaces.txt": "ce68aabc783e"})

    def test_a_clean_file_changed_by_no_save_is_still_reported(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "a"
            root.mkdir()
            clean = root / "x.txt"
            clean.write_text("before\n")

            class _ChangingApp(_RelaunchingApp):
                ROOTS = (str(root), "/p/b")

                def __init__(self) -> None:
                    super().__init__()
                    self.project = self.ROOTS[0]
                    self.docs[0] = [{"path": str(clean), "dirty": False, "project": self.ROOTS[0],
                                     "sha256": monkey_oracles._sha256_file(clean)}]

                def crash_and_relaunch(self, *args, **kwargs) -> None:
                    super().crash_and_relaunch(*args, **kwargs)
                    clean.write_text("changed by the relaunch\n")

            app = _ChangingApp()
            oracle = monkey_oracles.DataOracle(app)
            with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                    mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
                found = oracle.kill9_and_check(random.Random(1), waited=True)
            self.assertEqual([f[1] for f in found],
                             ["x.txt changed on disk across a kill -9 and relaunch, and nothing saved it"])


class CaretBoundsReportTests(unittest.TestCase):
    LOG = ("microide redraw frame: frame=1\n"
           "microide caret-bounds: after a move or an edit: /p/bom.txt has its caret at 2:801 "
           "(line length 0, 3 lines); the code that left it:\n"
           "  #1 /soak/bin/microide(+0xc4ccdc) [0x629b2a4b4cdc]\n"
           "  #2 /usr/lib/x86_64-linux-gnu/libc.so.6(__libc_start_main+0x88) [0x700eee22a718]\n"
           "microide input: key=Return\n")

    def test_without_a_binary_the_report_is_kept_as_logged(self) -> None:
        self.assertEqual(monkey_oracles.caret_bounds_reports(self.LOG), "".join(self.LOG.splitlines(True)[1:4]))

    def test_with_a_binary_the_frames_go_through_the_crash_stack_resolver(self) -> None:
        # Soak 872c8984d39b: the raw offsets cost a hand addr2line run. With no
        # such binary the resolver keeps the offsets, numbered in the crash-stack
        # shape; with the soak's binary they name the function and line.
        text = monkey_oracles.caret_bounds_reports(self.LOG, Path("/nonexistent/microide"))
        lines = text.splitlines()
        self.assertTrue(lines[0].startswith("microide caret-bounds: after a move or an edit"))
        self.assertEqual(lines[1], "#0 0xc4ccdc in ?? ?? [microide+0xc4ccdc]")
        self.assertEqual(lines[2], "#1 0x88 in __libc_start_main ?? [libc.so.6+0x88]")


class IdleEvidenceTests(unittest.TestCase):
    """Soak a64655101a5a: an idle app redrawing 60 times a second, and the evidence
    could not say what it redrew. The frames' dirty bounds name the surface."""

    def test_the_repainted_bounds_name_the_elements_under_them(self) -> None:
        app = mock.Mock()
        app.ui.return_value = {"elements": [
            {"name": "tab:README.md", "rect": [125, 18, 80, 14]},
            {"name": "status:line-column", "rect": [900, 300, 60, 12]},
        ]}
        oracle = monkey_oracles.IdleOracle(app)
        frames = [f"microide redraw frame: frame={i} reason=scheduled-partial dirty=1 clips=1 "
                  f"elapsed=1.0 ms bounds=120,16,200,18" for i in range(5)]
        frames.append("microide redraw frame: frame=9 reason=event-partial bounds=0,0,0,0")
        lines = oracle._repainted_regions(frames)
        self.assertEqual(lines[0], "repainted bounds (x,y,w,h), most common first:")
        self.assertIn("5  120,16,200,18  under: tab:README.md", lines[1])
        self.assertNotIn("status:line-column", lines[1])

    def test_the_frames_are_counted_by_the_event_that_asked_for_them(self) -> None:
        # Soak a64655101a5a: 60 event-partial frames a second, and nothing said
        # which event kept asking.
        app = mock.Mock()
        app.ui.return_value = {"elements": []}
        oracle = monkey_oracles.IdleOracle(app)
        frames = [f"microide redraw frame: frame={i} reason=event-partial bounds=0,86,515,1198 event=plugin-thread"
                  for i in range(4)]
        frames.append("microide redraw frame: frame=9 reason=event-partial bounds=0,86,515,1198 event=0x400")
        lines = oracle._repainted_regions(frames)
        self.assertEqual(lines[0], "frames by the event that asked for them: 4 x plugin-thread, 1 x 0x400")

    def test_frames_without_bounds_add_nothing(self) -> None:
        oracle = monkey_oracles.IdleOracle(mock.Mock())
        self.assertEqual(oracle._repainted_regions(["microide redraw frame: frame=1 dirty=1"]), [])


class ResourceOracleTests(unittest.TestCase):
    """Soak 6da9bc4a526a / d1e39df0281e / bdea62052550: the terminal profile keeps
    up to 200 terminals open, each with its pty, reader thread and shell, and every
    run crossed the fixed budgets with nothing leaked (20 opened and closed return
    to the baseline exactly). What the open panes hold is not growth."""

    def test_a_leak_finding_says_which_threads_and_where_the_memory_is(self) -> None:
        # The counts alone said "threads grew by 70" and "rss grew by 1.6 GB";
        # the bundle names the threads against the baseline and the mappings.
        import collections
        import os
        oracle = monkey_oracles.ResourceOracle.__new__(monkey_oracles.ResourceOracle)
        oracle.baseline_threads = collections.Counter({"gone-worker": 3})
        oracle.app = None  # no run: no log to read terminal starts from
        oracle.rss_steps = []
        evidence = oracle._what_it_holds(os.getpid())
        threads = evidence["threads.txt"].decode()
        self.assertIn("(   3, -3)  gone-worker", threads)
        self.assertIn("largest resident mappings (kB):", evidence["memory.txt"].decode())
        self.assertIn("% zero", evidence["memory-contents.txt"].decode())


    def test_the_rss_timeline_names_the_actions_of_the_largest_growth(self) -> None:
        # Soak e53948e728c8: 3.5 GB held after 150 steps, sampled every 50, and
        # nothing said which action took it.
        app = mock.Mock()
        app.actions = [{"key": "a"}, {"key": "b"}, {"foreign-clipboard": "x" * 1000}, {"key": "c"}]
        oracle = monkey_oracles.ResourceOracle(app)
        oracle.rss_steps = [(0, 1, 100), (1, 2, 110), (2, 3, 900_000), (3, 4, 900_010)]
        timeline = oracle.rss_timeline(jumps=1, around=0)
        self.assertIn("+899890 kB between step 1 and step 2 (actions 2..3):", timeline)
        self.assertIn('"foreign-clipboard": "xxxx', timeline)
        self.assertIn("(1025 chars)", timeline)

    def _oracle(self, samples):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        it = iter(samples)

        def sample():
            current = next(it)
            oracle.samples.append(current)
            if oracle.baseline is None:
                oracle.baseline = current
            return current
        oracle.sample = sample  # type: ignore[method-assign]
        return oracle

    def test_open_terminals_are_not_a_leak(self) -> None:
        start = {"fds": 33, "threads": 50, "children": 1, "rss_kb": 1, "panes": 1}
        many = {"fds": 33 + 3 * 120, "threads": 50 + 120, "children": 121, "rss_kb": 1, "panes": 121}
        oracle = self._oracle([start, many])
        oracle.check()
        self.assertEqual(oracle.check(), [])

    def test_an_unanswered_pane_count_keeps_the_last_answer(self) -> None:
        # Soak d1e39df0281e / bdea62052550 again: a terminal-profile run with 84
        # panes open stopped answering queries at its end, the count read 0, and
        # its shells and reader threads were reported as leaked.
        app = mock.Mock()
        app.proc.poll.return_value = None
        app.pid = os.getpid()
        app.query.side_effect = [[{"terminalPanes": 84}], RuntimeError("no control socket to connect to")]
        oracle = monkey_oracles.ResourceOracle(app)
        self.assertEqual(oracle.sample()["panes"], 84)
        self.assertEqual(oracle.sample()["panes"], 84, "the panes still open, not none")

    def test_panes_are_counted_from_terminals_when_projects_is_not_a_list(self) -> None:
        app = mock.Mock()
        app.query.side_effect = lambda name: None if name == "projects" else [{"panes": [1, 2]}, {"panes": []}]
        self.assertEqual(monkey_oracles.ResourceOracle(app)._terminal_panes(), 3)

    def test_growth_past_the_open_panes_is_reported(self) -> None:
        start = {"fds": 33, "threads": 50, "children": 1, "rss_kb": 1, "panes": 1}
        leaky = {"fds": 33 + 3 * 10 + 400, "threads": 60, "children": 11, "rss_kb": 1, "panes": 11}
        oracle = self._oracle([start, leaky])
        oracle.check()
        found = oracle.check()
        self.assertEqual(len(found), 1)
        self.assertIn("fds grew by 430", found[0][1])
        self.assertIn("plus 40 for 10 more open terminal pane(s)", found[0][1])


class _UndoEditor:
    """One clean editor buffer. `undo` and `redo` walk a real history; a churn
    hook may rewrite the file under the buffer between two commands, as the
    monkey's ExternalChurn thread does, and the buffer then reloads it."""

    def __init__(self, history: list[str], at: int, redo_drops: bool = False, kind: str = "editor") -> None:
        self.kind = kind
        self.project = "/w"
        self.actions: list[dict] = []
        self.last_ui = {"focus": "editor"}
        self.history = history
        self.at = at
        self.text = history[at]
        self.revision = 1
        self.redo_drops = redo_drops
        self.on_line = None  # called with each line sent, before it applies
        # A language server's edit (a format-document) asked for and not yet
        # answered: it lands on the buffer as one new history entry when the
        # app next processes its answer.
        self.pending_edit: str | None = None
        # How many more `buffer` answers say a save is on its way; when the
        # last of them has been given the save lands, and its final-newline
        # fix is one new history entry.
        self.save_pending_answers = 0

    def land_save(self) -> None:
        self.history = self.history[:self.at + 1] + [self.text + "\n"]
        self.at += 1
        self.text += "\n"
        self.revision += 1

    def land_pending_edit(self) -> None:
        if self.pending_edit is not None:
            self.history = self.history[:self.at + 1] + [self.pending_edit]
            self.at += 1
            self.text = self.pending_edit
            self.revision += 1
            self.pending_edit = None

    def query(self, verb, args=None):
        if verb == "status":
            in_flight = int(self.pending_edit is not None)
            # The answer arrives while the caller waits for it.
            self.land_pending_edit()
            return {"lspRequestsInFlight": in_flight}
        assert verb == "buffer", verb
        answer = {"kind": self.kind, "path": "/w/CHANGELOG.md", "text": self.text,
                  "revision": self.revision, "savePending": self.save_pending_answers > 0,
                  "undoDepth": self.at, "redoDepth": len(self.history) - 1 - self.at}
        if self.save_pending_answers > 0:
            self.save_pending_answers -= 1
            if self.save_pending_answers == 0:
                self.land_save()
        return answer

    def churn(self, counter: int) -> None:
        """The file rewritten on disk and the clean buffer reloaded; the row
        is recorded as App.record_external does, after the write."""
        self.text = f"churn {counter}\n" + self.text
        self.revision += 1
        self.actions.append({"churn": "CHANGELOG.md", "counter": counter,
                             "t": round(time.monotonic(), 3)})

    def send_line(self, line, timeout=15.0, record=True):
        if self.on_line is not None:
            self.on_line(line)
        if line == "undo" and self.at > 0:
            self.at -= 1
        elif line == "redo" and self.at + 1 < len(self.history):
            self.at += 1
            if self.redo_drops:
                self.text = self.history[self.at][:-1]
                self.revision += 1
                return {}
        else:
            return {}
        self.text = self.history[self.at]
        self.revision += 1
        return {}


class UndoAlgebraTests(unittest.TestCase):
    def test_a_churn_rewrite_during_the_check_is_not_an_undo_bug(self) -> None:
        # Soak d6710c671734: the churn thread prepended "churn 13\n" to the open
        # CHANGELOG.md between the check's two undos (at the bottom of the
        # history, so neither applied); the buffer reloaded it and the check
        # blamed "0 undo(s) then 0 redo(s)" for the 9 new characters.
        app = _UndoEditor(["v0"], at=0)
        lines = []

        def churn_on_second_undo(line: str) -> None:
            lines.append(line)
            if lines.count("undo") == 2:
                app.churn(13)

        app.on_line = churn_on_second_undo
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        self.assertEqual(oracle.check(asked=2), [])

    def test_a_reload_from_a_churn_just_before_the_check_is_not_an_undo_bug(self) -> None:
        # The row is recorded when the write lands, but the buffer reloads from
        # the file watcher a moment later -- inside the check.
        app = _UndoEditor(["v0"], at=0)
        app.actions.append({"churn": "CHANGELOG.md", "counter": 4,
                            "t": round(time.monotonic(), 3)})
        reloaded = []

        def late_reload(line: str) -> None:
            if not reloaded:
                reloaded.append(line)
                app.text = "churn 4\n" + app.text
                app.revision += 1

        app.on_line = late_reload
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        self.assertEqual(oracle.check(asked=1), [])

    def test_a_format_answered_during_the_check_is_not_an_undo_bug(self) -> None:
        # Soak 76e3925879dc: format-document went out, the check read the
        # buffer, and clangd's 199 edits landed before the first undo. Four
        # undos took back the formatting and three edits, four redos put them
        # all back, and the text was format(before) byte for byte: an exact
        # history, compared with a text read before the formatting landed.
        app = _UndoEditor(["v0", "v1", "v12"], at=2)
        app.pending_edit = "v12 formatted"

        def answer_before_the_first_undo(line: str) -> None:
            app.land_pending_edit()

        app.on_line = answer_before_the_first_undo
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        self.assertEqual(oracle.check(asked=3), [])
        self.assertEqual(app.text, "v12 formatted")

    def test_a_save_on_its_way_is_waited_for_and_its_fix_is_not_an_undo_bug(self) -> None:
        # Soak 245c087519cd: Save All went out, the check read the buffer, and
        # the save landed with its final newline before the undo. The undo took
        # the newline back, the redo put it back, and the text was the saved
        # text, compared with one read before the save landed.
        app = _UndoEditor(["v0", "v1"], at=1)
        app.save_pending_answers = 3
        lines: list[str] = []
        app.on_line = lines.append
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        self.assertEqual(oracle.check(asked=1), [])
        self.assertEqual(app.text, "v1\n")
        self.assertEqual(lines, ["undo", "redo"], "the landed save is where the undos start")

    def test_a_save_that_has_not_landed_in_time_ends_the_check(self) -> None:
        app = _UndoEditor(["v0", "v1"], at=1)
        app.save_pending_answers = 1 << 30
        lines: list[str] = []
        app.on_line = lines.append
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001):
            self.assertEqual(oracle.check(asked=1), [])
        self.assertEqual(lines, [], "nothing is undone under a save that may still edit the buffer")

    def test_a_redo_that_loses_text_is_still_reported(self) -> None:
        app = _UndoEditor(["v0", "v1", "v12"], at=2, redo_drops=True)
        # A churn of another file, and an old one of this file, excuse nothing.
        app.actions += [{"churn": "README.md", "counter": 1, "t": round(time.monotonic(), 3)},
                        {"churn": "CHANGELOG.md", "counter": 0, "t": round(time.monotonic() - 60, 3)}]
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        found = oracle.check(asked=2)
        self.assertEqual(len(found), 1)
        self.assertIn("2 undo(s) then 2 redo(s) changed the text of CHANGELOG.md", found[0][1])


class UndoAlgebraSurfaceTests(unittest.TestCase):
    def test_a_diff_side_and_a_merge_result_are_held_to_the_rule(self) -> None:
        # The rule was asked of editor buffers alone; a diff's editable side and
        # a merge's result have histories of their own.
        for kind in ("compare", "merge"):
            app = _UndoEditor(["v0", "v1", "v12"], at=2, redo_drops=True, kind=kind)
            found = monkey_oracles.UndoAlgebra(app, random.Random(0)).check(asked=2)
            self.assertEqual(len(found), 1, kind)

    def test_a_terminal_or_an_overlay_is_not(self) -> None:
        app = _UndoEditor(["v0", "v1"], at=1, redo_drops=True, kind="terminal")
        self.assertEqual(monkey_oracles.UndoAlgebra(app, random.Random(0)).check(asked=1), [])


class _DocumentsApp:
    """Answers `documents` with a fixed list."""

    def __init__(self, docs: list[dict]) -> None:
        self.docs = docs

    def query(self, verb, args=None):
        assert verb == "documents", verb
        return [dict(doc) for doc in self.docs]


class UntitledNamesTests(unittest.TestCase):
    def _doc(self, title: str, sha: str, project: str = "/p") -> dict:
        return {"path": "", "title": title, "dirty": True, "sha256": sha, "bytes": len(sha), "project": project}

    def test_two_different_unsaved_buffers_with_one_title_are_reported(self) -> None:
        # Soak 93ba7c8703e3: two different buffers both "Untitled-1"; a kill -9's
        # restore then brought both back with one of their texts.
        app = _DocumentsApp([self._doc("Untitled-1", "aa"), self._doc("Untitled-1", "bbbb")])
        found = monkey_oracles.DataOracle(app).check_untitled_names()
        self.assertEqual(len(found), 1)
        self.assertIn("2 different unsaved buffers are all titled Untitled-1", found[0][1])

    def test_one_buffer_in_two_panes_and_other_projects_are_not(self) -> None:
        app = _DocumentsApp([self._doc("Untitled-1", "aa"), self._doc("Untitled-1", "aa"),
                             self._doc("Untitled-1", "cc", project="/q"), self._doc("Untitled-2", "dd")])
        self.assertEqual(monkey_oracles.DataOracle(app).check_untitled_names(), [])



class FrameLatencyTest(unittest.TestCase):
    class FakeApp:
        def __init__(self) -> None:
            self.log = ""

        def _log_size(self) -> int:
            return len(self.log.encode())

        def log_since(self, offset: int, max_bytes: int) -> str:
            return self.log.encode()[offset:offset + max_bytes].decode()

    @staticmethod
    def frame(index: int, ms: float) -> str:
        return (f"microide redraw frame: frame={index} reason=prepared requested=partial rendered=partial "
                f"promoted=no dirty=1 clips=1 elapsed={ms:.2f} ms bounds=0,0,0,0\n")

    def test_a_slow_frame_is_reported_once_and_a_quick_one_never(self) -> None:
        app = self.FakeApp()
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.budget_ms = 500.0
        self.assertEqual(oracle.check(), [], "the first check only notes where the log is")
        app.log += self.frame(1, 12.0)
        self.assertEqual(oracle.check(), [], "a 12 ms frame is no finding")
        app.log += self.frame(2, 800.0)
        found = oracle.check()
        self.assertEqual(len(found), 1)
        self.assertEqual(found[0][0], "latency")
        self.assertIn("800 ms", found[0][1])
        self.assertIn("frame-latency.txt", oracle.evidence)
        app.log += self.frame(3, 900.0)
        self.assertEqual(oracle.check(), [], "a second slow frame of the same reason is not filed again")

    def test_a_slow_frames_evidence_counts_the_pages_read_from_the_disk(self) -> None:
        app = self.FakeApp()
        reads = iter([40, 340])
        app._main_thread_page_reads = lambda: next(reads)  # type: ignore[attr-defined]
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.check()
        app.log += self.frame(1, 5000.0 * monkey_oracles.q.SLOW_FACTOR)
        self.assertEqual(len(oracle.check()), 1)
        self.assertIn(b"waited for 300 pages from the disk", oracle.evidence["frame-latency.txt"])

    def test_the_pages_read_are_told_beside_the_frames_own_time(self) -> None:
        app = self.FakeApp()
        reads = iter([0, 7])
        app._main_thread_page_reads = lambda: next(reads)  # type: ignore[attr-defined]
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.budget_ms = 500.0
        oracle.check()
        app.log += self.frame(1, 900.0).rstrip("\n") + " mono=1.000 prepare=20.00 verify=0.00 present=0.00\n"
        self.assertEqual(len(oracle.check()), 1)
        told = oracle.evidence["frame-latency.txt"]
        self.assertIn(b"900 ms of the frame's own: prepare 20", told)
        self.assertIn(b"waited for 7 pages from the disk", told)

    class StarvedApp(FakeApp):
        def __init__(self, main_queued: float, helpers_queued: float) -> None:
            super().__init__()
            self.calls = 0
            self.main_queued, self.helpers_queued = main_queued, helpers_queued

        def _main_thread_sched(self) -> tuple[float, float]:
            self.calls += 1
            return (0.02 * self.calls, self.main_queued * (self.calls - 1))

        def _helper_threads_queued(self) -> float:
            return self.helpers_queued * (self.calls - 1)

    def test_a_frame_that_waited_on_a_starved_machine_is_counted_not_filed(self) -> None:
        # Soak 11e88fb8a903: 820 ms, 17 of them computing, under the soak's full load.
        waited = self.frame(1, 820.0).rstrip("\n") + " mono=1.000 prepare=10.00 verify=0.00 present=0.00 cpu=17.00\n"
        for main_queued, helpers_queued, filed in ((0.0, 0.0, True), (0.6, 0.0, False), (0.0, 5.0, False)):
            app = self.StarvedApp(main_queued, helpers_queued)
            oracle = monkey_oracles.FrameLatency(app, budget=0.5)
            oracle.budget_ms = 500.0
            oracle.check()
            app.log += waited
            found = oracle.check()
            self.assertEqual(bool(found), filed, (main_queued, helpers_queued, found))
            self.assertEqual(oracle.starved, 0 if filed else 1)

    def test_the_redraw_verifiers_time_is_not_the_frames(self) -> None:
        # Soak 7668ea621386: `elapsed` of a partial frame includes the QA verifier's
        # second full render and pixel compare.
        app = self.FakeApp()
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.budget_ms = 500.0
        oracle.check()
        app.log += self.frame(1, 900.0).rstrip("\n") + " mono=1.000 prepare=20.00 verify=700.00 present=30.00\n"
        self.assertEqual(oracle.check(), [], "170 ms of its own: within the budget")
        app.log += self.frame(2, 1500.0).rstrip("\n") + " mono=2.000 prepare=600.00 verify=700.00 present=50.00\n"
        found = oracle.check()
        self.assertEqual([kind for kind, _ in found], ["latency"])
        self.assertIn("took 750 ms", found[0][1])
        self.assertIn(b"prepare 600, paint 150; the renderer's 50 ms to present and the redraw verifier's 700 ms "
                      b"not counted", oracle.evidence["frame-latency.txt"])

    def test_the_renderers_time_to_present_is_not_the_frames(self) -> None:
        # Soak 20582af046cc: 30 ms to prepare, 5 to paint, 503 waiting in present.
        app = self.FakeApp()
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.budget_ms = 500.0
        oracle.check()
        app.log += self.frame(1, 538.0).rstrip("\n") + " mono=1.000 prepare=30.00 verify=0.00 present=503.00\n"
        self.assertEqual(oracle.check(), [], "35 ms of its own")
        app.log += self.frame(2, 1004.0).rstrip("\n") + " mono=2.000 prepare=300.00 verify=0.00 present=503.00\n"
        self.assertIn("took 501 ms", oracle.check()[0][1])


class InvariantOracleTests(unittest.TestCase):
    def app(self, answers):
        app = mock.Mock()
        app.log_since.return_value = ""
        asked = []

        def query(verb, args=None):
            asked.append((verb, args))
            answer = answers[verb]
            if isinstance(answer, Exception):
                raise answer
            return answer
        app.query.side_effect = query
        return app, asked

    def test_each_broken_rule_is_one_finding_with_the_state_beside_it(self):
        violations = {"violations": [{"rule": "tab-payload", "detail": "tab 2 has no editor"},
                                     {"rule": "untitled-unique", "detail": "Untitled-1 twice"}]}
        app, asked = self.app({"invariants": violations, "tabs": [{"title": "a"}], "documents": [], "editor": {}})
        oracle = monkey_oracles.InvariantOracle(app)
        found = oracle.check(deep=True)
        self.assertEqual(found, [("invariant", "tab-payload: tab 2 has no editor"),
                                 ("invariant", "untitled-unique: Untitled-1 twice")])
        self.assertEqual(asked[0], ("invariants", {"deep": True}))
        self.assertEqual(set(oracle.evidence), {"invariants.json", "tabs.json", "documents.json", "editor.json"})
        self.assertIn(b"tab 2 has no editor", oracle.evidence["invariants.json"])
        self.assertEqual(oracle.checks, 1)
        self.assertEqual(oracle.check(), [], "a rule already reported is not filed again")
        self.assertEqual(oracle.evidence, {}, "and a check that files nothing keeps no evidence")

    def test_a_new_rule_is_filed_after_an_old_one(self):
        app, _ = self.app({"invariants": {"violations": [{"rule": "a", "detail": "x"}]},
                           "tabs": [], "documents": [], "editor": {}})
        oracle = monkey_oracles.InvariantOracle(app)
        oracle.check()
        app.query.side_effect = lambda verb, args=None: (
            {"violations": [{"rule": "a", "detail": "x"}, {"rule": "b", "detail": "y"}]}
            if verb == "invariants" else {})
        self.assertEqual(oracle.check(), [("invariant", "b: y")])

    def test_a_clean_answer_files_nothing(self):
        app, asked = self.app({"invariants": {"ok": True, "violations": []}})
        oracle = monkey_oracles.InvariantOracle(app)
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.checks, 1)
        self.assertEqual([verb for verb, _ in asked], ["invariants"], "no evidence is gathered for a clean answer")

    def test_a_binary_without_the_query_is_not_asked_again(self):
        app, asked = self.app({"invariants": monkey_oracles.q.QaFailure("unknown query \"invariants\"")})
        oracle = monkey_oracles.InvariantOracle(app)
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.check(), [])
        self.assertEqual(len(asked), 1)
        self.assertTrue(oracle.unavailable)
        self.assertEqual(oracle.checks, 0)

    def test_another_failure_or_a_gone_app_is_no_finding_and_is_asked_again(self):
        app, asked = self.app({"invariants": monkey_oracles.q.QaFailure("timed out")})
        oracle = monkey_oracles.InvariantOracle(app)
        self.assertEqual(oracle.check(), [])
        self.assertFalse(oracle.unavailable)
        app.query.side_effect = monkey_oracles.q.AppGone("gone")
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.checks, 0)


class LivenessTests(unittest.TestCase):
    def app(self, what="query 'ui'", seconds=0.0, sched=None, stall="", waits="", helpers=None, profile=""):
        from types import SimpleNamespace
        return SimpleNamespace(slowest_answer=(what, seconds), slowest_sched=sched, slowest_stall=stall,
                               slowest_waits=waits, slowest_helpers=helpers, slowest_profile=profile,
                               resolve_stalls=lambda reports: reports.replace("+0x3", "FileWriteService::Flush"))

    def oracle(self, app):
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            return monkey_oracles.Liveness(app, budget=2.0)

    def test_an_answer_within_the_budget_files_nothing_and_resets_the_window(self):
        app = self.app(seconds=2.0, stall="x", waits="w", helpers=(1.0, 2.0), profile="p")
        self.assertEqual(self.oracle(app).check(), [])
        self.assertEqual((app.slowest_answer, app.slowest_sched, app.slowest_stall, app.slowest_waits,
                          app.slowest_helpers, app.slowest_profile), (("", 0.0), None, "", "", None, ""))

    def test_a_late_answer_names_its_subject_and_carries_the_stall(self):
        app = self.app(seconds=3.5, stall="#0 Frame()", waits="futex_wait", profile="perf lines")
        oracle = self.oracle(app)
        self.assertEqual(oracle.check(), [("latency", "the ui query took 3.50s to answer (budget 2.0s)")])
        latency = oracle.evidence["latency.txt"].decode()
        self.assertIn("query 'ui' took 3.50s (budget 2.0s)", latency)
        self.assertIn("#0 Frame()", latency)
        self.assertIn("futex_wait", latency)
        self.assertEqual(oracle.evidence["latency-profile.txt"], b"perf lines")
        oracle.app.slowest_answer = ("query 'ui'", 9.0)
        self.assertEqual(oracle.check(), [], "one finding per subject per run")
        oracle.app.slowest_answer = (repr("format-document"), 9.0)
        self.assertEqual(len(oracle.check()), 1, "another subject is filed")

    def test_an_answers_computing_is_judged_at_the_speed_of_a_release_build(self):
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            oracle = self.oracle(self.app(seconds=6.0, sched=(5.0, 0.0)))
            self.assertEqual(oracle.check(), [], "1 s waiting and 5 s computing at a fifth of the speed: 2.0 s")
            self.assertEqual(oracle.reported, set(), "and its subject may still be filed")
            oracle.app.slowest_answer, oracle.app.slowest_sched = ("query 'ui'", 6.05), (5.0, 0.0)
            self.assertEqual(oracle.check(), [("latency", "the ui query took 6.05s to answer (budget 2.0s); "
                                                          "its main thread was mostly computing")])
            self.assertIn("5.00s of it computing, counted as 1.00s (this build computes 5 times slower than a "
                          "release one): 2.05s against the budget", oracle.evidence["latency.txt"].decode())
            blocked = self.oracle(self.app(seconds=6.0, sched=(1.0, 0.0)))
            self.assertEqual(len(blocked.check()), 1, "5 s blocked are counted whole")
            clamped = self.oracle(self.app(seconds=2.5, sched=(9.0, 0.0)))
            self.assertEqual(clamped.check(), [], "no more computing than the answer took: 0.5 s")
        whole = self.oracle(self.app(seconds=6.0, sched=(5.0, 0.0)))
        self.assertEqual(len(whole.check()), 1, "a release build is judged as it runs")
        self.assertNotIn("counted as", whole.evidence["latency.txt"].decode())
        unknown = self.oracle(self.app(seconds=6.0))
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            self.assertEqual(len(unknown.check()), 1, "with no account of the thread the answer counts whole")

    def test_a_wait_in_the_channels_own_flush_of_the_writes_is_counted_not_filed(self):
        stack = ("#7 0x1 in microide::project::FileWriteService::Flush() /w/src/project/FileWriteService.cpp:36\n"
                 "#8 0x2 in microide::workspace::WorkspaceShell::ExecuteControlCommand(std::string const&) /w/x.cpp:264\n")
        oracle = self.oracle(self.app(what=repr("set-setting a b"), seconds=6.0, sched=(0.1, 0.0), stall=stack))
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 1)
        computing = self.oracle(self.app(seconds=6.0, sched=(5.0, 0.0), stall=stack))
        self.assertEqual(len(computing.check()), 1, "an answer that computed is the app's own time")
        for other in ("#7 0x1 in microide::project::FileWriteService::Flush() /w/a.cpp:36\n#8 0x2 in Save()\n",
                      "#8 0x2 in microide::workspace::WorkspaceShell::ExecuteControlCommand() /w/x.cpp:264\n", ""):
            elsewhere = self.oracle(self.app(seconds=6.0, sched=(0.1, 0.0), stall=other))
            self.assertEqual(len(elsewhere.check()), 1, "a wait anywhere else is filed")
            self.assertEqual(elsewhere.starved, 0)

    def test_a_late_answer_without_a_watchdog_stack_says_so(self):
        oracle = self.oracle(self.app(seconds=3.0))
        oracle.check()
        self.assertIn("printed nothing", oracle.evidence["latency.txt"].decode())
        self.assertNotIn("latency-profile.txt", oracle.evidence)

    def test_where_the_main_thread_sat(self):
        computing = self.oracle(self.app(seconds=4.0, sched=(3.0, 0.5)))
        self.assertTrue(computing.check()[0][1].endswith("its main thread was mostly computing"))
        self.assertIn("main thread over 4.00s", computing.evidence["latency.txt"].decode())
        blocked = self.oracle(self.app(seconds=4.0, sched=(0.5, 0.5)))
        self.assertTrue(blocked.check()[0][1].endswith("mostly blocked (I/O, a lock, a child)"))

    def test_a_starved_machine_is_counted_not_filed(self):
        oracle = self.oracle(self.app(seconds=4.0, sched=(0.5, 2.0)))
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 1)
        self.assertEqual(oracle.reported, set(), "a starved answer leaves its subject open")

    def test_a_wait_for_the_binarys_own_pages_is_counted_not_filed(self):
        faults = ("   8 x wchan=folio_wait_bit_common syscall=-1 0x7fff4364a298\n"
                  "   1 x wchan=0 syscall=running")
        oracle = self.oracle(self.app(seconds=8.26, sched=(0.15, 0.01), waits=faults))
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 1)
        self.assertEqual(oracle.reported, set(), "an answer the disk held back leaves its subject open")
        computing = self.oracle(self.app(seconds=8.26, sched=(6.0, 0.01), waits=faults))
        self.assertEqual(len(computing.check()), 1, "a main thread that computed is the app's own time")
        for held in ("   7 x wchan=futex_do_wait syscall=202 0x7ffe71d93dc8\n   2 x wchan=hrtimer_nanosleep syscall=230 0x0",
                     "   5 x wchan=folio_wait_bit_common syscall=0 0x11\n   1 x wchan=folio_wait_bit_common syscall=-1 0x7",
                     "   3 x wchan=0 syscall=-1 0x7ffc", ""):
            blocked = self.oracle(self.app(seconds=8.26, sched=(0.15, 0.01), waits=held))
            self.assertEqual(len(blocked.check()), 1, f"a wait inside a system call is filed: {held!r}")
            self.assertEqual(blocked.starved, 0)

    def test_each_wait_for_pages_is_counted_and_only_a_wait_that_outlasts_the_computing(self):
        faults = "   8 x wchan=folio_wait_bit_common syscall=-1 0x7fff4364a298"
        app = self.app(seconds=4.0, sched=(0.5, 0.5), waits=faults)
        oracle = self.oracle(app)
        self.assertEqual(oracle.check(), [])
        app.slowest_answer, app.slowest_sched, app.slowest_waits = ("query 'ui'", 4.0), (0.5, 0.5), faults
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 2)
        as_long = self.oracle(self.app(seconds=3.0, sched=(1.0, 1.0), waits=faults))
        self.assertEqual(len(as_long.check()), 1)
        self.assertEqual(as_long.starved, 0)

    def test_a_wait_on_starved_helper_threads_is_counted_not_filed(self):
        oracle = self.oracle(self.app(seconds=4.0, sched=(0.5, 0.5), helpers=(2.5, 4.0)))
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 1)
        computing = self.oracle(self.app(seconds=4.0, sched=(3.0, 0.5), helpers=(2.5, 4.0)))
        self.assertEqual(len(computing.check()), 1, "a main thread that computed is the app's own time")


class FakeClock:
    """A clock that only `sleep` moves, `stretch` times as far as it was asked to:
    a machine too busy to run the sleeper on time."""

    def __init__(self, stretch=1.0):
        self.now, self.stretch = 100.0, stretch

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now = round(self.now + seconds * self.stretch, 9)


class IdleOracleCheckTests(unittest.TestCase):
    """IdleOracle.check: the wake rate over a settled window, and what it saw."""

    def run_window(self, wakes, logged=(), samples=("do_poll poll",), churn=False, stretch=1.0, after_window=()):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        log = directory / "app.log"
        log.write_text("before the window\n")
        app = mock.Mock()
        app.log_path = log
        app.ui.return_value = {"elements": []}
        app.actions = []
        oracle = monkey_oracles.IdleOracle(app)
        counts = iter(wakes)
        sampled = iter(samples * 1000)

        def sample():
            if churn and not app.actions:
                app.actions.append({"churn": "CLAUDE.md", "counter": 143})
            if logged and log.read_text() == "before the window\n":
                with open(log, "a") as out:
                    out.write("".join(line + "\n" for line in logged))
            return next(sampled)

        def thread_sample():
            taken = THREAD_SAMPLES()
            if after_window and app.log_path.read_text() != "before the window\n":
                with open(log, "a") as out:
                    out.write("".join(line + "\n" for line in after_window))
            return taken
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.04), \
                mock.patch.object(monkey_oracles, "time", FakeClock(stretch)), \
                mock.patch.object(oracle, "_main_thread_wakes", side_effect=lambda: next(counts)), \
                mock.patch.object(oracle, "_thread_sample", side_effect=thread_sample), \
                mock.patch.object(oracle, "_sample_main_thread", side_effect=sample):
            found = oracle.check()
        app.settle_quiet.assert_called_once_with(most=1.0)
        return oracle, found

    def test_a_quiet_main_thread_files_nothing(self):
        oracle, found = self.run_window([100, 104])
        self.assertEqual(found, [])
        self.assertFalse(oracle.reported)
        self.assertIsNone(oracle.evidence)

    def test_a_busy_main_thread_is_one_finding_with_what_it_did(self):
        frames = [f"microide redraw frame: frame={i} reason=scheduled-partial dirty=1 bounds=1,2,3,4"
                  for i in range(3)]
        with mock.patch.object(monkey_oracles.IdleOracle, "WAKES_PER_FRAME", 1.0):
            oracle, found = self.run_window([0, 40], logged=frames + ["other line"],
                                            samples=("ep_poll epoll_wait", "futex_wait futex"))
        self.assertEqual(found, [("idle", "the main thread woke 1000 times a second while the app was idle "
                                          "(budget 250)")])
        self.assertTrue(oracle.reported)
        self.assertIn("voluntary wakes/s: 1000 (budget 250, and 75 allowed for 75 frames/s at 1 a frame)",
                      oracle.evidence)
        self.assertIn("frames in the window: 3 {'scheduled-partial': 3}", oracle.evidence)
        self.assertIn("log lines in the window: 4", oracle.evidence)
        self.assertIn("ep_poll epoll_wait", oracle.evidence)
        self.assertNotIn("before the window", oracle.evidence, "only what the window logged")
        oracle.app.settle_quiet.reset_mock()
        self.assertEqual(oracle.check(), [], "one finding per run")
        oracle.app.settle_quiet.assert_not_called()

    FRAME = "microide redraw frame: frame=1 reason=prepared dirty=1 bounds=1,2,3,4"

    def test_the_wakes_of_the_frames_painted_are_the_frames(self):
        with mock.patch.object(monkey_oracles.IdleOracle, "FRAME_BUDGET_PER_SECOND", 1000.0):
            oracle, found = self.run_window([0, 14], logged=[self.FRAME])
            self.assertEqual(found, [], "350 wakes/s with 25 frames/s: 250 and 100 for each frame")
            self.assertFalse(oracle.reported)
            _, found = self.run_window([0, 115], logged=[self.FRAME])
            self.assertEqual(found, [("idle", "the main thread woke 2875 times a second while the app was idle "
                                              "(budget 250)")], "over what one frame allows: 250 + 2500")
            _, found = self.run_window([0, 110], logged=[self.FRAME])
            self.assertEqual(found, [], "2750 is exactly it")

    def test_a_window_the_machine_stretched_is_measured_by_the_time_it_took(self):
        oracle, found = self.run_window([0, 2], logged=[self.FRAME] * 5, stretch=2000.0)
        self.assertEqual(found, [], "soak 25e55e70072f: frames painted over a stretched window are not 125 a second")
        self.assertFalse(oracle.reported)
        _, found = self.run_window([0, 1000], stretch=2000.0)
        self.assertEqual(found, [("idle", "the main thread woke 500 times a second while the app was idle "
                                          "(budget 250)")], "1000 wakes in the 2 s one stretched sample took")

    def test_frames_painted_after_the_window_are_not_in_it(self):
        oracle, found = self.run_window([0, 20], logged=["one line"], after_window=[self.FRAME] * 30)
        self.assertEqual(found, [("idle", "the main thread woke 500 times a second while the app was idle "
                                          "(budget 250)")], "the frames came with the second thread sample")
        self.assertIn("frames in the window: 0 {}", oracle.evidence)
        self.assertIn("log lines in the window: 1, over 0.04 s", oracle.evidence)

    def test_a_mirror_moving_files_is_not_idle(self):
        for moved in ("pull path=qa-wide/d03/f168.txt base=-", "push path=a.txt base=-"):
            oracle, found = self.run_window([0, 40], logged=[f"microide mirror-sync: {moved} status=ok"])
            self.assertEqual(found, [], moved)
            self.assertFalse(oracle.reported, "the next window measures again")
        _, found = self.run_window([0, 40], logged=["microide mirror-sync: listing manifest=3 rows=9 gone=0"])
        self.assertEqual(len(found), 1, "a mirror that only lists moved nothing")

    def test_frames_a_terminal_s_output_paints_are_not_idle(self):
        screens = iter([[{"tab": 0, "panes": [{"pane": 0, "screenGeneration": 7}]}],
                        [{"tab": 0, "panes": [{"pane": 0, "screenGeneration": 9}]}]])
        with mock.patch.object(monkey_oracles.IdleOracle, "_query_terminals", side_effect=lambda: next(screens)):
            oracle, found = self.run_window([0, 2], logged=[self.FRAME] * 3)
        self.assertEqual(found, [], "soak 25e55e70072f: a loop echoing a line every 10 ms is output, not idle")
        self.assertFalse(oracle.reported, "the next settled window is measured again")

    def test_frames_the_external_churn_paints_are_not_idle(self):
        oracle, found = self.run_window([0, 2], logged=[self.FRAME], churn=True)
        self.assertEqual(found, [], "soak 25e55e70072f on 9c39ef987: the churn rewrote a file every 250 ms "
                                    "through the window, and the tree repainted each")
        self.assertFalse(oracle.reported, "the next settled window is measured again")

    def test_an_idle_app_that_keeps_painting_is_a_finding_of_its_own(self):
        oracle, found = self.run_window([0, 2], logged=[self.FRAME])
        self.assertEqual(found, [("idle", "the app painted 25 frames a second while it was idle (budget 20)")])
        self.assertTrue(oracle.reported)
        self.assertIn("frames in the window: 1 {'prepared': 1}", oracle.evidence)
        with mock.patch.object(monkey_oracles.IdleOracle, "FRAME_BUDGET_PER_SECOND", 25.0):
            _, found = self.run_window([0, 2], logged=[self.FRAME])
        self.assertEqual(found, [], "exactly the frame budget is within it")
        _, found = self.run_window([0, 2], logged=["a line that is no frame"])
        self.assertEqual(found, [])

    def test_the_budget_is_per_second_at_its_edge(self):
        _, found = self.run_window([0, 10])
        self.assertEqual(found, [], "exactly the budget is within it")
        _, found = self.run_window([0, 11])
        self.assertEqual(len(found), 1)

    def test_an_app_that_went_away_files_nothing(self):
        for wakes in ([None, 500], [0, None]):
            oracle, found = self.run_window(wakes)
            self.assertEqual(found, [])
            self.assertFalse(oracle.reported)


class Kill9VerdictTests(unittest.TestCase):
    """What kill9_and_check says about each buffer once the relaunch is back:
    the branches mutation-test.sh found no test held (265 mutants survived)."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))

    def kill(self, before, after, waited=True, point=None, kill_at=None, between=None):
        app = _RelaunchingApp()
        app.docs[1] = [dict(doc) for doc in before]
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            if between is not None:
                between()
            app.docs[1] = [dict(doc) for doc in after]
        app.crash_and_relaunch = restore
        oracle = monkey_oracles.DataOracle(app)
        patches = [mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0),
                   mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None),
                   mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001)]
        if kill_at is not None:
            patches.append(mock.patch.object(oracle, "_kill_at", side_effect=kill_at))
        with contextlib.ExitStack() as stack:
            for patch in patches:
                stack.enter_context(patch)
            found = oracle.kill9_and_check(random.Random(1), waited=waited, point=point)
        self.assertTrue(all(kind == "data" for kind, _ in found), found)
        return [message for _, message in found]

    def file(self, name, text):
        path = self.dir / name
        path.write_text(text)
        return str(path), monkey_oracles._sha256_file(path)

    def test_a_buffer_back_as_it_was_staged_is_fine(self):
        doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        self.assertEqual(self.kill([doc], [doc]), [])

    def test_a_buffer_that_is_lost_is_named(self):
        doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        found = self.kill([doc], [])
        self.assertEqual(len(found), 1, found)
        self.assertTrue(found[0].startswith("the unsaved buffer y.txt did not come back after a kill -9"), found)

    def test_a_buffer_back_with_other_text_says_both_sizes(self):
        before = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        after = {**before, "sha256": "cc", "bytes": 7}
        self.assertEqual(self.kill([before], [after]),
                         ["the unsaved buffer y.txt came back after a kill -9 with different content (3 -> 7 bytes)"])

    def test_a_buffer_back_marked_saved_must_be_in_its_file(self):
        path, held = self.file("y.txt", "saved text\n")
        before = {"path": path, "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        self.assertEqual(self.kill([before], [{**before, "dirty": False}]),
                         ["the unsaved buffer y.txt came back after a kill -9 marked saved; its file does not hold it"])
        self.assertEqual(self.kill([{**before, "sha256": held}], [{**before, "sha256": held, "dirty": False}]), [],
                         "back clean and its file holds it: it was saved before the kill")

    def test_an_untitled_buffer_is_named_by_its_title(self):
        doc = {"path": "", "title": "Untitled-3", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        found = self.kill([doc], [])
        self.assertTrue(found and found[0].startswith("the unsaved buffer Untitled-3 did not come back"), found)

    def test_a_kill_without_the_wait_holds_no_buffer_to_coming_back(self):
        doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        self.assertEqual(self.kill([doc], [], waited=False), [])

    def test_a_clean_file_changed_on_disk_across_the_kill_is_reported(self):
        path, held = self.file("x.txt", "clean\n")
        doc = {"path": path, "dirty": False, "sha256": held, "bytes": 6, "project": "/p/b"}
        found = self.kill([doc], [doc], between=lambda: Path(path).write_text("changed\n"))
        self.assertEqual(found, ["x.txt changed on disk across a kill -9 and relaunch, and nothing saved it"])
        self.assertEqual(self.kill([doc], [doc]), [], "an untouched file is fine")

    def test_a_file_a_qa_plugin_writes_as_the_app_starts_is_not_the_apps_change(self):
        # Soak 4c7360b2d930: qa-api counts from zero again after the relaunch.
        path, held = self.file("qa-api-seen.txt", "cursor=30 ping=1\n")
        doc = {"path": path, "dirty": False, "sha256": held, "bytes": 17, "project": "/p/b"}
        self.assertEqual(self.kill([doc], [doc], between=lambda: Path(path).write_text("cursor=1\n")), [])

    def test_a_kill_at_a_named_point_says_where(self):
        doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
        edited = {**doc, "sha256": "edited"}
        found = self.kill([doc], [], point="kill:durable.renaming@session|edit",
                          kill_at=lambda point: (True, [edited], None))
        self.assertEqual(len(found), 1, found)
        self.assertTrue(found[0].endswith(" (killed at durable.renaming@session)"), found)
        self.assertEqual(self.kill([doc], [edited], point="kill:durable.renaming@session|edit",
                                   kill_at=lambda point: (True, [edited], None)), [],
                         "the edit the trigger made may come back instead of the staged text")
        found = self.kill([doc], [], point="kill:durable.renaming@session|edit",
                          kill_at=lambda point: (False, [doc], None))
        self.assertTrue(found and "killed at" not in found[0], "a trigger that did not die names no point")

    def test_a_merge_result_back_on_its_file_is_not_back(self):
        path = "/p/b/scheduler.cpp"
        before = [{"path": path, "dirty": True, "sha256": "file", "bytes": 9, "project": "/p/b",
                   "title": "compare: scheduler.cpp", "surface": "compare"},
                  {"path": path, "dirty": True, "sha256": "result", "bytes": 6, "project": "/p/b",
                   "title": "merge: scheduler.cpp", "surface": "merge"}]
        after = [before[0], {"path": "/p/b/other.cpp", "dirty": True, "sha256": "result", "bytes": 6,
                             "project": "/p/b", "title": "other.cpp", "surface": "editor"}]
        found = self.kill(before, after)
        self.assertTrue(any("the unsaved merge result for scheduler.cpp did not come back" in f for f in found),
                        found)


def _diff_row(kind="changed", left=1, right=1, left_text="a", right_text="b", left_spans=None, right_spans=None,
              hunk=0, **extra):
    row = {"kind": kind, "leftLine": left, "rightLine": right, "leftText": left_text, "rightText": right_text,
           "hunk": hunk}
    if left_spans is not None:
        row["leftSpans"] = left_spans
    if right_spans is not None:
        row["rightSpans"] = right_spans
    row.update(extra)
    return row


class StructuralDiffOracleTests(unittest.TestCase):
    def check(self, rows, **diff):
        app = mock.Mock()

        def query(verb, args=None):
            self.assertEqual((verb, args), ("compare", None))
            return {"available": True, "rows": rows, **diff}
        app.query.side_effect = query
        oracle = monkey_oracles.StructuralDiffOracle(app)
        found = [message for kind, message in oracle.check()]
        self.assertTrue(all(kind == "diff" for kind, _ in oracle.check()))
        return oracle, found

    def test_no_diff_in_front_or_no_answer_is_nothing(self):
        app = mock.Mock()
        app.query.return_value = {"available": False, "rows": [_diff_row(kind="unchanged", left_spans=[[0, 1]])]}
        self.assertEqual(monkey_oracles.StructuralDiffOracle(app).check(), [])
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(monkey_oracles.StructuralDiffOracle(app).check(), [])

    def test_a_marked_real_change_is_fine(self):
        _, found = self.check([_diff_row(left_text="x = 1", right_text="x = 2",
                                         left_spans=[[4, 5]], right_spans=[[4, 5]])])
        self.assertEqual(found, [])

    def test_a_span_on_a_side_that_did_not_change_or_is_absent(self):
        _, found = self.check([_diff_row(kind="unchanged", left_text="a", right_text="a", left_spans=[[0, 1]],
                                         hunk=-1)])
        self.assertEqual(found, ["the left side of row 1 (unchanged, left line 1) marks novel tokens on a side "
                                 "that did not change"])
        _, found = self.check([_diff_row(kind="added", left=0, left_text="", right_text="new",
                                         left_spans=[[0, 1]], right_spans=[[0, 3]])])
        self.assertEqual(found, ["the left side of row 1 (added, left line 0) marks novel tokens on a side "
                                 "that is absent"])

    def test_spans_must_be_inside_the_line_and_in_order(self):
        for spans in ([[0, 9]], [[2, 1]], [[3, 4], [1, 2]], [[1, 3], [2, 4]], [[-1, 1]]):
            _, found = self.check([_diff_row(left_text="abcd", right_text="abce", left_spans=spans)])
            self.assertEqual(len(found), 1, (spans, found))
            self.assertIn("outside its 4-byte line or out of order", found[0])
        _, found = self.check([_diff_row(left_text="abcd", right_text="abce", left_spans=[[0, 1], [1, 4]])])
        self.assertEqual(found, [], "adjacent spans are in order")

    def test_a_span_that_splits_a_character_keeps_the_row(self):
        oracle, found = self.check([_diff_row(left_text="\u00e9t\u00e9", right_text="ete",
                                              left_spans=[[1, 3]])])
        self.assertEqual(found, ["the left side of row 1 (changed, left line 1) has a novel span [1, 3) "
                                 "that splits a character"])
        self.assertIn("split-span-row-1.json", oracle.evidence)
        _, found = self.check([_diff_row(left_text="\u00e9t\u00e9", right_text="ete", left_spans=[[0, 2]])])
        self.assertEqual(found, [])

    def test_a_line_that_is_not_utf8_is_read_from_its_bytes(self):
        _, found = self.check([_diff_row(left_text="\ufffdb", right_text="ab", leftHex="ff62",
                                         left_spans=[[0, 1]])])
        self.assertEqual(found, [], "a lone 0xff is one character of its own")
        _, found = self.check([_diff_row(left_text="\ufffdb", right_text="ab", leftHex="ff62",
                                         left_spans=[[0, 3]])])
        self.assertIn("outside its 2-byte line", found[0])

    def test_a_hunk_that_starts_inside_a_literal_is_not_judged_by_its_tokens(self):
        line = "short trace, which makes it a clean target for the debugger walkthrough."
        rows = [_diff_row(left_text=line, right_text="    " + line, left_spans=[[0, 72]], right_spans=[[4, 76]])]
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])
        rows[0]["hunkEntersLiteral"] = True
        _, found = self.check(rows)
        self.assertEqual(found, [], "inside a string left open above it, re-indenting changes the string's text")
        rows.append(_diff_row(left=2, right=2, left_text="f(a,  b)", right_text="f(a, b)", left_spans=[[4, 5]], hunk=1))
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 2 changes only whitespace and line breaks, and marks tokens novel"],
                         "the hunks after a skipped one are still judged")

    def test_a_cut_row_is_skipped(self):
        _, found = self.check([_diff_row(kind="unchanged", left_spans=[[0, 1]], textTruncated=True, hunk=-1)])
        self.assertEqual(found, [])

    def test_a_layout_only_hunk_marks_nothing(self):
        rows = [_diff_row(left_text="f(a,  b)", right_text="f(a, b)", left_spans=[[4, 5]])]
        oracle, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])
        self.assertIn("structural-hunk-1.json", oracle.evidence)
        _, found = self.check([_diff_row(left_text="f(a,  b)", right_text="f(a, b)")])
        self.assertEqual(found, [], "unmarked, it is right")
        _, found = self.check([_diff_row(left_text='s("a  b")', right_text='s("a b")', left_spans=[[3, 7]])])
        self.assertEqual(found, [], "inside a string whitespace can matter")

    def test_a_reflowed_hunk_is_joined_across_its_rows(self):
        rows = [_diff_row(left_text="call(a,", right_text="call(a, b)", hunk=0),
                _diff_row(kind="deleted", right=0, left_text="     b)", right_text="", hunk=0)]
        _, found = self.check(rows)
        self.assertEqual(found, [])

    def test_a_real_change_must_show(self):
        _, found = self.check([_diff_row(left_text="x = 1", right_text="x = 2")])
        self.assertEqual(found, ["hunk 1 changes more than whitespace, and shows it as layout only "
                                 "(no novel token, no added or deleted line)"])
        _, found = self.check([_diff_row(kind="added", left=0, left_text="", right_text="y = 3")])
        self.assertEqual(found, [], "an added line with text shows itself")
        _, found = self.check([_diff_row(left_text="x = 1", right_text="x = 2", hunk=0),
                               _diff_row(kind="added", left=0, left_text="", right_text="   ", hunk=0)])
        self.assertEqual(len(found), 1, "an added blank line does not show a change")

    def test_a_cut_row_list_checks_complete_hunks_only(self):
        rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=0),
                _diff_row(left_text="y = 1", right_text="y = 2", hunk=1)]
        _, found = self.check(rows, rowsTruncated=True)
        self.assertEqual(found, ["hunk 1 changes more than whitespace, and shows it as layout only "
                                 "(no novel token, no added or deleted line)"])
        _, found = self.check([_diff_row(left_text="x = 1", right_text="x = 2", textTruncated=True)])
        self.assertEqual(found, [], "a hunk with a cut row is not judged")

    def test_the_token_rule_is_the_diffs(self):
        tokens = monkey_oracles.StructuralDiffOracle._tokens
        self.assertEqual(tokens("a->b += c.-d"), ["a", "->", "b", "+=", "c", ".-", "d"])
        self.assertEqual(tokens("f(x, 'y');"), ["f", "(", "x", ",", "'", "y", "'", ")", ";"])
        self.assertNotEqual(tokens("-S . -B"), tokens("-S .-B"))

    def test_a_word_and_a_space_are_the_diffs_not_pythons(self):
        tokens = monkey_oracles.StructuralDiffOracle._tokens
        marked = "a\u0308\u0304"
        self.assertEqual(tokens(marked), [marked], "a combining mark belongs to the word it follows")
        self.assertEqual(tokens("a\n\u0308\u0304"), ["a", "\u0308\u0304"])
        self.assertEqual(tokens("a $b"), ["a", "$b"])
        self.assertEqual(tokens("a$b"), ["a$b"])
        self.assertEqual(tokens("\u00abmot\u00bb"), ["\u00abmot\u00bb"], "a non-ASCII character outside the blocks")
        self.assertEqual(tokens("a\u00a0b \u2192\u2192 c\ufffdd"),
                         ["a", "\u00a0", "b", "\u2192", "\u2192", "c", "\ufffd", "d"])
        self.assertEqual(tokens("\U0001f600x \u3001 \u4e2d\u6587"), ["\U0001f600", "x", "\u3001", "\u4e2d\u6587"])
        self.assertEqual(tokens("a\x01\x02b"), ["a", "\x01\x02", "b"])

    def test_a_line_break_between_a_letter_and_its_combining_marks_is_a_change(self):
        rows = [_diff_row(left_text="a\u0308\u0304", right_text="a", left_spans=[[0, 5]], right_spans=[[0, 1]]),
                _diff_row(kind="added", left=0, left_text="", right=2, right_text=""),
                _diff_row(kind="added", left=0, left_text="", right=3, right_text="\u0308\u0304",
                          right_spans=[[0, 4]])]
        _, found = self.check(rows)
        self.assertEqual(found, [])

    def test_bytes_that_are_not_utf8_are_not_the_replacement_character(self):
        shown = "caf\ufffd na\ufffdve"
        _, found = self.check([_diff_row(left_text=shown, right_text=shown, leftHex="636166e9206e61ef7665",
                                         left_spans=[[3, 4], [7, 8]], right_spans=[[3, 6], [9, 12]])])
        self.assertEqual(found, [], "Latin-1 bytes on one side, real U+FFFD characters on the other")
        _, found = self.check([_diff_row(left_text=shown, right_text="  " + shown, leftHex="636166e9206e61ef7665",
                                         rightHex="2020636166e9206e61ef7665", left_spans=[[3, 4]])])
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"],
                         "the same bytes re-indented are still layout only")

    def test_a_space_taken_from_before_a_dollar_is_a_change(self):
        _, found = self.check([_diff_row(left_text="a $b", right_text="a$b", left_spans=[[2, 4]],
                                         right_spans=[[0, 3]])])
        self.assertEqual(found, [])


class RemoteConvergenceTests(unittest.TestCase):
    SETTLED = {"state": "ready", "filesPending": 0, "unsentPushes": 0}

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))
        self.oracle = None
        self.notifications_fail = False
        self.mirror = self.dir / "mirror"
        self.host = self.dir / "host"
        self.mirror.mkdir()
        self.host.mkdir()

    def check(self, statuses, trees=(({}, {}),), alive=True, slow=0.0001, end_by=None):
        """`statuses`: the status query's `remote` answers in turn (the last repeats);
        a dict with "elsewhere" stands for another project in front. `trees`: the
        (host, mirror) content sets in turn (the last repeats)."""
        app = mock.Mock()
        app.alive.return_value = alive
        app.log_since.return_value = ""
        app.work = None
        answers = list(statuses)

        def query(verb, args=None):
            if verb == "notifications":
                self.assertEqual(args, {"recent": True})
                if self.notifications_fail:
                    raise monkey_oracles.q.QaFailure("busy")
                return [{"message": "push refused"}]
            self.assertEqual((verb, args), ("status", None))
            remote = answers.pop(0) if len(answers) > 1 else answers[0]
            root = "/elsewhere" if remote.get("elsewhere") else str(self.mirror)
            return {"projectRoot": root, "remote": remote}
        app.query.side_effect = query
        sets = list(trees)
        fake_host = mock.Mock()

        def content_set(host, mirror):
            self.assertEqual((host, mirror), (self.host, self.mirror))
            return sets.pop(0) if len(sets) > 1 else sets[0]
        fake_host.content_set.side_effect = content_set
        oracle = self.oracle or monkey_oracles.RemoteConvergence(app, self.mirror, self.host, "remote-open host:/root")
        oracle.app = app
        oracle.end_by = end_by
        self.slept = []
        # A clock that moves only when the oracle sleeps: with the real one a slow
        # runner passed the shrunk deadline before the poll after a reconnect, and
        # CI reported "did not settle" for a project that settled on that poll.
        clock = [0.0]

        def sleep(seconds):
            self.slept.append(seconds)
            clock[0] += seconds
        with mock.patch.dict(sys.modules, {"remote_host": fake_host}), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow), \
                mock.patch.object(monkey_oracles.time, "monotonic", lambda: clock[0]), \
                mock.patch.object(monkey_oracles.time, "sleep", sleep):
            found = oracle.check()
        self.assertTrue(all(kind == "remote" for kind, _ in found), found)
        return oracle, app, [message for _, message in found]

    def test_a_gone_app_is_not_compared(self):
        oracle, _, found = self.check([self.SETTLED], alive=False)
        self.assertEqual(found, [])
        self.assertEqual(sum(oracle.outcomes.values()), 0)

    def test_settled_trees_that_agree_are_fine(self):
        oracle, app, found = self.check([self.SETTLED], trees=(({"a": "1", "b": "2"}, {"a": "1", "b": "2"}),))
        self.assertEqual(found, [])
        self.assertEqual(oracle.outcomes["agreed:2"], 1)
        app.send_line.assert_not_called()

    def test_another_project_in_front_is_reopened_first(self):
        oracle, app, found = self.check([{"elsewhere": True}, self.SETTLED])
        self.assertEqual(found, [])
        app.send_line.assert_called_once_with("remote-open host:/root", record=False)
        self.assertEqual(oracle.outcomes["reopened"], 1)

    def test_a_project_that_never_comes_back_in_front(self):
        oracle, _, found = self.check([{"elsewhere": True}])
        self.assertEqual(len(found), 1)
        self.assertTrue(found[0].startswith("the remote project is not in front "), found)
        self.assertTrue(found[0].endswith("after `remote-open` asked for it"), found)
        self.assertEqual(oracle.outcomes["elsewhere"], 1)

    def test_a_disconnected_project_is_reconnected(self):
        _, app, found = self.check([{"state": "disconnected"}, self.SETTLED])
        self.assertEqual(found, [])
        app.send_line.assert_called_once_with("remote-reconnect", record=False)

    def test_a_disconnect_that_takes_effect_during_the_wait_is_reconnected(self):
        # Soak 7c931807f648: the run's remote-disconnect met a session that was
        # reconnecting, and the project went "disconnected" after the first look.
        _, app, found = self.check([{"state": "reconnecting"}, {"state": "disconnected"}, self.SETTLED])
        self.assertEqual(found, [])
        app.send_line.assert_called_once_with("remote-reconnect", record=False)
        self.assertEqual(self.slept, [0.5, 0.5], "asked back, it has a whole wait to come back in")

    def test_a_project_that_stays_disconnected_is_asked_back_once_and_reported(self):
        _, app, found = self.check([{"state": "disconnected", "filesPending": 0, "unsentPushes": 0}])
        self.assertEqual(len(found), 1)
        self.assertTrue(found[0].endswith("(state disconnected, 0 pending, 0 unsent)"), found)
        app.send_line.assert_called_once_with("remote-reconnect", record=False)

    STUCK = {"state": "syncing", "filesPending": 3, "unsentPushes": 0}

    def test_a_wait_the_jobs_end_cuts_short_is_no_verdict(self):
        # Soak a4d46bd5fdb4: the last check of a run waited its whole window past
        # the job's hard timeout, and the job was killed with no result.
        oracle, _, found = self.check([self.STUCK], slow=1.0, end_by=2.0)
        self.assertEqual(found, [], "two seconds are not the 90 the verdict is about")
        self.assertEqual(self.slept, [0.5] * 4, "it waited to the job's end and no longer")
        self.assertEqual(oracle.outcomes["out-of-time"], 1)
        self.assertEqual(oracle.outcomes["unsettled"], 0)
        self.assertEqual(oracle.evidence, {})

    def test_a_whole_window_inside_the_job_still_gives_its_verdict(self):
        oracle, _, found = self.check([self.STUCK], slow=1.0, end_by=1000.0)
        self.assertEqual(len(found), 1)
        self.assertIn("did not settle within 90 s", found[0])
        self.assertEqual(len(self.slept), 180)
        self.assertEqual(oracle.outcomes["out-of-time"], 0)

    def test_progress_and_a_reconnect_do_not_wait_past_the_jobs_end(self):
        moving = [{"state": "syncing", "filesPending": owed, "unsentPushes": 0} for owed in range(900, 0, -1)]
        _, _, found = self.check(moving, slow=1.0, end_by=2.0)
        self.assertEqual((found, self.slept), ([], [0.5] * 4), "each step of progress renews the window")
        _, app, found = self.check([{"state": "disconnected"}], slow=1.0, end_by=2.0)
        self.assertEqual((found, self.slept), ([], [0.5] * 4), "and so does asking it back")
        app.send_line.assert_called_once_with("remote-reconnect", record=False)

    def test_each_check_the_jobs_end_cuts_short_is_counted(self):
        self.oracle, _, _ = self.check([self.STUCK], slow=1.0, end_by=2.0)
        self.check([self.STUCK], slow=1.0, end_by=2.0)
        self.assertEqual(self.oracle.outcomes["out-of-time"], 2)

    def test_a_project_elsewhere_at_the_jobs_end_is_no_verdict(self):
        oracle, _, found = self.check([{"elsewhere": True}], slow=1.0, end_by=2.0)
        self.assertEqual(found, [])
        self.assertEqual((oracle.outcomes["out-of-time"], oracle.outcomes["elsewhere"]), (1, 0))

    def test_trees_still_differing_at_the_jobs_end_are_no_verdict(self):
        trees = [({"a": "1"}, {"a": "2"})]
        oracle, _, found = self.check([self.SETTLED], trees=trees, slow=1.0, end_by=2.0)
        self.assertEqual(found, [], "two seconds are not the 15 the trees have to agree in")
        self.assertEqual(self.slept, [0.5] * 4)
        self.assertEqual((oracle.outcomes["out-of-time"], oracle.outcomes["differed"]), (1, 0))
        oracle, _, found = self.check([self.SETTLED], trees=trees, slow=1.0, end_by=1000.0)
        self.assertEqual(len(found), 1, "with its whole wait inside the job the difference is reported")
        self.assertEqual((oracle.outcomes["out-of-time"], oracle.outcomes["differed"]), (0, 1))

    def test_agreeing_trees_at_the_jobs_end_agree(self):
        oracle, _, found = self.check([self.SETTLED], slow=1.0, end_by=0.0)
        self.assertEqual(found, [])
        self.assertEqual((oracle.outcomes["out-of-time"], oracle.outcomes["agreed:0"]), (0, 1))

    def test_the_window_a_run_keeps_for_its_last_check(self):
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 5.0):
            self.assertEqual(monkey_oracles.RemoteConvergence.window_seconds(), 525.0)

    def test_a_project_that_never_settles_says_where_it_stopped(self):
        oracle, _, found = self.check([{"state": "syncing", "filesPending": 3, "unsentPushes": 1}])
        self.assertEqual(len(found), 1)
        self.assertIn("did not settle within", found[0])
        self.assertTrue(found[0].endswith("(state syncing, 3 pending, 1 unsent)"), found)
        self.assertEqual(self.slept, [0.5], "what it owed at the start is no progress: one window, not two")
        self.assertIn(b"push refused", oracle.evidence["remote-status.json"])
        self.assertEqual(oracle.outcomes["unsettled"], 1)

    def test_an_edit_that_waits_for_the_host_to_read_its_file_does_not_hold_the_project(self):
        # Soak 464a40fee2bd: the monkey typed into a file made mode 000 on the host
        # and saved. That save waits, untried, until the host can read the file.
        held = {"state": "ready", "filesPending": 0, "unsentPushes": 1, "unsentUntilHostReads": 1}
        oracle, _, found = self.check([held])
        self.assertEqual(found, [])
        self.assertEqual(oracle.outcomes["agreed:0"], 1)
        self.assertEqual(self.slept, [])

    def test_a_save_the_project_can_send_beside_a_held_one_is_still_unsettled(self):
        stuck = {"state": "ready", "filesPending": 0, "unsentPushes": 2, "unsentUntilHostReads": 1}
        oracle, _, found = self.check([stuck])
        self.assertEqual(len(found), 1)
        self.assertTrue(found[0].endswith("(state ready, 0 pending, 2 unsent)"), found)
        self.assertEqual(oracle.outcomes["unsettled"], 1)
        _, _, found = self.check([{"state": "ready", "filesPending": 0, "unsentPushes": 1}])
        self.assertEqual(len(found), 1, "a status that names no held edit owes every unsent save")

    def test_a_project_still_fetching_a_wide_tree_is_waited_for(self):
        fetching = [{"state": "syncing", "filesPending": owed, "unsentPushes": 0} for owed in (900, 600, 300, 1)]
        oracle, _, found = self.check([*fetching, self.SETTLED])
        self.assertEqual(found, [])
        self.assertEqual(oracle.outcomes["agreed:0"], 1)

    def test_a_project_that_stops_partway_is_still_unsettled(self):
        oracle, _, found = self.check([{"state": "syncing", "filesPending": 900, "unsentPushes": 0},
                                       {"state": "syncing", "filesPending": 600, "unsentPushes": 0}])
        self.assertEqual(len(found), 1)
        self.assertTrue(found[0].endswith("(state syncing, 600 pending, 0 unsent)"), found)
        self.assertEqual(oracle.outcomes["unsettled"], 1)

    def test_trees_still_coming_together_are_waited_for(self):
        host = {name: "1" for name in "abcd"}
        arriving = tuple((host, {name: "1" for name in "abcd"[:here]}) for here in range(5))
        oracle, _, found = self.check([self.SETTLED], trees=arriving)
        self.assertEqual(found, [], "a watch hands a wide tree over in parts, with nothing pending between two")
        self.assertEqual(oracle.outcomes["agreed:4"], 1)

    def test_trees_that_stop_coming_together_are_a_finding(self):
        host = {name: "1" for name in "abcd"}
        for name in host:
            (self.host / name).write_text(name)
        oracle, _, found = self.check([self.SETTLED], trees=((host, {}), (host, {"a": "1", "b": "1"})))
        self.assertEqual(found, ["the settled mirror and the host differ in 2 file(s); c is only on the host"])
        self.assertEqual(self.slept, [0.5, 0.5], "one window after the last file that came")

    def test_owed_counts_what_is_left_to_fetch_and_push(self):
        owed = monkey_oracles.RemoteConvergence.owed
        self.assertEqual(owed({"filesPending": 3, "unsentPushes": 4}), 7)
        self.assertEqual(owed({"unsentPushes": 2}), 2)
        self.assertEqual(owed({"filesPending": 0}), 0)
        self.assertIsNone(owed({"state": "connecting"}))

    def test_settled_needs_ready_and_nothing_owed(self):
        settled = monkey_oracles.RemoteConvergence.settled
        self.assertTrue(settled(self.SETTLED))
        self.assertFalse(settled({**self.SETTLED, "state": "offline"}))
        self.assertFalse(settled({**self.SETTLED, "filesPending": 1}))
        self.assertFalse(settled({**self.SETTLED, "unsentPushes": 2}))

    def test_a_conflict_a_held_delete_or_a_blocked_save_is_divergence_on_purpose(self):
        for key, outcome in (("conflicts", "conflicted"), ("heldDeletes", "conflicted"), ("blocked", "blocked")):
            oracle, _, found = self.check([{**self.SETTLED, key: 1}], trees=(({"a": "1"}, {}),))
            self.assertEqual(found, [], key)
            self.assertEqual(oracle.outcomes[outcome], 1, key)

    def test_trees_that_still_differ_once_settled_are_a_finding(self):
        (self.host / "a.txt").write_text("host\n")
        (self.mirror / "a.txt").write_text("mirror\n")
        oracle, _, found = self.check([self.SETTLED], trees=(({"a.txt": "h1", "b.txt": "2"}, {"a.txt": "m1"}),))
        self.assertEqual(found, ["the settled mirror and the host differ in 2 file(s); a.txt is with different "
                                 "content"])
        self.assertIn(b"a.txt: host h1 mirror m1", oracle.evidence["trees.txt"])
        self.assertIn(b"b.txt: host 2 mirror absent", oracle.evidence["trees.txt"])
        self.assertEqual(oracle.evidence["diff-a.txt.host"], b"host\n")
        self.assertEqual(oracle.evidence["diff-a.txt.mirror"], b"mirror\n")
        self.assertEqual(oracle.outcomes["differed"], 1)
        _, _, found = self.check([self.SETTLED], trees=(({"only.txt": "1"}, {}),))
        self.assertTrue(found[0].endswith("only.txt is only on the host"), found)
        _, _, found = self.check([self.SETTLED], trees=(({}, {"only.txt": "1"}),))
        self.assertTrue(found[0].endswith("only.txt is only in the mirror"), found)

    def test_trees_that_agree_within_the_window_are_fine(self):
        oracle, _, found = self.check([self.SETTLED], trees=(({"a": "1"}, {}), ({"a": "1"}, {"a": "1"})))
        self.assertEqual(found, [])

    def test_a_project_that_moved_while_it_compared_is_no_verdict(self):
        oracle, _, found = self.check([self.SETTLED, {**self.SETTLED, "filesPending": 2}],
                                      trees=(({"a": "1"}, {}),))
        self.assertEqual(found, [])
        self.assertEqual(oracle.outcomes["moved"], 1)

    def test_differing_lists_both_sides(self):
        self.assertEqual(monkey_oracles.RemoteConvergence.differing({"a": "1", "b": "2"}, {"a": "1", "c": "3"}),
                         ["b", "c"])


class Utf8BoundaryTests(unittest.TestCase):
    def test_each_well_formed_character_is_one_unit(self):
        boundaries = monkey_oracles._utf8_boundaries
        self.assertEqual(boundaries(b""), {0})
        self.assertEqual(boundaries(b"ab"), {0, 1, 2})
        self.assertEqual(boundaries("\u00e9a".encode()), {0, 2, 3})
        self.assertEqual(boundaries("\u4f60".encode()), {0, 3})
        self.assertEqual(boundaries("\U0001f600".encode()), {0, 4})
        self.assertEqual(boundaries("a\u00e9\u4f60\U0001f600".encode()), {0, 1, 3, 6, 10})

    def test_a_byte_outside_any_character_stands_alone(self):
        boundaries = monkey_oracles._utf8_boundaries
        self.assertEqual(boundaries(b"\x97a"), {0, 1, 2}, "a stray continuation byte")
        self.assertEqual(boundaries(b"\xc3a"), {0, 1, 2}, "a lead cut off by an ASCII byte")
        self.assertEqual(boundaries(b"\xe4\xbd"), {0, 1, 2}, "a three-byte lead cut off at the end")
        self.assertEqual(boundaries(b"\xc0\x80"), {0, 1, 2}, "an overlong lead is not a lead")
        self.assertEqual(boundaries(b"\xf5\x80\x80\x80"), {0, 1, 2, 3, 4}, "past U+10FFFF is not a lead")
        self.assertEqual(boundaries(b"\xed\xa0\x80"), {0, 1, 2, 3}, "a surrogate does not decode")
        self.assertEqual(boundaries(b"\xdf\xbf\xef\xbf\xbf\xf4\x8f\xbf\xbf"), {0, 2, 5, 9},
                         "the top of each length")


class LatencySubjectTests(unittest.TestCase):
    def test_a_query_by_its_verb_a_command_by_its_command(self):
        subject = monkey_oracles.latency_subject
        self.assertEqual(subject("query 'ui'"), "the ui query")
        self.assertEqual(subject("query 'crash-points'"), "the crash-points query")
        self.assertEqual(subject(repr("type a long line of text")), "the type command")
        self.assertEqual(subject('"format-document --all"'), "the format-document command")
        self.assertEqual(subject(repr("  key ctrl+s")), "the key command")
        self.assertEqual(subject("''"), "an empty command")
        self.assertEqual(subject(repr("   ")), "an empty command")
        self.assertEqual(subject(repr("it's")), "the it command")

    def test_anything_else_is_named_as_it_came(self):
        subject = monkey_oracles.latency_subject
        self.assertEqual(subject("hit-test"), "hit-test")
        self.assertEqual(subject("query 'a b'"), "query 'a b'")
        self.assertEqual(subject("'"), "'", "one quote is not a quoted line")
        self.assertEqual(subject("'unbalanced\""), "'unbalanced\"")
        self.assertEqual(subject("'bad \\x escape'"), "the bad command", "a line literal_eval refuses")


class ResourceOracleProcessTests(unittest.TestCase):
    """The leak oracle against a real process: a child that holds two files, a
    pipe and a sleeping child of its own. The holder says it is ready once its
    child's /proc entry names `sleep`: Popen returning is not enough under load,
    where the oracle once read the child between fork and exec (state R, no
    command line, program '?')."""

    def setUp(self):
        import subprocess
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))
        script = self.dir / "holder.py"
        script.write_text(
            "import os, subprocess, sys, time\n"
            f"a = open({str(self.dir / 'a.txt')!r}, 'w')\n"
            f"b = open({str(self.dir / 'b.txt')!r}, 'w')\n"
            "r, w = os.pipe()\n"
            "child = subprocess.Popen(['sleep', '30'])\n"
            "while not open(f'/proc/{child.pid}/cmdline', 'rb').read().startswith(b'sleep'):\n"
            "    time.sleep(0.005)\n"
            "print('ready', flush=True)\n"
            "time.sleep(30)\n")
        self.proc = subprocess.Popen([sys.executable, str(script)], stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, text=True)
        self.addCleanup(self.stop)
        self.assertEqual(self.proc.stdout.readline().strip(), "ready")

    def stop(self):
        import signal
        for child in Path(f"/proc/{self.proc.pid}/task/{self.proc.pid}/children").read_text().split() \
                if self.proc.poll() is None else []:
            with contextlib.suppress(OSError):
                os.kill(int(child), signal.SIGKILL)
        self.proc.kill()
        self.proc.wait()

    def app(self, terminals=None):
        app = mock.Mock()
        app.proc = self.proc
        app.pid = self.proc.pid
        app.work = None
        app.binary = None
        app.actions = []
        app.query.return_value = terminals if terminals is not None else []
        return app

    def test_a_sample_counts_what_the_process_holds(self):
        oracle = monkey_oracles.ResourceOracle(self.app())
        sample = oracle.sample()
        self.assertEqual(sample["children"], 1)
        self.assertGreaterEqual(sample["fds"], 5, "stdin/out/err, two files and a pipe's two ends")
        self.assertGreaterEqual(sample["threads"], 1)
        self.assertGreater(sample["rss_kb"], 0)
        self.assertEqual(sample["panes"], 0)
        self.assertIs(oracle.baseline, sample, "the first sample is the baseline")
        self.assertEqual(oracle.pid, self.proc.pid)
        self.assertGreater(sum(oracle.baseline_threads.values()), 0)
        second = oracle.sample()
        self.assertIs(oracle.baseline, sample, "a later sample keeps it")
        self.assertEqual(oracle.samples, [sample, second])

    def test_a_relaunch_starts_a_new_baseline_and_a_gone_app_samples_nothing(self):
        app = self.app()
        oracle = monkey_oracles.ResourceOracle(app)
        oracle.sample()
        oracle.pid = 1
        fresh = oracle.sample()
        self.assertIs(oracle.baseline, fresh)
        app.pid = None
        self.assertIsNone(oracle.sample())
        app.proc = None
        self.assertIsNone(oracle.sample())

    def test_open_terminal_panes_are_counted_in_either_answer_shape(self):
        oracle = monkey_oracles.ResourceOracle(self.app([{"panes": [1, 2]}, {"panes": []}]))
        self.assertEqual(oracle.sample()["panes"], 3, "a tab with no pane list is one pane")
        oracle = monkey_oracles.ResourceOracle(self.app({"tabs": [{"panes": [1, 2, 3]}]}))
        self.assertEqual(oracle.sample()["panes"], 3)
        app = self.app()
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(monkey_oracles.ResourceOracle(app).sample()["panes"], 0)

    def test_terminal_panes_of_a_project_in_the_background_are_counted(self):
        # Soak 2d33d0bc377e: 78 `term`, then project-next -- the 70 shells belonged to
        # the project left behind, and `terminals` listed the active one's 5 only.
        app = self.app()
        answers = {"projects": [{"index": 0, "active": False, "terminalPanes": 70},
                                {"index": 1, "active": True, "terminalPanes": 5}],
                   "terminals": [{"panes": [1]}] * 5}
        app.query.side_effect = lambda verb, *args: answers[verb]
        self.assertEqual(monkey_oracles.ResourceOracle(app).sample()["panes"], 75)
        answers["projects"] = [{"index": 0, "active": True}]
        self.assertEqual(monkey_oracles.ResourceOracle(app).sample()["panes"], 5,
                         "a binary that does not count them answers for the active project")

    def test_the_evidence_names_children_descriptors_threads_and_memory(self):
        oracle = monkey_oracles.ResourceOracle(self.app())
        oracle.sample()
        held = oracle._what_it_holds(self.proc.pid)
        children = held["children.txt"].decode()
        self.assertTrue(children.startswith("1 direct children by program: {'sleep': 1}"), children)
        self.assertIn("sleep 30", children)
        fds = held["fds.txt"].decode()
        self.assertRegex(fds, r"\s2  file:\.txt")
        pipes = re.search(r"(\d+)  pipe", fds)
        self.assertTrue(pipes and int(pipes.group(1)) >= 2, fds)
        threads = held["threads.txt"].decode()
        self.assertTrue(threads.startswith("threads by name: now (at the baseline, change)"))
        self.assertIn("+0)", threads)
        self.assertEqual(json.loads(held["memory-views.json"]), [])
        memory = held["memory.txt"].decode()
        self.assertIn("Rss:", memory)
        self.assertIn("largest resident mappings (kB):", memory)
        self.assertIn("python", memory.lower())

    def test_a_thread_gone_since_the_baseline_is_listed_at_zero(self):
        oracle = monkey_oracles.ResourceOracle(self.app())
        oracle.sample()
        oracle.baseline_threads["worker-gone"] = 2
        threads = oracle._what_it_holds(self.proc.pid)["threads.txt"].decode()
        self.assertIn("     0  (   2, -2)  worker-gone", threads)


class ResourceBudgetTests(unittest.TestCase):
    BASE = {"fds": 50, "threads": 20, "children": 2, "rss_kb": 100_000, "panes": 0}

    def check(self, now, reported=()):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        oracle.baseline = dict(self.BASE)
        oracle.pid = None
        oracle.reported = set(reported)
        with mock.patch.object(oracle, "sample", return_value={**self.BASE, **now}), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            return [message for _, message in oracle.check()]

    def test_growth_within_every_budget_is_fine(self):
        self.assertEqual(self.check({"fds": 50 + 256, "threads": 20 + 64, "children": 2 + 48,
                                     "rss_kb": 100_000 + 1_500_000}), [])

    def test_growth_past_a_budget_is_one_leak_per_resource(self):
        self.assertEqual(self.check({"fds": 50 + 257}),
                         ["the app's fds grew by 257 over the run (50 -> 307; budget 256)"])
        self.assertEqual(self.check({"threads": 85, "children": 51}),
                         ["the app's threads grew by 65 over the run (20 -> 85; budget 64)",
                          "the app's children grew by 49 over the run (2 -> 51; budget 48)"])
        self.assertEqual(self.check({"fds": 1000}, reported={"fds"}), [], "once per run")

    def test_memory_the_open_views_account_for_is_not_a_leak(self):
        totals = {"documents": 4096, "textBytes": 50 << 20, "diff": 400 << 20, "layoutCache": (62 << 20) + 1023}
        held_kb = (512 << 20) // 1024
        with mock.patch.object(monkey_oracles.ResourceOracle, "open_views_kb", return_value=held_kb):
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000 + held_kb}), [])
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000 + held_kb + 1}),
                             [f"the app's rss_kb grew by {1_500_000 + held_kb + 1} over the run "
                              f"(100000 -> {100_000 + 1_500_000 + held_kb + 1}; budget 1500000, "
                              f"plus {held_kb} its open views account for)"])
            self.assertEqual(self.check({"fds": 50 + 257}),
                             ["the app's fds grew by 257 over the run (50 -> 307; budget 256)"],
                             "what the views hold is memory, not descriptors")
        app = mock.Mock()
        app.query.return_value = {"views": [], "totals": totals}
        accounted = monkey_oracles.ResourceOracle(app).open_views_kb()
        self.assertEqual((accounted, type(accounted)), (held_kb, int), "the totals, less the count, in whole kB")
        app.query.assert_called_once_with("memory")
        app.query.return_value = {}
        self.assertEqual(monkey_oracles.ResourceOracle(app).open_views_kb(), 0, "a binary without the query")
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(monkey_oracles.ResourceOracle(app).open_views_kb(), 0, "an app that does not answer")

    def test_memory_the_allocator_holds_freed_is_not_a_leak(self):
        # Soak 141660795954: 1.1 GB of a 1.94 GB growth was the allocator's free list.
        views_kb, freed_kb = 300_000, 1_000_000
        with mock.patch.object(monkey_oracles.ResourceOracle, "open_views_kb", return_value=views_kb), \
                mock.patch.object(monkey_oracles.ResourceOracle, "freed_heap_kb", return_value=freed_kb):
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000 + views_kb + freed_kb}), [])
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000 + views_kb + freed_kb + 1}),
                             [f"the app's rss_kb grew by {1_500_000 + views_kb + freed_kb + 1} over the run "
                              f"(100000 -> {100_000 + 1_500_000 + views_kb + freed_kb + 1}; budget 1500000, "
                              f"plus {views_kb} its open views account for, plus {freed_kb} its allocator holds freed)"])
            self.assertEqual(self.check({"fds": 50 + 257}),
                             ["the app's fds grew by 257 over the run (50 -> 307; budget 256)"],
                             "what the allocator holds is memory, not descriptors")
        with mock.patch.object(monkey_oracles.ResourceOracle, "open_views_kb", return_value=0), \
                mock.patch.object(monkey_oracles.ResourceOracle, "freed_heap_kb", return_value=0):
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_001}),
                             ["the app's rss_kb grew by 1500001 over the run (100000 -> 1600001; budget 1500000)"],
                             "a leak with nothing freed says nothing of the allocator")
        app = mock.Mock()
        app.query.return_value = {"heap": {"inUse": 900 << 20, "free": (1 << 30) + 1023}}
        self.assertEqual(monkey_oracles.ResourceOracle(app).freed_heap_kb(), 1 << 20, "heap.free, in kB")
        app.query.assert_called_once_with("status")
        for answer in ({}, {"heap": None}, {"heap": {"inUse": 5}}):
            app.query.return_value = answer
            self.assertEqual(monkey_oracles.ResourceOracle(app).freed_heap_kb(), 0, answer)
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(monkey_oracles.ResourceOracle(app).freed_heap_kb(), 0, "an app that does not answer")

    def test_the_freed_heap_is_asked_only_once_the_budget_is_passed(self):
        with mock.patch.object(monkey_oracles.ResourceOracle, "open_views_kb", return_value=0), \
                mock.patch.object(monkey_oracles.ResourceOracle, "freed_heap_kb", return_value=0) as asked:
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000}), [])
            self.assertEqual(self.check({"fds": 50 + 257, "rss_kb": 100_000}),
                             ["the app's fds grew by 257 over the run (50 -> 307; budget 256)"])
            asked.assert_not_called()
            self.assertEqual(len(self.check({"rss_kb": 100_000 + 1_500_001})), 1)
            asked.assert_called_once()

    def test_the_views_are_asked_only_once_the_budget_is_passed(self):
        with mock.patch.object(monkey_oracles.ResourceOracle, "open_views_kb", return_value=0) as asked:
            self.assertEqual(self.check({"rss_kb": 100_000 + 1_500_000}), [])
            asked.assert_not_called()
            self.assertEqual(len(self.check({"rss_kb": 100_000 + 1_500_001})), 1)
            asked.assert_called_once()
            asked.reset_mock()
            self.assertEqual(self.check({"rss_kb": 9_000_000}, reported={"rss_kb"}), [])
            asked.assert_not_called()

    def test_open_terminal_panes_are_allowed_what_they_hold(self):
        self.assertEqual(self.check({"fds": 50 + 256 + 40, "panes": 10}), [])
        self.assertEqual(self.check({"fds": 50 + 256 + 41, "panes": 10}),
                         ["the app's fds grew by 297 over the run (50 -> 347; budget 256, "
                          "plus 40 for 10 more open terminal pane(s))"])

    def test_a_slow_build_gets_more_memory(self):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        oracle.baseline, oracle.pid = dict(self.BASE), None
        with mock.patch.object(oracle, "sample", return_value={**self.BASE, "rss_kb": 100_000 + 2_000_000}), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 3.0):
            self.assertEqual(oracle.check(), [], "the budget is 1.5 GB x slow factor / 2")

    def test_no_sample_or_no_baseline_is_nothing(self):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        with mock.patch.object(oracle, "sample", return_value=None):
            self.assertEqual(oracle.check(), [])


class CrashPointTests(unittest.TestCase):
    """DataOracle's kills at a named durable-write boundary: which boundaries it
    knows, which it picks, what makes the app pass one, and the kill itself."""

    def oracle(self, answers):
        app = mock.Mock()
        app.project = None

        def query(verb, args=None):
            answer = answers.get(verb, {})
            if isinstance(answer, Exception):
                raise answer
            return answer(args) if callable(answer) else answer
        app.query.side_effect = query
        return monkey_oracles.DataOracle(app), app

    def test_the_boundaries_passed_are_kept_across_launches(self):
        oracle, app = self.oracle({"crash-points": {"installed": True, "sites": [
            {"site": "durable.renaming", "files": {"session": 3, "recents": 1}},
            {"site": "", "files": {"x": 1}}, {"site": "durable.writing", "files": {"": 1}}]}})
        self.assertEqual(oracle.crash_points(), [("durable.renaming", "recents"), ("durable.renaming", "session")])
        app.query.side_effect = lambda verb, args=None: {"installed": True, "sites": [
            {"site": "durable.writing", "files": {"config (staging)": 1}}]}
        self.assertEqual(oracle.crash_points(), [("durable.renaming", "recents"), ("durable.renaming", "session"),
                                                 ("durable.writing", "config (staging)")])

    def test_the_start_of_a_read_is_no_boundary_to_kill_at(self):
        oracle, _ = self.oracle({"crash-points": {"installed": True, "sites": [
            {"site": "read.opening", "files": {"huge0.txt": 2}},
            {"site": "durable.renaming", "files": {"session": 1}},
            {"site": "tree.read.marker", "files": {"a": 1}}]}})
        self.assertEqual(oracle.crash_points(), [("durable.renaming", "session"), ("tree.read.marker", "a")])

    def test_a_binary_without_crash_points_knows_none(self):
        oracle, _ = self.oracle({"crash-points": {"installed": False, "sites": [
            {"site": "durable.writing", "files": {"session": 1}}]}})
        self.assertEqual(oracle.crash_points(), [])
        oracle, _ = self.oracle({"crash-points": RuntimeError("unknown query")})
        self.assertEqual(oracle.crash_points(), [])
        self.assertIsNone(oracle.choose_point(random.Random(1)))

    def test_a_point_is_a_rule_and_its_trigger_least_tried_first(self):
        oracle, _ = self.oracle({"crash-points": {"installed": True, "sites": [
            {"site": "durable.writing", "files": {"session (staging)": 1, "recents (staging)": 1}}]},
            "buffer": {"kind": "editor", "path": "/p/main.cpp"}})
        picks = collections.Counter(oracle.choose_point(random.Random(seed),
                                                        tried=lambda key: 1000 if "session" in key else 0)
                                    for seed in range(50))
        self.assertGreater(picks["kill:durable.writing@recents (staging)#1|open"], 45, picks)
        untried = {oracle.choose_point(random.Random(seed)) for seed in range(50)}
        self.assertEqual(untried, {"kill:durable.writing@recents (staging)#1|open",
                                   "kill:durable.writing@session (staging)#1|edit"})

    def test_the_trigger_is_what_passes_the_files_boundary(self):
        oracle, app = self.oracle({"buffer": {"kind": "editor", "path": "/p/main.cpp"}})
        self.assertEqual(oracle._trigger_for("recents"), "open")
        self.assertEqual(oracle._trigger_for("recents.bak"), "open")
        self.assertEqual(oracle._trigger_for("workspace-session (staging)"), "project")
        self.assertEqual(oracle._trigger_for("main.cpp (staging)"), "save")
        self.assertEqual(oracle._trigger_for("session"), "edit")
        app.query.side_effect = lambda verb, args=None: {"kind": "editor", "path": "/p/main.cpp", "readOnly": True}
        self.assertEqual(oracle._trigger_for("main.cpp"), "edit", "a read-only buffer is not saved")
        app.query.side_effect = lambda verb, args=None: {"kind": "compare", "path": "/p/main.cpp"}
        self.assertEqual(oracle._trigger_for("main.cpp"), "edit")
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(oracle._trigger_for("main.cpp"), "edit")

    def dying_app(self, trigger_kills=True, buffer=None, staged_after=None):
        oracle, app = self.oracle({})
        state = {"alive": True, "polls": 0}
        sent = []
        armed = []
        self.polls = state

        def query(verb, args=None):
            if verb == "crash-points":
                armed.append(args)
                return {}
            if verb == "documents":
                self.assertEqual(args, {"all": True})
                return [{"path": "/p/a.txt", "dirty": True, "sha256": "edited", "project": "/p"}]
            if verb == "buffer":
                return buffer or {}
            if verb == "persistence":
                state["polls"] += 1
                return {"staged": staged_after is not None and state["polls"] >= staged_after}
            return {}
        app.query.side_effect = query

        def send_line(line, record=True):
            self.assertIs(record, False, line)
            sent.append(line)
            if trigger_kills and line != "insert-line-below":
                state["alive"] = False
        app.send_line.side_effect = send_line
        app.alive.side_effect = lambda: state["alive"]
        app.dying.return_value = False
        return oracle, app, sent, armed

    def test_a_save_trigger_saves_the_dirty_buffer_and_the_app_dies(self):
        oracle, app, sent, armed = self.dying_app(buffer={"kind": "editor", "path": "/nowhere/a.txt", "dirty": True})
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001):
            died, after, saved = oracle._kill_at("kill:durable.renaming@a.txt#1|save")
        self.assertTrue(died)
        self.assertEqual(saved, "/nowhere/a.txt")
        self.assertEqual(sent, ["insert-line-below", "save"])
        self.assertEqual(armed[0], {"arm": "kill:durable.renaming@a.txt#1"})
        self.assertEqual(after[0]["sha256"], "edited")
        self.assertEqual(oracle.point_outcomes["hit:durable.renaming"], 1)

    def test_a_trigger_that_never_reaches_the_boundary_disarms_it(self):
        oracle, app, sent, armed = self.dying_app(trigger_kills=False)
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001):
            died, _, saved = oracle._kill_at("kill:durable.writing@workspace-session#1|project")
        self.assertFalse(died)
        self.assertIsNone(saved)
        self.assertEqual(sent, ["insert-line-below", "project-next"])
        self.assertEqual(armed[-1], {"disarm": True})
        self.assertEqual(oracle.point_outcomes["missed"], 1)

    def test_an_open_trigger_opens_a_file_recents_has_not_held(self):
        oracle, app, sent, _ = self.dying_app()
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        app.project = directory
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001):
            oracle._kill_at("kill:durable.renaming@recents#1|open")
        self.assertEqual((directory / "qa-point-1.txt").read_text(), "1\n")
        self.assertTrue(sent[1].startswith("open ") and "qa-point-1.txt" in sent[1], sent)

    def test_a_binary_without_the_query_is_not_killed(self):
        oracle, app = self.oracle({"crash-points": monkey_oracles.q.QaFailure("unknown query")})
        self.assertEqual(oracle._kill_at("kill:durable.writing@session#1|edit"), (False, [], None))
        app.send_line.assert_not_called()


class CleanBufferTests(unittest.TestCase):
    """DataOracle.check_clean: a clean buffer must hold its file's bytes once the
    file stops changing."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))

    def oracle(self, docs, content=None, file_writes_in_flight=()):
        app = mock.Mock()
        app.work = self.dir
        app.project = self.dir
        in_flight = list(file_writes_in_flight)

        def query(verb, args=None):
            if verb == "persistence":
                return {"fileWritesInFlight": in_flight.pop(0) if len(in_flight) > 1 else (in_flight or [0])[0]}
            if verb == "documents" and args and "content" in args:
                return content or []
            return [dict(doc) for doc in docs]
        app.query.side_effect = query
        return monkey_oracles.DataOracle(app), app

    def file(self, name, data):
        path = self.dir / name
        path.write_bytes(data)
        return str(path), hashlib.sha256(data).hexdigest()

    def check(self, oracle):
        with mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            return [message for _, message in oracle.check_clean()]

    def test_a_clean_buffer_that_holds_its_file_is_fine(self):
        path, sha = self.file("a.txt", b"same\n")
        oracle, _ = self.oracle([{"path": path, "sha256": sha, "dirty": False}])
        self.assertEqual(self.check(oracle), [])

    def test_a_disagreement_while_the_app_still_reads_files_waits_for_the_reads(self):
        # Soak 88696b6b00ac: an external rewrite of bom.txt was reloaded 2 s
        # later, its read queued behind a 50 MB file's; the oracle had judged
        # the clean buffer stale after 0.9 s while that read was still running.
        path, disk_sha = self.file("bom.txt", b"new bytes\n")
        reads = [1, 1, 1, 1, 1, 0]
        app = mock.Mock()
        app.work = self.dir
        app.project = self.dir

        def query(verb, args=None):
            if verb == "persistence":
                return {"fileReadsInFlight": reads.pop(0) if len(reads) > 1 else reads[0]}
            if verb == "documents" and args and "content" in args:
                return []
            landed = reads == [0]
            return [{"path": path, "sha256": disk_sha if landed else "f" * 64, "dirty": False}]
        app.query.side_effect = query
        oracle = monkey_oracles.DataOracle(app)
        self.assertEqual(self.check(oracle), [])

    def test_a_disagreement_outlasting_the_reads_is_still_a_finding(self):
        path, _ = self.file("a.txt", b"disk text\n")
        oracle, _ = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False}])
        self.assertEqual(len(self.check(oracle)), 1)

    def test_a_stable_disagreement_is_a_finding_with_both_sides(self):
        path, disk_sha = self.file("a.txt", b"disk text\n")
        (self.dir / "microide-1.log").write_text(
            f"microide buffer-io: read path={path} bytes=10\nmicroide other: path={path} \n"
            f"microide buffer-io: write path={self.dir / 'b.txt'} bytes=3\n")
        doc = {"path": path, "sha256": "f" * 64, "dirty": False}
        oracle, _ = self.oracle([doc], content=[{"path": path, "contentHex": b"buffer text\n".hex()}])
        self.assertEqual(self.check(oracle), [f"the clean buffer of a.txt differs from its file on disk "
                                              f"(buffer {'f' * 12}, disk {disk_sha[:12]}) and the file is not "
                                              f"changing"])
        self.assertEqual(oracle.evidence["mismatch-a.txt.disk"], b"disk text\n")
        self.assertEqual(oracle.evidence["mismatch-a.txt.buffer"], b"buffer text\n")
        summary = oracle.evidence["mismatch-a.txt.txt"].decode()
        self.assertIn("buffer 12 bytes, disk 10 bytes; first difference at byte 0", summary)
        self.assertIn(f"disk sha256:   {disk_sha}", summary)
        history = oracle.evidence["mismatch-a.txt.io.txt"].decode()
        self.assertIn("microide-1.log: microide buffer-io: read", history)
        self.assertNotIn("other", history)
        self.assertNotIn("b.txt", history)

    def test_the_first_difference_is_where_they_part(self):
        path, _ = self.file("a.txt", b"abcdXf")
        oracle, _ = self.oracle([], content=[{"path": path, "contentHex": b"abcdef".hex()}])
        summary = oracle._mismatch_evidence(path, ("x", "y"))[f"mismatch-a.txt.txt"].decode()
        self.assertIn("first difference at byte 4", summary)
        self.assertIn("buffer[4:+48]: b'ef'", summary)
        path, _ = self.file("b.txt", b"abc")
        oracle, _ = self.oracle([], content=[{"path": path, "contentHex": b"abcdef".hex()}])
        self.assertIn("first difference at byte 3", oracle._mismatch_evidence(path, ("x", "y"))[
            "mismatch-b.txt.txt"].decode(), "a prefix parts where the shorter ends")

    def test_a_file_still_being_rewritten_is_not_a_finding(self):
        path, _ = self.file("a.txt", b"one\n")
        oracle, _ = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False}])
        writes = iter([b"two\n", b"three\n", b"four\n"])
        real = oracle.clean_mismatches

        def changing(docs):
            found = real(docs)
            with contextlib.suppress(StopIteration):
                Path(path).write_bytes(next(writes))
            return found
        with mock.patch.object(oracle, "clean_mismatches", side_effect=changing):
            self.assertEqual(self.check(oracle), [])

    def test_dirty_read_only_mixed_and_pathless_buffers_are_not_compared(self):
        path, _ = self.file("a.txt", b"disk\n")
        for extra in ({"dirty": True}, {"readOnly": True}, {"mixedLineEndings": True}):
            oracle, _ = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False, **extra}])
            self.assertEqual(self.check(oracle), [], extra)
        oracle, _ = self.oracle([{"path": "", "sha256": "f" * 64, "dirty": False},
                                 {"path": str(self.dir / "gone.txt"), "sha256": "f" * 64, "dirty": False}])
        self.assertEqual(self.check(oracle), [], "no path, or no file to compare with")

    def test_a_save_temporary_of_this_process_is_a_leftover(self):
        (self.dir / ".git").mkdir()
        (self.dir / ".git" / ".x.microide-staging.42.0").write_text("")
        (self.dir / "sub").mkdir()
        (self.dir / "sub" / ".a.txt.microide-staging.42.3").write_text("")
        (self.dir / ".b.txt.microide-staging.7.0").write_text("")
        oracle, app = self.oracle([])
        self.assertEqual(oracle.staging_leftovers(42), [self.dir / "sub" / ".a.txt.microide-staging.42.3"])
        self.assertEqual(oracle.staging_leftovers(None), [])
        app.project = None
        self.assertEqual(oracle.staging_leftovers(42), [])

    def test_a_save_temporary_is_judged_only_once_no_file_write_is_in_flight(self):
        temporary = self.dir / ".a.txt.microide-staging.42.3"
        temporary.write_text("")
        with mock.patch.object(monkey_oracles, "FILE_WRITE_WAIT_S", 0.05):
            oracle, _ = self.oracle([], file_writes_in_flight=[1])
            self.assertEqual(oracle.staging_leftovers(42), [], "the write that owns it is still running")
            oracle, app = self.oracle([], file_writes_in_flight=[2, 1, 0])
            self.assertEqual(oracle.staging_leftovers(42), [temporary], "left after the last write landed")
            self.assertEqual([c.args[0] for c in app.query.call_args_list], ["persistence"] * 3)


class UndoAlgebraGuardTests(unittest.TestCase):
    """When UndoAlgebra.check stands aside, and what it counts: the conditions
    mutation-test.sh found no test held (65 mutants of check survived)."""

    def check(self, app, asked=2):
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001):
            return oracle, oracle.check(asked)

    def test_a_redo_that_loses_text_is_a_finding_with_both_texts(self):
        app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
        oracle, found = self.check(app)
        self.assertEqual(found, [("undo", "2 undo(s) then 2 redo(s) changed the text of CHANGELOG.md (3 -> 2 chars)")])
        self.assertEqual(oracle.evidence, {
            "undo-before.txt": b"abc", "undo-after.txt": b"ab",
            "undo-steps.txt": b"before: revision 1 undo 2 redo 0\n"
                              b"undo: revision 2 undo 1 redo 1\n"
                              b"undo: revision 3 undo 0 redo 2\n"
                              b"2 redo(s): revision 5 undo 2 redo 0\n"})

    def test_a_binary_without_the_depths_leaves_them_out_of_the_steps(self):
        app = _UndoEditor(["a", "ab"], at=1, redo_drops=True)
        answer = app.query

        def query(verb, args=None):
            out = answer(verb, args)
            for field in ("revision", "undoDepth", "redoDepth"):
                out.pop(field, None)
            return out
        app.query = query
        oracle, found = self.check(app, asked=1)
        self.assertEqual(len(found), 1)
        self.assertEqual(oracle.evidence["undo-steps.txt"],
                         b"before: revision - undo - redo -\nundo: revision - undo - redo -\n"
                         b"1 redo(s): revision - undo - redo -\n")

    def test_only_the_undos_that_applied_are_redone(self):
        app = _UndoEditor(["a", "ab"], at=1)
        lines = []
        app.on_line = lines.append
        _, found = self.check(app, asked=4)
        self.assertEqual(found, [])
        self.assertEqual(lines, ["undo"] * 4 + ["redo"], "one undo applied, so one redo")

    def test_an_editor_not_in_front_is_not_checked(self):
        for ui in ({"focus": "sidebar"}, {"focus": "editor", "overlay": {"visible": True}},
                   {"focus": "editor", "modal": "dirty-prompt"}, {"focus": "editor", "menu": {"open": True}}):
            app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
            app.last_ui = ui
            lines = []
            app.on_line = lines.append
            oracle, found = self.check(app)
            self.assertEqual(found, [], ui)
            self.assertEqual(lines, [], ui)
            self.assertEqual(oracle.evidence, {}, ui)
        app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
        app.last_ui = {"focus": "editor", "overlay": {"visible": False}, "menu": {"open": False}}
        self.assertEqual(len(self.check(app)[1]), 1, "a hidden overlay and a closed menu are not in the way")

    def test_a_read_only_or_textless_buffer_is_not_checked(self):
        for extra in ({"readOnly": True}, {"text": None}):
            app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
            answer = app.query

            def query(verb, args=None, extra=extra, answer=answer):
                out = answer(verb, args)
                if verb == "buffer":
                    out.update(extra)
                    if out.get("text") is None:
                        del out["text"]
                return out
            app.query = query
            lines = []
            app.on_line = lines.append
            self.assertEqual(self.check(app)[1], [], extra)
            self.assertEqual(lines, [], extra)

    def test_a_buffer_without_revisions_counts_every_undo(self):
        app = _UndoEditor(["a", "ab"], at=1)
        answer = app.query
        app.query = lambda verb, args=None: {k: v for k, v in answer(verb, args).items() if k != "revision"}
        lines = []
        app.on_line = lines.append
        self.check(app, asked=3)
        self.assertEqual(lines.count("redo"), 3)

    def test_a_tab_that_changes_under_the_commands_ends_the_check(self):
        for field in ("path", "kind"):
            app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
            answer = app.query
            calls = {"n": 0}

            def query(verb, args=None, field=field):
                out = answer(verb, args)
                if verb == "buffer":
                    calls["n"] += 1
                    if calls["n"] > 2:  # after the save wait's and the check's first reading
                        out[field] = "elsewhere"
                return out
            app.query = query
            lines = []
            app.on_line = lines.append
            self.assertEqual(self.check(app)[1], [], field)
            self.assertNotIn("redo", lines, field)


class UntitledNameTests(unittest.TestCase):
    def oracle(self, docs, tabs=None):
        app = mock.Mock()
        def query(verb, args=None):
            if verb == "documents":
                return [dict(d) for d in docs]
            self.assertEqual((verb, args), ("tabs", None))
            if isinstance(tabs, Exception):
                raise tabs
            return tabs
        app.query.side_effect = query
        return monkey_oracles.DataOracle(app)

    def test_two_texts_under_one_untitled_name_are_a_data_finding_with_the_tabs(self):
        docs = [{"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"},
                {"path": "", "title": "Untitled-1", "sha256": "b", "project": "/p"},
                {"path": "/p/x.txt", "title": "x.txt", "sha256": "c", "project": "/p"}]
        oracle = self.oracle(docs, tabs=[{"title": "Untitled-1", "group": 0}])
        self.assertEqual(oracle.check_untitled_names(),
                         [("data", "2 different unsaved buffers are all titled Untitled-1")])
        untitled = json.loads(oracle.untitled_evidence["untitled-documents.json"])
        self.assertEqual([d["sha256"] for d in untitled], ["a", "b"], "only the pathless buffers")
        self.assertEqual(json.loads(oracle.untitled_evidence["tabs.json"]), [{"title": "Untitled-1", "group": 0}])
        self.assertIn(b"\n ", oracle.untitled_evidence["tabs.json"], "indented for reading")

    def test_one_buffer_in_two_panes_or_a_titled_file_is_fine(self):
        same = [{"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"}] * 2
        self.assertEqual(self.oracle(same).check_untitled_names(), [])
        files = [{"path": "/p/a/x.txt", "title": "x.txt", "sha256": "a", "project": "/p"},
                 {"path": "/p/b/x.txt", "title": "x.txt", "sha256": "b", "project": "/p"}]
        self.assertEqual(self.oracle(files).check_untitled_names(), [], "files with one name are not untitled")
        other_projects = [{"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"},
                          {"path": "", "title": "Untitled-1", "sha256": "b", "project": "/q"}]
        self.assertEqual(self.oracle(other_projects).check_untitled_names(), [], "each project numbers its own")
        nameless = [{"path": "", "title": "", "sha256": "a"}, {"path": "", "title": "", "sha256": "b"}]
        self.assertEqual(self.oracle(nameless).check_untitled_names(), [])

    def test_the_documents_given_are_the_ones_judged(self):
        oracle = self.oracle([{"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"},
                              {"path": "", "title": "Untitled-1", "sha256": "b", "project": "/p"}])
        self.assertEqual(oracle.check_untitled_names([]), [], "an explicit list is not replaced by a query")

    def test_tabs_that_cannot_be_asked_leave_the_rest_of_the_evidence(self):
        docs = [{"path": "", "title": "Untitled-2", "sha256": "a", "project": "/p"},
                {"path": "", "title": "Untitled-2", "sha256": "b", "project": "/p"}]
        oracle = self.oracle(docs, tabs=RuntimeError("busy"))
        self.assertEqual(len(oracle.check_untitled_names()), 1)
        self.assertEqual(oracle.untitled_evidence["tabs.json"], b"null")


class TerminalOriginsEdgeTests(unittest.TestCase):
    def log(self, pids, stack=("  #0 0x1 in StartPty", "  #1 0x2 in OpenTerminal")):
        return "".join(f"microide terminal-life: start pid={pid}\n" + "".join(line + "\n" for line in stack)
                       for pid in pids)

    def test_more_than_twenty_shells_are_cut_with_an_ellipsis(self):
        pids = set(range(100, 121))
        text = monkey_oracles.terminal_origins(self.log(sorted(pids)), pids)
        first = text.splitlines()[0]
        self.assertTrue(first.startswith("21 alive shell(s) started here: 100 (never stopped)"), first)
        self.assertTrue(first.endswith(" ..."), first)
        self.assertNotIn("120 (", first)
        twenty = set(range(100, 120))
        self.assertFalse(monkey_oracles.terminal_origins(self.log(sorted(twenty)), twenty)
                         .splitlines()[0].endswith(" ..."), "exactly twenty fit")

    def test_with_a_binary_the_stack_is_symbolized_without_its_frame_numbers(self):
        seen = {}

        def symbolize(block, binary):
            seen["block"], seen["binary"] = block, binary
            return "StartPty at TerminalPty.cpp:12\n"
        with mock.patch.object(monkey_oracles.q, "symbolize_backtrace", side_effect=symbolize):
            text = monkey_oracles.terminal_origins(self.log([7]), {7}, Path("/bin/microide"))
        self.assertEqual(seen["block"], "microide terminal-life: start\n0x1 in StartPty\n0x2 in OpenTerminal")
        self.assertEqual(seen["binary"], Path("/bin/microide"))
        self.assertIn("StartPty at TerminalPty.cpp:12", text)
        self.assertNotIn("#0", text)

    def test_lines_between_starts_end_a_stack(self):
        text = "microide terminal-life: start pid=1\n  #0 a\nother line\n  #1 not-part\n"
        out = monkey_oracles.terminal_origins(text, {1})
        self.assertIn("  #0 a", out)
        self.assertNotIn("not-part", out)
        self.assertEqual(monkey_oracles.terminal_origins("", set()), "")


class _LoggingRelaunchingApp(_RelaunchingApp):
    """The relaunching app with a work tree (its state records) and a log the
    killed process wrote, as the driver's App has."""

    def __init__(self, work: Path) -> None:
        super().__init__()
        self.work = work
        self.log = ""
        self.persistence = {"staged": True}
        self.read_limits: list[int] = []

    def _log_size(self) -> int:
        return len(self.log)

    def log_since(self, mark: int, limit: int) -> str:
        self.read_limits.append(limit)
        return self.log[mark:mark + limit]

    def query(self, verb, args=None):
        if verb == "persistence":
            if isinstance(self.persistence, Exception):
                raise self.persistence
            return self.persistence
        return super().query(verb, args)


def _io_line(kind: str, path: str, sha: str) -> str:
    return f"microide buffer-io: {kind} path={path} doc=0x1 rev=1 dirty=1 bytes=3 sha={sha[:12]}\n"


class Kill9ProcedureTests(unittest.TestCase):
    """What kill9_and_check does around the verdicts: the row it records, the wait,
    the evidence it keeps, and the save a kill cut part-way."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))

    def app(self):
        return _LoggingRelaunchingApp(self.dir / "work")

    def run_kill(self, app, *, rng=None, waited=True, point=None, choose=None, kill_at=None, after=None,
                 between=None):
        oracle = monkey_oracles.DataOracle(app)
        relaunch = app.crash_and_relaunch

        def restore(*args, **kwargs):
            relaunch(*args, **kwargs)
            if between is not None:
                between()
            if after is not None:
                app.docs[1] = [dict(d) for d in after]
        app.crash_and_relaunch = restore
        slept = []
        with mock.patch.object(monkey_oracles.time, "sleep", slept.append), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001), \
                contextlib.ExitStack() as stack:
            if kill_at is not None:
                stack.enter_context(mock.patch.object(oracle, "_kill_at", side_effect=lambda p: kill_at(oracle, p)))
            found = oracle.kill9_and_check(rng or random.Random(1), waited=waited, point=point, choose=choose)
        self.assertTrue(all(kind == "data" for kind, _ in found), found)
        return oracle, [message for _, message in found], slept

    def test_the_kill_is_recorded_for_a_replay(self):
        app = self.app()
        self.run_kill(app)
        self.assertEqual(app.actions[-1], {"kill9": True, "waited": True})
        app = self.app()
        self.run_kill(app, point="kill:durable.writing@session#1|edit",
                      kill_at=lambda oracle, p: (False, [], None))
        self.assertEqual(app.actions[-1], {"kill9": True, "waited": True,
                                           "point": "kill:durable.writing@session#1|edit"})

    def test_whether_it_waits_is_drawn_seven_in_ten(self):
        for draw, waited in ((0.69, True), (0.71, False)):
            app = self.app()
            rng = mock.Mock()
            rng.random.return_value = draw
            _, _, slept = self.run_kill(app, rng=rng, waited=None)
            self.assertEqual(app.actions[-1]["waited"], waited, draw)
            self.assertEqual(bool(slept) and slept[0] == monkey_oracles.CRASH_SAFETY_QUIET_S * 0.001, waited)
        app = self.app()
        self.run_kill(app, waited=False, point="kill:x@y#1|edit", kill_at=lambda oracle, p: (False, [], None))
        self.assertTrue(app.actions[-1]["waited"], "a kill at a point always waits for the flush")

    def test_a_point_chosen_once_the_flush_has_run(self):
        app = self.app()
        chosen = []

        def choose():
            chosen.append(app.query("persistence"))
            return "kill:durable.renaming@session#1|edit"
        self.run_kill(app, waited=None, choose=choose, kill_at=lambda oracle, p: (False, [], None))
        self.assertEqual(len(chosen), 1)
        self.assertEqual(app.actions[-1]["point"], "kill:durable.renaming@session#1|edit")
        self.assertTrue(app.actions[-1]["waited"])

    def test_a_flush_that_never_stages_is_a_finding_and_an_old_binary_is_not(self):
        app = self.app()
        app.persistence = {"staged": False, "armed": False, "settled": True, "writeFailing": True}
        oracle, found, _ = self.run_kill(app)
        self.assertIn("the crash-safety flush did not stage the unsaved buffers within 20s of quiet "
                      "(the `persistence` query never answered staged)", found)
        # Soak 5fae008f5eb2: which condition held it back is the evidence.
        self.assertEqual(oracle.last_kill["staging"], app.persistence)
        app = self.app()
        app.persistence = monkey_oracles.q.QaFailure("unknown query \"persistence\"")
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, [])

    def test_the_killed_process_state_is_kept_beside_the_run(self):
        app = self.app()
        (app.work / "state" / "projects").mkdir(parents=True)
        (app.work / "state" / "projects" / "session").write_text("record")
        (app.work / "kill-state").mkdir()
        (app.work / "kill-state" / "stale").write_text("from an earlier kill")
        oracle, _, _ = self.run_kill(app)
        self.assertEqual(oracle.last_kill_state, app.work / "kill-state")
        self.assertEqual((app.work / "kill-state" / "projects" / "session").read_text(), "record")
        self.assertFalse((app.work / "kill-state" / "stale").exists(), "the previous kill's copy is replaced")
        self.assertEqual(set(oracle.last_kill), {"before", "after", "staging"})
        self.assertIn("/p/b/y.txt", [doc["path"] for doc in oracle.last_kill["before"]])
        app = _RelaunchingApp()
        oracle, _, _ = self.run_kill(app)
        self.assertIsNone(oracle.last_kill_state, "no work tree, nothing kept")

    def test_a_save_cut_part_way_leaves_the_old_or_the_written_bytes(self):
        path = self.dir / "a.txt"
        old, written, other = b"old\n", b"new\n", b"ne\n"

        def scenario(now: bytes):
            path.write_bytes(old)
            app = self.app()
            app.docs[1] = [{"path": str(path), "dirty": True, "sha256": "edited", "bytes": 4, "project": "/p/b"}]

            def kill_at(oracle, point):
                oracle.saved_file_before = hashlib.sha256(old).hexdigest()
                app.log += _io_line("writing", str(path), hashlib.sha256(written).hexdigest())
                path.write_bytes(now)
                return True, list(app.docs[1]), str(path)
            _, found, _ = self.run_kill(app, point="kill:durable.renaming@a.txt#1|save", kill_at=kill_at,
                                        after=app.docs[1])
            return found
        self.assertEqual(scenario(old), [])
        self.assertEqual(scenario(written), [])
        self.assertIn("a save of a.txt killed part-way (killed at durable.renaming@a.txt#1) left the file neither "
                      "as it was nor as the save was writing it", scenario(other))

    def test_a_killed_save_is_judged_by_what_it_left_not_by_a_later_save(self):
        # Soak 4aaa9704fa50: the kill left binary.bin as it was, and the relaunch
        # saved the restored buffer into it on the oracle's own project lap
        # (`editor.autosave = on_focus_change`): the file read after the lap held
        # that save, and the killed one was filed as leaving a third thing.
        path = self.dir / "a.txt"
        old, written = b"old\n", b"new\n"
        path.write_bytes(old)
        app = self.app()
        app.docs[1] = [{"path": str(path), "dirty": True, "sha256": "edited", "bytes": 4, "project": "/p/b"}]
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            relaunch(*args, **kwargs)
            path.write_bytes(b"restored buffer, saved on the lap\n")
        app.crash_and_relaunch = crash

        def kill_at(oracle, point):
            oracle.saved_file_before = hashlib.sha256(old).hexdigest()
            app.log += _io_line("writing", str(path), hashlib.sha256(written).hexdigest())
            return True, list(app.docs[1]), str(path)
        _, found, _ = self.run_kill(app, point="kill:durable.renaming-source@a.txt#1|save", kill_at=kill_at,
                                    after=app.docs[1])
        self.assertEqual([f for f in found if "killed part-way" in f], [])

    def test_a_buffer_saved_before_the_kill_is_owed_nothing(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        sha = hashlib.sha256(b"saved\n").hexdigest()
        app = self.app()
        app.docs[1] = [{"path": str(path), "dirty": True, "sha256": "unsaved", "bytes": 4, "project": "/p/b"}]
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            if kwargs.get("between"):
                app.log += _io_line("write", str(path), sha)
            relaunch(*args, **kwargs)
        app.crash_and_relaunch = crash
        _, found, _ = self.run_kill(app, after=[])
        self.assertEqual(found, [], "the log says it was saved and the file holds what it wrote")

    def test_a_buffer_the_trigger_changed_back_clean_must_be_in_its_file(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"trigger saved\n")
        held = hashlib.sha256(b"trigger saved\n").hexdigest()
        before = {"path": str(path), "dirty": True, "sha256": "staged", "bytes": 6, "project": "/p/b"}

        def scenario(back_sha):
            app = self.app()
            app.docs[1] = [dict(before)]
            edited = {**before, "sha256": "edited"}
            _, found, _ = self.run_kill(app, point="kill:durable.writing@session#1|edit",
                                        kill_at=lambda oracle, p: (True, [edited], None),
                                        after=[{**before, "sha256": back_sha, "dirty": False}])
            return found
        self.assertEqual(scenario(held), [])
        self.assertEqual(scenario("other"), ["the unsaved buffer a.txt came back after a kill -9 marked saved; its "
                                             "file does not hold it (killed at durable.writing@session#1)"])

    def test_a_clean_file_the_trigger_touched_may_change_on_disk(self):
        path = self.dir / "c.txt"
        path.write_bytes(b"clean\n")
        sha = hashlib.sha256(b"clean\n").hexdigest()
        clean = {"path": str(path), "dirty": False, "sha256": sha, "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [clean]

        def kill_at(oracle, point):
            path.write_bytes(b"saved by the trigger\n")
            return True, [{**clean, "sha256": "changed"}], None
        _, found, _ = self.run_kill(app, point="kill:durable.writing@c.txt#1|save", kill_at=kill_at, after=[clean])
        self.assertEqual(found, [])


class FrameLatencyEdgeTests(unittest.TestCase):
    App = FrameLatencyTest.FakeApp

    @staticmethod
    def frame(index, ms, reason="prepared", requested="partial", rendered="full"):
        return (f"microide redraw frame: frame={index} reason={reason} requested={requested} rendered={rendered} "
                f"promoted=no dirty=1 clips=1 elapsed={ms:.2f} ms bounds=0,0,0,0\n")

    def oracle(self, app, slow=1.0):
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            return monkey_oracles.FrameLatency(app, budget=0.5)

    def test_the_budget_is_stretched_by_the_slow_factor_and_held_at_its_edge(self):
        self.assertEqual(self.oracle(self.App(), slow=3.0).budget_ms, 1500.0)
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        app.log += self.frame(1, 500.0)
        self.assertEqual(oracle.check(), [], "exactly the budget is within it")
        app.log += self.frame(2, 500.5)
        self.assertEqual(oracle.check(), [("latency", "a prepared frame took 500 ms to prepare and paint "
                                                      "(partial requested, full rendered; budget 500 ms)")])

    def test_each_reason_is_filed_once_and_another_reason_is_filed(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        app.log += self.frame(1, 900.0) + self.frame(2, 950.0, reason="event-partial")
        first = oracle.check()
        self.assertEqual(len(first), 1, "one finding per check")
        self.assertIn("prepared frame", first[0][1])
        app.log += self.frame(3, 950.0, reason="event-partial")
        self.assertIn("event-partial frame", oracle.check()[0][1])

    def test_the_evidence_is_the_trace_up_to_the_slow_frame(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        app.log += "".join(f"trace line {i}\n" for i in range(60)) + self.frame(9, 900.0) + "after\n"
        oracle.check()
        evidence = oracle.evidence["frame-latency.txt"].decode()
        self.assertTrue(evidence.endswith("elapsed=900.00 ms bounds=0,0,0,0\n"), evidence[-80:])
        self.assertNotIn("after", evidence)
        self.assertEqual(evidence.count("\n"), 41, "forty lines before it and the frame itself")
        self.assertNotIn("trace line 19\n", evidence)
        self.assertIn("trace line 20\n", evidence)
        app.log += self.frame(10, 10.0)
        oracle.check()
        self.assertEqual(oracle.evidence, {}, "a check that files nothing keeps none")

    def test_a_frame_that_names_only_its_preparation_has_no_present_or_verifier_time(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        line = self.frame(1, 900.0).rstrip("\n") + " prepare=700.00\n"
        app.log += line
        oracle.check()
        self.assertEqual(oracle.evidence["frame-latency.txt"].decode(),
                         line + "900 ms of the frame's own: prepare 700, paint 200; the renderer's 0 ms to "
                                "present and the redraw verifier's 0 ms not counted\n")

    def test_a_frames_computing_is_judged_at_the_builds_speed_and_its_waiting_as_it_is(self):
        # Soak 7668ea621386 on the unoptimised build: 1268 ms of a literal scan
        # that a release build does in 55.
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            app.log += self.frame(1, 1400.0).rstrip("\n") + " prepare=1300.00 verify=100.00 present=5.00 cpu=1250.00\n"
            self.assertEqual(oracle.check(), [], "50 ms waiting and 1250 computing, a fifth of it counted: 300")
            app.log += self.frame(2, 2500.0).rstrip("\n") + " prepare=2500.00 verify=0.00 present=0.00 cpu=2500.00\n"
            self.assertEqual(oracle.check(), [], "2500 ms computing counts as 500: the budget, not over it")
        self.assertEqual(oracle.reported, set())

    def test_a_frame_over_the_budget_at_the_builds_speed_is_filed_with_its_account(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        line = self.frame(1, 1010.0).rstrip("\n") + " prepare=880.00 verify=100.00 present=10.00 cpu=250.00\n"
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            app.log += line
            found = oracle.check()
        self.assertEqual(found, [("latency", "a prepared frame took 900 ms to prepare and paint "
                                             "(partial requested, full rendered; budget 500 ms)")])
        self.assertEqual(oracle.evidence["frame-latency.txt"].decode(),
                         line + "900 ms of the frame's own: prepare 880, paint 20; the renderer's 10 ms to "
                                "present and the redraw verifier's 100 ms not counted\n"
                                "250 ms of it computing, counted as 50 (this build computes 5 times "
                                "slower than a release one): 700 ms against the budget\n")

    def test_a_frame_never_computes_longer_than_it_took(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            app.log += self.frame(1, 600.0).rstrip("\n") + " prepare=590.00 verify=0.00 present=5.00 cpu=9000.00\n"
            self.assertEqual(oracle.check(), [], "600 ms, all of it computing: 120")
            app.log += self.frame(2, 2600.0).rstrip("\n") + " prepare=2590.00 verify=0.00 present=5.00 cpu=9000.00\n"
            self.assertEqual(len(oracle.check()), 1, "2600 ms, all of it computing: 520")

    def test_a_release_builds_computing_is_counted_whole(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        line = self.frame(1, 900.0).rstrip("\n") + " prepare=700.00 verify=0.00 present=0.00 cpu=900.00\n"
        app.log += line
        self.assertEqual(len(oracle.check()), 1)
        self.assertEqual(oracle.evidence["frame-latency.txt"].decode(),
                         line + "900 ms of the frame's own: prepare 700, paint 200; the renderer's 0 ms to "
                                "present and the redraw verifier's 0 ms not counted\n")

    def test_the_frames_scopes_above_the_quoted_lines_are_kept(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        damage = "".join(f"microide damage: {i}\n" for i in range(39))
        app.log += ("[perf] of the frame before\n" + self.frame(1, 10.0) + "[perf] first\nnoise\n[perf] second\n"
                    + "[perf] top of the quoted lines\n" + damage + self.frame(2, 900.0) + "after\n")
        oracle.check()
        self.assertEqual(oracle.evidence["frame-latency.txt"].decode(),
                         "[perf] first\n[perf] second\n[perf] top of the quoted lines\n" + damage
                         + self.frame(2, 900.0))

    def test_the_first_frames_scopes_are_kept_from_the_start_of_the_window(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        damage = "".join(f"microide damage: {i}\n" for i in range(50))
        app.log += "[perf] early\n" + damage + self.frame(1, 900.0) + "after\n"
        oracle.check()
        evidence = oracle.evidence["frame-latency.txt"].decode()
        self.assertTrue(evidence.startswith("[perf] early\nmicroide damage: 10\n"), evidence[:80])
        self.assertEqual(evidence.count("\n"), 42)

    def test_a_new_reason_after_a_reported_one_in_the_same_window_is_filed(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        app.log += self.frame(1, 900.0)
        oracle.check()
        app.log += self.frame(2, 900.0) + self.frame(3, 900.0, reason="event-partial")
        found = oracle.check()
        self.assertEqual(len(found), 1)
        self.assertIn("event-partial frame", found[0][1])

    def test_a_slow_first_line_is_its_own_evidence(self):
        app = self.App()
        oracle = self.oracle(app)
        oracle.check()
        app.log += self.frame(1, 900.0)
        oracle.check()
        self.assertEqual(oracle.evidence["frame-latency.txt"].decode(), self.frame(1, 900.0))

    def test_a_window_reads_at_most_four_mebibytes(self):
        app = mock.Mock()
        app._log_size.side_effect = [10, 20]
        app.log_since.return_value = ""
        oracle = self.oracle(app)
        oracle.check()
        oracle.check()
        app.log_since.assert_called_once_with(10, 4 * 1024 * 1024)

    def test_only_the_lines_since_the_last_check_are_read(self):
        app = self.App()
        oracle = self.oracle(app)
        app.log = self.frame(1, 900.0)
        self.assertEqual(oracle.check(), [], "what was logged before the first check is not read")
        self.assertEqual(oracle.check(), [])
        app.log = ""
        self.assertEqual(oracle.check(), [], "a relaunched app's log starts over")
        app.log += self.frame(2, 900.0)
        self.assertEqual(len(oracle.check()), 1)


def THREAD_SAMPLES() -> str:
    """The idle window's two thread samples: the second is the first plus one
    busy second of a worker."""
    THREAD_SAMPLES.calls += 1
    return ("10 0 0 microide\n11 0 0 mirror-sync\nrss 100\n" if THREAD_SAMPLES.calls % 2
            else "10 0 0 microide\n11 20000000 700 mirror-sync\nrss 100\n")


THREAD_SAMPLES.calls = 0


class ProcReaderTests(unittest.TestCase):
    """The oracles' /proc readers, against this test process and a child of it."""

    def test_the_main_threads_voluntary_wakes_are_read_and_grow(self):
        app = mock.Mock()
        app.proc.poll.return_value = None
        app.pid = os.getpid()
        oracle = monkey_oracles.IdleOracle(app)
        first = oracle._main_thread_wakes()
        self.assertIsInstance(first, int)
        for _ in range(5):
            time.sleep(0.001)
        self.assertGreater(oracle._main_thread_wakes(), first)
        app.proc.poll.return_value = 0
        self.assertIsNone(oracle._main_thread_wakes(), "an exited app has none")
        app.proc = None
        self.assertIsNone(oracle._main_thread_wakes())
        app.proc = mock.Mock()
        app.proc.poll.return_value = None
        app.pid = 2 ** 22 + 12345
        self.assertIsNone(oracle._main_thread_wakes(), "a pid that is gone")

    def test_the_thread_sample_is_this_process_and_nothing_for_an_app_that_is_gone(self):
        app = mock.Mock()
        app.proc.poll.return_value = None
        app.pid = os.getpid()
        oracle = monkey_oracles.IdleOracle(app)
        threads, rss = monkey_oracles.thread_cost.parse_sample(oracle._thread_sample())
        self.assertIn(str(os.getpid()), threads)
        self.assertGreater(rss, 0)
        app.proc.poll.return_value = 0
        self.assertEqual(oracle._thread_sample(), "", "an exited app has none")
        app.proc = None
        self.assertEqual(oracle._thread_sample(), "")

    def test_a_sample_is_the_wait_channel_and_the_syscall(self):
        app = mock.Mock()
        app.pid = os.getpid()
        sample = monkey_oracles.IdleOracle(app)._sample_main_thread()
        parts = sample.split(" ")
        self.assertEqual(len(parts), 2, sample)
        self.assertTrue(all(parts), sample)
        app.pid = 2 ** 22 + 12345
        self.assertEqual(monkey_oracles.IdleOracle(app)._sample_main_thread(), "? ?")
        app.proc = None
        self.assertEqual(monkey_oracles.IdleOracle(app)._sample_main_thread(), "")

    def test_each_step_notes_the_rss_and_a_relaunch_starts_over(self):
        app = mock.Mock()
        app.proc.poll.return_value = None
        app.pid = os.getpid()
        app.actions = [1, 2, 3]
        oracle = monkey_oracles.ResourceOracle(app)
        oracle.note_step(1)
        oracle.note_step(2)
        self.assertEqual([(step, actions) for step, actions, _ in oracle.rss_steps], [(1, 3), (2, 3)])
        self.assertTrue(all(rss > 0 for _, _, rss in oracle.rss_steps))
        app.pid = os.getppid()
        oracle.note_step(3)
        self.assertEqual([step for step, _, _ in oracle.rss_steps], [3], "a new process starts the list afresh")
        app.proc.poll.return_value = 1
        oracle.note_step(4)
        self.assertEqual(len(oracle.rss_steps), 1, "an exited app notes nothing")
        app.proc = None
        oracle.note_step(5)
        self.assertEqual(len(oracle.rss_steps), 1)


class RssTimelineTests(unittest.TestCase):
    def oracle(self, steps, actions=()):
        app = mock.Mock()
        app.actions = list(actions)
        oracle = monkey_oracles.ResourceOracle(app)
        oracle.rss_steps = list(steps)
        return oracle

    def test_one_step_is_no_timeline(self):
        self.assertEqual(self.oracle([(0, 0, 10)]).rss_timeline(), "")
        self.assertEqual(self.oracle([]).rss_timeline(), "")

    def test_the_rows_are_thinned_to_forty(self):
        timeline = self.oracle([(i, i, 100 + i) for i in range(200)]).rss_timeline(jumps=0)
        rows = timeline.splitlines()
        self.assertEqual(rows[0], "step  actions  rss_kb")
        self.assertEqual(len(rows), 41)
        self.assertEqual(rows[1], "    0        0  100")
        self.assertEqual(rows[2], "    5        5  105")

    def test_the_largest_jumps_come_first_and_a_fall_is_none(self):
        steps = [(0, 0, 100), (1, 1, 150), (2, 2, 400), (3, 3, 300), (4, 4, 320)]
        actions = [{"a": i} for i in range(5)]
        timeline = self.oracle(steps, actions).rss_timeline(jumps=5, around=1)
        jumps = [line for line in timeline.splitlines() if line.startswith("+")]
        self.assertEqual(jumps, ["+250 kB between step 1 and step 2 (actions 1..2):",
                                 "+50 kB between step 0 and step 1 (actions 0..1):",
                                 "+20 kB between step 3 and step 4 (actions 3..4):"])
        block = timeline.split("+250 kB", 1)[1].split("\n+", 1)[0]
        self.assertIn('{"a": 0}', block, "`around` actions before the jump's own")
        self.assertIn('{"a": 1}', block)
        self.assertNotIn('{"a": 2}', block)
        self.assertTrue(timeline.endswith("\n"))

    def test_a_long_action_is_cut_at_three_hundred_characters(self):
        timeline = self.oracle([(0, 0, 1), (1, 1, 2)], [{"t": "x" * 400}]).rss_timeline(jumps=1, around=0)
        line = next(line for line in timeline.splitlines() if '"t"' in line)
        self.assertEqual(len(line), 2 + 300 + len("... (409 chars)"))
        self.assertTrue(line.endswith("... (409 chars)"))
        short = self.oracle([(0, 0, 1), (1, 1, 2)], [{"t": "x"}]).rss_timeline(jumps=1, around=0)
        self.assertIn('  {"t": "x"}\n', short)


class UndoPickTests(unittest.TestCase):
    def test_one_to_four_undos_from_the_oracles_own_generator(self):
        picks = {monkey_oracles.UndoAlgebra(mock.Mock(), random.Random(seed)).pick() for seed in range(60)}
        self.assertEqual(picks, {1, 2, 3, 4})
        self.assertEqual(monkey_oracles.UndoAlgebra(mock.Mock(), random.Random(7)).pick(),
                         random.Random(7).randint(1, 4))


class Kill9DetailTests(Kill9ProcedureTests):
    """The details of kill9_and_check the procedure tests left open."""

    def test_the_snapshot_is_every_projects_documents(self):
        app = self.app()
        app.active = 0
        oracle, _, _ = self.run_kill(app)
        self.assertEqual({doc["path"] for doc in oracle.last_kill["before"]}, {"/p/a/x.txt", "/p/b/y.txt"})

    def test_the_killed_log_is_read_up_to_sixteen_mebibytes(self):
        app = self.app()
        self.run_kill(app)
        self.assertEqual(app.read_limits, [16 * 1024 * 1024])

    def test_the_state_copy_keeps_links_as_links(self):
        app = self.app()
        state = app.work / "state"
        state.mkdir(parents=True)
        (state / "session").write_text("record")
        (state / "session.link").symlink_to("session")
        oracle, _, _ = self.run_kill(app)
        self.assertTrue((oracle.last_kill_state / "session.link").is_symlink())

    def test_an_app_without_a_work_tree_is_killed_all_the_same(self):
        app = _RelaunchingApp()
        del app.work
        oracle, found, _ = self.run_kill(app)
        self.assertIsNone(oracle.last_kill_state)
        self.assertEqual(found, [])

    def test_the_point_is_what_the_kill_is_armed_with(self):
        app = self.app()
        armed = []
        self.run_kill(app, point="kill:durable.writing@session#1|edit",
                      kill_at=lambda oracle, point: (armed.append(point), (False, [], None))[1])
        self.assertEqual(armed, ["kill:durable.writing@session#1|edit"])

    def test_a_point_always_waits_whatever_the_draw(self):
        app = self.app()
        rng = mock.Mock()
        rng.random.return_value = 0.99
        self.run_kill(app, rng=rng, waited=None, point="kill:x@y#1|edit", kill_at=lambda oracle, p: (False, [], None))
        self.assertTrue(app.actions[-1]["waited"])
        app = self.app()
        rng.random.return_value = 0.7
        self.run_kill(app, rng=rng, waited=None)
        self.assertFalse(app.actions[-1]["waited"], "0.7 itself does not wait")

    def test_the_point_is_named_by_its_rule_whatever_its_file_holds(self):
        for point, named in (("kill:durable.writing@a:b.txt#1|edit", "durable.writing@a:b.txt#1"),
                             ("kill:durable.writing@a|b.txt#1|edit", "durable.writing@a"),
                             ("durable.writing@x#1|edit", "durable.writing@x#1")):
            app = self.app()
            doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "bb", "bytes": 3, "project": "/p/b"}
            app.docs[1] = [doc]
            _, found, _ = self.run_kill(app, point=point, kill_at=lambda oracle, p: (True, [doc], None), after=[])
            self.assertEqual(found, [f"the unsaved buffer y.txt did not come back after a kill -9 (the crash-safety "
                                     f"flush had 3.5s of quiet) (killed at {named})"], point)
        app = self.app()
        app.docs[1] = [doc]
        _, found, _ = self.run_kill(app, point="kill:x@y#1|edit", kill_at=lambda oracle, p: (False, [doc], None),
                                    after=[])
        self.assertEqual(found, ["the unsaved buffer y.txt did not come back after a kill -9 (the crash-safety "
                                 "flush had 3.5s of quiet)"], "a trigger that did not die names no point")

    def test_an_untouched_clean_file_is_still_held_across_a_point_kill(self):
        path = self.dir / "c.txt"
        path.write_bytes(b"clean\n")
        clean = {"path": str(path), "dirty": False, "sha256": hashlib.sha256(b"clean\n").hexdigest(),
                 "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [clean]
        _, found, _ = self.run_kill(app, point="kill:durable.writing@session#1|edit",
                                    kill_at=lambda oracle, p: (True, [clean], None), after=[clean],
                                    between=lambda: path.write_bytes(b"changed\n"))
        self.assertEqual(found, ["c.txt changed on disk across a kill -9 and relaunch, and nothing saved it"])



class Kill9EachBufferTests(Kill9ProcedureTests):
    """Every buffer is judged: a buffer the check passes over must not end the
    check for the buffers after it."""

    LOST = {"path": "/p/b/z.txt", "dirty": True, "sha256": "zz", "bytes": 2, "project": "/p/b"}
    LOST_MESSAGE = ("the unsaved buffer z.txt did not come back after a kill -9 (the crash-safety flush had 3.5s "
                    "of quiet)")

    def test_after_a_buffer_saved_before_the_kill(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        first = {"path": str(path), "dirty": True, "sha256": hashlib.sha256(b"saved\n").hexdigest(),
                 "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first, self.LOST]
        _, found, _ = self.run_kill(app, after=[])
        self.assertEqual(found, [self.LOST_MESSAGE])

    def test_after_a_buffer_its_log_says_was_saved(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        sha = hashlib.sha256(b"saved\n").hexdigest()
        first = {"path": str(path), "dirty": True, "sha256": "unsaved", "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first, self.LOST]
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            if kwargs.get("between"):
                app.log += _io_line("write", str(path), sha)
            relaunch(*args, **kwargs)
        app.crash_and_relaunch = crash
        _, found, _ = self.run_kill(app, after=[])
        self.assertEqual(found, [self.LOST_MESSAGE])

    def test_a_buffer_back_dirty_was_not_saved_whatever_the_log_says(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        sha = hashlib.sha256(b"saved\n").hexdigest()
        first = {"path": str(path), "dirty": True, "sha256": "unsaved", "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first]
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            if kwargs.get("between"):
                app.log += _io_line("write", str(path), sha)
            relaunch(*args, **kwargs)
        app.crash_and_relaunch = crash
        _, found, _ = self.run_kill(app, after=[{**first, "sha256": sha, "bytes": 6}])
        self.assertEqual(found, ["the unsaved buffer a.txt came back after a kill -9 with different content "
                                 "(6 -> 6 bytes)"])

    def test_after_a_buffer_in_the_file_a_killed_save_was_writing(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"old\n")
        first = {"path": str(path), "dirty": True, "sha256": "staged", "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first, self.LOST]

        def kill_at(oracle, point):
            oracle.saved_file_before = hashlib.sha256(b"old\n").hexdigest()
            return True, [first, self.LOST], str(path)
        _, found, _ = self.run_kill(app, point="kill:durable.renaming@a.txt#1|save", kill_at=kill_at,
                                    after=[{**first, "sha256": "transformed"}])
        self.assertEqual(found, [self.LOST_MESSAGE + " (killed at durable.renaming@a.txt#1)"])

    def test_a_save_point_with_no_logged_write_is_not_a_part_way_save(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"other\n")
        doc = {"path": str(path), "dirty": True, "sha256": "staged", "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [doc]

        def kill_at(oracle, point):
            oracle.saved_file_before = "something else"
            return True, [doc], str(path)
        _, found, _ = self.run_kill(app, point="kill:durable.renaming@a.txt#1|save", kill_at=kill_at, after=[doc])
        self.assertEqual(found, [])

    def test_after_a_trigger_changed_buffer_back_clean_in_its_file(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        held = hashlib.sha256(b"saved\n").hexdigest()
        first = {"path": str(path), "dirty": True, "sha256": "staged", "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first, self.LOST]
        _, found, _ = self.run_kill(app, point="kill:x@y#1|edit",
                                    kill_at=lambda oracle, p: (True, [{**first, "sha256": "edited"}, self.LOST], None),
                                    after=[{**first, "sha256": held, "dirty": False}])
        self.assertEqual(found, [self.LOST_MESSAGE + " (killed at x@y#1)"])

    def test_after_an_untouched_buffer_back_clean_in_its_file(self):
        path = self.dir / "a.txt"
        path.write_bytes(b"saved\n")
        held = hashlib.sha256(b"saved\n").hexdigest()
        first = {"path": str(path), "dirty": True, "sha256": held, "bytes": 6, "project": "/p/b"}
        app = self.app()
        app.docs[1] = [first, self.LOST]
        _, found, _ = self.run_kill(app, after=[{**first, "dirty": False}])
        self.assertEqual(found, [self.LOST_MESSAGE])

    def test_after_a_merge_result_that_came_back_untitled(self):
        path = "/p/b/m.cpp"
        file_buffer = {"path": path, "dirty": True, "sha256": "file", "bytes": 4, "project": "/p/b",
                       "title": "compare: m.cpp", "surface": "compare"}
        result = {"path": path, "dirty": True, "sha256": "result", "bytes": 6, "project": "/p/b",
                  "title": "merge: m.cpp", "surface": "merge"}
        app = self.app()
        app.docs[1] = [result, file_buffer, self.LOST]
        untitled = {"path": "", "dirty": True, "sha256": "result", "bytes": 6, "project": "/p/b",
                    "title": "Untitled-1", "surface": "editor"}
        _, found, _ = self.run_kill(app, after=[file_buffer, untitled])
        self.assertEqual(found, [self.LOST_MESSAGE])

    def test_a_merge_result_may_come_back_as_the_trigger_left_it(self):
        path = "/p/b/m.cpp"
        file_buffer = {"path": path, "dirty": True, "sha256": "file", "bytes": 4, "project": "/p/b",
                       "title": "compare: m.cpp", "surface": "compare"}
        result = {"path": path, "dirty": True, "sha256": "result", "bytes": 6, "project": "/p/b",
                  "title": "merge: m.cpp", "surface": "merge"}
        app = self.app()
        app.docs[1] = [result, file_buffer]
        edited = {**result, "sha256": "edited"}
        for back_sha in ("result", "edited"):
            untitled = {"path": "", "dirty": True, "sha256": back_sha, "bytes": 6, "project": "/p/b",
                        "title": "Untitled-1", "surface": "editor"}
            app = self.app()
            app.docs[1] = [result, file_buffer]
            _, found, _ = self.run_kill(app, point="kill:x@y#1|edit",
                                        kill_at=lambda oracle, p: (True, [edited, file_buffer], None),
                                        after=[file_buffer, untitled])
            self.assertEqual(found, [], back_sha)

    def test_a_buffer_back_as_staged_after_a_trigger_edit_is_fine(self):
        doc = {"path": "/p/b/y.txt", "dirty": True, "sha256": "staged", "bytes": 3, "project": "/p/b"}
        for back_sha in ("staged", "edited"):
            app = self.app()
            app.docs[1] = [doc]
            _, found, _ = self.run_kill(app, point="kill:x@y#1|edit",
                                        kill_at=lambda oracle, p: (True, [{**doc, "sha256": "edited"}], None),
                                        after=[{**doc, "sha256": back_sha}])
            self.assertEqual(found, [], back_sha)


class _LappingApp(_LoggingRelaunchingApp):
    """Two projects that both owe a buffer, so the relaunch loads one and the
    oracle's lap the other; `keeps` are paths an autosave cannot write, and
    `drop_after_lap` paths the lap's documents no longer list."""

    def __init__(self, work: Path) -> None:
        super().__init__(work)
        self.keeps: set[str] = set()
        self.drop_after_lap: set[str] = set()
        self.docs = {0: [{"path": "/p/a/x.txt", "dirty": True, "sha256": "xx", "bytes": 2, "project": "/p/a"}],
                     1: [{"path": "/p/b/y.txt", "dirty": True, "sha256": "yy", "bytes": 2, "project": "/p/b"}]}

    def send_line(self, line, timeout=15.0, record=True):
        if line == "project-next":
            self.lines.append(line)
            if self.autosave == "on_focus_change":
                for doc in self.docs[self.active]:
                    if doc["dirty"] and doc["path"] not in self.keeps:
                        doc.update(dirty=False, sha256=doc["sha256"] + "-saved")
            at = self.catalog.index(self.active)
            self.active = self.catalog[(at + 1) % len(self.catalog)]
            self.loaded[self.active] = True
            for p in self.docs:
                self.docs[p] = [d for d in self.docs[p] if d["path"] not in self.drop_after_lap]
            return {}
        return super().send_line(line, timeout, record)


class Kill9LapTests(Kill9ProcedureTests):
    """The lap that loads the projects the relaunch did not, with and without
    an autosave that saves what it leaves."""

    def app(self):
        return _LappingApp(self.dir / "work")

    def test_the_lap_with_autosave_saves_both_and_owes_nothing(self):
        app = self.app()
        app.autosave = "on_focus_change"
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, [], "the active project's buffer is judged as read before the lap")
        self.assertIn("project-next", app.lines)

    def test_a_background_buffer_back_changed_without_autosave_is_reported(self):
        app = self.app()
        relaunch = app.crash_and_relaunch

        def changed(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[0] = [{**app.docs[0][0], "sha256": "other", "bytes": 5}]
        app.crash_and_relaunch = changed
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, ["the unsaved buffer x.txt came back after a kill -9 with different content "
                                 "(2 -> 5 bytes)"])

    def test_a_background_buffer_the_lap_could_not_save_is_still_judged(self):
        app = self.app()
        app.autosave = "on_focus_change"
        app.keeps = {"/p/a/x.txt"}
        relaunch = app.crash_and_relaunch

        def changed(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[0] = [{**app.docs[0][0], "sha256": "other", "bytes": 5}]
        app.crash_and_relaunch = changed
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, ["the unsaved buffer x.txt came back after a kill -9 with different content "
                                 "(2 -> 5 bytes)"])

    def test_a_buffer_after_one_the_lap_saved_is_still_judged(self):
        app = self.app()
        app.autosave = "on_focus_change"
        app.docs[0].append({"path": "/p/a/z.txt", "dirty": True, "sha256": "zz", "bytes": 2, "project": "/p/a"})
        app.drop_after_lap = {"/p/a/z.txt"}
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, ["the unsaved buffer z.txt did not come back after a kill -9 (the crash-safety "
                                 "flush had 3.5s of quiet)"])

    def test_a_buffer_read_before_the_lap_is_back_though_the_lap_lists_it_no_more(self):
        app = self.app()
        app.drop_after_lap = {"/p/b/y.txt"}
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, [])

    def test_a_link_to_a_file_the_lap_saved_is_not_changed_by_nothing(self):
        target = self.dir / "x.txt"
        target.write_bytes(b"before\n")
        link = self.dir / "link.txt"
        link.symlink_to(target)
        app = self.app()
        app.autosave = "on_focus_change"
        app.docs[0] = [{"path": str(target), "dirty": True, "sha256": "xx", "bytes": 2, "project": "/p/a"}]
        app.docs[1].append({"path": str(link), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(),
                            "bytes": 7, "project": "/p/b"})
        send = app.send_line

        def lap(line, timeout=15.0, record=True):
            if line == "project-next" and app.active == 0:
                target.write_bytes(b"autosaved\n")
            return send(line, timeout, record)
        app.send_line = lap
        _, found, _ = self.run_kill(app)
        self.assertEqual(found, [])
        app = self.app()
        app.docs[0] = [{"path": str(target), "dirty": True, "sha256": "xx", "bytes": 2, "project": "/p/a"}]
        target.write_bytes(b"before\n")
        app.docs[1].append({"path": str(link), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(),
                            "bytes": 7, "project": "/p/b"})
        _, found, _ = self.run_kill(app, between=lambda: target.write_bytes(b"changed\n"))
        self.assertIn("link.txt changed on disk across a kill -9 and relaunch, and nothing saved it", found)

    def taken_back(self, *, waited, autosave="on_focus_change"):
        """A buffer clean at the kill (its edit undone) that comes back unsaved."""
        source = self.dir / "u.txt"
        source.write_bytes(b"before\n")
        app = self.app()
        app.autosave = autosave
        clean = {"path": str(source), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(), "bytes": 7,
                 "project": "/p/b"}
        app.docs[1].append(clean)
        relaunch, send = app.crash_and_relaunch, app.send_line

        def crash(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = [doc for doc in app.docs[1] if doc.get("path") != str(source)]
            app.docs[1].append({**clean, "dirty": True, "sha256": "undone", "bytes": 9})

        def lap(line, timeout=15.0, record=True):
            if line == "project-next" and app.active == 1 and autosave == "on_focus_change":
                source.write_bytes(b"undone\n")
            return send(line, timeout, record)
        app.crash_and_relaunch, app.send_line = crash, lap
        return self.run_kill(app, waited=waited)[1]

    def test_text_taken_back_before_the_flush_could_run_may_come_back(self):
        # Soak 5d03b8e57444: undone 0.1 s before the kill, back from the session
        # and saved by the lap's autosave.
        self.assertEqual(self.taken_back(waited=False), [])

    def test_text_taken_back_and_flushed_does_not_come_back(self):
        said = "the clean buffer u.txt came back after a kill -9 with unsaved text"
        for autosave in ("off", "on_focus_change"):
            self.assertIn(said, self.taken_back(waited=True, autosave=autosave))

    def test_the_unsaved_text_of_a_file_comes_back_in_every_buffer_of_it(self):
        target = self.dir / "t.txt"
        target.write_bytes(b"before\n")
        link = self.dir / "link.txt"
        link.symlink_to(target)
        app = self.app()
        unsaved = {"path": str(link), "dirty": True, "sha256": "xx", "bytes": 2, "project": "/p/b"}
        clean = {"path": str(target), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(), "bytes": 7,
                 "project": "/p/b"}
        app.docs[1].extend([unsaved, clean])
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            relaunch(*args, **kwargs)
            app.docs[1] = [doc for doc in app.docs[1] if doc.get("path") != str(target)]
            app.docs[1].append({**unsaved, "path": str(target)})
        app.crash_and_relaunch = crash
        self.assertEqual(self.run_kill(app, waited=True)[1], [])

    def test_the_laps_autosave_is_waited_for(self):
        # Soaks f39152a8f936, c1e524d8ff5b: the save was still being written when
        # the buffers were read, so the buffer was unsaved and its file changed.
        target = self.dir / "x.txt"
        target.write_bytes(b"before\n")
        app = self.app()
        app.autosave = "on_focus_change"
        app.docs[0] = [{"path": str(target), "dirty": True, "sha256": "xx", "bytes": 2, "project": "/p/a"}]
        app.docs[1].append({"path": str(target), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(),
                            "bytes": 7, "project": "/p/b"})
        app.keeps = {str(target)}
        send, query = app.send_line, app.query
        asked = []

        def lap(line, timeout=15.0, record=True):
            if line == "project-next" and app.active == 0:
                target.write_bytes(b"autosaved\n")
            return send(line, timeout, record)

        def settling(what, *args):
            if what != "persistence" or target.read_bytes() == b"before\n":
                return query(what, *args)
            asked.append(what)
            if len(asked) > 1:
                app.docs[0][0] = {**app.docs[0][0], "dirty": False}
            return {"staged": True, "fileWritesInFlight": int(len(asked) < 2)}
        app.send_line, app.query = lap, settling
        self.assertEqual(self.run_kill(app)[1], [])

    def test_every_clean_file_is_checked_past_one_a_save_explains(self):
        saved = self.dir / "s.txt"
        saved.write_bytes(b"s\n")
        other = self.dir / "o.txt"
        other.write_bytes(b"o\n")
        app = self.app()
        app.autosave = "on_focus_change"
        app.docs[0] = [{"path": str(saved), "dirty": True, "sha256": "s0", "bytes": 2, "project": "/p/a"}]
        app.docs[1].extend([
            {"path": str(saved), "dirty": False, "sha256": hashlib.sha256(b"s\n").hexdigest(), "bytes": 2,
             "project": "/p/b", "title": "s"},
            {"path": str(other), "dirty": False, "sha256": hashlib.sha256(b"o\n").hexdigest(), "bytes": 2,
             "project": "/p/b"}])
        send = app.send_line

        def lap(line, timeout=15.0, record=True):
            if line == "project-next" and app.active == 0:
                saved.write_bytes(b"autosaved\n")
            return send(line, timeout, record)
        app.send_line = lap
        _, found, _ = self.run_kill(app, between=lambda: other.write_bytes(b"changed\n"))
        self.assertEqual(found, ["o.txt changed on disk across a kill -9 and relaunch, and nothing saved it"])


class Kill9SavedFilesTests(Kill9LapTests):
    """Which files the disk check may excuse as saved by the lap: only those of
    background buffers the lap's autosave actually left clean."""

    def link_case(self, *, autosave, back_x_clean=False, keep_x=False, x_in_active=False):
        target = self.dir / "x.txt"
        target.write_bytes(b"before\n")
        link = self.dir / "link.txt"
        if not link.is_symlink():
            link.symlink_to(target)
        app = self.app()
        app.autosave = autosave
        if keep_x:
            app.keeps = {str(target)}
        project = 1 if x_in_active else 0
        app.docs[project] = [{"path": str(target), "dirty": True, "sha256": "xx", "bytes": 2,
                              "project": app.ROOTS[project]}] + (app.docs[project] if x_in_active else [])
        app.docs[1].append({"path": str(link), "dirty": False, "sha256": hashlib.sha256(b"before\n").hexdigest(),
                            "bytes": 7, "project": "/p/b"})
        relaunch = app.crash_and_relaunch

        def crash(*args, **kwargs):
            relaunch(*args, **kwargs)
            target.write_bytes(b"changed outside\n")
            if back_x_clean:
                app.docs[project][0] = {**app.docs[project][0], "dirty": False}
        app.crash_and_relaunch = crash
        _, found, _ = self.run_kill(app)
        return found

    LINK = "link.txt changed on disk across a kill -9 and relaunch, and nothing saved it"

    def test_without_autosave_nothing_is_excused(self):
        self.assertIn(self.LINK, self.link_case(autosave="off", back_x_clean=True))

    def test_the_active_projects_buffer_is_not_excused(self):
        self.assertIn(self.LINK, self.link_case(autosave="off", x_in_active=True))

    def test_a_buffer_the_lap_left_dirty_is_not_excused(self):
        self.assertIn(self.LINK, self.link_case(autosave="on_focus_change", keep_x=True))

    def test_the_active_projects_buffer_the_lap_saved_is_excused(self):
        # Soak e0bb186aee2b: the lap leaves the active project first, and with
        # autosave on focus change that saves the buffer the relaunch had just
        # brought back unsaved; a clean tab on the same file is not "changed".
        self.assertEqual(self.link_case(autosave="on_focus_change", x_in_active=True), [])

    def test_the_active_projects_buffer_the_lap_left_dirty_is_not_excused(self):
        self.assertIn(self.LINK, self.link_case(autosave="on_focus_change", x_in_active=True, keep_x=True))

    def test_the_active_projects_buffer_back_clean_before_the_lap_is_not_excused(self):
        found = self.link_case(autosave="on_focus_change", x_in_active=True, back_x_clean=True)
        self.assertIn(self.LINK, found)


class LeakEvidenceFormatTests(unittest.TestCase):
    @staticmethod
    def stat(pid, comm, state="S", start=500):
        rest = [state] + ["0"] * 18 + [str(start)] + ["0"] * 5
        return f"{pid} ({comm}) " + " ".join(rest)

    def test_children_by_program_with_state_age_and_command(self):
        report = monkey_oracles.ResourceOracle.children_report([
            (11, self.stat(11, "bash", "S", 500), b"/bin/bash\0-l\0"),
            (12, self.stat(12, "sle) ep", "Z", 900), b"sleep\x0030\0"),
            (13, self.stat(13, "bash", "R", 300), b"/usr/bin/bash\0"),
        ], uptime=20.0, ticks=100)
        self.assertEqual(report, "3 direct children by program: {'bash': 2, 'sleep': 1}\n"
                                 "pid state age_s  command\n"
                                 "11 S     15.0  /bin/bash -l\n"
                                 "12 Z     11.0  sleep 30\n"
                                 "13 R     17.0  /usr/bin/bash\n")

    def test_a_child_with_an_unreadable_stat_or_no_command_line(self):
        report = monkey_oracles.ResourceOracle.children_report([
            (11, "11 (x) S 1 2", b"x\0"),
            (12, self.stat(12, "y"), b""),
            (13, self.stat(13, "z", start=10).replace(" 10 ", " ten "), b"z\0"),
        ], uptime=10.0, ticks=100)
        self.assertEqual(report, "3 direct children by program: {'?': 1}\n"
                                 "pid state age_s  command\n"
                                 "12 S      5.0  \n")

    def test_a_long_command_line_is_cut_at_two_hundred(self):
        report = monkey_oracles.ResourceOracle.children_report(
            [(5, self.stat(5, "p"), b"p\0" + b"a" * 300)], uptime=10.0, ticks=100)
        line = report.splitlines()[2]
        self.assertEqual(line, "5 S      5.0  " + ("p " + "a" * 300)[:200])

    def test_a_descriptor_is_counted_by_what_it_points_at(self):
        kind = monkey_oracles.ResourceOracle.fd_kind
        self.assertEqual(kind("pipe:[123]"), "pipe")
        self.assertEqual(kind("anon_inode:[eventfd]"), "anon_inode")
        self.assertEqual(kind("socket:[1:2]"), "socket")
        self.assertEqual(kind("/dev/pts/3"), "/dev/pts")
        self.assertEqual(kind("/dev/null"), "/dev/null")
        self.assertEqual(kind("/home/u/a.txt"), "file:.txt")
        self.assertEqual(kind("/home/u/odd:name.log"), "file:.log")
        self.assertEqual(kind("/home/u/Makefile"), "file:")
        self.assertEqual(monkey_oracles.ResourceOracle.fds_report(
            ["pipe:[1]", "pipe:[2]", "/dev/null", "/a/b.txt", "pipe:[3]"]),
            "    3  pipe\n    1  /dev/null\n    1  file:.txt\n")

    def test_threads_now_against_the_baseline(self):
        report = monkey_oracles.ResourceOracle.threads_report(
            collections.Counter({"worker": 5, "main": 1}), collections.Counter({"worker": 2, "gone": 3}))
        self.assertEqual(report, "threads by name: now (at the baseline, change)\n"
                                 "     5  (   2, +3)  worker\n"
                                 "     1  (   0, +1)  main\n"
                                 "     0  (   3, -3)  gone\n")

    def test_the_evidence_reads_the_logs_in_order_and_names_the_origins(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        app = mock.Mock()
        app.work = directory
        app.binary = None
        app.actions = []
        oracle = monkey_oracles.ResourceOracle(app)
        first = directory / "microide-2.log"
        second = directory / "microide-1.log"
        first.write_text("microide terminal-life: start pid=99\n")
        second.write_text("  #0 0x1 in StartPty\n")
        os.utime(first, (1, 1))
        os.utime(second, (2, 2))
        (directory / "other.log").write_text("microide terminal-life: start pid=98\n")
        with mock.patch.object(monkey_oracles, "terminal_origins", wraps=monkey_oracles.terminal_origins) as origins:
            out = oracle._what_it_holds(os.getpid())
        log_text, alive, binary = origins.call_args.args
        self.assertEqual(log_text, "microide terminal-life: start pid=99\n  #0 0x1 in StartPty\n",
                         "microide logs only, oldest first")
        self.assertIsNone(binary)
        self.assertNotIn("children-origin.txt", out, "no alive child has a traced start")
        self.assertNotIn("rss-timeline.txt", out)
        oracle.rss_steps = [(0, 0, 1), (1, 0, 2)]
        with mock.patch.object(monkey_oracles, "terminal_origins", return_value="origins\n"):
            out = oracle._what_it_holds(os.getpid())
        self.assertEqual(out["children-origin.txt"], b"origins\n")
        self.assertTrue(out["rss-timeline.txt"].startswith(b"step  actions  rss_kb"))
        app.binary = "/bin/microide"
        with mock.patch.object(monkey_oracles, "terminal_origins", return_value="") as origins:
            oracle._what_it_holds(os.getpid())
        self.assertEqual(origins.call_args.args[2], Path("/bin/microide"))


class LeakEvidenceReaderTests(unittest.TestCase):
    def test_uptime_is_the_boot_clock_or_zero(self):
        uptime = monkey_oracles.ResourceOracle._uptime
        self.assertAlmostEqual(uptime(), time.clock_gettime(time.CLOCK_BOOTTIME), delta=2.0)
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "u").write_text("123.5 9999.0\n")
        self.assertEqual(uptime(directory / "u"), 123.5)
        for text in ("", "garbage 1\n"):
            (directory / "u").write_text(text)
            self.assertEqual(uptime(directory / "u"), 0.0, repr(text))
        self.assertEqual(uptime(directory / "missing"), 0.0)

    def test_a_gone_process_has_no_children_no_descriptors_and_no_child_record(self):
        gone = 2 ** 22 + 12345
        oracle = monkey_oracles.ResourceOracle
        self.assertEqual(oracle._child_pids(gone), [])
        self.assertIsNone(oracle._read_child(gone))
        self.assertEqual(oracle._fd_targets(gone), [])
        holds = monkey_oracles.ResourceOracle(mock.Mock(work=None, binary=None, actions=[]))._what_it_holds(gone)
        self.assertTrue(holds["children.txt"].startswith(b"0 direct children by program: {}"))
        self.assertEqual(holds["fds.txt"], b"\n")

    def test_this_process_reads_as_itself(self):
        child = monkey_oracles.ResourceOracle._read_child(os.getpid())
        self.assertEqual(child[0], os.getpid())
        self.assertTrue(child[1].startswith(f"{os.getpid()} ("))
        self.assertIn(b"python", child[2])
        with open(__file__) as held:
            self.assertIn(os.path.realpath(__file__), monkey_oracles.ResourceOracle._fd_targets(os.getpid()))
            del held

    def test_a_descriptor_closed_while_it_is_listed_is_skipped(self):
        read, write = os.pipe()
        real = os.readlink

        def closing(path, *args, **kwargs):
            if str(path).endswith(f"/{write}"):
                raise FileNotFoundError(path)
            return real(path, *args, **kwargs)
        try:
            with mock.patch.object(monkey_oracles.os, "readlink", side_effect=closing):
                targets = monkey_oracles.ResourceOracle._fd_targets(os.getpid())
        finally:
            os.close(read)
            os.close(write)
        self.assertTrue(any(t.startswith("pipe:") for t in targets))

    def test_a_command_line_or_log_that_is_not_utf8_is_still_read(self):
        report = monkey_oracles.ResourceOracle.children_report(
            [(5, LeakEvidenceFormatTests.stat(5, "p"), b"caf\xe9\0x\0")], uptime=10.0, ticks=100)
        self.assertIn("caf\ufffd x", report)
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "microide-1.log").write_bytes(b"\xff microide terminal-life: start pid=1\n")
        app = mock.Mock(work=directory, binary=None, actions=[])
        with mock.patch.object(monkey_oracles, "terminal_origins", return_value="") as origins:
            monkey_oracles.ResourceOracle(app)._what_it_holds(os.getpid())
        self.assertTrue(origins.call_args.args[0].startswith("\ufffd microide"))

    def test_the_start_field_must_be_there_and_a_number(self):
        stat20 = "5 (p) S " + " ".join(["0"] * 18) + " 500"
        stat19 = "5 (p) S " + " ".join(["0"] * 18)
        report = monkey_oracles.ResourceOracle.children_report([(5, stat20, b"p\0"), (6, stat19, b"q\0")],
                                                               uptime=10.0, ticks=100)
        self.assertEqual(report.splitlines()[2:], ["5 S      5.0  p"])

    def test_the_program_is_the_first_word_whatever_follows(self):
        report = monkey_oracles.ResourceOracle.children_report(
            [(5, LeakEvidenceFormatTests.stat(5, "p"), b"/bin/sh\0-c\0a b\0")], uptime=10.0, ticks=100)
        self.assertTrue(report.startswith("1 direct children by program: {'sh': 1}"), report)
        self.assertEqual(monkey_oracles.ResourceOracle.fd_kind("socket:[1:2:3]"), "socket")


class LeakEvidenceChildTests(unittest.TestCase):
    def test_the_children_of_a_process_are_listed(self):
        import subprocess
        child = subprocess.Popen(["sleep", "30"])
        try:
            self.assertIn(child.pid, monkey_oracles.ResourceOracle._child_pids(os.getpid()))
        finally:
            child.kill()
            child.wait()

    def test_an_unreadable_log_is_passed_over(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        locked = directory / "microide-1.log"
        locked.write_text("secret\n")
        locked.chmod(0)
        self.addCleanup(locked.chmod, 0o600)
        (directory / "microide-2.log").write_text("readable\n")
        app = mock.Mock(work=directory, binary=None, actions=[])
        with mock.patch.object(monkey_oracles, "terminal_origins", return_value="") as origins:
            monkey_oracles.ResourceOracle(app)._what_it_holds(os.getpid())
        self.assertEqual(origins.call_args.args[0], "readable\n")


class StructuralDiffDetailTests(StructuralDiffOracleTests):
    REAL = "changes more than whitespace, and shows it as layout only (no novel token, no added or deleted line)"

    def test_a_row_outside_any_hunk_is_not_joined_to_one(self):
        row = _diff_row(left_text="x = 1", right_text="x = 2")
        del row["hunk"]
        _, found = self.check([row])
        self.assertEqual(found, [])

    def test_a_cut_row_does_not_stop_the_rows_after_it(self):
        cut = _diff_row(kind="unchanged", left_spans=[[0, 1]], textTruncated=True, hunk=-1)
        bad = _diff_row(kind="unchanged", left_text="a", right_text="a", right_spans=[[0, 1]], hunk=-1)
        _, found = self.check([cut, bad])
        self.assertEqual(found, ["the right side of row 2 (unchanged, right line 1) marks novel tokens on a side "
                                 "that did not change"])

    def test_a_side_with_no_line_number_is_absent(self):
        row = _diff_row(kind="added", left_text="", right_text="new", left_spans=[[0, 1]], right_spans=[[0, 3]])
        del row["leftLine"]
        _, found = self.check([row])
        self.assertEqual(found, ["the left side of row 1 (added, left line None) marks novel tokens on a side "
                                 "that is absent"])
        row = _diff_row(kind="deleted", right=0, left_text="old", right_text="", left_spans=[[0, 3]],
                        right_spans=[[0, 1]])
        _, found = self.check([row])
        self.assertEqual(found, ["the right side of row 1 (deleted, right line 0) marks novel tokens on a side "
                                 "that is absent"])
        del row["rightLine"]
        _, found = self.check([row])
        self.assertEqual(found, ["the right side of row 1 (deleted, right line None) marks novel tokens on a side "
                                 "that is absent"])

    def test_both_sides_of_a_row_are_judged(self):
        row = _diff_row(kind="added", left=0, left_text="", right_text="abc", left_spans=[[0, 1]],
                        right_spans=[[0, 9]])
        _, found = self.check([row])
        self.assertEqual(found, ["the left side of row 1 (added, left line 0) marks novel tokens on a side that is "
                                 "absent",
                                 "the right side of row 1 (added, right line 1) has a novel span [0, 9) outside its "
                                 "3-byte line or out of order"])
        row = _diff_row(left_text="\u00e9", right_text="abcd", left_spans=[[0, 1]], right_spans=[[0, 9]])
        _, found = self.check([row])
        self.assertEqual(len(found), 2, "a split on the left does not stop the right")

    def test_a_side_with_no_text_is_an_empty_line(self):
        row = _diff_row(left_text="x", right_text="y", left_spans=[[0, 2]])
        del row["leftText"]
        _, found = self.check([row])
        self.assertIn("has a novel span [0, 2) outside its 0-byte line or out of order", found[0])

    def test_an_empty_span_is_out_of_order(self):
        _, found = self.check([_diff_row(left_text="ab", right_text="ac", left_spans=[[1, 1]])])
        self.assertIn("has a novel span [1, 1) outside its 2-byte line", found[0])

    def test_the_split_evidence_is_the_row_the_side_and_the_bytes(self):
        row = _diff_row(left_text="\u00e9", right_text="e", left_spans=[[0, 1]])
        oracle, _ = self.check([row])
        evidence = oracle.evidence["split-span-row-1.json"]
        self.assertEqual(json.loads(evidence), {"row": row, "side": "left", "bytes": "c3a9"})
        self.assertTrue(evidence.startswith(b'{\n "row": {\n  "kind"'), evidence[:30])
        oracle, _ = self.check([row, dict(row)])
        self.assertEqual(set(oracle.evidence), {"split-span-row-1.json", "split-span-row-2.json"})

    def test_a_cut_row_list_drops_only_its_last_hunk(self):
        rows = [_diff_row(left_text="x = 1", right_text="x = 1", hunk=0),
                _diff_row(left_text="y = 1", right_text="y = 2", hunk=1),
                _diff_row(left_text="z = 1", right_text="z = 2", hunk=2)]
        _, found = self.check(rows, rowsTruncated=True)
        self.assertEqual(found, [f"hunk 2 {self.REAL}"])

    def test_a_hunk_with_a_cut_row_does_not_stop_the_hunks_after_it(self):
        rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=0, textTruncated=True),
                _diff_row(left_text="y = 1", right_text="y = 2", hunk=1)]
        _, found = self.check(rows)
        self.assertEqual(found, [f"hunk 2 {self.REAL}"])

    def test_a_layout_only_hunk_over_several_rows_is_judged_as_one_text(self):
        rows = [_diff_row(left_text="call(a,", right_text="call(a, b)", left_spans=[[0, 4]], hunk=0),
                _diff_row(kind="deleted", right=0, left_text="     b)", right_text="", hunk=0)]
        oracle, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])
        self.assertEqual(json.loads(oracle.evidence["structural-hunk-1.json"]), rows)
        rows = [_diff_row(left_text="call(a, b)", right_text="call(a,", right_spans=[[0, 4]], hunk=0),
                _diff_row(kind="added", left=0, left_text="", right_text="     b)", hunk=0)]
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])

    def test_a_comment_or_a_quote_anywhere_in_the_hunk_excuses_its_marks(self):
        for left, right in (("a  # x", "a # x"), ("a /* x */", "a  /* x */"), ("a // b", "a  // b"),
                            ("f('a  b')", "f('a b')"), ("  `code` text", "`code` text")):
            _, found = self.check([_diff_row(left_text=left, right_text=right, left_spans=[[0, 1]])])
            self.assertEqual(found, [], left)

    def test_an_added_or_deleted_line_with_text_shows_the_change(self):
        for kind, left, right in (("deleted", 1, 0), ("added", 0, 1)):
            rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=0),
                    _diff_row(kind=kind, left=left, right=right, left_text="q" if left else "",
                              right_text="q" if right else "", hunk=0)]
            _, found = self.check(rows)
            self.assertEqual(found, [], kind)
        rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=0),
                _diff_row(kind="changed", left_text="q", right_text="r", hunk=0)]
        _, found = self.check(rows)
        self.assertEqual(found, [f"hunk 1 {self.REAL}"], "a changed row is not an added or deleted line")


class StructuralDiffHunkTextTests(StructuralDiffOracleTests):
    """How a hunk's two texts are put together: the lines of each side, in order,
    a missing text an empty line, a side with no line number not there."""

    def test_a_row_without_its_text_is_an_empty_line_of_its_side(self):
        rows = [_diff_row(left_text="x", right_text="x", hunk=0, left_spans=[[0, 1]]),
                _diff_row(kind="changed", left_text="y", right_text="y", hunk=0)]
        del rows[1]["leftText"]
        del rows[1]["rightText"]
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])

    def test_a_side_without_a_line_number_adds_nothing_to_its_text(self):
        rows = [_diff_row(left_text="x", right_text="x", hunk=0, left_spans=[[0, 1]]),
                _diff_row(kind="added", left_text="ghost", right_text="", hunk=0)]
        del rows[1]["leftLine"]
        rows[1]["rightLine"] = 0
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])
        rows[1]["leftLine"] = 0
        del rows[1]["rightLine"]
        rows[1]["rightText"] = "ghost"
        rows[1]["leftText"] = ""
        _, found = self.check(rows)
        self.assertEqual(found, ["hunk 1 changes only whitespace and line breaks, and marks tokens novel"])

    def test_an_added_line_without_text_does_not_show_a_change(self):
        for missing in ("leftText", "rightText"):
            extra = _diff_row(kind="added", left=0, left_text="", right_text="   ", hunk=0)
            del extra[missing]
            rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=0), extra]
            _, found = self.check(rows)
            self.assertEqual(len(found), 1, missing)

    def test_the_real_change_evidence_is_its_rows(self):
        rows = [_diff_row(left_text="x = 1", right_text="x = 2", hunk=4)]
        oracle, found = self.check(rows)
        self.assertEqual(found, ["hunk 5 changes more than whitespace, and shows it as layout only (no novel token, "
                                 "no added or deleted line)"])
        evidence = oracle.evidence["structural-hunk-5.json"]
        self.assertEqual(json.loads(evidence), rows)
        self.assertTrue(evidence.startswith(b'[\n {\n  "kind"'), evidence[:20])
        oracle, _ = self.check([_diff_row(left_text="f(a,  b)", right_text="f(a, b)", left_spans=[[4, 5]], hunk=2)])
        self.assertTrue(oracle.evidence["structural-hunk-3.json"].startswith(b'[\n {\n  "kind"'))


class RemoteConvergenceDetailTests(RemoteConvergenceTests):
    def test_outcomes_accumulate_over_checks(self):
        oracle, _, _ = self.check([self.SETTLED], trees=(({"a": "1"}, {"a": "1"}),))
        self.oracle = oracle
        for statuses, trees in (([self.SETTLED], (({"a": "1"}, {"a": "1"}),)),
                                ([{"elsewhere": True}, self.SETTLED], (({"a": "1"}, {"a": "1"}),)),
                                ([{"elsewhere": True}], (({}, {}),)),
                                ([{"elsewhere": True}], (({}, {}),)),
                                ([{"state": "x"}], (({}, {}),)), ([{"state": "x"}], (({}, {}),)),
                                ([{**self.SETTLED, "conflicts": 1}], (({}, {}),)),
                                ([{**self.SETTLED, "conflicts": 1}], (({}, {}),)),
                                ([{**self.SETTLED, "blocked": 1}], (({}, {}),)),
                                ([{**self.SETTLED, "blocked": 1}], (({}, {}),)),
                                ([self.SETTLED], (({"a": "1"}, {}),)), ([self.SETTLED], (({"a": "1"}, {}),)),
                                ([self.SETTLED, {**self.SETTLED, "filesPending": 1}], (({"a": "1"}, {}),)),
                                ([self.SETTLED, {**self.SETTLED, "filesPending": 1}], (({"a": "1"}, {}),))):
            self.check(statuses, trees=trees)
        self.assertEqual(dict(oracle.outcomes), {"agreed:1": 3, "reopened": 3, "elsewhere": 2, "unsettled": 2,
                                                 "conflicted": 2, "blocked": 2, "differed": 2, "moved": 2})

    def test_a_check_that_files_nothing_keeps_no_evidence(self):
        oracle, _, _ = self.check([{"state": "x"}])
        self.assertIn("remote-status.json", oracle.evidence)
        self.oracle = oracle
        self.check([self.SETTLED])
        self.assertEqual(oracle.evidence, {})

    def test_it_waits_half_a_second_between_reads(self):
        self.check([{"state": "syncing"}, self.SETTLED])
        self.assertEqual(self.slept, [0.5])
        self.check([self.SETTLED], trees=(({"a": "1"}, {}), ({"a": "1"}, {"a": "1"})))
        self.assertEqual(self.slept, [0.5])

    def test_the_unsettled_evidence_is_the_status_and_the_recent_notices(self):
        remote = {"state": "syncing", "filesPending": 3, "unsentPushes": 1}
        oracle, _, _ = self.check([remote])
        evidence = oracle.evidence["remote-status.json"]
        self.assertEqual(json.loads(evidence), {"remote": remote, "notifications": [{"message": "push refused"}]})
        self.assertTrue(evidence.startswith(b'{\n "remote": {\n  "state"'))
        self.notifications_fail = True
        oracle, _, _ = self.check([remote])
        self.assertEqual(json.loads(oracle.evidence["remote-status.json"])["notifications"], [])

    def test_each_reason_a_project_moved_while_it_compared(self):
        for key in ("conflicts", "heldDeletes", "blocked"):
            oracle, _, found = self.check([self.SETTLED, {**self.SETTLED, key: 1}], trees=(({"a": "1"}, {}),))
            self.assertEqual(found, [], key)
            self.assertEqual(dict(oracle.outcomes), {"moved": 1}, key)


class RemoteConvergenceEvidenceTests(RemoteConvergenceTests):
    def test_the_trees_evidence_names_each_path_on_both_sides(self):
        host = {"a.txt": "0123456789abcdef", "b.txt": "2", "c.txt": "3", "d.txt": "4"}
        mirror = {"a.txt": "fedcba9876543210", "c.txt": "x", "d.txt": "y", "e.txt": "5"}
        for name in ("a.txt", "b.txt", "c.txt", "d.txt"):
            (self.host / name).write_text(name)
        oracle, _, found = self.check([self.SETTLED], trees=((host, mirror),))
        self.assertEqual(found, ["the settled mirror and the host differ in 5 file(s); a.txt is with different content"])
        self.assertEqual(oracle.evidence["trees.txt"].decode(),
                         "a.txt: host 0123456789ab mirror fedcba987654\n"
                         "b.txt: host 2 mirror absent\n"
                         "c.txt: host 3 mirror x\n"
                         "d.txt: host 4 mirror y\n"
                         "e.txt: host absent mirror 5")
        sides = {name for name in oracle.evidence if name.startswith("diff-") and name.endswith(".host")}
        self.assertEqual(sides, {"diff-a.txt.host", "diff-b.txt.host", "diff-c.txt.host"}, "the first three paths")

    def test_the_listings_the_engine_was_given_are_evidence_when_it_logged_any(self):
        # Soak 461981061920: 13400 files gone on the host and kept in the mirror,
        # and no line said whether a listing or a delta ever told the engine.
        (self.host / "a.txt").write_text("a")
        oracle, _, _ = self.check([self.SETTLED], trees=(({"a.txt": "1"}, {}),))
        self.assertNotIn("listings.txt", oracle.evidence)
        asked = []

        def logged(app, prefix, marker, keep):
            asked.append((app, prefix, marker, keep))
            return ["microide.log: listing manifest=3", "microide.log: delta manifest=4"]
        with mock.patch.object(monkey_oracles, "_logged_lines", logged):
            oracle, _, _ = self.check([self.SETTLED], trees=(({"a.txt": "1"}, {}),))
        self.assertEqual(oracle.evidence["listings.txt"],
                         b"microide.log: listing manifest=3\nmicroide.log: delta manifest=4\n")
        self.assertEqual(asked[-1], (oracle.app, "microide mirror-sync:", " manifest=", 60))


class MemoryReportTests(unittest.TestCase):
    ROLLUP = ("55a0-7ffc ---p 00000000 00:00 0 [rollup]\nRss:  900 kB\nPss:  800 kB\nPss_Anon: 1 kB\n"
              "Anonymous:  700 kB\nSwap:  0 kB\nPrivate_Dirty:  600 kB\nShared_Clean: 5 kB\n")
    SMAPS = ("55a0-55a1 r--p 00000000 08:01 12 /usr/bin/microide\nSize: 4 kB\nRss:  100 kB\n"
             "55b0-55b1 rw-p 00000000 00:00 0 [heap]\nRss:  300 kB\nRss:  50 kB\n"
             "7f00-7f01 rw-p 00000000 00:00 0\nRss:  200 kB\n"
             "7f10-7f11 r--p 00000000 08:01 13 /usr/lib/libc.so\nRss:  100 kB\n"
             "VmFlags: rd wr mr mw me ac\n")

    def test_the_rollup_totals_and_the_largest_mappings(self):
        report = monkey_oracles.ResourceOracle.memory_report(self.ROLLUP, self.SMAPS)
        self.assertEqual(report, "Rss:  900 kB\nPss:  800 kB\nAnonymous:  700 kB\nSwap:  0 kB\n"
                                 "Private_Dirty:  600 kB\n"
                                 "largest resident mappings (kB):\n"
                                 "         350  [heap]\n"
                                 "         200  [anonymous]\n"
                                 "         100  /usr/bin/microide\n"
                                 "         100  /usr/lib/libc.so\n")

    def test_rss_before_any_mapping_and_only_twelve_mappings(self):
        smaps = "Rss: 7 kB\n" + "".join(f"{i:x}0-{i:x}1 r--p 0 0:0 1 /f{i}\nRss: {100 + i} kB\n" for i in range(14))
        report = monkey_oracles.ResourceOracle.memory_report("", smaps).splitlines()
        self.assertEqual(report[0], "largest resident mappings (kB):")
        self.assertEqual(len(report), 13)
        self.assertEqual(report[1], "         113  /f13")
        self.assertNotIn("?", "\n".join(report), "seven kB before any mapping is not among the largest")
        report = monkey_oracles.ResourceOracle.memory_report("", "Rss: 7 kB\n")
        self.assertEqual(report, "largest resident mappings (kB):\n           7  ?\n")

    def test_a_total_whose_value_has_a_colon_and_a_mapping_with_every_permission(self):
        report = monkey_oracles.ResourceOracle.memory_report(
            "Swap:  0 kB [a:b]\n", "50-60 rwxp 0 0:0 1 /jit\nRss: 9 kB\n")
        self.assertEqual(report, "Swap:  0 kB [a:b]\nlargest resident mappings (kB):\n           9  /jit\n")

    def test_the_anonymous_regions_each_by_itself_largest_first(self):
        regions = monkey_oracles.ResourceOracle.anonymous_regions(self.SMAPS)
        self.assertEqual(regions, [(300, 0x55b0, 0x55b1, "[heap]"), (200, 0x7f00, 0x7f01, ""),
                                   (50, 0x55b0, 0x55b1, "[heap]")])
        self.assertEqual(monkey_oracles.ResourceOracle.anonymous_regions(self.SMAPS, most=1),
                         [(300, 0x55b0, 0x55b1, "[heap]")])

    def test_only_eight_regions_and_none_from_what_is_no_mapping(self):
        smaps = ("Rss: 7 kB\nVmFlags: rd wr\nSize: 4 kB\nKernelPageSize: 4 kB\n1-2 r\nRss: 9 kB\n" +
                 "".join(f"{i + 1:x}000-{i + 1:x}fff rw-p 0 0:0 0\nRss: {100 + i} kB\n" for i in range(10)) +
                 "f000-ffff rw-p 0 0:0 0 [stack]\nRss: 999 kB\n")
        regions = monkey_oracles.ResourceOracle.anonymous_regions(smaps)
        self.assertEqual(len(regions), 8)
        self.assertEqual(regions[0], (109, 0xa000, 0xafff, ""))
        self.assertEqual(regions[-1], (102, 0x3000, 0x3fff, ""))

    def test_a_sample_says_how_much_is_zero_how_much_text_and_how_it_starts(self):
        describe = monkey_oracles.ResourceOracle.describe_bytes
        self.assertEqual(describe(b"ab\x00\x00"), " 50% zero  50% text  |ab..|")
        self.assertEqual(describe(b"\x00" * 8), "100% zero   0% text  |........|")
        self.assertEqual(describe(b" ~\t\n\x7f\x1f\x80\xff"), "  0% zero  50% text  | ~......|")
        self.assertEqual(describe(b"x" * 95 + b"yz" + b"\x00" * 3), "  3% zero  97% text  |" + "x" * 95 + "y|")

    def test_each_region_with_samples_spread_over_it(self):
        asked = []

        def read(address, size):
            asked.append((address, size))
            return b"" if address == 0x4000000 else b"A" * 4

        report = monkey_oracles.ResourceOracle.contents_report(
            [(2048, 0x4000000, 0x4000000 + 3 * 8192, ""), (12, 0x10000, 0x10000 + 4096 * 3, "[heap]")], read, samples=3)
        self.assertEqual(report,
                         "the anonymous regions with the most resident memory, and samples of each:\n"
                         "      2048 kB resident of 24 kB at 4000000 [anonymous]"
                         "  (64 MB-aligned: a thread's malloc arena)\n"
                         "    +0x2000    0% zero 100% text  |AAAA|\n"
                         "    +0x4000    0% zero 100% text  |AAAA|\n"
                         "        12 kB resident of 12 kB at 10000 [heap]\n"
                         "    +0x0    0% zero 100% text  |AAAA|\n"
                         "    +0x1000    0% zero 100% text  |AAAA|\n"
                         "    +0x2000    0% zero 100% text  |AAAA|\n")
        self.assertEqual(asked, [(0x4000000, 256), (0x4002000, 256), (0x4004000, 256),
                                 (0x10000, 256), (0x11000, 256), (0x12000, 256)])

    def test_six_samples_of_a_region_and_one_that_is_not_an_arena(self):
        report = monkey_oracles.ResourceOracle.contents_report(
            [(1, 0x4000000 + 4096, 0x4000000 + 4096 + 6 * 4096 * 5 + 4000, "")], lambda address, size: b"\x00")
        lines = report.splitlines()
        self.assertEqual(lines[1], "         1 kB resident of 123 kB at 4001000 [anonymous]")
        self.assertEqual([line.split()[0] for line in lines[2:]],
                         ["+0x0", "+0x5000", "+0xa000", "+0xf000", "+0x14000", "+0x19000"])

    def test_this_process_says_what_its_own_memory_holds(self):
        import os
        report = monkey_oracles.ResourceOracle._memory_contents(os.getpid())
        self.assertIn("the anonymous regions with the most resident memory", report)
        self.assertIn("% zero", report)
        self.assertEqual(monkey_oracles.ResourceOracle._memory_contents(2 ** 22 + 7), "")

    def test_a_line_that_only_looks_like_a_mapping_is_not_one(self):
        smaps = ("10-20 r--p 0 0:0 1 /real\nRss: 1 kB\n"
                 "Some-Field: 2 kB x y z\nRss: 2 kB\n"
                 "30-40 r--p 0\nRss: 4 kB\n")
        report = monkey_oracles.ResourceOracle.memory_report("", smaps)
        self.assertEqual(report, "largest resident mappings (kB):\n           7  /real\n")

    def test_this_process_has_both_parts_and_a_gone_one_has_neither(self):
        report = monkey_oracles.ResourceOracle._memory(os.getpid())
        self.assertTrue(report.startswith("Rss:"), report[:40])
        self.assertIn("python", report)
        self.assertEqual(monkey_oracles.ResourceOracle._memory(2 ** 22 + 12345), "largest resident mappings (kB):\n")


class InvariantEvidenceTests(InvariantOracleTests):
    VIOLATION = {"violations": [{"rule": "r", "detail": "d"}]}

    def test_checks_are_counted_and_the_state_queries_asked_as_they_should_be(self):
        app, asked = self.app({"invariants": {"violations": []}})
        oracle = monkey_oracles.InvariantOracle(app)
        oracle.check()
        oracle.check(deep=True)
        self.assertEqual(oracle.checks, 2)
        self.assertEqual(asked, [("invariants", {"deep": False}), ("invariants", {"deep": True})])
        app, asked = self.app({"invariants": self.VIOLATION, "tabs": [1], "documents": [2], "editor": {"e": 3}})
        oracle = monkey_oracles.InvariantOracle(app)
        oracle.check()
        self.assertEqual(asked[1:], [("tabs", None), ("documents", {"all": True}), ("editor", None)])
        self.assertEqual(oracle.evidence["invariants.json"], json.dumps(self.VIOLATION, indent=1).encode())
        self.assertEqual(oracle.evidence["tabs.json"], b"[\n 1\n]")
        self.assertEqual(oracle.evidence["documents.json"], b"[\n 2\n]")
        self.assertEqual(oracle.evidence["editor.json"], b'{\n "e": 3\n}')

    def test_a_state_query_that_fails_leaves_the_others(self):
        app, _ = self.app({"invariants": self.VIOLATION, "tabs": RuntimeError("busy"), "documents": [2],
                           "editor": {}})
        oracle = monkey_oracles.InvariantOracle(app)
        self.assertEqual(len(oracle.check()), 1)
        self.assertNotIn("tabs.json", oracle.evidence)
        self.assertIn("documents.json", oracle.evidence)

    def test_the_caret_reports_are_read_from_the_whole_log_with_the_binary(self):
        app, _ = self.app({"invariants": self.VIOLATION, "tabs": [], "documents": [], "editor": {}})
        app.log_since.return_value = "the log"
        app.binary = Path("/bin/microide")
        oracle = monkey_oracles.InvariantOracle(app)
        with mock.patch.object(monkey_oracles, "caret_bounds_reports", return_value="caret report\n") as reports:
            oracle.check()
        app.log_since.assert_called_once_with(0, 8 * 1024 * 1024)
        reports.assert_called_once_with("the log", Path("/bin/microide"))
        self.assertEqual(oracle.evidence["caret-bounds.txt"], b"caret report\n")
        app.log_since.side_effect = RuntimeError("gone")
        oracle.reported.clear()
        oracle.check()
        self.assertNotIn("caret-bounds.txt", oracle.evidence)
        app.log_since.side_effect = None
        del app.binary
        oracle.reported.clear()
        with mock.patch.object(monkey_oracles, "caret_bounds_reports", return_value="") as reports:
            oracle.check()
        self.assertIsNone(reports.call_args.args[1])
        self.assertNotIn("caret-bounds.txt", oracle.evidence)


class KillAtDetailTests(CrashPointTests):
    def kill(self, oracle, point, slow=0.001):
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            return oracle._kill_at(point)

    def test_the_save_needs_a_dirty_editor_with_a_path(self):
        for buffer in ({"kind": "compare", "path": "/x/a.txt", "dirty": True},
                       {"kind": "editor", "path": "", "dirty": True},
                       {"kind": "editor", "path": "/x/a.txt", "dirty": False}):
            oracle, app, sent, _ = self.dying_app(trigger_kills=False, buffer=buffer)
            _, _, saved = self.kill(oracle, "kill:durable.renaming@a.txt#1|save")
            self.assertIsNone(saved, buffer)
            self.assertNotIn("save", sent, buffer)

    def test_the_file_a_save_will_write_is_read_before_it(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "a.txt").write_bytes(b"on disk\n")
        oracle, _, _, _ = self.dying_app(buffer={"kind": "editor", "path": str(directory / "a.txt"), "dirty": True})
        self.kill(oracle, "kill:durable.renaming@a.txt#1|save")
        self.assertEqual(oracle.saved_file_before, hashlib.sha256(b"on disk\n").hexdigest())
        oracle_two, _, _, _ = self.dying_app()
        oracle_two.saved_file_before = "from an earlier kill"
        self.kill(oracle_two, "kill:durable.writing@session#1|edit")
        self.assertIsNone(oracle_two.saved_file_before, "each kill starts with no saved file")

    def test_an_edit_trigger_opens_nothing_and_open_triggers_count_up(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        oracle, app, sent, _ = self.dying_app(trigger_kills=False)
        app.project = directory
        self.kill(oracle, "kill:durable.writing@session#1|edit")
        self.assertEqual(sent, ["insert-line-below"])
        self.kill(oracle, "kill:durable.renaming@recents#1|open")
        self.kill(oracle, "kill:durable.renaming@recents#1|open")
        self.assertEqual((directory / "qa-point-2.txt").read_text(), "2\n")
        self.assertTrue(sent[-1].endswith("qa-point-2.txt") or "qa-point-2.txt" in sent[-1], sent)
        oracle, app, sent, _ = self.dying_app(trigger_kills=False)
        app.project = None
        self.kill(oracle, "kill:durable.renaming@recents#1|open")
        self.assertEqual(sent, ["insert-line-below"], "with no project there is nowhere to make the file")

    def test_an_open_trigger_in_a_project_it_cannot_write_still_opens(self):
        oracle, app, sent, _ = self.dying_app(trigger_kills=False)
        app.project = Path("/proc")
        self.kill(oracle, "kill:durable.renaming@recents#1|open")
        self.assertTrue(sent[1].startswith("open "), sent)

    def test_a_trigger_that_fails_mid_request_is_the_death_asked_for(self):
        oracle, app, _, _ = self.dying_app()
        app.send_line.side_effect = monkey_oracles.q.QaFailure("the app died under the request")
        app.alive.side_effect = lambda: False
        self.assertEqual(self.kill(oracle, "kill:durable.writing@session#1|edit"), (True, [], None))

    def test_the_wait_polls_until_staged_and_a_dying_app_is_waited_for(self):
        oracle, app, _, _ = self.dying_app(trigger_kills=False, staged_after=3)
        died, _, _ = self.kill(oracle, "kill:durable.writing@session#1|edit", slow=1.0)
        self.assertFalse(died)
        self.assertEqual(self.polls["polls"], 3)
        oracle, app, _, _ = self.dying_app(trigger_kills=False)
        app.dying.return_value = True
        self.kill(oracle, "kill:durable.writing@session#1|edit", slow=1.0)
        self.assertEqual(self.polls["polls"], 0, "a dying app is not polled")
        app.wait_gone.assert_called_once_with(60.0)

    def test_the_rule_ends_at_the_first_bar(self):
        oracle, app, sent, armed = self.dying_app(trigger_kills=False)
        self.kill(oracle, "kill:durable.writing@a|b#1|edit")
        self.assertEqual(armed[0], {"arm": "kill:durable.writing@a"})


class KillAtOutcomeTests(KillAtDetailTests):
    def test_the_site_a_rule_names(self):
        site = monkey_oracles._rule_site
        self.assertEqual(site("kill:durable.writing@session (staging)#1"), "durable.writing")
        self.assertEqual(site("kill:durable.renaming#2"), "durable.renaming")
        self.assertEqual(site("delay=5000:durable.fsyncing@a:b.txt"), "durable.fsyncing")
        self.assertEqual(site("fail=ENOSPC:tree-op.moved@a@b"), "tree-op.moved")
        self.assertEqual(site("kill:s#1#2"), "s")
        self.assertEqual(site("durable.written@x"), "durable.written")

    def test_outcomes_count_hits_by_site_and_misses(self):
        oracle, app, _, _ = self.dying_app(trigger_kills=False)
        slept = []
        with mock.patch.object(monkey_oracles, "CRASH_SAFETY_QUIET_S", 0.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.0001), \
                mock.patch.object(monkey_oracles.time, "sleep", slept.append):
            oracle._kill_at("kill:durable.writing@session#1|edit")
            oracle._kill_at("kill:durable.writing@session#1|edit")
        self.assertEqual(dict(oracle.point_outcomes), {"missed": 2})
        self.assertTrue(slept and all(s == 0.05 for s in slept), slept)
        oracle, _, _, _ = self.dying_app()
        self.kill(oracle, "kill:durable.renaming@a.txt#1|project")
        self.kill(oracle, "kill:durable.renaming@a.txt#1|project")
        self.assertEqual(dict(oracle.point_outcomes), {"hit:durable.renaming": 2})

    def test_a_disarm_the_app_refuses_is_not_an_error(self):
        oracle, app, _, _ = self.dying_app(trigger_kills=False)
        query = app.query.side_effect

        def refusing(verb, args=None):
            if verb == "crash-points" and args == {"disarm": True}:
                raise monkey_oracles.q.QaFailure("gone")
            return query(verb, args)
        app.query.side_effect = refusing
        self.assertEqual(self.kill(oracle, "kill:x@y#1|edit")[0], False)


class LivenessDetailTests(LivenessTests):
    def test_the_evidence_in_full(self):
        app = self.app(seconds=3.5, sched=(3.0, 0.0), stall="#0 Frame()", waits="futex_wait 202", profile="")
        oracle = self.oracle(app)
        oracle.check()
        self.assertEqual(oracle.evidence["latency.txt"].decode(),
                         "query 'ui' took 3.50s (budget 2.0s)\n"
                         "main thread over 3.50s: 3.00s on a CPU, 0.00s waiting for one, 0.50s blocked\n"
                         "the app's stall watchdog during it (MICROIDE_TRACE_STALL_MS):\n"
                         "#0 Frame()\n"
                         "where the main thread sat while the answer was late (wchan, syscall nr and first arg; "
                         "sampled every 0.2s):\n"
                         "futex_wait 202\n")
        self.assertEqual(set(oracle.evidence), {"latency.txt"})
        oracle = self.oracle(self.app(seconds=3.5))
        oracle.check()
        self.assertEqual(oracle.evidence["latency.txt"].decode(),
                         "query 'ui' took 3.50s (budget 2.0s)\n"
                         "the app's stall watchdog printed nothing during it (no single loop turn ran that long, "
                         "or the binary predates the watchdog)\n")

    def test_an_app_without_the_newer_fields(self):
        from types import SimpleNamespace
        app = SimpleNamespace(slowest_answer=("query 'ui'", 3.5), slowest_sched=None, slowest_stall="",
                              resolve_stalls=lambda reports: reports)
        oracle = self.oracle(app)
        self.assertEqual(len(oracle.check()), 1)
        self.assertEqual(set(oracle.evidence), {"latency.txt"})
        self.assertNotIn("where the main thread sat", oracle.evidence["latency.txt"].decode())

    def test_a_quiet_check_clears_the_evidence_and_starved_ones_add_up(self):
        app = self.app(seconds=3.5)
        oracle = self.oracle(app)
        oracle.check()
        app.slowest_answer = ("query 'ui'", 1.0)
        oracle.check()
        self.assertEqual(oracle.evidence, {})
        for _ in range(2):
            app.slowest_answer, app.slowest_sched = ("query 'tabs'", 4.0), (0.5, 3.0)
            oracle.check()
        app.slowest_answer, app.slowest_sched, app.slowest_helpers = ("query 'x'", 4.0), (0.5, 0.5), (3.0, 4.0)
        oracle.check()
        self.assertEqual(oracle.starved, 3)

    def test_the_blocked_time_and_its_edges(self):
        def verdict(seconds, ran, queued, helpers=(3.0, 4.0)):
            oracle = self.oracle(self.app(seconds=seconds, sched=(ran, queued), helpers=helpers))
            found = oracle.check()
            return found[0][1].rsplit("mostly ", 1)[1] if found else "starved"
        self.assertEqual(verdict(3.0, 1.4, 1.0), "computing", "0.6 s blocked is less than 1.4 s run")
        self.assertEqual(verdict(3.0, 0.9, 1.4), "computing", "0.7 s blocked is less than 0.9 s run")
        self.assertEqual(verdict(3.0, 1.0, 1.0), "computing", "as long blocked as run is not blocked on helpers")
        self.assertEqual(verdict(3.0, 1.0, 1.0, helpers=None), "computing", "as long as it ran counts as computing")
        self.assertEqual(verdict(3.0, 0.9, 1.0, helpers=None), "blocked (I/O, a lock, a child)")


class RepaintedRegionTests(unittest.TestCase):
    def regions(self, frames, elements=None, ui_error=False):
        app = mock.Mock()
        if ui_error:
            app.ui.side_effect = RuntimeError("busy")
        else:
            app.ui.return_value = {} if elements is None else {"elements": elements}
        return monkey_oracles.IdleOracle(app)._repainted_regions(frames)

    @staticmethod
    def frame(bounds, event=None):
        return f"microide redraw frame: frame=1 reason=x bounds={bounds}" + (f" event={event}" if event else "")

    def test_the_first_field_of_its_name_is_read(self):
        self.assertEqual(monkey_oracles._trace_field("a bounds=1,2,3,4 x bounds=9", "bounds="), "1,2,3,4")
        self.assertEqual(monkey_oracles._trace_field("a bounds=", "bounds="), "")

    def test_no_elements_or_no_ui_leaves_the_regions_unnamed(self):
        self.assertEqual(self.regions([self.frame("0,0,5,5")]),
                         ["repainted bounds (x,y,w,h), most common first:", "    1  0,0,5,5  under: -"])
        self.assertEqual(self.regions([self.frame("0,0,5,5")], ui_error=True)[1], "    1  0,0,5,5  under: -")

    def test_the_three_most_repainted_and_the_five_most_asking(self):
        frames = [self.frame(f"{i},0,1,1", event=f"e{i}") for i in range(7) for _ in range(7 - i)]
        lines = self.regions(frames, elements=[])
        self.assertEqual(lines[0], "frames by the event that asked for them: "
                                   "7 x e0, 6 x e1, 5 x e2, 4 x e3, 3 x e4")
        self.assertEqual(lines[2:], ["    7  0,0,1,1  under: -", "    6  1,0,1,1  under: -", "    5  2,0,1,1  under: -"])

    def test_bounds_that_do_not_parse_do_not_stop_the_rest(self):
        lines = self.regions([self.frame("a,b,c,d")] * 3 + [self.frame("1,2,3,4")], elements=[])
        self.assertEqual(lines, ["repainted bounds (x,y,w,h), most common first:", "    1  1,2,3,4  under: -"])

    def test_an_element_is_under_a_region_only_when_they_overlap(self):
        def under(rect):
            return self.regions([self.frame("10,10,10,10")], elements=[{"name": "e", "rect": rect}])[1]
        for rect in ([19, 19, 5, 5], [5, 5, 6, 6], [15, 0, 1, 11], [0, 15, 11, 1]):
            self.assertTrue(under(rect).endswith("under: e"), rect)
        for rect in ([20, 10, 5, 5], [10, 20, 5, 5], [5, 10, 5, 5], [10, 5, 5, 5], [0, 0, 100], None):
            self.assertTrue(under(rect).endswith("under: -"), rect)
        self.assertTrue(under([12, 30, 1, 1]).endswith("under: -"), "x overlaps, y does not")

    def test_at_most_twelve_names(self):
        elements = [{"name": f"n{i}", "rect": [0, 0, 5, 5]} for i in range(13)]
        line = self.regions([self.frame("0,0,5,5")], elements=elements)[1]
        self.assertEqual(line, "    1  0,0,5,5  under: " + ", ".join(f"n{i}" for i in range(12)))


class IdleEvidenceDetailTests(IdleOracleCheckTests):
    def test_the_evidence_in_full(self):
        frames = [f"microide redraw frame: frame={i} reason=scheduled-partial dirty=1 bounds=1,2,3,4" for i in range(2)]
        lines = frames + [f"line {i}" for i in range(42)] + ["bad \udcff".encode("utf-8", "surrogateescape")
                                                              .decode("utf-8", "replace")]
        oracle, found = self.run_window([0, 40], logged=lines, samples=("ep_poll epoll_wait",))
        evidence = oracle.evidence.splitlines()
        self.assertEqual(evidence[:4], ["voluntary wakes/s: 1000 (budget 250, and 5000 allowed for 50 frames/s "
                                        "at 100 a frame)",
                                        "frames in the window: 2 {'scheduled-partial': 2}",
                                        "repainted bounds (x,y,w,h), most common first:",
                                        "    2  1,2,3,4  under: -"])
        self.assertEqual(evidence[4], "log lines in the window: 45, over 0.04 s (0.04 s asked for)")
        self.assertRegex(evidence[5], r"^threads in the window: cpu=\d+\.\d+% wakeups=\d+\.\d/s .*"
                                      r"\[mirror-sync \d+\.\d/s \d+\.\d+%\]$")
        self.assertEqual(evidence[6], "main thread wchan + syscall, sampled:")
        self.assertRegex(evidence[7], r"^\s+\d+  ep_poll epoll_wait$")
        self.assertEqual(evidence[8], "last log lines:")
        self.assertEqual(evidence[9], "  line 3")
        self.assertEqual(len(evidence), 9 + 40)
        self.assertTrue(oracle.evidence.endswith("\n") and not oracle.evidence.endswith("\n\n"))

    def test_a_log_that_is_not_utf8_is_read(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        log = directory / "app.log"
        log.write_text("")
        app = mock.Mock()
        app.log_path = log
        app.ui.return_value = {"elements": []}
        oracle = monkey_oracles.IdleOracle(app)
        counts = iter([0, 40])

        def sample():
            if log.stat().st_size == 0:
                log.write_bytes(b"\xff\xfe broken\n")
            return "x y"
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.04), \
                mock.patch.object(oracle, "_main_thread_wakes", side_effect=lambda: next(counts)), \
                mock.patch.object(oracle, "_thread_sample", side_effect=THREAD_SAMPLES), \
                mock.patch.object(oracle, "_sample_main_thread", side_effect=sample), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            oracle.check()
        self.assertIn("\ufffd\ufffd broken", oracle.evidence)

    def test_an_app_without_a_log_still_reports(self):
        for app in (mock.Mock(spec=["settle_quiet", "ui", "query"]), mock.Mock(log_path=Path("/nonexistent/app.log"))):
            app.ui.return_value = {"elements": []}
            oracle = monkey_oracles.IdleOracle(app)
            counts = iter([0, 40])
            with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.04), \
                    mock.patch.object(oracle, "_main_thread_wakes", side_effect=lambda: next(counts)), \
                    mock.patch.object(oracle, "_thread_sample", side_effect=THREAD_SAMPLES), \
                    mock.patch.object(oracle, "_sample_main_thread", return_value="x y"):
                self.assertEqual(len(oracle.check()), 1)
            self.assertIn("log lines in the window: 0", oracle.evidence)

    def test_the_window_is_sampled_forty_times_and_a_slow_build_is_allowed_more(self):
        oracle = monkey_oracles.IdleOracle(mock.Mock(spec=["settle_quiet", "ui", "query"]))
        slept = []
        counts = iter([0, 600])
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0), \
                mock.patch.object(oracle, "_main_thread_wakes", side_effect=lambda: next(counts)), \
                mock.patch.object(oracle, "_thread_sample", side_effect=THREAD_SAMPLES), \
                mock.patch.object(oracle, "_sample_main_thread", return_value="x y"), \
                mock.patch.object(monkey_oracles, "_past", side_effect=[False] * 3 + [True]), \
                mock.patch.object(monkey_oracles.time, "sleep", slept.append):
            found = oracle.check()
        self.assertEqual(slept, [2.0 / 40] * 3)
        self.assertEqual(found, [], "300 wakes a second is within 250 x 2")


class ResourceCheckDetailTests(unittest.TestCase):
    BASE = {"fds": 50, "threads": 20, "children": 2, "rss_kb": 100_000}

    def oracle(self, baseline, sample, slow=1.0, reported=()):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        oracle.baseline = baseline
        oracle.pid = 7
        oracle.reported = set(reported)
        holds = mock.Mock(return_value={"children.txt": b"x"})
        with mock.patch.object(oracle, "sample", return_value=sample), \
                mock.patch.object(oracle, "_what_it_holds", holds), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            found = oracle.check()
        return oracle, found, holds

    def test_no_baseline_yet_is_nothing(self):
        _, found, _ = self.oracle(None, dict(self.BASE))
        self.assertEqual(found, [])

    def test_samples_without_a_pane_count_count_none(self):
        _, found, _ = self.oracle(dict(self.BASE), {**self.BASE, "fds": 50 + 257})
        self.assertEqual(found, [("leak", "the app's fds grew by 257 over the run (50 -> 307; budget 256)")])
        _, found, _ = self.oracle(dict(self.BASE), {**self.BASE, "fds": 50 + 257, "panes": 1})
        self.assertEqual(found, [], "one pane more than a baseline without a count allows its four")

    def test_the_memory_budget_grows_with_half_the_slow_factor_and_never_shrinks(self):
        _, found, _ = self.oracle(dict(self.BASE), {**self.BASE, "rss_kb": 100_000 + 1_600_000}, slow=1.0)
        self.assertEqual(len(found), 1)
        _, found, _ = self.oracle(dict(self.BASE), {**self.BASE, "rss_kb": 100_000 + 2_300_000}, slow=3.0)
        self.assertEqual(found, [("leak", "the app's rss_kb grew by 2300000 over the run (100000 -> 2400000; "
                                          "budget 2250000)")])

    def test_a_leak_is_reported_once_and_its_evidence_gathered_once(self):
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        oracle.baseline, oracle.pid = dict(self.BASE), 7
        holds = mock.Mock(return_value={"children.txt": b"x"})
        grown = {**self.BASE, "fds": 400, "threads": 100}
        with mock.patch.object(oracle, "sample", return_value=grown), \
                mock.patch.object(oracle, "_what_it_holds", holds), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertEqual(len(oracle.check()), 2)
            self.assertEqual(oracle.check(), [])
        holds.assert_called_once_with(7)
        self.assertEqual(oracle.evidence, {"children.txt": b"x"})
        self.assertEqual(oracle.reported, {"fds", "threads"})
        _, _, holds = self.oracle(dict(self.BASE), grown)
        holds.assert_called_once_with(7)
        oracle = monkey_oracles.ResourceOracle(mock.Mock())
        oracle.baseline, oracle.pid = dict(self.BASE), None
        with mock.patch.object(oracle, "sample", return_value=grown), \
                mock.patch.object(oracle, "_what_it_holds") as unasked:
            oracle.check()
        unasked.assert_not_called()


class UntitledEvidenceTests(UntitledNameTests):
    def test_a_files_two_buffers_are_not_an_untitled_collision(self):
        docs = [{"path": "/p/m.cpp", "title": "compare: m.cpp", "sha256": "a", "project": "/p"},
                {"path": "/p/m.cpp", "title": "merge: m.cpp", "sha256": "b", "project": "/p"}]
        self.assertEqual(self.oracle(docs).check_untitled_names(), [])

    def test_the_evidence_is_indented_one_space(self):
        docs = [{"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"},
                {"path": "", "title": "Untitled-1", "sha256": "b", "project": "/p"}]
        oracle = self.oracle(docs, tabs=[{"t": 1}])
        oracle.check_untitled_names()
        self.assertEqual(oracle.untitled_evidence["untitled-documents.json"], json.dumps(docs, indent=1).encode())
        self.assertEqual(oracle.untitled_evidence["tabs.json"], b'[\n {\n  "t": 1\n }\n]')


class UndoAlgebraEdgeTests(UndoAlgebraGuardTests):
    def test_a_check_with_no_count_picks_its_own(self):
        app = _UndoEditor(["a", "ab"], at=1)
        oracle = monkey_oracles.UndoAlgebra(app, random.Random(0))
        lines = []
        app.on_line = lines.append
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 0.001), \
                mock.patch.object(oracle, "pick", return_value=3) as pick:
            oracle.check()
        pick.assert_called_once_with()
        self.assertEqual(lines.count("undo"), 3)

    def test_an_undo_at_the_bottom_of_the_history_is_not_redone(self):
        app = _UndoEditor(["a"], at=0)
        lines = []
        app.on_line = lines.append
        self.check(app, asked=2)
        self.assertEqual(lines, ["undo", "undo"])

    def test_a_tab_whose_path_alone_changes_is_not_compared(self):
        app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
        answer = app.query
        calls = {"n": 0}

        def query(verb, args=None):
            out = answer(verb, args)
            if verb == "buffer":
                calls["n"] += 1
                if calls["n"] == 5:  # the reading after the redos
                    out["path"] = "/w/elsewhere.md"
            return out
        app.query = query
        self.assertEqual(self.check(app)[1], [])

    def test_an_untitled_buffer_is_named_untitled_and_a_textless_answer_is_empty(self):
        app = _UndoEditor(["a", "ab", "abc"], at=2, redo_drops=True)
        answer = app.query
        calls = {"n": 0}

        def query(verb, args=None):
            out = answer(verb, args)
            if verb == "buffer":
                out["path"] = ""
                calls["n"] += 1
                if calls["n"] == 5:  # the reading after the redos
                    del out["text"]
            return out
        app.query = query
        oracle, found = self.check(app)
        self.assertEqual(found, [("undo", "2 undo(s) then 2 redo(s) changed the text of untitled (3 -> 0 chars)")])
        self.assertEqual(oracle.evidence["undo-after.txt"], b"")


class MismatchEvidenceTests(CleanBufferTests):
    def test_the_summary_in_full(self):
        path, _ = self.file("a.txt", b"0123456789" * 6 + b"tail-disk")
        oracle, _ = self.oracle([], content=[{"path": path, "contentHex": (b"0123456789" * 6 + b"tail-buffer").hex()},
                                             {"path": str(self.dir / "other.txt"), "contentHex": b"zz".hex()}])
        out = oracle._mismatch_evidence(path, ("bufsha", "disksha"))
        lines = out["mismatch-a.txt.txt"].decode().splitlines()
        self.assertEqual(lines[:6], [f"path: {path}", "buffer sha256: bufsha", "disk sha256:   disksha",
                                     "buffer 71 bytes, disk 69 bytes; first difference at byte 65",
                                     "buffer[65:+48]: b'buffer'", "disk[65:+48]:   b'disk'"])
        self.assertTrue(lines[6].startswith("disk mtime_ns "))
        self.assertTrue(out["mismatch-a.txt.txt"].endswith(b"\n") and not out["mismatch-a.txt.txt"].endswith(b"\n\n"))
        self.assertEqual(out["mismatch-a.txt.buffer"], b"0123456789" * 6 + b"tail-buffer")

    def test_forty_eight_bytes_from_where_they_part(self):
        path, _ = self.file("a.txt", b"x" + b"d" * 60)
        oracle, _ = self.oracle([], content=[{"path": path, "contentHex": (b"x" + b"b" * 60).hex()}])
        lines = oracle._mismatch_evidence(path, ("b", "d"))["mismatch-a.txt.txt"].decode().splitlines()
        self.assertEqual(lines[4], "buffer[1:+48]: b'" + "b" * 48 + "'")
        self.assertEqual(lines[5], "disk[1:+48]:   b'" + "d" * 48 + "'")

    def test_a_side_that_cannot_be_read_is_left_out(self):
        oracle, _ = self.oracle([], content=[])
        out = oracle._mismatch_evidence(str(self.dir / "gone.txt"), ("b", "d"))
        self.assertEqual(set(out), {"mismatch-gone.txt.txt"})
        self.assertEqual(out["mismatch-gone.txt.txt"].decode(),
                         f"path: {self.dir / 'gone.txt'}\nbuffer sha256: b\ndisk sha256:   d\n")
        path, _ = self.file("b.txt", b"disk")
        oracle, _ = self.oracle([], content=[{"path": path}])
        out = oracle._mismatch_evidence(path, ("b", "d"))
        self.assertEqual(set(out), {"mismatch-b.txt.disk", "mismatch-b.txt.txt"})
        self.assertEqual(len(out["mismatch-b.txt.txt"].decode().splitlines()), 3)

    def test_the_io_history_is_one_line_each(self):
        path, _ = self.file("a.txt", b"x")
        (self.dir / "microide-1.log").write_text(f"microide buffer-io: read path={path} x\n"
                                                 f"microide buffer-io: write path={path} y\n")
        oracle, _ = self.oracle([], content=[])
        history = oracle._mismatch_evidence(path, ("b", "d"))["mismatch-a.txt.io.txt"]
        self.assertEqual(history, (f"microide-1.log: microide buffer-io: read path={path} x\n"
                                   f"microide-1.log: microide buffer-io: write path={path} y\n").encode())


class UndoChurnWindowTests(unittest.TestCase):
    def oracle(self, actions):
        app = mock.Mock()
        app.project = "/w"
        app.actions = actions
        return monkey_oracles.UndoAlgebra(app, random.Random(0))

    def test_a_churn_row_from_the_grace_before_the_check_on_counts(self):
        started = 100.0
        since = started - monkey_oracles.CHURN_RELOAD_GRACE_S
        churned = self.oracle([{"churn": "a.txt", "t": since}])._churned_during_check
        self.assertTrue(churned("/w/a.txt", started), "a row at the edge of the grace counts")
        self.assertFalse(self.oracle([{"churn": "a.txt", "t": since - 0.01}])._churned_during_check("/w/a.txt", started))
        self.assertTrue(self.oracle([{"churn": "a.txt"}])._churned_during_check("/w/a.txt", started),
                        "a row with no time counts")
        self.assertFalse(self.oracle([{"churn": "b.txt", "t": started}])._churned_during_check("/w/a.txt", started))
        self.assertFalse(self.oracle([{"churn": "a.txt", "t": started}])._churned_during_check(None, started))

    def test_a_file_a_qa_plugin_writes_itself_counts_at_any_time(self):
        for name in monkey_oracles.PLUGIN_WRITTEN_FILES:
            self.assertTrue(self.oracle([])._churned_during_check(f"/w/{name}", 100.0), name)

    def test_an_external_step_on_the_file_or_a_git_step_counts_like_the_churn(self):
        started = 100.0

        def churned(row):
            return self.oracle([row])._churned_during_check("/w/a.txt", started)
        self.assertTrue(churned({"external": "append", "target": "a.txt", "t": started}))
        self.assertFalse(churned({"external": "append", "target": "b.txt", "t": started}), "another file's")
        self.assertTrue(churned({"external": "git-switch", "target": "b.txt", "t": started}),
                        "a git step may rewrite any file")
        self.assertFalse(churned({"external": "digit-switch", "target": "b.txt", "t": started}))
        self.assertFalse(churned({"external": "append", "target": "a.txt", "t": started - 60}), "long before")
        self.assertFalse(churned({"external": "", "target": "a.txt", "t": started}))
        self.assertFalse(churned({"target": "a.txt", "t": started}), "a row that is no outside step")
        self.assertFalse(churned({"line": "open a.txt", "t": started}))

    def test_only_the_last_sixty_four_rows_are_read(self):
        row = {"churn": "a.txt", "t": 100.0}
        self.assertTrue(self.oracle([row] + [{}] * 63)._churned_during_check("/w/a.txt", 100.0))
        self.assertFalse(self.oracle([row] + [{}] * 64)._churned_during_check("/w/a.txt", 100.0))


class _FakeClock:
    """time.monotonic and time.sleep for code that waits: a sleep moves the clock."""

    def __init__(self):
        self.now = 1000.0
        self.slept: list[float] = []

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.slept.append(seconds)
        self.now += seconds

    def patch(self):
        stack = contextlib.ExitStack()
        stack.enter_context(mock.patch.object(monkey_oracles.time, "monotonic", self.monotonic))
        stack.enter_context(mock.patch.object(monkey_oracles.time, "sleep", self.sleep))
        return stack


class RssTimelineEdgeTests(RssTimelineTests):
    def test_up_to_eighty_steps_are_all_kept(self):
        timeline = self.oracle([(i, i, 100) for i in range(50)]).rss_timeline(jumps=0)
        self.assertEqual(len(timeline.splitlines()), 51)

    def test_a_fall_back_to_the_first_steps_level_is_no_jump(self):
        timeline = self.oracle([(0, 0, 1000), (1, 0, 10), (2, 0, 20)]).rss_timeline(jumps=5, around=0)
        jumps = [line for line in timeline.splitlines() if line.startswith("+")]
        self.assertEqual(jumps, ["+10 kB between step 1 and step 2 (actions 0..0):"])

    def test_no_growth_is_no_jump_and_an_app_without_actions_has_none_to_list(self):
        oracle = monkey_oracles.ResourceOracle(mock.Mock(spec=[]))
        oracle.rss_steps = [(0, 0, 5), (1, 0, 5), (2, 0, 9)]
        jumps = [line for line in oracle.rss_timeline(jumps=5).splitlines() if line.startswith("+")]
        self.assertEqual(jumps, ["+4 kB between step 1 and step 2 (actions 0..0):"])

    def test_an_action_is_shown_as_written_and_cut_past_three_hundred(self):
        timeline = self.oracle([(0, 0, 1), (1, 1, 2)], [{"t": "\u00e9"}]).rss_timeline(jumps=1, around=0)
        self.assertIn('  {"t": "\u00e9"}\n', timeline)
        exactly = {"t": "x" * (300 - len('{"t": ""}'))}
        timeline = self.oracle([(0, 0, 1), (1, 1, 2)], [exactly]).rss_timeline(jumps=1, around=0)
        self.assertIn("  " + json.dumps(exactly) + "\n", timeline)
        over = {"t": "x" * (301 - len('{"t": ""}'))}
        timeline = self.oracle([(0, 0, 1), (1, 1, 2)], [over]).rss_timeline(jumps=1, around=0)
        self.assertIn("... (301 chars)", timeline)


class ResourceSampleEdgeTests(unittest.TestCase):
    app = ResourceOracleProcessTests.app

    def setUp(self):
        import subprocess
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))
        script = self.dir / "holder.py"
        script.write_text(
            "import subprocess, threading, time\n"
            "kids = [subprocess.Popen(['sleep', '30'])]\n"
            "t = threading.Thread(target=lambda: kids.append(subprocess.Popen(['sleep', '30'])))\n"
            "t.start(); t.join()\n"
            "worker = threading.Thread(target=lambda: time.sleep(30), daemon=True)\n"
            "worker.start()\n"
            "print('ready', flush=True)\n"
            "time.sleep(30)\n")
        self.proc = subprocess.Popen([sys.executable, str(script)], stdout=subprocess.PIPE,
                                     stderr=subprocess.DEVNULL, text=True)
        self.addCleanup(self.stop)
        self.assertEqual(self.proc.stdout.readline().strip(), "ready")

    def stop(self):
        import signal
        if self.proc.poll() is None:
            for task in Path(f"/proc/{self.proc.pid}/task").iterdir():
                for child in monkey_oracles._task_children(task):
                    with contextlib.suppress(OSError):
                        os.kill(int(child), signal.SIGKILL)
        self.proc.kill()
        self.proc.wait()

    def test_children_of_every_thread_and_the_status_fields(self):
        oracle = monkey_oracles.ResourceOracle(self.app())
        sample = oracle.sample()
        self.assertEqual(sample["children"], 2)
        status = Path(f"/proc/{self.proc.pid}/status").read_text()
        self.assertEqual(sample["threads"], int(status.split("Threads:")[1].split()[0]))
        self.assertGreater(sample["rss_kb"], 1000)

    def test_a_thread_that_exited_since_the_listing_has_no_children(self):
        gone = Path(tempfile.mkdtemp()) / "task" / "424242"
        self.assertEqual(monkey_oracles._task_children(gone), [])

    def test_a_status_without_the_fields_samples_nothing(self):
        oracle = monkey_oracles.ResourceOracle(self.app())
        real = Path.read_text

        def no_threads(path, *args, **kwargs):
            text = real(path, *args, **kwargs)
            return "\n".join(l for l in text.splitlines() if not l.startswith("Threads")) if path.name == "status" \
                else text
        with mock.patch.object(Path, "read_text", no_threads):
            self.assertIsNone(oracle.sample())


class CheckCleanFlowTests(CleanBufferTests):
    def test_the_documents_are_asked_once_and_judged_for_names_too(self):
        path, sha = self.file("a.txt", b"same\n")
        docs = [{"path": path, "sha256": sha, "dirty": False},
                {"path": "", "title": "Untitled-1", "sha256": "a", "project": "/p"},
                {"path": "", "title": "Untitled-1", "sha256": "b", "project": "/p"}]
        oracle, app = self.oracle(docs)
        found = self.check(oracle)
        self.assertEqual(found, ["2 different unsaved buffers are all titled Untitled-1"])
        documents = [c for c in app.query.call_args_list if c.args[0] == "documents"]
        self.assertEqual(len(documents), 1)
        self.assertIn("untitled-documents.json", oracle.evidence)

    def test_a_disagreement_is_read_again_three_times_a_gap_apart(self):
        path, _ = self.file("a.txt", b"disk\n")
        oracle, _ = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False}])
        slept = []
        with mock.patch.object(monkey_oracles.time, "sleep", slept.append), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            found = oracle.check_clean()
        self.assertEqual(slept, [0.6, 0.6, 0.6])
        self.assertEqual([kind for kind, _ in found], ["data"])
        self.assertEqual(oracle.untitled_evidence, {})
        oracle, _ = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False}])
        reads = []
        real = oracle.clean_mismatches

        def counted(docs):
            reads.append(1)
            return real(docs)
        with mock.patch.object(oracle, "clean_mismatches", side_effect=counted), \
                mock.patch.object(monkey_oracles.time, "sleep", lambda _s: None):
            oracle.check_clean(attempts=2)
        self.assertEqual(len(reads), 3, "one read, one more for two attempts, and one once the app reads no file")


class LspAnswersTests(unittest.TestCase):
    def oracle(self, answers):
        app = mock.Mock()
        it = iter(answers)

        def query(verb, args=None):
            self.assertEqual(verb, "status")
            answer = next(it)
            if isinstance(answer, Exception):
                raise answer
            return answer
        app.query.side_effect = query
        return monkey_oracles.UndoAlgebra(app, random.Random(0))

    def test_it_waits_while_requests_are_in_flight(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": 2}, {"lspRequestsInFlight": 1}, {"lspRequestsInFlight": 0}])
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertTrue(oracle._lsp_answers_landed())
        self.assertEqual(clock.slept, [0.02, 0.02])

    def test_a_binary_without_the_field_reads_as_none_in_flight(self):
        with _FakeClock().patch():
            self.assertTrue(self.oracle([{}])._lsp_answers_landed())
            self.assertTrue(self.oracle([{"lspRequestsInFlight": None}])._lsp_answers_landed())

    def test_requests_still_in_flight_at_the_deadline_or_no_answer_is_no(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": 1}] * 1000)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            self.assertFalse(oracle._lsp_answers_landed())
        self.assertAlmostEqual(sum(clock.slept), monkey_oracles.LSP_ANSWER_WAIT_S * 2.0, delta=0.03)
        with _FakeClock().patch():
            self.assertFalse(self.oracle([monkey_oracles.q.QaFailure("busy")])._lsp_answers_landed())


class RequestsSettleTests(unittest.TestCase):
    def oracle(self, answers, make=monkey_oracles.lsp_settle, field="lspRequestsInFlight"):
        app = mock.Mock()
        it = iter(answers)

        def query(verb, args=None):
            self.assertEqual(verb, "status")
            answer = next(it)
            if isinstance(answer, Exception):
                raise answer
            return answer
        app.query.side_effect = query
        return make(app)

    def test_requests_that_end_before_the_deadline_are_no_finding(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": 3}, {"lspRequestsInFlight": 1}, {"lspRequestsInFlight": 0}])
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertEqual(oracle.check(), [])
        self.assertEqual(clock.slept, [0.02, 0.02])

    def test_a_request_still_counted_at_the_deadline_is_a_finding(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": 2}] * 2000)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 3.0):
            found = oracle.check()
        self.assertEqual(found, [("lsp-settle", "2 language-server request(s) still in flight 10 s after the "
                                                "chaos server's last reply was due")])
        self.assertAlmostEqual(sum(clock.slept), monkey_oracles.SETTLE_S * 3.0, delta=0.03)

    def test_the_debug_adapter_form_reads_its_own_count(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": 0, "dapRequestsInFlight": 1}] * 2000,
                             make=monkey_oracles.dap_settle)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            found = oracle.check()
        self.assertEqual(found, [("dap-settle", "1 debug-adapter request(s) still in flight 10 s after the "
                                                "chaos server's last reply was due")])
        with _FakeClock().patch():
            self.assertEqual(self.oracle([{"lspRequestsInFlight": 4, "dapRequestsInFlight": 0}],
                                         make=monkey_oracles.dap_settle).check(), [])

    def test_a_real_servers_slow_answers_are_not_judged(self):
        clock = _FakeClock()
        stuck = {"lspRequestsInFlight": 3, "lspPendingByServer": {"c": 5, "qachaos": 0}}
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertEqual(self.oracle([stuck]).check(), [])
        self.assertEqual(clock.slept, [])

    def test_the_chaos_servers_own_requests_are_judged(self):
        clock = _FakeClock()
        held = {"lspRequestsInFlight": 4, "lspPendingByServer": {"c": 3, "qachaos": 1}}
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            found = self.oracle([held] * 2000).check()
        self.assertEqual(found, [("lsp-settle", "1 language-server request(s) still in flight 10 s after the "
                                                "chaos server's last reply was due")])

    def test_a_request_begun_that_no_server_holds_is_a_dropped_answer(self):
        clock = _FakeClock()
        dropped = {"lspRequestsInFlight": 3, "lspPendingByServer": {"c": 1, "qachaos": 0, "retiring": 1}}
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            found = self.oracle([dropped] * 2000).check()
        self.assertEqual(found, [("lsp-settle", "the host counts 1 language-server request(s) in flight that "
                                                "no server holds, 10 s on")])
        settles = [dropped, {"lspRequestsInFlight": 2, "lspPendingByServer": {"c": 2}}]
        with _FakeClock().patch():
            self.assertEqual(self.oracle(settles).check(), [])

    def test_the_debug_adapter_form_judges_the_chaos_adapter_alone(self):
        with _FakeClock().patch():
            gdb_busy = {"dapRequestsInFlight": 2, "dapPendingByAdapter": {"gdb": 2, "qachaos": 0}}
            self.assertEqual(self.oracle([gdb_busy], make=monkey_oracles.dap_settle).check(), [])
            chaos = {"dapRequestsInFlight": 1, "dapPendingByAdapter": {"qachaos": 1}, "lspRequestsInFlight": 7}
            self.assertEqual(self.oracle([chaos] * 2000, make=monkey_oracles.dap_settle).check(),
                             [("dap-settle", "1 debug-adapter request(s) still in flight 10 s after the "
                                             "chaos server's last reply was due")])

    @staticmethod
    def adapter_status(held, oldest_ms):
        return {"dapRequestsInFlight": held, "dapPendingByAdapter": {"qachaos": held},
                "dapOldestPendingMs": {"qachaos": oldest_ms} if held else {}}

    def test_requests_that_follow_one_another_past_the_wait_are_no_finding(self):
        following = [self.adapter_status(1, age_ms) for _ in range(8) for age_ms in range(0, 2000, 20)]
        self.assertGreater(len(following) * 0.02, monkey_oracles.SETTLE_S)
        clock = _FakeClock()
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertEqual(self.oracle(following + [self.adapter_status(0, 0)],
                                         make=monkey_oracles.dap_settle).check(), [])
        self.assertAlmostEqual(sum(clock.slept), len(following) * 0.02, delta=0.03)

    def test_a_request_that_only_grows_older_is_a_finding(self):
        clock = _FakeClock()
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            found = self.oracle([self.adapter_status(1, 20 * n) for n in range(2000)],
                                make=monkey_oracles.dap_settle).check()
        self.assertEqual([rule for rule, _ in found], ["dap-settle"])
        self.assertAlmostEqual(sum(clock.slept), monkey_oracles.SETTLE_S, delta=0.03)

    def test_requests_that_never_stop_following_one_another_are_a_finding(self):
        clock = _FakeClock()
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            found = self.oracle([self.adapter_status(1, 20 * (n % 50)) for n in range(9000)],
                                make=monkey_oracles.dap_settle).check()
        self.assertEqual([rule for rule, _ in found], ["dap-settle"])
        self.assertAlmostEqual(sum(clock.slept), monkey_oracles.SETTLE_CHAIN_S, delta=0.03)

    def seconds_to_a_finding(self, statuses, slow):
        clock = _FakeClock()
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            found = self.oracle(statuses, make=monkey_oracles.dap_settle).check()
        self.assertEqual([rule for rule, _ in found], ["dap-settle"])
        return sum(clock.slept)

    def test_a_request_whose_age_stands_still_does_not_begin_the_wait_again(self):
        waited = self.seconds_to_a_finding([self.adapter_status(1, 700)] * 9000, slow=1.0)
        self.assertAlmostEqual(waited, monkey_oracles.SETTLE_S, delta=0.03)

    def test_every_wait_is_stretched_for_a_slow_app(self):
        follows_once = [self.adapter_status(1, 900)] * 50 + [self.adapter_status(1, 0)] * 9000
        self.assertAlmostEqual(self.seconds_to_a_finding(follows_once, slow=3.0),
                               1.0 + monkey_oracles.SETTLE_S * 3.0, delta=0.03)
        never_stops = [self.adapter_status(1, 20 * (n % 50)) for n in range(9000)]
        self.assertAlmostEqual(self.seconds_to_a_finding(never_stops, slow=0.5),
                               monkey_oracles.SETTLE_CHAIN_S * 0.5, delta=0.03)

    def test_the_age_of_no_request_is_nothing(self):
        oracle = monkey_oracles.dap_settle(mock.Mock())
        self.assertEqual(oracle._oldest_ms({"dapOldestPendingMs": {"qachaos": 40, "gdb": 900}}), 40)
        self.assertEqual(oracle._oldest_ms({"dapOldestPendingMs": {"gdb": 900}}), 0)
        self.assertEqual(oracle._oldest_ms({"dapOldestPendingMs": None}), 0)

    def test_the_wait_is_the_longest_chaos_reply_and_a_margin(self):
        self.assertEqual(monkey_oracles.CHAOS_LONGEST_S, 2.0)
        self.assertEqual(monkey_oracles.SETTLE_S, 10.0)

    def test_an_app_that_does_not_answer_is_not_this_oracles_finding(self):
        with _FakeClock().patch():
            self.assertEqual(self.oracle([monkey_oracles.q.QaFailure("busy")]).check(), [])

    def test_a_count_that_went_below_zero_never_settles(self):
        clock = _FakeClock()
        oracle = self.oracle([{"lspRequestsInFlight": -1}] * 2000)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            self.assertEqual(oracle.check()[0][0], "lsp-settle")


class LoggedHistoryTests(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(self.dir, ignore_errors=True))

    def test_every_log_oldest_first_unreadable_ones_passed_over(self):
        newer = self.dir / "microide-1.log"
        older = self.dir / "microide-2.log"
        locked = self.dir / "microide-3.log"
        newer.write_bytes(b"P path=/a x new\n")
        older.write_bytes(b"P path=/a \xff old\nP path=/b no\nQ path=/a no\n")
        locked.write_text("P path=/a locked\n")
        os.utime(older, (1, 1))
        os.utime(locked, (2, 2))
        os.utime(newer, (3, 3))
        locked.chmod(0)
        self.addCleanup(locked.chmod, 0o600)
        (self.dir / "other.log").write_text("P path=/a other\n")
        app = mock.Mock(work=self.dir)
        self.assertEqual(monkey_oracles._logged_history(app, "P", "/a"),
                         ["microide-2.log: P path=/a \ufffd old", "microide-1.log: P path=/a x new"])
        self.assertEqual(monkey_oracles._logged_history(app, "P", "/a", keep=1), ["microide-1.log: P path=/a x new"])
        self.assertEqual(monkey_oracles._logged_history(mock.Mock(spec=[]), "P", "/a"), [])


class DefaultLimitTests(unittest.TestCase):
    def test_the_timeline_shows_five_jumps_with_three_actions_before_each(self):
        app = mock.Mock()
        app.actions = [{"a": i} for i in range(40)]
        oracle = monkey_oracles.ResourceOracle(app)
        oracle.rss_steps = [(i, 4 * i, 100 * i * i) for i in range(10)]
        timeline = oracle.rss_timeline()
        jumps = [line for line in timeline.splitlines() if line.startswith("+")]
        self.assertEqual(len(jumps), 5)
        self.assertEqual(jumps[0], "+1700 kB between step 8 and step 9 (actions 32..36):")
        block = timeline.split(jumps[0], 1)[1].split("\n+", 1)[0]
        self.assertEqual([json.loads(line) for line in block.strip().splitlines()],
                         [{"a": i} for i in range(29, 36)])

    def test_the_history_keeps_the_last_two_hundred_lines(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "microide-1.log").write_text("".join(f"P path=/a n{i}\n" for i in range(201)))
        history = monkey_oracles._logged_history(mock.Mock(work=directory), "P", "/a")
        self.assertEqual(len(history), 200)
        self.assertTrue(history[0].endswith(" n1"))


class FreshOracleTests(unittest.TestCase):
    def test_every_oracle_starts_with_no_evidence_and_nothing_reported(self):
        app = mock.Mock()
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            liveness = monkey_oracles.Liveness(app)
            frames = monkey_oracles.FrameLatency(app)
        self.assertEqual(liveness.budget, 5.0)
        self.assertEqual(frames.budget_ms, 1000.0)
        data = monkey_oracles.DataOracle(app)
        self.assertEqual((data.evidence, data.untitled_evidence, data.saved_file_before), ({}, {}, None))
        for oracle in (liveness, frames, monkey_oracles.UndoAlgebra(app, random.Random(0)),
                       monkey_oracles.ResourceOracle(app), monkey_oracles.InvariantOracle(app),
                       monkey_oracles.StructuralDiffOracle(app),
                       monkey_oracles.RemoteConvergence(app, Path("/m"), Path("/h"), "x")):
            self.assertEqual(oracle.evidence, {}, type(oracle).__name__)
        self.assertIsNone(monkey_oracles.RemoteConvergence(app, Path("/m"), Path("/h"), "x").end_by)
        self.assertIs(monkey_oracles.InvariantOracle(app).unavailable, False)
        self.assertIs(monkey_oracles.IdleOracle(app).reported, False)
        self.assertIsNone(monkey_oracles.ResourceOracle(app).rss_pid)


class TerminalOriginsOrderTests(unittest.TestCase):
    def test_a_frame_before_any_start_is_ignored(self):
        self.assertEqual(monkey_oracles.terminal_origins("  #0 stray\n", {1}),
                         "1 alive child(ren) with no traced start: 1\n")

    def test_every_start_is_read_and_a_restart_is_not_stopped(self):
        log = ("microide terminal-life: start pid=1\n  #0 a\n"
               "microide terminal-life: stop pid=1\n"
               "microide terminal-life: start pid=1\n  #0 a\n"
               "microide terminal-life: start pid=2\n  #0 a\n")
        self.assertEqual(monkey_oracles.terminal_origins(log, {1, 2}),
                         "2 alive shell(s) started here: 1 (never stopped) 2 (never stopped)\n  #0 a\n")

    def test_the_most_shared_stack_comes_first(self):
        log = ("microide terminal-life: start pid=1\n  #0 a\n"
               "microide terminal-life: start pid=2\n  #0 b\n"
               "microide terminal-life: start pid=3\n  #0 b\n")
        self.assertTrue(monkey_oracles.terminal_origins(log, {1, 2, 3}).startswith("2 alive shell(s)"))

    def test_the_symbolized_stack_keeps_its_indent(self):
        with mock.patch.object(monkey_oracles.q, "symbolize_backtrace", return_value="  frame\n\n"):
            text = monkey_oracles.terminal_origins("microide terminal-life: start pid=1\n  #0 a\n", {1}, Path("/b"))
        self.assertEqual(text.splitlines()[1], "  frame")

    def test_at_most_twenty_unknown_children(self):
        text = monkey_oracles.terminal_origins("", set(range(1, 22)))
        self.assertEqual(text, "21 alive child(ren) with no traced start: " + " ".join(map(str, range(1, 21))) + "\n")


class MergeResultBesideTests(unittest.TestCase):
    RESULT = {"path": "/p/m.cpp", "project": "/p", "surface": "merge", "dirty": True}

    def test_only_another_surfaces_dirty_buffer_of_the_same_file_counts(self):
        beside = monkey_oracles._result_beside_its_files_buffer
        own = {"path": "/p/m.cpp", "project": "/p", "surface": "compare", "dirty": True}
        self.assertTrue(beside(self.RESULT, [self.RESULT, own]))
        self.assertFalse(beside(self.RESULT, [self.RESULT, {**own, "surface": "merge"}]))
        self.assertFalse(beside(self.RESULT, [self.RESULT, {**own, "dirty": False}]))
        self.assertFalse(beside(self.RESULT, [self.RESULT, {**own, "path": "/p/other.cpp"}]))
        self.assertFalse(beside({**self.RESULT, "surface": "editor"}, [own]))
        self.assertTrue(beside(self.RESULT, [{k: v for k, v in own.items() if k != "surface"}]))


class DataOracleSmallTests(unittest.TestCase):
    def app(self, answers):
        app = mock.Mock()
        app.asked = []

        def query(verb, args=None):
            app.asked.append((verb, args))
            answer = answers[verb]
            if isinstance(answer, Exception):
                raise answer
            return answer(args) if callable(answer) else answer
        app.query.side_effect = query
        return app

    def test_documents_are_the_active_projects_unless_every_one_is_asked(self):
        app = self.app({"documents": [{"path": "a"}]})
        oracle = monkey_oracles.DataOracle(app)
        oracle.documents()
        oracle.documents(all_projects=True)
        self.assertEqual(app.asked, [("documents", None), ("documents", {"all": True})])
        self.assertEqual(monkey_oracles.DataOracle(self.app({"documents": {"not": "a list"}})).documents(), [])

    def test_a_clean_mismatch_after_a_dirty_buffer_and_one_without_a_sha(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "a.txt").write_text("disk")
        disk = hashlib.sha256(b"disk").hexdigest()
        oracle = monkey_oracles.DataOracle(mock.Mock())
        found = oracle.clean_mismatches([{"path": str(directory / "a.txt"), "dirty": True},
                                         {"path": str(directory / "a.txt"), "dirty": False}])
        self.assertEqual(found, {str(directory / "a.txt"): ("", disk)})

    def test_the_buffer_io_history_keeps_two_hundred(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "microide-1.log").write_text(
            "".join(f"microide buffer-io: read path=/a n{i}\n" for i in range(201)))
        history = monkey_oracles.DataOracle(mock.Mock(work=directory))._buffer_io_history("/a")
        self.assertEqual(len(history), 200)

    def test_an_answer_with_no_sites_knows_none(self):
        oracle = monkey_oracles.DataOracle(self.app({"crash-points": {"installed": True}}))
        self.assertEqual(oracle.crash_points(), [])

    def test_the_least_tried_weighting_is_one_over_one_plus_tries(self):
        oracle = monkey_oracles.DataOracle(self.app({"crash-points": {"installed": True, "sites": [
            {"site": "s", "files": {"a": 1, "b": 1}}]}, "buffer": {}}))
        rng = mock.Mock()
        rng.choices.return_value = [("s", "a")]
        oracle.choose_point(rng, tried=lambda key: 3 if key == "s@a" else 0)
        self.assertEqual(rng.choices.call_args.kwargs["weights"], [0.25, 1.0])
        oracle.choose_point(rng)
        self.assertEqual(rng.choices.call_args.kwargs["weights"], [1.0, 1.0])

    def test_the_active_projects_documents(self):
        docs = [{"path": "a", "project": "/p"}, {"path": "b", "project": "/q"}, {"path": "c"}]
        oracle = monkey_oracles.DataOracle(self.app({"status": {"projectRoot": "/p"}}))
        self.assertEqual([d["path"] for d in oracle._of_active_project(docs)], ["a", "c"])
        oracle = monkey_oracles.DataOracle(self.app({"status": {}}))
        self.assertEqual(oracle._of_active_project(docs), docs)
        oracle = monkey_oracles.DataOracle(self.app({"status": RuntimeError("busy")}))
        self.assertEqual(oracle._of_active_project(docs), docs)

    def test_settings_that_are_not_a_list_say_no_mode(self):
        oracle = monkey_oracles.DataOracle(self.app({"settings": {"editor.autosave": "on"}}))
        self.assertIsNone(oracle._autosave_mode())

    def test_a_lap_only_for_an_owed_project_that_has_not_loaded(self):
        projects = [{"root": "/p", "loaded": True, "active": True}, {"root": "/q", "loaded": False}]
        app = self.app({"projects": projects, "settings": [{"id": "editor.autosave", "value": "off"}]})
        oracle = monkey_oracles.DataOracle(app)
        self.assertIsNone(oracle._load_restored_projects([{"project": "/p", "dirty": True}]))
        app.send_line.assert_not_called()

    def test_a_lap_with_no_active_project_still_goes_round(self):
        projects = [{"root": "/p", "loaded": True}, {"root": "/q", "loaded": False}]
        app = self.app({"projects": projects, "settings": [{"id": "editor.autosave", "value": "on_focus_change"}]})
        oracle = monkey_oracles.DataOracle(app)
        self.assertEqual(oracle._load_restored_projects([{"project": "/q", "dirty": True}]), set())
        self.assertEqual(app.send_line.call_count, 2)

    def test_the_restore_is_waited_for_on_the_clock(self):
        clock = _FakeClock()
        answers = iter([[], [], [{"path": "a", "project": "/p"}]])
        app = self.app({"documents": lambda args: (self.assertEqual(args, {"all": True}), next(answers))[1]})
        oracle = monkey_oracles.DataOracle(app)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            after = oracle._wait_restored([{"path": "a", "project": "/p"}])
        self.assertEqual(after, [{"path": "a", "project": "/p"}])
        self.assertEqual(clock.slept, [0.2, 0.2])
        clock = _FakeClock()
        app = self.app({"documents": []})
        with clock.patch(), mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            monkey_oracles.DataOracle(app)._wait_restored([{"path": "a"}])
        self.assertAlmostEqual(sum(clock.slept), 20.0, delta=0.3)

    def test_the_staged_answer_is_waited_for_on_the_clock(self):
        clock = _FakeClock()
        answers = iter([{"staged": False}, {"staged": False}, {"staged": True}])
        oracle = monkey_oracles.DataOracle(self.app({"persistence": lambda args: next(answers)}))
        with clock.patch():
            self.assertTrue(oracle.wait_staged(5.0))
        self.assertEqual(clock.slept, [0.1, 0.1])
        clock = _FakeClock()
        oracle = monkey_oracles.DataOracle(self.app({"persistence": {"staged": False}}))
        with clock.patch():
            self.assertFalse(oracle.wait_staged(1.0))
        self.assertAlmostEqual(sum(clock.slept), 1.0, delta=0.15)

    def test_the_staged_wait_counts_the_main_threads_computing_at_release_speed(self):
        # Soak 5fae008f5eb2 (sighting 20261129-005505, default build): the main
        # thread computed 13.9 s of the wait, the flush could not run, and a
        # slow unoptimised build was filed as a flush that never staged.
        clock = _FakeClock()
        start = clock.now
        app = self.app({"persistence": {"staged": False}})
        app._main_thread_sched = lambda: (clock.now - start, 0.0)
        with clock.patch(), mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            self.assertFalse(monkey_oracles.DataOracle(app).wait_staged(1.0))
        self.assertAlmostEqual(sum(clock.slept), 5.0, delta=0.3)

    def test_a_churn_or_an_external_step_among_the_last_twenty_rows(self):
        app = mock.Mock(project="/w")
        oracle = monkey_oracles.DataOracle(app)
        app.actions = [{"churn": "a.txt"}] + [{}] * 19
        self.assertTrue(oracle._churned("/w/a.txt"))
        app.actions = [{"churn": "a.txt"}] + [{}] * 20
        self.assertFalse(oracle._churned("/w/a.txt"))
        app.actions = [{"churn": "b.txt"}]
        self.assertFalse(oracle._churned("/w/a.txt"))
        app.actions = [{"external": "git-checkout"}]
        self.assertTrue(oracle._churned("/w/a.txt"))

    def test_a_path_relative_to_the_project(self):
        relative = monkey_oracles._project_relative
        self.assertEqual(relative(mock.Mock(project="/w"), "/w/a/b.txt"), "a/b.txt")
        self.assertEqual(relative(mock.Mock(project="/w"), "/wx/a.txt"), "/wx/a.txt")
        self.assertEqual(relative(mock.Mock(project=None), "/w/a.txt"), "/w/a.txt")


class ResourceSmallTests(unittest.TestCase):
    def test_a_step_whose_status_cannot_be_read_or_parsed_notes_nothing(self):
        app = mock.Mock()
        app.proc.poll.return_value = None
        app.actions = []
        oracle = monkey_oracles.ResourceOracle(app)
        app.pid = 2 ** 22 + 12345
        oracle.note_step(1)
        app.pid = os.getpid()
        for status in ("VmRSS: abc kB\n", "VmRSS:\n"):
            with mock.patch.object(Path, "read_text", return_value=status):
                oracle.note_step(2)
        self.assertEqual(oracle.rss_steps, [])

    def test_threads_are_counted_by_name(self):
        import ctypes
        import threading
        stop = threading.Event()
        named = threading.Barrier(3)

        def named_wait():
            ctypes.CDLL(None, use_errno=True).prctl(15, b"qa-same", 0, 0, 0)
            named.wait()
            stop.wait()
        threads = [threading.Thread(target=named_wait) for _ in range(2)]
        for thread in threads:
            thread.start()
        named.wait(timeout=10)
        try:
            names = monkey_oracles.ResourceOracle._thread_names(os.getpid())
        finally:
            stop.set()
            for thread in threads:
                thread.join()
        self.assertEqual(names["qa-same"], 2)
        real = Path.read_text

        def flaky(path, *args, **kwargs):
            if path.name == "comm":
                raise FileNotFoundError(path)
            return real(path, *args, **kwargs)
        with mock.patch.object(Path, "read_text", flaky):
            self.assertEqual(monkey_oracles.ResourceOracle._thread_names(os.getpid()), collections.Counter())

    def test_terminal_panes_are_asked_of_the_terminals_query(self):
        app = mock.Mock()
        app.query.side_effect = lambda verb, args=None: {"tabs": [{"panes": [1]}]} if verb == "terminals" else {}
        self.assertEqual(monkey_oracles.ResourceOracle(app)._terminal_panes(), 1)
        app.query.side_effect = lambda verb, args=None: {}
        self.assertEqual(monkey_oracles.ResourceOracle(app)._terminal_panes(), 0)


class SmallHelperTests(unittest.TestCase):
    def test_a_line_that_merely_starts_and_ends_with_the_same_letter_is_no_quote(self):
        self.assertEqual(monkey_oracles.latency_subject("XcmdX"), "XcmdX")
        self.assertEqual(monkey_oracles.latency_subject("'\\x41bc d'"), "the Abc command", "escapes are read")

    def test_caret_reports_keep_only_their_own_frames(self):
        log = "  #9 stray\nmicroide caret-bounds: r1\n  #1 a\nother\n  #2 not-r1\nmicroide caret-bounds: r2\n  #1 b\n"
        self.assertEqual(monkey_oracles.caret_bounds_reports(log),
                         "microide caret-bounds: r1\n  #1 a\nmicroide caret-bounds: r2\n  #1 b\n")
        blocks = []
        with mock.patch.object(monkey_oracles.q, "symbolize_backtrace",
                               side_effect=lambda block, binary: blocks.append(block) or "S\n"):
            text = monkey_oracles.caret_bounds_reports(log, Path("/b"))
        self.assertEqual(text, "S\nS\n")
        self.assertEqual(blocks, ["microide caret-bounds: r1\na", "microide caret-bounds: r2\nb"])

    def test_the_main_thread_sample_is_its_wait_channel_and_syscall(self):
        app = mock.Mock(pid=os.getpid())
        wchan = Path(f"/proc/{os.getpid()}/task/{os.getpid()}/wchan")
        sample = monkey_oracles.IdleOracle(app)._sample_main_thread()
        self.assertEqual(len(sample.split(" ")), 2)
        if wchan.exists() and wchan.read_text().strip() and wchan.read_text().strip() != "0":
            self.assertNotIn("?", sample)
        read = []
        answers = iter(["sleep_wait\n", "7 0x3 0x4\n"])

        def reading(path, *args, **kwargs):
            read.append(path.name)
            return next(answers)
        with mock.patch.object(Path, "read_text", reading):
            self.assertEqual(monkey_oracles.IdleOracle(app)._sample_main_thread(), "sleep_wait 7")
        self.assertEqual(read, ["wchan", "syscall"])
        with mock.patch.object(Path, "read_text", side_effect=["", "7\n"]):
            self.assertEqual(monkey_oracles.IdleOracle(app)._sample_main_thread(), "- 7")


class RemoteSideEvidenceDetailTests(RemoteConvergenceTests):
    def test_each_side_is_cut_at_a_mebibyte_and_stamped(self):
        (self.host / "big.bin").write_bytes(b"h" * ((1 << 20) + 5))
        oracle = monkey_oracles.RemoteConvergence(mock.Mock(work=None), self.mirror, self.host, "x")
        out = oracle._side_evidence("big.bin")
        self.assertEqual(len(out["diff-big.bin.host"]), 1 << 20)
        stamps = out["diff-big.bin.txt"].decode().splitlines()
        self.assertTrue(stamps[0].startswith(f"host: {(1 << 20) + 5} bytes, mtime_ns "))
        self.assertEqual(stamps[1], "mirror: No such file or directory")
        self.assertTrue(out["diff-big.bin.txt"].endswith(b"\n") and not out["diff-big.bin.txt"].endswith(b"\n\n"))

    def test_no_project_root_is_another_project_in_front(self):
        app = mock.Mock()
        app.query.return_value = {"remote": {"state": "ready"}}
        oracle = monkey_oracles.RemoteConvergence(app, self.mirror, self.host, "x")
        self.assertEqual(oracle._remote(), {"elsewhere": True})
        app.query.return_value = {"projectRoot": str(self.mirror)}
        self.assertEqual(oracle._remote(), {})


class LastGapTests(unittest.TestCase):
    def test_an_unrelated_line_between_two_starts_does_not_end_the_reading(self):
        log = ("microide terminal-life: start pid=1\n  #0 a\nsomething else\n"
               "microide terminal-life: start pid=2\n  #0 a\n")
        self.assertEqual(monkey_oracles.terminal_origins(log, {1, 2}),
                         "2 alive shell(s) started here: 1 (never stopped) 2 (never stopped)\n  #0 a\n")

    def test_the_buffer_io_history_passes_its_limit_on(self):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        (directory / "microide-1.log").write_text(
            "".join(f"microide buffer-io: read path=/a n{i}\n" for i in range(3)))
        history = monkey_oracles.DataOracle(mock.Mock(work=directory))._buffer_io_history("/a", keep=1)
        self.assertEqual(history, ["microide-1.log: microide buffer-io: read path=/a n2"])


class ResourceEvidenceDetailTests(unittest.TestCase):
    def test_the_memory_views_are_the_memory_query_sorted_and_indented(self):
        app = mock.Mock()
        app.query.return_value = {"totals": {"textBytes": 2, "diff": 1}, "views": []}
        self.assertEqual(monkey_oracles.ResourceOracle(app)._memory_views(),
                         '{\n "totals": {\n  "diff": 1,\n  "textBytes": 2\n },\n "views": []\n}')
        app.query.assert_called_once_with("memory")
        app.query.side_effect = RuntimeError("busy")
        self.assertEqual(monkey_oracles.ResourceOracle(app)._memory_views(), '{"error": "busy"}')

    def test_only_a_mapping_no_file_backs_is_an_anonymous_region(self):
        regions = monkey_oracles.ResourceOracle.anonymous_regions
        self.assertEqual(regions("Rss:                  5 kB\n"), [], "a figure before any mapping is no region's")
        self.assertEqual(regions("7f00-7f10 rwxp 00000000 00:00 0\nRss: 7 kB\n"), [(7, 0x7f00, 0x7f10, "")],
                         "a mapping is known by its address range, whatever its permissions")
        self.assertEqual(regions("7f00-7f10 r--p 00000000 08:01 9 /usr/lib/libc.so\nRss: 7 kB\n"
                                 "a-b rw-p\nRss: 9 kB\nSome-Field: 1 2 3 4\nRss: 3 kB\n"), [],
                         "a short line or a field with a dash in its name starts no mapping")
        self.assertEqual(regions("10-20 rw-p 00000000 00:00 0 [heap]\nRss: 4 kB\n30-40 rw-p 0 00:00 0\nRss: 6 kB\n"
                                 "50-60 rw-p 0 00:00 0 [stack]\nRss: 8 kB\n", most=2),
                         [(6, 0x30, 0x40, ""), (4, 0x10, 0x20, "[heap]")])


class SettleCountTests(unittest.TestCase):
    def test_nothing_begun_is_nothing_dropped(self):
        settle = monkey_oracles.lsp_settle(mock.Mock())
        self.assertEqual(settle._unsettled({"lspPendingByServer": {"c": 0, "qachaos": 0}}), (0, 0))
        self.assertEqual(settle._unsettled({settle.begun_field: 0, "lspPendingByServer": {"c": 0}}), (0, 0))
        self.assertEqual(settle._unsettled({settle.begun_field: 3, "lspPendingByServer": {"c": 1, "qachaos": 1}}),
                         (1, 1))


class StagingWaitEdgeTests(unittest.TestCase):
    def oracle(self, sched=None):
        app = mock.Mock(spec=["query"])
        app.query.return_value = {"staged": False, "armed": True}
        if sched is not None:
            app._main_thread_sched = sched
        return monkey_oracles.DataOracle(app)

    def waited(self, oracle, limit_s=1.0):
        clock = _FakeClock()
        with clock.patch(), mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            self.assertFalse(oracle.wait_staged(limit_s))
        return clock

    def test_a_new_oracle_has_no_staging_answer_and_keeps_the_last_one(self):
        oracle = self.oracle()
        self.assertEqual(oracle.last_staging, {})
        self.waited(oracle)
        self.assertEqual(oracle.last_staging, {"staged": False, "armed": True})

    def test_a_wait_with_no_cpu_reading_counts_whole(self):
        self.assertAlmostEqual(sum(self.waited(self.oracle()).slept), 1.0, delta=0.15)
        readings = iter([None] + [(float(n), 0.0) for n in range(1, 100)])
        self.assertAlmostEqual(sum(self.waited(self.oracle(lambda: next(readings))).slept), 1.0, delta=0.15,
                               msg="no reading before the wait: nothing of it is known to be computing")

    def test_only_the_part_spent_computing_is_judged_at_release_speed(self):
        clock = _FakeClock()
        oracle = self.oracle(lambda: (100.0 + (clock.now - 1000.0) / 2, 0.0))
        with clock.patch(), mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            self.assertFalse(oracle.wait_staged(1.0))
        self.assertAlmostEqual(sum(clock.slept), 1.0 / 0.6, delta=0.15,
                               msg="half the wait computing: each second counts 0.5 + 0.5 / 5")

    def test_the_limit_itself_ends_the_wait(self):
        self.assertEqual(self.waited(self.oracle(), limit_s=0.0).slept, [])


class CleanBufferStillReadingTests(CleanBufferTests):
    def test_a_disagreement_while_a_read_outlasts_the_wait_is_not_judged(self):
        path, _ = self.file("a.txt", b"disk text\n")
        oracle, app = self.oracle([{"path": path, "sha256": "f" * 64, "dirty": False}])
        answer = app.query.side_effect
        app.query.side_effect = lambda verb, args=None: (
            {"fileReadsInFlight": 1} if verb == "persistence" else answer(verb, args))
        with mock.patch.object(monkey_oracles, "FILE_READ_WAIT_S", 0.0):
            self.assertEqual(self.check(oracle), [])
        self.assertEqual(oracle.evidence, {})


class LivenessFlushTests(LivenessTests):
    FLUSH = "#3 +0x3\n#4 ExecuteControlCommand\n"

    def test_an_answer_blocked_in_the_channels_flush_is_counted_each_time(self):
        app = self.app(seconds=4.0, sched=(0.5, 0.5), stall=self.FLUSH)
        oracle = self.oracle(app)
        self.assertEqual(oracle.check(), [])
        app.slowest_answer, app.slowest_sched, app.slowest_stall = ("query 'ui'", 4.0), (0.5, 0.5), self.FLUSH
        self.assertEqual(oracle.check(), [])
        self.assertEqual(oracle.starved, 2)

    def test_as_long_blocked_as_run_is_not_the_channels_flush(self):
        oracle = self.oracle(self.app(seconds=3.0, sched=(1.0, 1.0), stall=self.FLUSH))
        self.assertEqual(len(oracle.check()), 1)
        self.assertEqual(oracle.starved, 0)

    def test_the_account_keeps_the_schedule_beside_the_release_speed(self):
        oracle = self.oracle(self.app(seconds=20.0, sched=(10.0, 1.0)))
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", 5.0):
            self.assertEqual(len(oracle.check()), 1)
        account = oracle.evidence["latency.txt"].decode()
        self.assertIn("main thread over 20.00s", account)
        self.assertIn("10.00s of it computing, counted as 2.00s", account)


class FrameLatencyScheduleTests(unittest.TestCase):
    """FrameLatency._sched_since_last_check: what each thread waited for a CPU
    between two checks, from readings that may be missing on either side."""

    def windows(self, main, helpers):
        app = FrameLatencyTest.FakeApp()
        main, helpers = iter(main), iter(helpers)
        app._main_thread_sched = lambda: next(main)
        app._helper_threads_queued = lambda: next(helpers)
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        clock = _FakeClock()
        out = []
        with clock.patch():
            for _ in range(2):
                out.append(oracle._sched_since_last_check())
                clock.sleep(4.0)
        self.assertEqual(out[0], (None, None), "the first check has no window before it")
        return out[1]

    def test_the_window_is_what_was_queued_since_the_last_check(self):
        self.assertEqual(self.windows([(1.0, 2.0), (1.5, 2.75)], [3.0, 4.5]), (0.75, (1.5, 4.0)))
        self.assertEqual(self.windows([(1.0, 2.0), (1.5, 2.75)], [3.0, 2.0]), (0.75, (0.0, 4.0)),
                         "helper threads that ended take their queued time with them")

    def test_a_reading_missing_on_either_side_is_no_window(self):
        self.assertEqual(self.windows([None, (1.5, 2.75)], [3.0, 4.5]), (None, (1.5, 4.0)))
        self.assertEqual(self.windows([(1.0, 2.0), None], [3.0, 4.5]), (None, (1.5, 4.0)))
        self.assertEqual(self.windows([None, None], [3.0, 4.5]), (None, (1.5, 4.0)))
        self.assertEqual(self.windows([(1.0, 2.0), (1.5, 2.75)], [None, 4.5]), (0.75, None))
        self.assertEqual(self.windows([(1.0, 2.0), (1.5, 2.75)], [3.0, None]), (0.75, None))
        self.assertEqual(self.windows([(1.0, 2.0), (1.5, 2.75)], [None, None]), (0.75, None))


class FrameLatencyStarvedTests(unittest.TestCase):
    def check(self, frames, main_queued=0.0, compute_factor=1.0):
        """The findings and the starved count for `frames`, each (took ms, cpu
        ms or None), on a machine whose main thread queued `main_queued` s."""
        app = FrameLatencyTest.StarvedApp(main_queued, 0.0)
        oracle = monkey_oracles.FrameLatency(app, budget=0.5)
        oracle.budget_ms = 500.0
        oracle.check()
        for index, (took, cpu) in enumerate(frames):
            app.log += FrameLatencyTest.frame(index, took).rstrip("\n") + " mono=1.000 prepare=10.00" + (
                f" cpu={cpu:.2f}\n" if cpu is not None else "\n")
        with mock.patch.object(monkey_oracles.q, "COMPUTE_FACTOR", compute_factor):
            found = [message for _, message in oracle.check()]
        return found, oracle.starved, oracle.evidence

    def test_a_frame_with_no_cpu_reading_computed_nothing(self):
        found, _, evidence = self.check([(500.5, None)], compute_factor=5.0)
        self.assertEqual(len(found), 1, "none of it is judged at release speed")
        self.assertNotIn(b"computing", evidence["frame-latency.txt"])

    def test_a_frame_that_mostly_computed_did_not_wait_on_the_machine(self):
        found, starved, _ = self.check([(820.0, 500.0)], main_queued=0.7)
        self.assertEqual((len(found), starved), (1, 0), "320 ms waiting is less than 500 computing")
        found, starved, _ = self.check([(800.0, 400.0)], main_queued=0.3)
        self.assertEqual((len(found), starved), (1, 0), "as long waiting as computing is not mostly waiting")

    def test_the_wait_is_starved_from_half_of_it_queued(self):
        self.assertEqual(self.check([(820.0, 20.0)], main_queued=0.4)[1], 1, "0.4 s queued of 0.8 s waiting")
        found, starved, _ = self.check([(820.0, 20.0)], main_queued=0.3998)
        self.assertEqual((len(found), starved), (1, 0), "just under half")

    def test_starved_frames_are_each_counted_and_the_next_frame_is_still_judged(self):
        found, starved, _ = self.check([(820.0, 17.0), (830.0, 17.0), (3000.0, 17.0)], main_queued=0.5)
        self.assertEqual(starved, 2)
        self.assertEqual(len(found), 1, found)
        self.assertIn("took 3000 ms", found[0])


class IdleWindowTests(IdleOracleCheckTests):
    BUSY = (0, 40)

    def busy_check(self, app, on_sample=lambda: None, wakes=BUSY, **patched):
        """One check of `app` with a main thread that woke `wakes`; `on_sample`
        runs inside the window."""
        oracle = monkey_oracles.IdleOracle(app)
        counts = iter(wakes)

        def sample():
            on_sample()
            return "do_poll poll"
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", patched.pop("slow", 0.04)))
            stack.enter_context(mock.patch.object(monkey_oracles, "time", FakeClock()))
            stack.enter_context(mock.patch.object(oracle, "_main_thread_wakes", side_effect=lambda: next(counts)))
            stack.enter_context(mock.patch.object(oracle, "_sample_main_thread", side_effect=sample))
            stack.enter_context(mock.patch.object(oracle, "_thread_sample", side_effect=THREAD_SAMPLES))
            for name, value in patched.items():
                stack.enter_context(mock.patch.object(monkey_oracles, name, value))
            return oracle, oracle.check()

    def app(self, actions, log_text=None):
        directory = Path(tempfile.mkdtemp())
        self.addCleanup(lambda: __import__("shutil").rmtree(directory, ignore_errors=True))
        app = mock.Mock()
        app.log_path = directory / "app.log"
        if log_text is not None:
            app.log_path.write_text(log_text)
        app.actions = actions
        app.ui.return_value = {"elements": []}
        return app

    def test_what_happened_before_the_window_is_not_the_windows(self):
        app = self.app([{"churn": "CLAUDE.md"}, {"external": "git commit"}])
        _, found = self.busy_check(app, lambda: app.actions.append({"action": "type", "text": "x"}))
        self.assertEqual(len(found), 1, "a churn before the window, and typed steps in it")

    def test_an_external_step_in_the_window_is_not_idle(self):
        app = self.app([])
        oracle, found = self.busy_check(app, lambda: app.actions.append({"external": "git commit"}))
        self.assertEqual(found, [])
        self.assertFalse(oracle.reported)

    def test_an_app_that_lists_no_actions_is_still_measured(self):
        app = mock.Mock(spec=["settle_quiet", "query"])
        app.query.return_value = []
        self.assertEqual(len(self.busy_check(app)[1]), 1)

    def test_terminals_that_wrote_nothing_leave_the_window_measured(self):
        screens = [{"tab": 0, "panes": [{"pane": 0, "screenGeneration": 7}]}]
        with mock.patch.object(monkey_oracles.IdleOracle, "_query_terminals", return_value=screens):
            _, found = self.run_window(self.BUSY)
        self.assertEqual(len(found), 1)

    def test_the_screens_are_each_panes_generation_by_tab_and_pane(self):
        app = mock.Mock()
        app.query.return_value = [{"tab": 0, "panes": [{"pane": 0, "screenGeneration": 7},
                                                       {"pane": 1, "screenGeneration": 3}, "not a pane"]},
                                  {"tab": 1, "panes": [{"pane": 0, "screenGeneration": 5}]},
                                  {"tab": 2}, "not a tab"]
        self.assertEqual(monkey_oracles.IdleOracle(app)._terminal_screens(), {(0, 0): 7, (0, 1): 3, (1, 0): 5})
        app.query.assert_called_once_with("terminals")

    def test_exactly_a_budget_is_within_it(self):
        def checked(wakes=0, frames=0):
            app = self.app([], log_text="")
            text = (self.FRAME + "\n") * frames
            return self.busy_check(app, lambda: app.log_path.write_text(text), wakes=(0, wakes), slow=2.0)
        self.assertEqual(checked(wakes=1000)[1], [], "500 a second is 250 times the slow factor")
        oracle, found = checked(wakes=1002)
        self.assertEqual(len(found), 1)
        self.assertIn("[mirror-sync 350.0/s 1.000%]", oracle.evidence, "700 over the two seconds")
        self.assertEqual(checked(frames=80)[1], [], "40 frames a second is 20 times the slow factor")
        self.assertEqual(len(checked(frames=82)[1]), 1)

    def test_an_app_with_no_log_has_logged_nothing(self):
        for app in (mock.Mock(spec=[]), mock.Mock(log_path=Path("/nonexistent/app.log"))):
            self.assertEqual(monkey_oracles.IdleOracle(app)._log_size(), 0)

    def test_a_slow_build_is_allowed_more_frames_not_fewer(self):
        def painted(frames):
            app = self.app([], log_text="")
            text = "".join(self.FRAME + "\n" for _ in range(frames))
            return self.busy_check(app, lambda: app.log_path.write_text(text), wakes=(0, 2), slow=2.0,
                                   _past=mock.Mock(side_effect=[False, True]))[1]
        self.assertEqual(painted(30), [], "15 frames a second against 20 x the slow factor")
        self.assertEqual(painted(90), [("idle", "the app painted 45 frames a second while it was idle (budget 20)")])


ORIGINAL = bytes(range(64)) * 4


class _StateRecordApp:
    """An app that does what PersistenceService does, or one thing wrong."""

    def __init__(self, work: Path, wrong: str = "") -> None:
        self.work = work
        self.project = Path("/somewhere/taskflow")
        self.wrong = wrong
        self.rows: list[dict] = []
        self.starts = 0
        self.running = True
        self.dirty = False
        self.leaving = 0
        self.modal: str | None = None
        self.keys: list[str] = []
        project = work / "state" / "microide" / "projects" / "taskflow-1"
        other = work / "state" / "microide" / "projects" / "another-0"
        project.mkdir(parents=True)
        other.mkdir()
        for record in (work / "state" / "microide" / "recents", project / "session", project / "config"):
            record.write_bytes(ORIGINAL)
        (other / "session").write_bytes(b"another project's, which this launch never reads")

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        assert what == "notifications"
        return list(self.rows)

    def send(self, *words: str, record: bool = True):
        assert words == ("quit",) and record is False, "the row of the fault redoes its quits in a replay"
        if self.dirty and self.wrong != "hangs at quit":
            self.modal = "unsaved-prompt"
        elif self.wrong == "quits slowly":
            self.leaving = 3
        elif self.wrong != "hangs at quit":
            self.running = False
        return {"ok": True}

    def ui(self):
        if self.leaving:
            self.leaving -= 1
            self.running = self.leaving > 0
            raise monkey_oracles.q.QaFailure("busy leaving")
        return {"modal": self.modal}

    def send_line(self, line: str, record: bool = True, **_):
        assert record is False and self.modal == "unsaved-prompt"
        if self.wrong == "takes no keys":
            raise monkey_oracles.q.QaFailure("no answer")
        self.keys.append(line)
        if self.keys[-2:] == ["key right", "key return"]:
            self.dirty = False
            self.leaving = 2
        return {"ok": True}

    def restart(self, between=None, record: bool = True) -> None:
        assert record is False, "the row of the fault redoes its restarts in a replay"
        assert not (self.running and self.dirty), "this quit asks about unsaved text, and nobody answers"
        self.running = False
        self.modal, self.leaving = None, 0
        if self.wrong == "writes over" and self.starts == 1:
            for record in (self.work / "state" / "microide").rglob("*"):
                if record.is_file() and not os.access(record, os.R_OK):
                    record.chmod(0o600)
                    record.write_bytes(b"a newer session")
                    record.chmod(0)
        if between is not None:
            between()
        self.starts += 1
        self.rows = []
        if self.wrong == "does not start" or (self.wrong == "does not start again" and self.starts == 2):
            return
        self.running = True
        for role, (pattern, name) in monkey_oracles.STATE_FAULT_RECORDS.items():
            for record in sorted((self.work / "state" / "microide").glob(pattern.format(project="taskflow"))):
                self._load(record, name)

    def _load(self, record: Path, name: str) -> None:
        if self.wrong == "says nothing":
            return
        if not os.access(record, os.R_OK):
            self.dirty = self.wrong in ("restores older text", "takes no keys")
            self.rows.append({"message": f"Could not read {name}. Nothing is saved over what is stored until it "
                                         f"can be read. {record}: permission denied."})
            return
        data = record.read_bytes()
        if data == ORIGINAL:
            if self.wrong == "still reported" and self.starts == 2:
                self.rows.append({"message": f"Could not read {name}. {record}: permission denied."})
            return
        if self.wrong == "format unknown":
            self.rows.append({"message": f"Could not read {name}. {record}: written in a format this version "
                                         "does not know."})
            return
        aside = Path(str(record) + ".damaged-20261227-010203")
        if self.wrong != "names no file":
            record.rename(aside)
            if self.wrong == "keeps other bytes":
                aside.write_bytes(b"tidied")
        self.rows.append({"message": f"Found damage in {name}; starting without what it held. "
                                     f"The damaged file is kept as {aside}."})


class StateLoadFaultTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        for name in ("NOTICE_SECONDS",):
            patch = mock.patch.object(monkey_oracles.StateLoadFault, name, 0.0)
            patch.start()
            self.addCleanup(patch.stop)
        clock = _FaultClock(type("World", (), {"tick": lambda self, now: None})())
        for name, fake in (("sleep", clock.sleep), ("monotonic", clock.monotonic)):
            patch = mock.patch.object(monkey_oracles.time, name, fake)
            patch.start()
            self.addCleanup(patch.stop)

    def judge(self, kind: str, role: str, wrong: str = ""):
        work = Path(self.tmp.name) / f"{kind}-{role}-{wrong.replace(' ', '-')}"
        app = _StateRecordApp(work, wrong)
        oracle = monkey_oracles.StateLoadFault(app)
        return oracle.run(kind, role), oracle, app

    def test_an_app_that_keeps_its_word_is_clean_for_every_fault_of_every_record(self) -> None:
        for kind in monkey_oracles.STATE_FAULT_KINDS:
            for role in monkey_oracles.STATE_FAULT_RECORDS:
                found, oracle, app = self.judge(kind, role)
                self.assertEqual(found, [], f"{kind} {role}")
                self.assertEqual(dict(oracle.outcomes), {kind: 1})
                self.assertEqual(app.starts, 2 if kind == "unreadable" else 1)
                record = oracle.record(role)
                if kind == "unreadable":
                    self.assertEqual(record.read_bytes(), ORIGINAL, "and the record is readable again after")

    def test_damage_read_as_an_unknown_format_is_clean_when_the_record_is_left_alone(self) -> None:
        self.assertEqual(self.judge("corrupt", "recents", "format unknown")[0], [])

    def test_a_start_that_says_nothing_is_reported(self) -> None:
        for kind in monkey_oracles.STATE_FAULT_KINDS:
            found, _, _ = self.judge(kind, "project-session", "says nothing")
            self.assertEqual([k for k, _ in found], ["data"], kind)
            self.assertIn("said nothing of it: the project session", found[0][1])

    def test_an_app_that_does_not_start_is_reported(self) -> None:
        found, _, _ = self.judge("short", "recents", "does not start")
        self.assertIn("did not start with a damaged state record", found[0][1])

    def test_a_notice_that_names_no_kept_file_is_reported(self) -> None:
        found, _, _ = self.judge("corrupt", "project-settings", "names no file")
        self.assertIn("names no file that exists", found[0][1])

    def test_a_kept_file_without_the_damaged_bytes_is_reported(self) -> None:
        found, _, _ = self.judge("short", "recents", "keeps other bytes")
        self.assertIn("does not hold the damaged bytes", found[0][1])

    def test_an_unreadable_record_written_over_is_reported(self) -> None:
        found, _, app = self.judge("unreadable", "project-session", "writes over")
        self.assertIn("was written over", found[0][1])

    def test_a_record_still_reported_once_readable_is_reported(self) -> None:
        found, _, _ = self.judge("unreadable", "recents", "still reported")
        self.assertIn("can be read again is still reported", found[0][1])

    def test_a_run_with_no_such_record_judges_nothing_and_says_so(self) -> None:
        work = Path(self.tmp.name) / "none"
        app = _StateRecordApp(work)
        (work / "state" / "microide" / "recents").unlink()
        oracle = monkey_oracles.StateLoadFault(app)
        self.assertEqual(oracle.run("corrupt", "recents"), [])
        self.assertEqual(dict(oracle.outcomes), {"no record": 1})

    def test_every_verdict_is_a_data_finding_that_names_the_record_and_the_fault(self) -> None:
        for kind, role, wrong, said, named in (
                ("short", "recents", "does not start", "did not start with a damaged state record",
                 "the recent projects and files (short: recents)"),
                ("corrupt", "project-settings", "names no file", "names no file that exists",
                 "the project settings (corrupt: config)"),
                ("short", "recents", "keeps other bytes", "does not hold the damaged bytes",
                 "the recent projects and files (short: recents)"),
                ("unreadable", "project-session", "writes over", "was written over",
                 "the project session (unreadable: session)"),
                ("unreadable", "recents", "still reported", "can be read again is still reported",
                 "the recent projects and files (unreadable: recents)"),
                ("unreadable", "recents", "does not start again", "did not start once its state record could be read",
                 "the recent projects and files (unreadable: recents)"),
                ("unreadable", "recents", "says nothing", "it could not read said nothing of it",
                 "the recent projects and files (unreadable: recents)")):
            found, oracle, _ = self.judge(kind, role, wrong)
            self.assertEqual([k for k, _ in found], ["data"], wrong)
            self.assertIn(said, found[0][1])
            self.assertIn(named, found[0][1])
            if kind == "unreadable" and wrong != "writes over":
                self.assertEqual(oracle.record(role).stat().st_mode & 0o777, 0o600, wrong)

    def test_older_unsaved_text_the_start_brought_back_is_discarded_at_the_quit_that_asks(self) -> None:
        found, oracle, app = self.judge("unreadable", "project-session", "restores older text")
        self.assertEqual(found, [])
        self.assertEqual(dict(oracle.outcomes), {"unreadable": 1, "asked before the quit": 1})
        self.assertEqual(app.keys, ["key right", "key return"], "Discard, once")
        self.assertEqual(app.starts, 2)

    def test_every_quit_that_asks_is_counted_and_a_slow_quit_is_waited_for_unasked(self) -> None:
        app = _StateRecordApp(Path(self.tmp.name) / "asks-twice", "restores older text")
        oracle = monkey_oracles.StateLoadFault(app)
        self.assertEqual((oracle.run("unreadable", "recents"), oracle.run("unreadable", "recents")), ([], []))
        self.assertEqual(dict(oracle.outcomes), {"unreadable": 2, "asked before the quit": 2})
        self.assertEqual(app.keys, ["key right", "key return"] * 2, "answered once each, however long the quit takes")
        found, oracle, app = self.judge("unreadable", "recents", "quits slowly")
        self.assertEqual((found, app.keys, dict(oracle.outcomes)), ([], [], {"unreadable": 1}))

    def test_a_prompt_that_takes_no_answer_is_an_app_that_did_not_quit(self) -> None:
        found, oracle, app = self.judge("unreadable", "recents", "takes no keys")
        self.assertEqual([kind for kind, _ in found], ["expect"])
        self.assertEqual(dict(oracle.outcomes), {"unreadable": 1, "asked before the quit": 1})

    def test_an_app_that_neither_quits_nor_asks_is_reported_and_its_record_given_back(self) -> None:
        clock = [0.0]

        def sleep(seconds):
            clock[0] += 1.0
        with mock.patch.object(monkey_oracles.StateLoadFault, "QUIT_SECONDS", 15.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0), \
                mock.patch.object(monkey_oracles.time, "monotonic", lambda: clock[0]), \
                mock.patch.object(monkey_oracles.time, "sleep", sleep):
            found, oracle, app = self.judge("unreadable", "recents", "hangs at quit")
        self.assertEqual(found, [("expect", "an app that could not read a state record neither quit nor asked: "
                                            "the recent projects and files (unreadable: recents)")])
        self.assertEqual(clock[0], 30.0, "a slow run's wait")
        self.assertEqual(oracle.record("recents").stat().st_mode & 0o777, 0o600)

    def test_the_outcomes_count_every_fault(self) -> None:
        app = _StateRecordApp(Path(self.tmp.name) / "twice")
        oracle = monkey_oracles.StateLoadFault(app)
        for _ in range(2):
            app.work.joinpath("state", "microide", "recents").write_bytes(ORIGINAL)
            self.assertEqual(oracle.run("unreadable", "recents"), [])
        app.work.joinpath("state", "microide", "recents").unlink()
        for _ in range(2):
            self.assertEqual(oracle.run("short", "recents"), [])
        self.assertEqual(dict(oracle.outcomes), {"unreadable": 2, "no record": 2})

    def test_the_damage_done_is_exactly_what_each_fault_is(self) -> None:
        record = Path(self.tmp.name) / "record"
        data = bytes(range(41))
        record.write_bytes(data)
        self.assertEqual(monkey_oracles.damage_state_record(record, "corrupt"),
                         bytes(byte ^ 0x5A for byte in data[:16]) + data[16:])
        self.assertEqual(record.read_bytes()[:17], bytes(byte ^ 0x5A for byte in data[:16]) + data[16:17])
        record.write_bytes(data)
        self.assertEqual(monkey_oracles.damage_state_record(record, "short"), data[:20])
        self.assertEqual(record.read_bytes(), data[:20])
        self.assertEqual(monkey_oracles.damage_state_record(record, "unreadable"), data[:20])
        self.assertEqual(record.stat().st_mode & 0o777, 0)
        record.chmod(0o600)
        with self.assertRaisesRegex(ValueError, "melted"):
            monkey_oracles.damage_state_record(record, "melted")

    def test_a_record_is_found_without_a_project_and_a_notice_without_text_is_empty(self) -> None:
        app = _StateRecordApp(Path(self.tmp.name) / "bare")
        app.project = None
        oracle = monkey_oracles.StateLoadFault(app)
        self.assertEqual(oracle.record("recents").name, "recents")
        nameless = app.work / "state" / "microide" / "projects" / "-7"
        nameless.mkdir()
        (nameless / "session").write_bytes(ORIGINAL)
        self.assertEqual(oracle.record("project-session"), nameless / "session")
        app.rows = [{"message": None}, {"message": "said"}, {}]
        self.assertEqual(oracle._notices(), ["", "said", ""])
        self.assertEqual(monkey_oracles._notice_texts(app), ["", "said", ""])

    def test_a_notice_is_waited_for_as_long_as_a_slow_run_allows_and_no_longer(self) -> None:
        clock = [0.0]
        asked = []

        class Late:
            def __init__(self, at):
                self.at = at

            def query(self, what, args=None):
                asked.append(clock[0])
                return [{"message": "Found damage in x; kept"}] if clock[0] >= self.at else []

        def sleep(seconds):
            clock[0] += seconds * 10
        with mock.patch.object(monkey_oracles.StateLoadFault, "NOTICE_SECONDS", 10.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0), \
                mock.patch.object(monkey_oracles.time, "monotonic", lambda: clock[0]), \
                mock.patch.object(monkey_oracles.time, "sleep", sleep):
            self.assertEqual(monkey_oracles.StateLoadFault(Late(20.0))._notice("Found damage in x"),
                             "Found damage in x; kept")
            clock[0] = 0.0
            del asked[:]
            self.assertIsNone(monkey_oracles.StateLoadFault(Late(1e9))._notice("Found damage in x"))
            self.assertEqual(asked, [float(second) for second in range(21)])

    def test_a_record_read_back_keeps_its_mode_and_one_that_is_gone_is_a_finding(self) -> None:
        app = _StateRecordApp(Path(self.tmp.name) / "modes")
        oracle = monkey_oracles.StateLoadFault(app)
        record = oracle.record("recents")
        for mode in (0, 0o640):
            record.chmod(mode)
            self.assertEqual(oracle._left_alone("WHAT", record, ORIGINAL), [])
            self.assertEqual(record.stat().st_mode & 0o777, mode)
        record.chmod(0o600)
        record.unlink()
        found = oracle._left_alone("WHAT", record, ORIGINAL)
        self.assertEqual([k for k, _ in found], ["data"])
        self.assertIn("could not read is gone: WHAT; ", found[0][1])

    def test_damage_the_app_could_not_tell_and_wrote_over_names_the_record(self) -> None:
        app = _StateRecordApp(Path(self.tmp.name) / "untold")
        oracle = monkey_oracles.StateLoadFault(app)
        record = oracle.record("recents")
        app.rows = [{"message": "Could not read the list. unknown format."}]
        found = oracle._judge_damaged("WHAT", "the list", record, b"what the fault left")
        self.assertEqual([k for k, _ in found], ["data"])
        self.assertIn("was written over: WHAT; 19 bytes before", found[0][1])
        app.rows = [{"message": "Found damage in the list; starting without what it held."}]
        found = oracle._judge_damaged("WHAT", "the list", record, ORIGINAL)
        self.assertEqual([k for k, _ in found], ["data"])
        self.assertIn("names no file that exists: WHAT", found[0][1])

    def test_the_second_start_is_given_a_slow_runs_time_to_speak(self) -> None:
        slept = []
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 3.0), \
                mock.patch.object(monkey_oracles.time, "sleep", slept.append):
            self.assertEqual(self.judge("unreadable", "recents")[0], [])
        self.assertIn(3.0, slept)
        self.assertEqual([seconds for seconds in slept if seconds not in (3.0, 0.1)], [])

    def test_only_the_launched_projects_record_is_damaged(self) -> None:
        _, oracle, app = self.judge("corrupt", "project-session")
        other = app.work / "state" / "microide" / "projects" / "another-0" / "session"
        self.assertEqual(other.read_bytes(), b"another project's, which this launch never reads")
        twin = app.work / "state" / "microide" / "projects" / "taskflow-2"
        twin.mkdir()
        (twin / "config").write_bytes(ORIGINAL)
        self.assertIsNone(oracle.record("project-settings"), "two projects of one folder name: neither is picked")
        self.assertEqual(oracle.run("short", "project-settings"), [])
        self.assertEqual(oracle.outcomes["no record"], 1)

    def test_an_unreadable_record_is_readable_again_whatever_the_verdict(self) -> None:
        for wrong in ("says nothing", "does not start", "writes over"):
            _, _, app = self.judge("unreadable", "recents", wrong)
            records = [path for path in (app.work / "state").rglob("*") if path.is_file()]
            self.assertEqual([path.name for path in records if not os.access(path, os.R_OK)], [], wrong)
            self.assertEqual(len(records), 4, wrong)


class _FaultClock:
    """time.monotonic and time.sleep of the oracles' module: a sleep moves the
    clock, and tells the fake world that time passed."""

    def __init__(self, world) -> None:
        self.now = 0.0
        self.world = world

    def monotonic(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += seconds
        self.world.tick(self.now)


class _StallWorld:
    def __init__(self, mirror: Path, wrong: str = "", state: str = "ready") -> None:
        self.mirror = mirror
        self.wrong = wrong
        self.state = state
        self.pids = [11]
        self.faults: list[str] = []
        self.stalled_at: float | None = None
        self.resumed_at: float | None = None
        self.now = 0.0
        self.running = True
        self.project_root = str(mirror)
        self.notices_after = 6.0

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        assert what == "status"
        return {"projectRoot": self.project_root, "remote": {"state": self.state}}

    def server_pids(self):
        return list(self.pids)

    def fault(self, kind: str) -> int:
        self.faults.append(kind)
        if kind == "stall":
            self.stalled_at = self.now
        if kind == "resume":
            self.resumed_at = self.now
        return 1

    def tick(self, now: float) -> None:
        self.now = now
        if self.stalled_at is None or self.wrong == "never notices":
            return
        if self.wrong == "app dies" and now - self.stalled_at >= 1.0:
            self.running = False
        if now - self.stalled_at >= self.notices_after and 12 not in self.pids:
            if self.wrong == "new session only":
                self.pids.append(12)
            else:
                self.state = "reconnecting"
        if now - self.stalled_at >= self.notices_after + 1.0 and self.state == "reconnecting":
            self.pids.append(12)
            self.state = "ready"


class HostStallTest(unittest.TestCase):
    def judge(self, wrong: str = "", state: str = "ready", elsewhere: bool = False, pids=None, slow: float = 1.0,
              runs: int = 1, notices_after: float = 6.0):
        mirror = Path("/mirror/taskflow")
        world = _StallWorld(mirror, wrong, state)
        world.notices_after = notices_after
        if elsewhere:
            world.project_root = "/another"
        if pids is not None:
            world.pids = pids
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.HostStall(world, world, mirror)
            for _ in range(runs):
                found = oracle.run()
                world.stalled_at = None
                if world.wrong != "app dies":
                    world.state, world.pids = state, [11] if pids is None else pids
        return found, dict(oracle.outcomes), world, clock

    def test_a_slow_run_gives_the_app_as_much_longer_to_notice(self) -> None:
        found, outcomes, world, _ = self.judge(slow=2.0, notices_after=45.0)
        self.assertEqual((found, outcomes), ([], {"noticed": 1}))
        found, outcomes, world, _ = self.judge("never notices", slow=2.0)
        self.assertIn("answered nothing for 60 s", found[0][1])
        self.assertGreaterEqual(world.resumed_at, 60.0)

    def test_the_outcomes_count_every_stall(self) -> None:
        for kwargs, outcome in (({}, "noticed"), ({"wrong": "never notices"}, "unnoticed"),
                                ({"wrong": "app dies"}, "app died"), ({"state": "reconnecting"}, "not connected"),
                                ({"pids": []}, "no server")):
            self.assertEqual(self.judge(runs=2, **kwargs)[1], {outcome: 2}, outcome)

    def test_an_app_that_reconnects_is_clean_and_the_host_is_set_going_again(self) -> None:
        found, outcomes, world, clock = self.judge()
        self.assertEqual((found, outcomes), ([], {"noticed": 1}))
        self.assertEqual(world.faults, ["stall", "resume"])
        self.assertLess(world.resumed_at, 7.0, "it resumes as soon as the app has noticed")

    def test_a_new_session_counts_as_noticing_when_no_look_caught_the_state(self) -> None:
        found, outcomes, _, _ = self.judge("new session only")
        self.assertEqual((found, outcomes), ([], {"noticed": 1}))

    def test_a_project_that_goes_on_saying_connected_is_reported_and_the_host_resumed(self) -> None:
        found, outcomes, world, clock = self.judge("never notices")
        self.assertEqual(outcomes, {"unnoticed": 1})
        self.assertEqual(found, [("remote", "the host answered nothing for 30 s and the project went on "
                                            "saying it is connected")])
        self.assertEqual(world.faults, ["stall", "resume"])
        self.assertGreaterEqual(world.resumed_at, 30.0)

    def test_it_stalls_nothing_when_the_project_is_not_connected_or_not_in_front(self) -> None:
        for kwargs, outcome in (({"state": "reconnecting"}, "not connected"), ({"elsewhere": True}, "not connected"),
                                ({"pids": []}, "no server")):
            found, outcomes, world, _ = self.judge(**kwargs)
            self.assertEqual((found, outcomes, world.faults), ([], {outcome: 1}, []), kwargs)

    def test_an_app_that_died_is_another_oracles_and_the_host_is_resumed(self) -> None:
        found, outcomes, world, _ = self.judge("app dies")
        self.assertEqual((found, outcomes, world.faults), ([], {"app died": 1}, ["stall", "resume"]))


class _RefuseWorld:
    """The app and its mirror engine: a save writes the mirror and tries the
    host; a refused one is blocked and told, and tried again when the host's
    directory changes."""

    def __init__(self, root: Path, wrong: str = "") -> None:
        self.wrong = wrong
        self.mirror = root / "mirror"
        self.host = root / "host"
        for side in (self.mirror, self.host):
            (side / "src").mkdir(parents=True)
            (side / "src" / "main.cpp").write_text("int main() {}\n")
        (self.host / "src" / "main.cpp").chmod(0o640)
        (self.host / "src").chmod(0o750)
        self.lines: list[str] = []
        self.rows: list[dict] = []
        self.blocked = 0
        self.unsent = 0
        self.conflicts = 0
        self.state = "ready"
        self.typed = ""
        self.opened: Path | None = None
        self.pending: Path | None = None
        self.running = True
        self.modes_at_save: tuple[str, str] | None = None
        self.now = 0.0
        self.tells_after = 0.0
        self.takes_after = 0.0
        self.refused_at: float | None = None
        self.freed_at: float | None = None

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        if what == "notifications":
            return list(self.rows)
        if what == "ui":
            return {"focus": "editor", "modal": None, "prompt": None, "overlay": {"visible": False},
                    "menu": {"open": False}, "elements": ["not kept"]}
        if what == "buffer":
            return {"kind": "editor", "dirty": "save" not in self.lines, "text": self.typed}
        return {"projectRoot": str(self.mirror), "remote": {
            "state": self.state, "blocked": self.blocked, "unsentPushes": self.unsent, "filesPending": 0,
            "conflicts": self.conflicts}}

    def send_line(self, line: str, record: bool = True, **_):
        assert record is False, "the fault's own lines are not recorded: a replay makes them again"
        self.lines.append(line)
        verb, _, rest = line.partition(" ")
        if verb == "open":
            self.opened = Path(rest.strip("'\""))
        elif verb == "type":
            if self.wrong in ("cannot type", "dies typing"):
                self.running = self.wrong == "cannot type"
                raise monkey_oracles.q.QaFailure("no answer")
            self.typed = rest
        elif verb == "save" and self.wrong == "keeps older edits":
            return {"ok": False, "error": "Not saved: main.cpp changed on disk since it was opened. Compare, "
                                          "Reload or Overwrite in the banner above it"}
        elif verb == "save":
            self._save()
        elif verb == "remote-blocked" and self.wrong != "retry does nothing":
            self._push()
        return {"ok": True}

    def active_tab(self):
        return {"kind": "editor", "path": str(self.opened)}

    def _marker(self) -> str:
        return self.typed.strip("'\"").replace("\\n", "")

    def _save(self) -> None:
        name = self.opened.relative_to(self.mirror)
        target = self.host / name
        self.modes_at_save = (oct(target.stat().st_mode & 0o777), oct(target.parent.stat().st_mode & 0o777))
        if self.wrong != "loses the text":
            target = self.mirror / name
            target.write_text(self._marker() + "\n" + target.read_text())
        self.pending = name
        self._push()

    def _push(self) -> None:
        if self.pending is None:
            return
        target = self.host / self.pending
        if not os.access(target.parent, os.W_OK):
            if self.refused_at is None:
                self.refused_at = self.now
            if self.now - self.refused_at < self.tells_after:
                return
            if self.wrong == "writes the host anyway":
                target.parent.chmod(0o750)
                target.chmod(0o640)
                target.write_text("forced\n")
                target.chmod(0o444)
                target.parent.chmod(0o555)
            if self.wrong == "meets a change":
                self.conflicts = 1
                return
            if self.wrong != "counts nothing":
                self.blocked = 1
            if self.wrong == "says nothing":
                self.rows = [{"message": None}]
            else:
                self.rows = [{"message": f"Cannot save {self.pending} on qa-local: cannot create a temporary "
                                         f"file for {self.pending}: Permission denied in taskflow"}]
            return
        if self.freed_at is None:
            self.freed_at = self.now
        if self.now - self.freed_at < self.takes_after:
            return
        target.write_text((self.mirror / self.pending).read_text())
        if self.wrong != "stays blocked":
            self.blocked = 0
        self.pending = None

    def tick(self, now: float) -> None:
        self.now = now
        if self.wrong not in ("retry does nothing", "sent only by retry"):
            self._push()


class PushRefusedTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def judge(self, wrong: str = "", slow: float = 1.0, runs: int = 1, tells_after: float = 0.0,
              takes_after: float = 0.0):
        world = _RefuseWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong)
        world.tells_after, world.takes_after = tells_after, takes_after
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
            for run in range(runs):
                found = oracle.run("src/main.cpp", f"// refused by the host {4 + run}")
                world.evidence = oracle.evidence
                world.blocked, world.conflicts, world.pending, world.rows = 0, 0, None, []
                world.refused_at = world.freed_at = None
                (world.host / "src" / "main.cpp").write_bytes((world.mirror / "src" / "main.cpp").read_bytes())
        host_file = world.host / "src" / "main.cpp"
        self.assertEqual((oct(host_file.stat().st_mode & 0o777), oct(host_file.parent.stat().st_mode & 0o777)),
                         ("0o640", "0o750"),
                         "the host is given back as it was, whatever the verdict")
        return found, dict(oracle.outcomes), world

    def test_an_app_that_tells_keeps_and_sends_later_is_clean(self) -> None:
        found, outcomes, world = self.judge()
        self.assertEqual((found, outcomes), ([], {"refused and sent": 1}))
        arrived = (world.host / "src" / "main.cpp").read_text()
        self.assertTrue(arrived.startswith("// refused by the host 4\n") and arrived.endswith("int main() {}\n"))
        self.assertEqual(world.lines[:1], [f"open {monkey_oracles.q.quote_arg(str(world.mirror / 'src/main.cpp'))}"])
        self.assertEqual([line.split(" ")[0] for line in world.lines], ["open", "goto", "type", "save"])

    def test_the_host_refuses_as_a_read_only_file_in_a_read_only_directory(self) -> None:
        self.assertEqual(self.judge()[2].modes_at_save, ("0o444", "0o555"))

    def test_a_slow_run_gives_the_app_as_much_longer_to_tell_and_to_send(self) -> None:
        limit = monkey_oracles.PushRefused.TOLD_SECONDS
        found, outcomes, world = self.judge(slow=2.0, tells_after=1.5 * limit)
        self.assertEqual((found, outcomes), ([], {"refused and sent": 1}))
        self.assertEqual(self.judge(slow=2.0, tells_after=2.5 * limit)[1], {"not told": 1})
        limit = monkey_oracles.PushRefused.ARRIVE_SECONDS
        found, outcomes, world = self.judge(slow=2.0, takes_after=1.5 * limit)
        self.assertEqual((found, outcomes), ([], {"refused and sent": 1}))
        self.assertNotIn("remote-blocked", " ".join(world.lines), "it arrived by itself, within the slow run's time")

    def test_the_outcomes_count_every_refusal(self) -> None:
        for wrong, outcome in (("", "refused and sent"), ("says nothing", "not told"), ("cannot type", "not typed"),
                               ("retry does nothing", "not sent after"), ("loses the text", "text lost"),
                               ("writes the host anyway", "host changed"),
                               ("meets a change", "became a conflict")):
            self.assertEqual(self.judge(wrong, runs=2)[1], {outcome: 2}, outcome)
        world = _RefuseWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        world.unsent = 1
        oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
        oracle.run("src/main.cpp", "m")
        oracle.run("src/main.cpp", "m")
        self.assertEqual(dict(oracle.outcomes), {"not settled": 2})

    def test_every_verdict_about_the_host_is_a_remote_finding(self) -> None:
        for wrong, said in (("says nothing", "was not reported: src/main.cpp (1 blocked; the notifications: [''])"),
                            ("counts nothing", "was not reported: src/main.cpp (0 blocked; the notifications: ['Cannot"),
                            ("cannot type", "a save the host refuses could not be made: no answer"),
                            ("retry does nothing", "was not sent once the host took it: src/main.cpp (1 blocked)"),
                            ("writes the host anyway", "the host's file changed under a save it refused")):
            found = self.judge(wrong)[0]
            self.assertEqual([kind for kind, _ in found], ["remote"], wrong)
            self.assertIn(said, found[0][1])

    def test_an_app_that_died_while_typing_is_another_oracles(self) -> None:
        found, outcomes, _ = self.judge("dies typing")
        self.assertEqual((found, outcomes), ([], {"not typed": 1}))

    def test_a_save_sent_only_by_retry_is_clean(self) -> None:
        found, outcomes, world = self.judge("sent only by retry")
        self.assertEqual((found, outcomes), ([], {"refused and sent": 1}))
        self.assertEqual(world.lines[-1], f"remote-blocked {monkey_oracles.q.quote_arg(str(world.mirror))} retry")

    def test_a_refusal_nobody_is_told_of_is_reported(self) -> None:
        for wrong in ("says nothing", "counts nothing"):
            found, outcomes, _ = self.judge(wrong)
            self.assertEqual(outcomes, {"not told": 1}, wrong)
            self.assertIn("a save the host refused was not reported: src/main.cpp", found[0][1])

    def test_a_save_that_meets_a_change_of_the_host_is_a_conflict_and_not_judged(self) -> None:
        found, outcomes, world = self.judge("meets a change")
        self.assertEqual((found, outcomes), ([], {"became a conflict": 1}))
        self.assertEqual([line.split(" ")[0] for line in world.lines], ["open", "goto", "type", "save"],
                         "nothing is retried")

    def test_a_file_the_hosts_own_programs_may_not_write_is_left(self) -> None:
        world = _RefuseWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
        self.assertEqual(oracle.candidate(["src/main.cpp"]), "src/main.cpp")
        (world.host / "src" / "main.cpp").chmod(0o444)
        self.assertIsNone(oracle.candidate(["src/main.cpp"]))

    def test_text_that_is_not_in_the_mirror_is_reported_as_lost(self) -> None:
        found, outcomes, world = self.judge("loses the text")
        self.assertEqual(outcomes, {"text lost": 1})
        self.assertEqual(found[0][0], "data")
        self.assertEqual(sorted(world.evidence), ["refused-mirror-file", "refused-save.json"])
        self.assertEqual(world.evidence["refused-mirror-file"], b"int main() {}\n")
        said = json.loads(world.evidence["refused-save.json"])
        opened = f"open {monkey_oracles.q.quote_arg(str(world.mirror / 'src/main.cpp'))}"
        self.assertEqual(said["replies"], {line: {"ok": True} for line in (
            opened, "goto 1:1", world.lines[2], "save")})
        front = {"tab": {"kind": "editor", "path": str(world.mirror / "src/main.cpp")},
                 "ui": {"focus": "editor", "modal": None, "prompt": None, "overlay": {"visible": False},
                        "menu": {"open": False}}}
        text = world.lines[2].partition(" ")[2]
        self.assertEqual(said["typed"], {**front, "buffer": {"kind": "editor", "dirty": True, "text": text}},
                         "before the save")
        self.assertEqual(said["now"], {**front, "buffer": {"kind": "editor", "dirty": False, "text": text}})
        self.assertEqual(said["remote"]["blocked"], 1)
        self.assertTrue(said["notifications"][0].startswith("Cannot save src/main.cpp on "))
        self.assertTrue(world.evidence["refused-save.json"].startswith(b'{\n "replies"'), "readable as it is")
        oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
        world.wrong, world.blocked, world.pending, world.rows = "", 0, None, []
        world.refused_at = world.freed_at = None
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep):
            self.assertEqual((oracle.run("src/main.cpp", "// a later one"), oracle.evidence), ([], {}))
        self.assertEqual(sorted(self.judge("writes the host anyway")[2].evidence),
                         ["refused-mirror-file", "refused-save.json"], "any other verdict keeps it too")
        self.assertEqual(self.judge()[2].evidence, {})

    def test_a_save_the_app_puts_to_the_user_first_never_reached_the_host(self) -> None:
        # Soak round 3, seed 66: older unsaved edits, then Take Remote rewrote the file under them.
        found, outcomes, world = self.judge("keeps older edits", runs=2)
        self.assertEqual((found, outcomes, world.evidence), ([], {"changed on disk first": 2}, {}))
        self.assertNotIn("remote-blocked", " ".join(world.lines))

    def test_a_host_file_changed_under_the_refusal_is_reported(self) -> None:
        found, outcomes, _ = self.judge("writes the host anyway")
        self.assertEqual(outcomes, {"host changed": 1})
        self.assertIn("the host's file changed under a save it refused", found[0][1])

    def test_a_save_never_sent_once_the_host_takes_it_is_reported(self) -> None:
        found, outcomes, world = self.judge("retry does nothing")
        self.assertEqual(outcomes, {"not sent after": 1})
        self.assertIn("was not sent once the host took it: src/main.cpp (1 blocked)", found[0][1])

    def test_a_save_that_arrived_and_is_still_counted_blocked_is_reported(self) -> None:
        found, outcomes, _ = self.judge("stays blocked")
        self.assertEqual(outcomes, {"not sent after": 1})
        self.assertIn("(1 blocked)", found[0][1])

    def test_it_refuses_nothing_over_a_project_with_work_or_questions_open(self) -> None:
        for field in ("unsent", "blocked", "conflicts"):
            world = _RefuseWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
            setattr(world, field, 1)
            oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
            self.assertEqual((oracle.run("src/main.cpp", "m"), dict(oracle.outcomes), world.lines),
                             ([], {"not settled": 1}, []), field)

    def test_a_line_the_app_does_not_answer_is_reported_and_the_host_given_back(self) -> None:
        found, outcomes, _ = self.judge("cannot type")
        self.assertEqual(outcomes, {"not typed": 1})
        self.assertIn("could not be made", found[0][1])

    def test_the_candidate_is_a_text_file_both_sides_hold_alike(self) -> None:
        world = _RefuseWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        oracle = monkey_oracles.PushRefused(world, world.mirror, world.host)
        (world.host / "only-host.txt").write_text("x")
        for side in (world.host, world.mirror):
            (side / "binary.bin").write_bytes(b"\xff\xfe\x00")
            (side / "differs.txt").write_text(side.name)
            (side / "same.txt").write_text("same")
            (side / "link.txt").symlink_to("same.txt")
        self.assertEqual(oracle.candidate(["missing", "only-host.txt", "binary.bin", "differs.txt", "src",
                                           "link.txt", "same.txt", "src/main.cpp"]), "same.txt")
        self.assertIsNone(oracle.candidate(["missing", "binary.bin"]))


class _SelfAccountApp:
    def __init__(self) -> None:
        self.surface = {
            "commands": ["save", "split-right"], "focusTargets": ["editor", "overlay"],
            "sidebarViews": ["tree"], "panelContents": ["terminal"], "overlayModes": ["file-finder"],
            "tabKinds": ["editor", "settings"],
            "menus": {"File": [{"label": "Save", "command": "save"}]},
            "contextMenus": {"file": [{"label": "Open"}, {"label": "Split Right", "command": "split-right"}]}}
        self.state = {"focus": "overlay", "sidebar": {"view": "tree", "visible": True},
                      "panel": {"content": "terminal", "visible": True},
                      "overlay": {"mode": "file-finder", "visible": True}}
        self.tabs = [{"kind": "editor"}, {"kind": "settings"}]
        first = {"document": 0, "path": "/p/a", "textBytes": 10, "undoHistory": 4, "layoutCache": 7,
                 "highlightTokens": 1, "highlightStates": 2, "caretCaches": 3, "diff": 0}
        again = {**first, "textBytes": 0, "undoHistory": 0}
        other = {**first, "document": 1, "path": "/p/b", "diff": 50}
        self.memory = {"views": [first, again, other], "totals": {
            "documents": 2, "textBytes": 20, "undoHistory": 8, "layoutCache": 21, "highlightTokens": 3,
            "highlightStates": 6, "caretCaches": 9, "diff": 50}}
        self.fails = False

    def ui(self):
        return self.state

    def query(self, what, args=None):
        if self.fails:
            raise monkey_oracles.q.QaFailure("no answer")
        return {"surface": self.surface, "tabs": self.tabs, "memory": self.memory}[what]


class SelfAccountTest(unittest.TestCase):
    def judge(self, change=None):
        app = _SelfAccountApp()
        if change:
            change(app)
        oracle = monkey_oracles.SelfAccount(app)
        return [detail for kind, detail in oracle.check() if kind == "state"], dict(oracle.outcomes)

    def test_an_app_whose_accounts_agree_is_clean(self) -> None:
        self.assertEqual(self.judge(), ([], {"agreed": 1}))

    def test_the_outcomes_count_every_check_and_every_one_unanswered(self) -> None:
        app = _SelfAccountApp()
        oracle = monkey_oracles.SelfAccount(app)
        self.assertEqual((oracle.check(), oracle.check()), ([], []))
        app.surface["commands"].remove("save")
        oracle.check()
        oracle.check()

        def unanswered(what, args=None):
            raise monkey_oracles.q.QaFailure("no answer")
        app.query = unanswered
        self.assertEqual((oracle.check(), oracle.check()), ([], []))
        self.assertEqual(dict(oracle.outcomes), {"agreed": 2, "disagreed": 2, "no answer": 2})

    def test_a_memory_total_that_is_absent_counts_as_nothing(self) -> None:
        self.assertEqual(monkey_oracles.SelfAccount.memory_findings({"views": [], "totals": {}}), [])
        found = monkey_oracles.SelfAccount.memory_findings(
            {"views": [{"document": 1, "path": "/p/a", "textBytes": 3}], "totals": {"documents": 1, "textBytes": 4}})
        self.assertEqual(found, ["the memory account's total textBytes is 4 and its rows add up to 3"])

    def test_what_is_hidden_need_not_be_listed(self) -> None:
        def hide(app):
            for part, field in (("sidebar", "view"), ("panel", "content"), ("overlay", "mode")):
                app.state[part] = {field: "something-else", "visible": False}
            app.state["focus"] = None
            app.tabs = [{"kind": ""}]
        self.assertEqual(self.judge(hide), ([], {"agreed": 1}))

    def test_each_thing_shown_and_not_listed_is_reported(self) -> None:
        for inventory, name in (("focusTargets", "overlay"), ("sidebarViews", "tree"), ("panelContents", "terminal"),
                                ("overlayModes", "file-finder"), ("tabKinds", "settings")):
            found, outcomes = self.judge(lambda app: app.surface[inventory].remove(name))
            self.assertEqual(found, [f"the app shows a {name} the surface inventory's {inventory} does not list"])
            self.assertEqual(outcomes, {"disagreed": 1})
        found, _ = self.judge(lambda app: app.surface.pop("tabKinds"))
        self.assertEqual(len(found), 2, "an inventory without the list names nothing")

    def test_a_menu_row_for_a_command_the_inventory_lacks_is_reported(self) -> None:
        found, _ = self.judge(lambda app: app.surface["commands"].remove("save"))
        self.assertEqual(found, ["the surface inventory's menu File runs save, which is not one of its commands"])
        found, _ = self.judge(lambda app: app.surface["commands"].remove("split-right"))
        self.assertEqual(found, ["the surface inventory's context menu file runs split-right, "
                                 "which is not one of its commands"])

    def test_every_total_is_held_against_its_rows(self) -> None:
        for field in monkey_oracles.SelfAccount.BYTE_FIELDS:
            def off(app, field=field):
                app.memory["totals"][field] += 1
            found, _ = self.judge(off)
            self.assertEqual(len(found), 1, field)
            self.assertIn(f"total {field} is", found[0])
        found, _ = self.judge(lambda app: app.memory["totals"].pop("diff"))
        self.assertEqual(found, ["the memory account's total diff is None and its rows add up to 50"])

    def test_a_buffer_counted_for_each_of_its_views_is_reported(self) -> None:
        for field in ("textBytes", "undoHistory"):
            def twice(app, field=field):
                app.memory["views"][1][field] = 5
                app.memory["totals"][field] += 5
            found, _ = self.judge(twice)
            self.assertEqual(found, [f"the memory account counts {field} of /p/a again for a second view of the "
                                     "same buffer (5 bytes)"])

    def test_the_document_count_is_the_number_of_distinct_buffers(self) -> None:
        def three(app):
            app.memory["totals"]["documents"] = 3
        self.assertEqual(self.judge(three)[0], ["the memory account's totals say 3 documents and its rows show 2"])

    def test_an_app_that_does_not_answer_is_another_oracles(self) -> None:
        def silent(app):
            app.fails = True
        self.assertEqual(self.judge(silent), ([], {"no answer": 1}))


class _ReminderApp:
    """The reminder service and its clock: a move ahead asks what is due by
    then to ring, a ring lands `lands_after` seconds later (its claim in the
    note's file) and is then a notice, and a recurring reminder moves to its
    next time."""

    def __init__(self, wrong: str = "", lands_after: float = 0.0) -> None:
        self.wrong = wrong
        self.lands_after = lands_after
        self.now = 1000
        self.ahead = 0
        self.time = 0.0
        self.reminders = [{"note": "work/plan.md", "due": 1060, "unseen": False},
                          {"note": "daily.md", "due": 1060, "unseen": False, "every": 86400},
                          {"note": "later.md", "due": 5000, "unseen": False},
                          {"note": "held.md", "due": 900, "unseen": False},
                          {"note": "done.md", "due": 0, "unseen": True}]
        self.claims: list[tuple[float, dict, int]] = []
        self.rows: list[dict] = []
        self.asked: list = []

    def tick(self, now: float) -> None:
        self.time = now

    def _land(self) -> None:
        landing = [claim for claim in self.claims if claim[0] <= self.time]
        self.claims = [claim for claim in self.claims if claim[0] > self.time]
        for _, reminder, due in landing:
            reminder["unseen"] = True
            reminder["due"] = due + reminder["every"] if "every" in reminder else 0
            if self.wrong == "stays due" and "every" in reminder:
                reminder["due"] = due
            if self.wrong != "tells nobody":
                self.rows.append({"message": f"Reminder: {reminder['note'].rsplit('/', 1)[-1][:-3]}"})

    def query(self, what, args=None):
        if self.wrong == "does not answer":
            raise monkey_oracles.q.QaFailure("no answer")
        self._land()
        if what == "notifications":
            return list(self.rows)
        assert what == "note-clock"
        self.asked.append(args)
        before = self.now
        self.now += (args or {}).get("advance", 0) + (1 if args or not self.ahead else 0)
        self.ahead += (args or {}).get("advance", 0)
        for reminder in self.reminders:
            due = reminder["due"]
            if self.wrong == "rings everything" and due > self.now and args:
                due = self.now
            if not before < due <= self.now or self.wrong == "rings nothing":
                continue
            if not any(claimed is reminder for _, claimed, _ in self.claims):
                self.claims.append((self.time + self.lands_after, reminder, due))
        if self.wrong == "forgets one" and args:
            self.reminders = self.reminders[1:]
        return {"now": self.now, "aheadSeconds": self.ahead,
                "reminders": [{k: v for k, v in r.items() if k != "every"} for r in self.reminders]}


class ByBufferTest(unittest.TestCase):
    def test_the_merges_of_one_file_are_numbered_in_their_order(self) -> None:
        docs = [{"path": "/p/m.cpp", "project": "/p", "surface": "merge", "sha256": sha} for sha in "abc"]
        docs.append({"path": "/p/m.cpp", "project": "/p", "surface": "editor", "sha256": "d"})
        self.assertEqual([(merge, order, doc["sha256"])
                          for ((_, merge), order), doc in monkey_oracles._by_buffer(docs).items()],
                         [(True, 0, "a"), (True, 1, "b"), (True, 2, "c"), (False, 0, "d")])


class _ConflictWorld:
    """A remote project and its Host Conflicts section: a file changed on both sides
    while apart is a conflict some time after they meet, its row ticks at a
    click, and an action row settles the ticked ones."""

    ROWS = ("Select all", "Keep Local", "Take Remote", "Merge")

    def __init__(self, root: Path, wrong: str = "") -> None:
        self.wrong = wrong
        self.mirror, self.host = root / "mirror", root / "host"
        for side in (self.mirror, self.host):
            (side / "src").mkdir(parents=True)
            (side / "src" / "main.cpp").write_text("int main() {}\n")
        self.state = "not ready" if wrong == "not settled" else "ready"
        self.error = ""
        self.failed_connects = 0
        self.conflicts = 0
        self.ticked = False
        self.shown = False
        self.tab = "editor"
        self.lines: list[str] = []
        self.now = 0.0
        self.met_at: float | None = None
        self.acted: tuple[float, str] | None = None
        self.raises_after = 2.0
        self.settles_after = 2.0
        self.running = True
        self.top = 100
        self.moves = 0

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        assert what == "status"
        return {"projectRoot": str(self.mirror),
                "remote": {"state": self.state, "error": self.error, "conflicts": self.conflicts, "filesPending": 0,
                           "blocked": 0}}

    def active_tab(self):
        return {"kind": self.tab}

    def _rows(self) -> list[str]:
        if not self.shown or not self.conflicts or self.wrong == "no rows":
            return []
        actions = [row for row in self.ROWS if not (self.wrong == "no action row" and row != "Select all")]
        return [*actions, ("[x] " if self.ticked else "[ ] ") + "src/main.cpp"]

    def elements(self, kind=None, prefix=""):
        assert (kind, prefix) == ("row", "row:git/")
        rows = [{"kind": "row", "name": f"row:git/{label}", "rect": [0, self.top + 20 * index, 200, 20]}
                for index, label in enumerate(self._rows())]
        if rows and self.moves:
            self.moves -= 1
            self.top += 200
        return rows

    def send_line(self, line: str, record: bool = True) -> dict:
        assert record is False
        self.lines.append(line)
        file = self.mirror / "src" / "main.cpp"
        if line.startswith("type "):
            if self.wrong in ("cannot type", "cannot type and dies"):
                self.running = self.wrong == "cannot type"
                raise monkey_oracles.q.QaFailure("the editor is read-only")
            self.typed = line[len("type "):].strip('"')
        elif line == "save" and self.wrong != "save does nothing":
            file.write_text(self.typed + file.read_text())
        elif line == "remote-disconnect":
            self.state = "disconnected"
        elif line == "remote-reconnect" and self.failed_connects:
            self.failed_connects -= 1
            self.error = "connection closed: link dead"
        elif line == "remote-reconnect":
            self.state, self.error = "ready", ""
            self.met_at = self.now
        elif line == "remote-conflicts":
            self.shown = True
        elif line.startswith("pointer click "):
            at = int((float(line.split()[3]) - self.top) // 20)
            row = self._rows()[at] if at >= 0 else "a changed file"
            if row.startswith("[") and self.wrong != "tick ignored":
                self.ticked = True
            elif self.ticked and row in self.ROWS[1:]:
                self.acted = (self.now, row)
        elif line.startswith("remote-resolve "):
            self.tab = "editor"
            self.acted = (self.now, "Keep Local")
        return {"ok": True}

    def tick(self, now: float) -> None:
        self.now = now
        mine, host = self.mirror / "src" / "main.cpp", self.host / "src" / "main.cpp"
        if self.met_at is not None and now - self.met_at >= self.raises_after and self.acted is None:
            if self.wrong == "takes the host silently":
                mine.write_text(host.read_text())
            elif self.wrong == "mangles the mirror silently":
                mine.write_text("mangled\n")
            elif self.wrong != "raises nothing":
                self.conflicts = 1
        if self.wrong == "dies" and self.met_at is not None:
            self.running = False
        if self.acted is None or now - self.acted[0] < self.settles_after or self.wrong == "never settles":
            return
        row = self.acted[1]
        if row == "Merge":
            if self.wrong != "merge opens nothing":
                self.tab = "merge"
            if self.wrong == "merge takes a side":
                mine.write_text(host.read_text())
            return
        if (row == "Keep Local") != (self.wrong == "takes the other side"):
            host.write_text(mine.read_text())
        else:
            mine.write_text(host.read_text())
        if self.wrong != "stays in conflict":
            self.conflicts = 0


class ConflictRowsTest(unittest.TestCase):
    def test_a_row_is_clicked_only_where_it_stays(self) -> None:
        # Remote seed 62: the lists above the conflicts grew between the look
        # and the click, which opened another file's diff.
        def change(world):
            world.moves = 3
        found, outcomes, world = self.judge("local", change=change)
        self.assertEqual((found, outcomes), ([], {"local: settled": 1}))
        self.assertEqual([line for line in world.lines if line.startswith("pointer")],
                         ["pointer click 100.0 790.0", "pointer click 100.0 730.0"])

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def judge(self, how: str = "local", wrong: str = "", slow: float = 1.0, change=None, outcomes=None):
        world = _ConflictWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong)
        if change:
            change(world)
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.ConflictRows(world, world.mirror, world.host)
            if outcomes is not None:
                oracle.outcomes = outcomes
            found = oracle.run("src/main.cpp", how, "// both 5")
        return found, dict(oracle.outcomes), world

    def sides(self, world) -> tuple[str, str]:
        return ((world.mirror / "src/main.cpp").read_text().splitlines()[0],
                (world.host / "src/main.cpp").read_text().splitlines()[0])

    def test_keep_local_and_take_remote_leave_both_sides_with_that_text(self) -> None:
        found, outcomes, world = self.judge("local")
        self.assertEqual((found, outcomes), ([], {"local: settled": 1}))
        self.assertEqual(self.sides(world), ("// both 5 on this machine int main() {}", "// both 5 on this machine int main() {}"))
        found, outcomes, world = self.judge("remote")
        self.assertEqual((found, outcomes), ([], {"remote: settled": 1}))
        self.assertEqual(self.sides(world), ("// both 5 on the host", "// both 5 on the host"))

    def test_the_conflict_is_made_apart_and_settled_through_the_rows(self) -> None:
        _, _, world = self.judge("remote")
        self.assertEqual([line.split(" ")[0] for line in world.lines],
                         ["remote-disconnect", "open", "goto", "type", "save", "remote-reconnect", "remote-conflicts",
                          "pointer", "pointer"])
        self.assertEqual(world.lines[1], f"open {monkey_oracles.q.quote_arg(str(world.mirror / 'src/main.cpp'))}")
        self.assertEqual(world.lines[2:4], ["goto 1:1", 'type "// both 5 on this machine "'])
        self.assertEqual(world.lines[-2:], ["pointer click 100.0 190.0", "pointer click 100.0 150.0"],
                         "the file's row, then Take Remote, each at its middle")
        self.assertEqual(self.judge("local")[2].lines[-1], "pointer click 100.0 130.0")
        self.assertEqual(self.judge("merge")[2].lines[-2:],
                         ["pointer click 100.0 170.0", "remote-resolve src/main.cpp local"])

    def test_merge_opens_the_merge_takes_no_side_and_the_run_then_keeps_its_own(self) -> None:
        found, outcomes, world = self.judge("merge")
        self.assertEqual((found, outcomes, world.conflicts), ([], {"merge: opened": 1}, 0))
        found, outcomes, world = self.judge("merge", "merge opens nothing")
        self.assertEqual((found, outcomes), ([("state", "Merge on the conflict of src/main.cpp opened no merge")],
                                             {"merge: not opened": 1}))
        self.assertEqual(world.lines[-1], "remote-resolve src/main.cpp local", "settled all the same")
        found, outcomes, _ = self.judge("merge", "merge takes a side")
        self.assertEqual((found, outcomes), ([("data", "Merge on the conflict of src/main.cpp changed a side before "
                                                       "anything was resolved")], {"merge: a side taken": 1}))

    def test_a_conflict_never_raised_or_settled_silently_is_reported(self) -> None:
        found, outcomes, _ = self.judge(wrong="raises nothing")
        self.assertEqual((found, outcomes), ([("remote", "src/main.cpp was changed on both sides while apart and after "
                                                         "60 s there is no conflict and neither moved")],
                                             {"nothing happened": 1}))
        found, outcomes, _ = self.judge(wrong="takes the host silently")
        self.assertEqual(outcomes, {"taken silently": 1})
        self.assertEqual(found, [("data", "src/main.cpp was changed on both sides while apart and one side was taken "
                                          "without a conflict: the mirror opens with ['// both 5 on the host'], the "
                                          "host's with ['// both 5 on the host']")])

    def test_a_connection_that_fails_is_asked_for_once_more(self) -> None:
        # Soak a732c2b00fd4: the link died while the server started, the
        # project stayed disconnected and the oracle blamed the conflict.
        def fails(times):
            def change(world):
                world.failed_connects = times
            return change
        found, outcomes, world = self.judge(change=fails(1))
        self.assertEqual((found, outcomes), ([], {"local: settled": 1}))
        self.assertEqual(world.lines.count("remote-reconnect"), 2)
        shared: collections.Counter[str] = collections.Counter()
        self.judge(change=fails(2), outcomes=shared)
        found, _, world = self.judge(change=fails(2), outcomes=shared)
        self.assertEqual((found, dict(shared)), ([], {"not connected": 2}))
        self.assertEqual(world.lines.count("remote-reconnect"), 2)
        found, outcomes, _ = self.judge(wrong="raises nothing", change=fails(1))
        self.assertEqual((found[0][0], outcomes), ("remote", {"nothing happened": 1}), "connected, it owes the conflict")

    def test_only_a_disconnect_with_a_reason_is_a_failed_connection(self) -> None:
        world = _ConflictWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        oracle = monkey_oracles.ConflictRows(world, world.mirror, world.host)
        for state, error, failed in (("disconnected", "link dead", True), ("disconnected", "", False),
                                     ("reconnecting", "link dead", False), ("ready", "", False)):
            world.state, world.error = state, error
            self.assertIs(oracle._connect_failed(), failed, (state, error))

    def test_a_mirror_changed_without_a_conflict_is_told_side_by_side(self) -> None:
        found, _, _ = self.judge(wrong="mangles the mirror silently")
        self.assertEqual(found, [("data", "src/main.cpp was changed on both sides while apart and one side was taken "
                                          "without a conflict: the mirror opens with ['mangled'], the host's with "
                                          "['// both 5 on the host']")])

    def test_after_a_merge_the_run_waits_only_until_the_conflict_is_gone(self) -> None:
        _, _, world = self.judge("merge")
        self.assertEqual(world.conflicts, 0, "kept as this machine's before the run goes on")
        self.assertLess(world.now, 20.0, "and no longer than that takes")

    def test_every_outcome_is_counted_each_time(self) -> None:
        for how, wrong, outcome in (
                ("local", "", "local: settled"), ("local", "not settled", "not settled"),
                ("local", "save does nothing", "not made"), ("local", "cannot type", "not made"),
                ("local", "raises nothing", "nothing happened"), ("local", "takes the host silently", "taken silently"),
                ("local", "no rows", "row not ticked"), ("local", "no action row", "no action row"),
                ("remote", "never settles", "remote: not settled"), ("merge", "", "merge: opened"),
                ("merge", "merge opens nothing", "merge: not opened"),
                ("merge", "merge takes a side", "merge: a side taken")):
            shared: collections.Counter[str] = collections.Counter()
            self.judge(how, wrong, outcomes=shared)
            self.judge(how, wrong, outcomes=shared)
            self.assertEqual(dict(shared), {outcome: 2}, (how, wrong))

    def test_an_app_that_died_while_the_conflict_was_made_is_not_reported_here(self) -> None:
        self.assertEqual(self.judge(wrong="cannot type and dies")[:2], ([], {"not made": 1}))
        path = Path(self.tmp.name) / "bytes"
        path.write_bytes(b"caf\xe9\n")
        self.assertEqual(monkey_oracles._text_or_blank(path), "caf\ufffd\n")
        self.assertEqual(monkey_oracles._text_or_blank(Path(self.tmp.name) / "missing"), "")

    def test_rows_that_are_missing_or_do_nothing_are_state_findings(self) -> None:
        for wrong, outcome, said in (
                ("no rows", "row not ticked", "the conflict on src/main.cpp has no row in the Host Conflicts section that a "
                                              "click ticks"),
                ("tick ignored", "row not ticked", "the conflict on src/main.cpp has no row in the Host Conflicts section "
                                                   "that a click ticks"),
                ("no action row", "no action row", "the Host Conflicts section shows no Keep Local row")):
            found, outcomes, _ = self.judge(wrong=wrong)
            self.assertEqual((found, outcomes), ([("state", said)], {outcome: 1}), wrong)

    def test_a_side_left_with_the_wrong_text_is_reported_by_whose_it_is(self) -> None:
        found, outcomes, _ = self.judge("local", "takes the other side")
        self.assertEqual(outcomes, {"local: not settled": 1})
        self.assertEqual(found, [("data", "Keep Local on the conflict of src/main.cpp did not leave both sides with "
                                          "this machine's text: the mirror opens with ['// both 5 on the host'], the "
                                          "host's with ['// both 5 on the host'] (0 conflicts)")])
        found, outcomes, _ = self.judge("remote", "never settles")
        self.assertEqual(outcomes, {"remote: not settled": 1})
        self.assertEqual(found, [("data", "Take Remote on the conflict of src/main.cpp did not leave both sides with "
                                          "the host's text: the mirror opens with ['// both 5 on this machine int main() "
                                          "{}'], the host's with ['// both 5 on the host'] (1 conflicts)")])
        found, outcomes, _ = self.judge("local", "never settles")
        self.assertEqual(found[0][0], "remote", "this machine's text is kept; it is the host that did not get it")
        found, outcomes, _ = self.judge("local", "stays in conflict")
        self.assertEqual((found[0][0], outcomes), ("remote", {"local: not settled": 1}))

    def test_the_waits_are_as_long_as_a_slow_run_allows(self) -> None:
        def raises_late(seconds):
            def change(world):
                world.raises_after = seconds
            return change

        def settles_late(seconds):
            def change(world):
                world.settles_after = seconds
            return change
        limit = monkey_oracles.ConflictRows.RAISE_SECONDS
        self.assertEqual(self.judge(slow=2.0, change=raises_late(1.5 * limit))[1], {"local: settled": 1})
        self.assertEqual(self.judge(slow=2.0, change=raises_late(2.5 * limit))[1], {"nothing happened": 1})
        self.assertIn("after 120 s", self.judge(slow=2.0, change=raises_late(2.5 * limit))[0][0][1])
        limit = monkey_oracles.ConflictRows.SETTLE_SECONDS
        self.assertEqual(self.judge(slow=2.0, change=settles_late(1.5 * limit))[1], {"local: settled": 1})
        self.assertEqual(self.judge(slow=2.0, change=settles_late(2.5 * limit))[1], {"local: not settled": 1})

    def test_what_is_not_judged(self) -> None:
        found, outcomes, world = self.judge(wrong="not settled")
        self.assertEqual((found, outcomes, world.lines), ([], {"not settled": 1}, []))
        for key in ("conflicts", "blocked"):
            world = _ConflictWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
            status = world.query("status")
            status["remote"][key] = 1
            world.query = lambda what, args=None, status=status: status
            oracle = monkey_oracles.ConflictRows(world, world.mirror, world.host)
            self.assertEqual((oracle.run("src/main.cpp", "local", "m"), dict(oracle.outcomes), world.lines),
                             ([], {"not settled": 1}, []), key)
        found, outcomes, world = self.judge(wrong="save does nothing")
        self.assertEqual((found, outcomes), ([], {"not made": 1}))
        self.assertNotIn("remote-reconnect", world.lines)
        found, outcomes, _ = self.judge(wrong="cannot type")
        self.assertEqual((found, outcomes), ([("remote", "a conflict on src/main.cpp could not be made: the editor is "
                                                         "read-only")], {"not made": 1}))
        self.assertEqual(self.judge(wrong="dies")[0], [("remote", "src/main.cpp was changed on both sides while apart "
                                                                  "and after 60 s there is no conflict and neither "
                                                                  "moved")])


class _HistoryWorld:
    """A host terminal: what a program printed stays on the host, a terminal
    of an app started again holds the tail, and a wheel at its top fetches a page."""

    TAIL = 40
    PAGE = 25

    def __init__(self, wrong: str = "") -> None:
        self.wrong = wrong
        self.state = "not ready" if wrong == "not settled" else "ready"
        self.host_rows: list[str] = []
        self.held: list[str] = []
        self.lines: list[str] = []
        self.now = 0.0
        self.printed_at: float | None = None
        self.back_at: float | None = None
        self.prints_after = 1.0
        self.attaches_after = 2.0
        self.pages_after = 0.0
        self.wheeled_at: float | None = None
        self.tail = self.TAIL
        self.above = 0
        self.tabs_before_it = 0
        self.running = True

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        if what == "terminal-output":
            assert args == {"lines": 20000}
            if self.wrong == "terminal gone" and self.back_at is not None:
                raise monkey_oracles.q.QaFailure("no terminal tabs")
            if self.back_at is not None and self.tabs_before_it:
                return {"text": "$ another terminal"}
            return {"text": "\n".join(["$ seq", *self.held, "$ "])}
        assert what == "status"
        return {"projectRoot": "/mirror", "remote": {"state": self.state, "filesPending": 0}}

    def wait_staged(self, limit: float) -> bool | None:
        self.lines.append(f"(staged within {limit:.0f})")
        return {"never staged": False, "an older app": None}.get(self.wrong, True)

    def crash_and_relaunch(self, restore_workspace: bool = False) -> None:
        assert restore_workspace is True, "the remote project is not the one the run names"
        self.lines.append("(killed)")
        self.state, self.held = "offline", []
        self.back_at = self.now

    def ui(self):
        return {} if self.wrong == "no geometry" else {"terminal": {"rect": [0, 400, 800, 200]}}

    def send_line(self, line: str, record: bool = True) -> dict:
        assert record is False
        self.lines.append(line)
        if line.startswith("term "):
            if self.wrong in ("no terminal", "no terminal and dies"):
                self.running = self.wrong == "no terminal"
                raise monkey_oracles.q.QaFailure("no host session")
            self.command = line
            self.printed_at = self.now
        elif line == "term-next":
            assert self.state == "ready", "the adopted terminal comes with the connection"
            self.tabs_before_it -= 1
        elif line.startswith("pointer wheel "):
            assert line == "pointer wheel 400.0 500.0 -40", line
            if self.wheeled_at is None:
                self.wheeled_at = self.now
        return {"ok": True}

    def _page(self) -> None:
        first = max(0, self.above - self.PAGE)
        page = self.host_rows[first:self.above]
        self.above = first
        if self.wrong == "page twice":
            page = page + page[-1:]
        if self.wrong == "page reversed":
            page = page[::-1]
        if self.wrong == "page skips a line":
            page = page[:1] + page[2:]
        self.held = page + self.held

    def tick(self, now: float) -> None:
        self.now = now
        if (self.wrong == "dies while paging" and self.wheeled_at is not None) or \
                (self.wrong == "dies while apart" and self.back_at is not None):
            self.running = False
        if self.printed_at is not None and now - self.printed_at >= self.prints_after and not self.host_rows \
                and self.wrong != "prints nothing":
            tag = re.search(r"sed s/\^/(QA-H\d+-)/", self.command).group(1)
            count = int(re.search(r"seq 1 (\d+)", self.command).group(1))
            self.host_rows = [f"{tag}{n}" for n in range(1, count + 1)]
            self.held = list(self.host_rows)
        if self.back_at is not None and now - self.back_at >= self.attaches_after and self.state == "offline" \
                and self.wrong != "never back":
            self.state = "ready"
            tail = len(self.host_rows) if self.wrong == "holds it all" else self.tail
            self.held = [] if self.wrong == "no tail" else self.host_rows[-tail:]
            self.above = len(self.host_rows) - tail
            if self.wrong == "tail loses its end":
                self.held = self.held[:-1]
        if self.wheeled_at is not None and now - self.wheeled_at >= self.pages_after \
                and self.wrong != "never pages" and self.above > 0:
            self.wheeled_at = None
            self._page()


class HostHistoryTest(unittest.TestCase):
    def judge(self, wrong: str = "", slow: float = 1.0, lines: int = 100, change=None, outcomes=None):
        world = _HistoryWorld(wrong)
        if change:
            change(world)
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.HostHistory(world, Path("/mirror"), world.wait_staged)
            if outcomes is not None:
                oracle.outcomes = outcomes
            found = oracle.run(7, lines)
        return found, dict(oracle.outcomes), world

    def test_a_terminal_that_pages_every_line_back_once_in_order_is_clean(self) -> None:
        found, outcomes, world = self.judge()
        self.assertEqual((found, outcomes), ([], {"paged": 1}))
        self.assertEqual(world.held, [f"QA-H7-{n}" for n in range(1, 101)])
        self.assertEqual(world.lines[:4], ["set-setting terminal.restore_sessions true",
                                           'term sh -c "seq 1 100 | sed s/^/QA-H7-/; exec sh"',
                                           "(staged within 20)", "(killed)"])
        self.assertEqual(self.judge(slow=2.0)[2].lines[2], "(staged within 40)")
        self.assertEqual(self.judge("an older app")[1], {"paged": 1}, "one that cannot say so is not waited for")
        self.assertEqual(set(world.lines[4:]), {"pointer wheel 400.0 500.0 -40"})
        self.assertEqual(len(world.lines[4:]), 3, "a wheel a page, and none once line 1 is there")
        self.assertIn("seq 1 1500 ", self.judge(lines=monkey_oracles.HOST_HISTORY_LINES)[2].lines[1])

    def test_a_terminal_adopted_behind_the_one_in_front_is_brought_forward(self) -> None:
        def change(world):
            world.tabs_before_it = 2
        found, outcomes, world = self.judge(change=change)
        self.assertEqual((found, outcomes), ([], {"paged": 1}))
        self.assertEqual(world.lines[4:6], ["term-next", "term-next"])
        self.assertNotIn("term-next", world.lines[6:])

    def test_a_terminal_given_everything_at_once_is_clean_and_counted_apart(self) -> None:
        found, outcomes, world = self.judge("holds it all")
        self.assertEqual((found, outcomes), ([], {"held whole": 1}))
        self.assertEqual(world.lines[4:], [], "nothing to page")

    def test_lines_lost_doubled_or_out_of_order_are_data_findings(self) -> None:
        said = "a host terminal that printed 100 lines and was given 40 of them when the app started again " \
               "holds, scrolled to its top, "
        for wrong, what in (("never pages", "only lines 61 to 100 of 100"),
                            ("page twice", "line 10 twice"),
                            ("page reversed", "line 9 after line 10"),
                            ("page skips a line", "line 2 missing between 1 and 3")):
            found, outcomes, _ = self.judge(wrong)
            self.assertEqual((found, outcomes), ([("data", said + what)], {"paged": 1, "wrong": 1}), wrong)
        found, outcomes, _ = self.judge("no geometry")
        self.assertEqual(found, [("data", said + "only lines 61 to 100 of 100")])

    def test_a_tail_that_does_not_come_back_is_a_remote_finding(self) -> None:
        for wrong in ("never back", "no tail", "tail loses its end"):
            found, outcomes, world = self.judge(wrong)
            self.assertEqual((found, outcomes), ([("remote", "a host terminal that printed 100 lines did not show its "
                                                             "last one again 60 s after the app was started "
                                                             "again")], {"tail not back": 1}), wrong)
            self.assertLessEqual(set(world.lines[4:]), {"term-next"}, "looked for, and nothing scrolled")

    def test_the_waits_are_as_long_as_a_slow_run_allows(self) -> None:
        def late(name, seconds):
            def change(world):
                setattr(world, name, seconds)
            return change
        for name, limit, outcome in (("prints_after", monkey_oracles.HostHistory.PRINT_SECONDS, "not printed"),
                                     ("attaches_after", monkey_oracles.HostHistory.ATTACH_SECONDS, "tail not back")):
            self.assertEqual(self.judge(slow=2.0, change=late(name, 1.5 * limit))[1], {"paged": 1}, name)
            self.assertEqual(self.judge(slow=2.0, change=late(name, 2.5 * limit))[1], {outcome: 1}, name)
        limit = monkey_oracles.HostHistory.PAGE_SECONDS
        self.assertEqual(self.judge(slow=2.0, change=late("pages_after", 1.5 * limit))[1], {"paged": 1})
        self.assertEqual(self.judge(slow=2.0, change=late("pages_after", 2.5 * limit))[1], {"paged": 1, "wrong": 1})
        self.assertIn("120 s after", self.judge("never back", slow=2.0)[0][0][1])

    def test_a_tail_of_one_line_or_none_tagged_is_paged_all_the_same(self) -> None:
        def tail(rows):
            def change(world):
                world.tail = rows
            return change
        self.assertEqual(self.judge(change=tail(1))[:2], ([], {"paged": 1}))
        self.assertEqual(self.judge(change=tail(2))[:2], ([], {"paged": 1}))

    def test_every_outcome_is_counted_each_time(self) -> None:
        for wrong, outcome in (("", {"paged": 2}), ("holds it all", {"held whole": 2}), ("not settled", {"not settled": 2}),
                               ("prints nothing", {"not printed": 2}),
                               ("never staged", {"session not written": 2}), ("never back", {"tail not back": 2}),
                               ("no terminal", {"not made": 2}), ("dies while paging", {"app died": 2}),
                               ("never pages", {"paged": 2, "wrong": 2})):
            shared: collections.Counter[str] = collections.Counter()
            self.judge(wrong, outcomes=shared)
            self.judge(wrong, outcomes=shared)
            self.assertEqual(dict(shared), outcome, wrong)

    def test_an_app_that_died_is_not_reported_here(self) -> None:
        self.assertEqual(self.judge("dies while apart")[:2], ([], {"tail not back": 1}))
        self.assertEqual(self.judge("no terminal and dies")[:2], ([], {"not made": 1}))

    def test_a_terminal_that_cannot_be_read_reads_as_empty(self) -> None:
        self.assertEqual(self.judge("terminal gone")[1], {"tail not back": 1})
        world = _HistoryWorld()
        world.query = lambda what, args=None: {}
        self.assertEqual(monkey_oracles.HostHistory(world, Path("/mirror"), world.wait_staged)._text(), "")
        world.query = mock.Mock(side_effect=monkey_oracles.q.QaFailure("gone"))
        self.assertEqual(monkey_oracles.HostHistory(world, Path("/mirror"), world.wait_staged)._text(), "")

    def test_the_verdict_names_the_first_thing_wrong(self) -> None:
        verdict = monkey_oracles.history_verdict
        self.assertEqual((verdict([1, 2, 3, 4], 4), verdict([], 4)), (None, "none of its 4 lines"))
        self.assertEqual((verdict([3, 4], 4), verdict([1, 2, 4], 4)),
                         ("only lines 3 to 4 of 4", "line 3 missing between 2 and 4"))
        self.assertEqual((verdict([1, 2, 2, 3, 4], 4), verdict([3, 1, 2, 4], 4), verdict([1, 2, 3], 4)),
                         ("line 2 twice", "line 1 after line 3", "its last line is 3 of 4"))
        self.assertEqual(monkey_oracles.history_rows("$ seq\nQA-H7-1\nQA-H7-2  \n(gap)\nQA-H7-4\nQA-H70-9\n", "QA-H7-"),
                         [1, 2, 4])

    def test_what_is_not_judged(self) -> None:
        found, outcomes, world = self.judge("not settled")
        self.assertEqual((found, outcomes, world.lines), ([], {"not settled": 1}, []))
        found, outcomes, world = self.judge("prints nothing")
        self.assertEqual((found, outcomes, len(world.lines)), ([], {"not printed": 1}, 2))
        found, outcomes, world = self.judge("never staged")
        self.assertEqual((found, outcomes, world.lines[-1]), ([], {"session not written": 1}, "(staged within 20)"))
        found, outcomes, _ = self.judge("no terminal")
        self.assertEqual((found, outcomes), ([("remote", "a host terminal's history could not be paged: no host "
                                                         "session")], {"not made": 1}))
        self.assertEqual(self.judge("dies while paging")[:2], ([], {"app died": 1}))


class _PullWorld:
    """A project whose mirror takes the host's rewrite of the cut file some
    time after the link is back -- or in one of the ways it must not."""

    def __init__(self, root: Path, wrong: str = "", had_old: bool = True, arrives_after: float = 3.0) -> None:
        self.wrong = wrong
        self.mirror, self.host = root / "mirror", root / "host"
        self.mirror.mkdir(parents=True)
        self.host.mkdir()
        self.old = monkey_oracles.pull_cut_bytes(1, blocks=3)
        if had_old:
            (self.mirror / monkey_oracles.PULL_CUT_FILE).write_bytes(self.old)
            (self.host / monkey_oracles.PULL_CUT_FILE).write_bytes(self.old)
        self.arrives_after = arrives_after
        self.owes_after = 0.0
        self.state = "not ready" if wrong == "not settled" else "ready"
        self.faults: list[str] = []
        self.lines: list[str] = []
        self.now = 0.0
        self.back_at: float | None = None
        self.running = True

    def alive(self) -> bool:
        return self.running

    @staticmethod
    def _bytes(path: Path) -> bytes | None:
        return path.read_bytes() if path.exists() else None

    def _host_file(self) -> bytes:
        return self._bytes(self.host / monkey_oracles.PULL_CUT_FILE) or b""

    def query(self, what, args=None):
        assert what == "status"
        if self.wrong == "whole at once" and (self.host / monkey_oracles.PULL_CUT_FILE).exists():
            (self.mirror / monkey_oracles.PULL_CUT_FILE).write_bytes(self._host_file())
        differs = self._bytes(self.host / monkey_oracles.PULL_CUT_FILE) != \
            self._bytes(self.mirror / monkey_oracles.PULL_CUT_FILE)
        pending = int(self.state == "ready" and self.wrong != "owes nothing" and not self.faults and differs
                      and self.now >= self.owes_after)
        return {"projectRoot": str(self.mirror), "remote": {"state": self.state, "filesPending": pending}}

    def fault(self, kind: str) -> int:
        self.faults.append(kind)
        file = self.mirror / monkey_oracles.PULL_CUT_FILE
        new = self._host_file()
        if kind == "server" and self.wrong == "part at the cut":
            file.write_bytes(new[:1000])
        if kind == "server" and self.wrong == "whole at the cut":
            file.write_bytes(new)
        return 1

    def send_line(self, line: str, record: bool = True) -> dict:
        assert record is False
        self.lines.append(line)
        self.back_at = self.now
        return {"ok": True}

    def tick(self, now: float) -> None:
        self.now = now
        if self.back_at is None or self.wrong == "never arrives":
            return
        file = self.mirror / monkey_oracles.PULL_CUT_FILE
        new = self._host_file()
        if self.wrong == "dies" and now - self.back_at >= 1.0:
            self.running = False
        elif self.wrong == "mixes on the way" and now - self.back_at >= 1.0:
            file.write_bytes(new[:monkey_oracles.PULL_CUT_BLOCK] + self.old[monkey_oracles.PULL_CUT_BLOCK:])
        elif now - self.back_at >= self.arrives_after:
            file.write_bytes(new)


class PullCutTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def judge(self, wrong: str = "", slow: float = 1.0, runs: int = 1, outcomes=None, **world_args):
        world = _PullWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong, **world_args)
        clock = _FaultClock(world)
        blocks = functools.partial(monkey_oracles.pull_cut_bytes, blocks=3)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow), \
                mock.patch.object(monkey_oracles, "pull_cut_bytes", blocks):
            oracle = monkey_oracles.PullCut(world, world, world.mirror, world.host)
            if outcomes is not None:
                oracle.outcomes = outcomes
            for run in range(runs):
                found = oracle.run(7 + run)
                world.faults, world.back_at = [], None
                world.old = (world.mirror / monkey_oracles.PULL_CUT_FILE).read_bytes() \
                    if (world.mirror / monkey_oracles.PULL_CUT_FILE).exists() else world.old
        return found, dict(oracle.outcomes), world

    def test_a_file_that_stays_old_until_it_is_whole_is_clean(self) -> None:
        found, outcomes, world = self.judge()
        self.assertEqual((found, outcomes), ([], {"cut on the old, then whole": 1}))
        self.assertEqual(world.faults, [], "reset by the helper")
        found, outcomes, world = self.judge(had_old=False)
        self.assertEqual((found, outcomes), ([], {"cut on the old, then whole": 1}), "no file yet is the old state")
        self.assertEqual((world.mirror / monkey_oracles.PULL_CUT_FILE).read_bytes(),
                         monkey_oracles.pull_cut_bytes(7, blocks=3))

    def test_the_host_is_stopped_then_killed_once_the_download_is_owed_and_the_link_asked_back(self) -> None:
        world = _PullWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        clock = _FaultClock(world)
        seen: list[tuple[str, bytes]] = []
        fault = world.fault
        world.fault = lambda kind: (seen.append((kind, world._host_file()[:6])), fault(kind))[1]
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles, "pull_cut_bytes",
                                  functools.partial(monkey_oracles.pull_cut_bytes, blocks=3)):
            monkey_oracles.PullCut(world, world, world.mirror, world.host).run(9)
        self.assertEqual(seen, [("stall", b"pull 9"), ("server", b"pull 9")], "the host holds the new file at the cut")
        self.assertEqual(world.lines, ["remote-reconnect"])
        self.assertAlmostEqual(clock.now, 3.0, delta=0.01, msg="no wait before the cut: the download was owed at once")

    def test_a_download_never_owed_is_cut_all_the_same_after_the_start_limit(self) -> None:
        limit = monkey_oracles.PullCut.START_SECONDS
        for slow in (1.0, 2.0):
            world = _PullWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), "owes nothing")
            clock = _FaultClock(world)
            cut_at: list[float] = []
            fault = world.fault
            world.fault = lambda kind: (cut_at.append(clock.now), fault(kind))[1]
            with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                    mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                    mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow), \
                    mock.patch.object(monkey_oracles, "pull_cut_bytes",
                                      functools.partial(monkey_oracles.pull_cut_bytes, blocks=3)):
                oracle = monkey_oracles.PullCut(world, world, world.mirror, world.host)
                self.assertEqual(oracle.run(9), [])
            self.assertAlmostEqual(cut_at[0], limit * slow, delta=0.05)

    def test_a_file_already_whole_is_cut_at_once(self) -> None:
        found, outcomes, world = self.judge("whole at the cut")
        self.assertEqual((found, outcomes), ([], {"cut on the new, then whole": 1}))

    def test_a_part_or_a_mix_is_a_data_finding(self) -> None:
        found, outcomes, _ = self.judge("part at the cut")
        self.assertEqual(found, [("data", "a pull cut mid-transfer left qa-pull-cut.bin in the mirror as the first "
                                          "1000 bytes of the new content")])
        self.assertEqual(outcomes, {"mixed at the cut": 1})
        found, outcomes, world = self.judge("mixes on the way")
        self.assertEqual(found, [("data", "after a pull cut mid-transfer qa-pull-cut.bin was in the mirror as the new "
                                          "content up to byte 65541, then the old (196608 bytes)")])
        self.assertEqual(outcomes, {"mixed after the cut": 1})
        self.assertEqual(world.lines, ["remote-reconnect"])

    def test_a_pull_that_never_completes_is_a_remote_finding_after_the_limit(self) -> None:
        limit = monkey_oracles.PullCut.ARRIVE_SECONDS
        found, outcomes, _ = self.judge("never arrives")
        self.assertEqual(found, [("remote", "a pull cut mid-transfer did not complete once the link was back: "
                                            "qa-pull-cut.bin is still the old content after 180 s (state ready, "
                                            "0 pending)")])
        self.assertEqual(outcomes, {"never arrived": 1})
        self.assertEqual(self.judge(slow=2.0, arrives_after=1.5 * limit)[1], {"cut on the old, then whole": 1})
        self.assertEqual(self.judge(slow=2.0, arrives_after=2.5 * limit)[1], {"never arrived": 1})
        self.assertIn("after 360 s", self.judge(slow=2.0, arrives_after=2.5 * limit)[0][0][1])

    def test_an_unsettled_project_or_a_dead_app_is_not_judged(self) -> None:
        found, outcomes, world = self.judge("not settled", runs=2)
        self.assertEqual((found, outcomes, world.lines), ([], {"not settled": 2}, []))
        self.assertFalse((world.host / monkey_oracles.PULL_CUT_FILE).read_bytes() !=
                         monkey_oracles.pull_cut_bytes(1, blocks=3), "the host is not touched")
        self.assertEqual(self.judge("dies")[:2], ([], {"app died": 1}))

    def cut_at(self, wrong: str = "", owes_after: float = 0.0, had_old: bool = True) -> float:
        world = _PullWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong, had_old=had_old)
        world.owes_after = owes_after
        clock = _FaultClock(world)
        cut_at: list[float] = []
        fault = world.fault
        world.fault = lambda kind: (cut_at.append(clock.now), fault(kind))[1]
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles, "pull_cut_bytes",
                                  functools.partial(monkey_oracles.pull_cut_bytes, blocks=3)):
            monkey_oracles.PullCut(world, world, world.mirror, world.host).run(9)
        return cut_at[0]

    def test_the_cut_waits_for_the_download_to_be_owed_or_the_file_to_be_whole(self) -> None:
        self.assertAlmostEqual(self.cut_at(owes_after=1.0), 1.0, delta=0.05)
        self.assertAlmostEqual(self.cut_at(owes_after=1.0, had_old=False), 1.0, delta=0.05,
                               msg="no file yet is not the whole file")
        self.assertAlmostEqual(self.cut_at("whole at once", owes_after=99.0), 0.0, delta=0.05,
                               msg="a file already whole is not waited on")

    def test_every_outcome_is_counted_each_time(self) -> None:
        for wrong, outcome in (("part at the cut", "mixed at the cut"), ("mixes on the way", "mixed after the cut"),
                               ("dies", "app died"), ("never arrives", "never arrived")):
            shared: collections.Counter[str] = collections.Counter()
            self.judge(wrong, outcomes=shared)
            self.judge(wrong, outcomes=shared)
            self.assertEqual(dict(shared), {outcome: 2}, wrong)

    def test_the_file_and_what_it_holds_are_told_apart(self) -> None:
        whole = monkey_oracles.pull_cut_bytes(1)
        self.assertEqual((len(whole), whole[:15], whole[15:17], whole[-1:]),
                         (384 * 65536, b"pull 1 block 0\n", b"..", b"."))
        old, new = monkey_oracles.pull_cut_bytes(1, blocks=3), monkey_oracles.pull_cut_bytes(2, blocks=3)
        which = monkey_oracles.which_version
        self.assertEqual((which(old, old, new), which(new, old, new), which(None, None, new)), ("old", "new", "old"))
        self.assertEqual(which(None, old, new), "no file, where the old content was")
        self.assertEqual(which(b"", None, new), "an empty file")
        self.assertEqual(which(new[:100], old, new), "the first 100 bytes of the new content")
        self.assertEqual(which(new + b"x", old, new), "neither content (196609 bytes, as the new up to byte 196608)")
        self.assertEqual(which(b"zzz", None, new), "neither content (3 bytes, as the new up to byte 0)")
        self.assertEqual(which(b"zzz", old, new), "neither content (3 bytes, as the new up to byte 0)")
        self.assertEqual(which(new[:70000] + b"z" * 10, old, new),
                         "neither content (70010 bytes, as the new up to byte 70000)")
        self.assertEqual(which(new[:70000] + old[70000:], old, new),
                         "the new content up to byte 131077, then the old (196608 bytes)")

    def test_the_outcomes_count_every_cut(self) -> None:
        self.assertEqual(self.judge(runs=2)[1], {"cut on the old, then whole": 2})
        self.assertEqual(self.judge("never arrives", runs=2)[1], {"never arrived": 1, "not settled": 1},
                         "a project still owing the file is not cut again")


class ReminderClockTest(unittest.TestCase):
    def judge(self, wrong: str = "", change=None, lands_after: float = 0.0, slow: float = 1.0):
        app = _ReminderApp(wrong, lands_after)
        if change:
            change(app)
        clock = _FaultClock(app)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.ReminderClock(app)
            found = oracle.run()
        return [detail for kind, detail in found if kind == "state"], dict(oracle.outcomes), app

    def test_the_clock_moves_to_the_earliest_pending_reminder_and_what_is_due_rings(self) -> None:
        found, outcomes, app = self.judge()
        self.assertEqual((found, outcomes), ([], {"rang:2": 1}))
        self.assertEqual(app.asked, [None, {"advance": 59}, None],
                         "to the earliest time still ahead, held ones aside, then how the clock stands")

    def test_a_ring_is_waited_for_as_long_as_a_slow_run_allows(self) -> None:
        limit = monkey_oracles.ReminderClock.TOLD_SECONDS
        found, outcomes, app = self.judge(lands_after=0.5 * limit)
        self.assertEqual((found, outcomes), ([], {"rang:2": 1}), "a ring lands once its claim in the file is won")
        self.assertEqual(self.judge(lands_after=1.5 * limit, slow=2.0)[1], {"rang:2": 1})
        found, outcomes, app = self.judge(lands_after=1.5 * limit)
        self.assertEqual(outcomes, {"disagreed": 1})
        self.assertTrue(found[0].startswith("the reminder of work/plan.md was due at 1060 and at ") and
                        found[0].endswith(" it has not rung (due 1060, unseen False)"), found)

    def test_a_reminder_due_this_very_second_or_without_a_time_is_not_pending(self) -> None:
        def due_now(app):
            app.reminders = [{"note": "now.md", "due": 1000, "unseen": False}]
        self.assertEqual(self.judge(change=due_now)[1], {"nothing pending": 1})

        class Bare:
            def query(self, what, args=None):
                return {"now": 0, "reminders": [{"note": "x.md"}]}
        oracle = monkey_oracles.ReminderClock(Bare())
        self.assertEqual((oracle.run(), oracle.run()), ([], []))
        self.assertEqual(dict(oracle.outcomes), {"nothing pending": 2})

    def test_the_outcomes_count_every_move_of_the_clock(self) -> None:
        app = _ReminderApp()
        clock = _FaultClock(app)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 1.0):
            oracle = monkey_oracles.ReminderClock(app)
            oracle.run()
            app.reminders.append({"note": "next.md", "due": app.now + 30, "unseen": False})
            oracle.run()
            app.reminders.append({"note": "third.md", "due": app.now + 30, "unseen": False})
            app.wrong = "rings nothing"
            oracle.run()
            app.reminders.append({"note": "fourth.md", "due": app.now + 30, "unseen": False})
            oracle.run()
            app.wrong = "does not answer"
            oracle.run()
            oracle.run()
        self.assertEqual(dict(oracle.outcomes), {"rang:2": 1, "rang:1": 1, "disagreed": 2, "no answer": 2})

    def test_a_notice_is_waited_for_as_long_as_a_slow_run_allows(self) -> None:
        class Late:
            def __init__(self, clock, at):
                self.clock, self.at = clock, at

            def query(self, what, args=None):
                return [{"message": None}, {"message": "Reminder: plan"}] if self.clock.now >= self.at else []
        for at, told in ((1.5 * monkey_oracles.ReminderClock.TOLD_SECONDS, True),
                         (2.5 * monkey_oracles.ReminderClock.TOLD_SECONDS, False)):
            clock = _FaultClock(type("World", (), {"tick": lambda self, now: None})())
            with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                    mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                    mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
                self.assertEqual(monkey_oracles.ReminderClock(Late(clock, at))._told("Reminder: plan"), told)

    def test_the_edges_of_what_has_rung(self) -> None:
        judge = monkey_oracles.ReminderClock.judge

        def row(due=None, unseen=False):
            return {"note": "n.md", "unseen": unseen, **({} if due is None else {"due": due})}
        self.assertEqual(judge({"now": 0, "reminders": [row()]}, {"now": 5, "reminders": [row(0, True)]}), ([], []),
                         "a reminder without a time was not due")
        self.assertEqual(judge({"now": 10, "reminders": [row(10)]}, {"now": 20, "reminders": [row(10)]}), ([], []),
                         "one due at the second the clock stood at is the launch hold's")
        self.assertEqual(judge({"now": 10, "reminders": [row(20)]}, {"now": 20, "reminders": [row(0, True)]}),
                         ([], ["n.md"]), "one due at the second the clock reached has rung")
        self.assertEqual(judge({"now": 10, "reminders": [row(20)]}, {"now": 20, "reminders": [row(unseen=True)]}),
                         ([], ["n.md"]), "a rung reminder with no next time")
        wrong, rung = judge({"now": 10, "reminders": [row(15)]}, {"now": 20, "reminders": [row(20, True)]})
        self.assertEqual((len(wrong), rung), (1, []), "a next time that is already here is not a next time")
        self.assertEqual(judge({"now": 10, "reminders": [row(10)]}, {"now": 10, "reminders": [row(10, True)]}),
                         ([], []), "a clock that did not move judges nothing")
        wrong, _ = judge({"now": 10, "reminders": [row(90)]}, {"now": 20, "reminders": [row(95)]})
        self.assertEqual(wrong, ["the reminder of n.md is due at 90 and at 20 it has rung or moved (due 95, unseen False)"])

    def test_with_nothing_pending_the_clock_is_left_alone(self) -> None:
        def none_pending(app):
            app.reminders = [r for r in app.reminders if r["due"] <= app.now]
        found, outcomes, app = self.judge(change=none_pending)
        self.assertEqual((found, outcomes, app.asked), ([], {"nothing pending": 1}, [None]))

    def test_a_reminder_that_does_not_ring_is_reported(self) -> None:
        found, outcomes, _ = self.judge("rings nothing")
        self.assertEqual(outcomes, {"disagreed": 1})
        self.assertEqual(found, [
            "the reminder of work/plan.md was due at 1060 and at 1061 it has not rung (due 1060, unseen False)",
            "the reminder of daily.md was due at 1060 and at 1061 it has not rung (due 1060, unseen False)"])

    def test_a_recurring_reminder_left_due_is_reported(self) -> None:
        found, _, _ = self.judge("stays due")
        self.assertEqual(found, ["the reminder of daily.md was due at 1060 and at 1061 it has not rung "
                                 "(due 1060, unseen True)"])

    def test_a_reminder_rung_before_its_time_is_reported(self) -> None:
        found, _, _ = self.judge("rings everything")
        self.assertEqual(found, ["the reminder of later.md is due at 5000 and at 1061 it has rung or moved "
                                 "(due 0, unseen True)"])

    def test_a_ring_no_notice_names_is_reported(self) -> None:
        found, _, _ = self.judge("tells nobody")
        self.assertEqual(found, ["the reminder of work/plan.md rang and no notice names the note",
                                 "the reminder of daily.md rang and no notice names the note"])

    def test_a_reminder_gone_after_the_move_is_reported(self) -> None:
        found, _, _ = self.judge("forgets one")
        self.assertEqual(found, ["the reminder of work/plan.md is gone after the clock moved"])

    def test_an_app_that_does_not_answer_is_another_oracles(self) -> None:
        self.assertEqual(self.judge("does not answer")[:2], ([], {"no answer": 1}))


class _NotesWorld:
    """Two notes folders and a sync between them: each tick it copies what
    differs both ways (the newer wins by a counter), unless told to be wrong."""

    def __init__(self, root: Path, wrong: str = "") -> None:
        self.wrong = wrong
        self.hub = root / "hub"
        self.local = root / "local"
        for side in (self.hub, self.local):
            (side / ".sync").mkdir(parents=True)
            (side / ".sync" / "table").write_text(side.name)
            (side / "plan.md").write_text("plan\n")
        (self.hub / "Hub 1").mkdir()
        (self.hub / "Hub 1" / "inside.md").write_text("from the hub\n")
        (self.local / "mine.md").write_text("from here\n")
        self.state = "syncing"
        self.waiting = 2
        self.problems: list = []
        self.running = True
        self.linked = True
        self.ticks = 0
        self.lines: list[str] = []

    def alive(self) -> bool:
        return self.running

    def send_line(self, line: str, record: bool = True, **_):
        assert record is False, "the oracle's own line is not recorded: a replay's check sends it again"
        if self.wrong == "takes no line":
            raise monkey_oracles.q.QaFailure("no answer")
        self.lines.append(line)
        if self.wrong in ("syncs again after", "waits again after"):
            self.ticks, self.state, self.waiting = 2, "syncing", 2
        return {"ok": True}

    def ui(self):
        if self.wrong == "does not answer":
            raise monkey_oracles.q.QaFailure("no answer")
        if not self.linked:
            return {}
        return {"notesSync": {"state": self.state, "waiting": self.waiting, "problems": self.problems,
                              "text": "Syncing"}}

    def tick(self, now: float) -> None:
        self.ticks += 1
        if self.wrong in ("never settles", "stopped"):
            return
        if self.ticks == 2 and self.wrong != "says synced early":
            self._copy()
        if self.ticks >= 3 or self.wrong == "says synced early":
            self.state, self.waiting = "synced", 0
        if self.wrong == "syncs again after" and self.ticks >= 6:
            self.state = "syncing"
        if self.wrong == "waits again after" and self.ticks >= 6:
            self.waiting = 1
        if self.wrong == "asks after" and self.ticks >= 6:
            self.problems = [{"row": "held"}]

    def _copy(self) -> None:
        if self.wrong == "one way only" or not self.lines or set(self.lines) != {"notes-sync"}:
            pairs = [(self.hub, self.local)]
        else:
            pairs = [(self.hub, self.local), (self.local, self.hub)]
        for source, target in pairs:
            for path in source.rglob("*.md"):
                rel = path.relative_to(source)
                if rel.parts[0] == ".sync" or (self.wrong == "loses a folder" and len(rel.parts) > 1):
                    continue
                (target / rel).parent.mkdir(parents=True, exist_ok=True)
                (target / rel).write_text(path.read_text())


class NotesConvergenceTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def judge(self, wrong: str = "", change=None, end_by=None, checks: int = 1, slow: float = 1.0):
        world = _NotesWorld(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong)
        if change:
            change(world)
        clock = _FaultClock(world)
        with mock.patch.object(monkey_oracles.time, "monotonic", clock.monotonic), \
                mock.patch.object(monkey_oracles.time, "sleep", clock.sleep), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", slow):
            oracle = monkey_oracles.NotesConvergence(world, world.hub, world.local)
            oracle.end_by = end_by
            for _ in range(checks):
                found = oracle.check()
                if end_by is not None:
                    oracle.end_by = clock.now + end_by
        return found, dict(oracle.outcomes), oracle, clock

    def test_folders_that_end_alike_are_clean_and_the_syncs_own_folder_is_not_compared(self) -> None:
        found, outcomes, oracle, _ = self.judge()
        self.assertEqual((found, outcomes), ([], {"agreed:3": 1}))
        self.assertEqual(oracle.app.lines, ["notes-sync"], "a note written here by another program travels when "
                                                           "a sync is asked for: asked once, before judging")
        self.assertEqual(sorted(monkey_oracles.notes_tree(oracle.hub)), ["Hub 1/inside.md", "mine.md", "plan.md"])
        self.assertEqual(monkey_oracles.notes_tree(Path(self.tmp.name) / "missing"), {})

    def test_the_second_clients_changes_are_exactly_what_each_says(self) -> None:
        hub = Path(tempfile.mkdtemp(dir=self.tmp.name)) / "deep" / "notes"
        change = monkey_oracles.apply_to_notes_hub
        self.assertEqual(monkey_oracles.NOTES_HUB_OPS, ("create", "rewrite", "append", "delete", "folder", "rename"))
        for op in ("rewrite", "append", "delete", "rename"):
            self.assertEqual(change(hub, op, 1), f"nothing to {op}")
        self.assertEqual(change(hub, "create", 1), "created hub-1.md")
        self.assertEqual((hub / "hub-1.md").read_text(), "# From the hub 1\nwritten on another machine\n")
        self.assertEqual(change(hub, "folder", 2), "created Hub 2/inside-2.md")
        self.assertEqual(change(hub, "folder", 2), "created Hub 2/inside-2.md", "the folder may be there already")
        self.assertEqual((hub / "Hub 2" / "inside-2.md").read_text(), "# Inside 2\nfrom the other machine\n")
        (hub / ".sync").mkdir()
        (hub / ".sync" / "state.md").write_text("the hub's own")
        (hub / "not-a-note.txt").write_text("left alone")
        (hub / "folder.md").mkdir()
        self.assertEqual(change(hub, "append", 3), "appended to hub-1.md", "by the counter among the notes, sorted")
        self.assertEqual((hub / "hub-1.md").read_text(),
                         "# From the hub 1\nwritten on another machine\nadded by the other machine 3\n")
        self.assertEqual(change(hub, "rewrite", 4), "rewrote Hub 2/inside-2.md")
        self.assertEqual((hub / "Hub 2" / "inside-2.md").read_text(), "# Rewritten 4\nby the other machine\n")
        self.assertEqual(change(hub, "rename", 5), "renamed hub-1.md to hub-1-moved-5.md")
        self.assertEqual(change(hub, "rename", 4), "renamed Hub 2/inside-2.md to Hub 2/inside-2-moved-4.md")
        self.assertEqual(sorted(path.relative_to(hub).as_posix() for path in hub.rglob("*") if path.is_file()),
                         [".sync/state.md", "Hub 2/inside-2-moved-4.md", "hub-1-moved-5.md", "not-a-note.txt"])
        self.assertEqual(change(hub, "delete", 6), "deleted Hub 2/inside-2-moved-4.md")
        self.assertEqual(change(hub, "delete", 7), "deleted hub-1-moved-5.md")
        self.assertEqual(change(hub, "delete", 8), "nothing to delete")
        self.assertEqual((hub / ".sync" / "state.md").read_text(), "the hub's own")
        with self.assertRaisesRegex(ValueError, "unknown notes hub change 'burn'"):
            change(hub, "create", 9) and change(hub, "burn", 9)

    def test_a_note_that_cannot_be_read_is_in_the_tree_as_such(self) -> None:
        root = Path(tempfile.mkdtemp(dir=self.tmp.name))
        (root / "kept.md").write_text("x")
        with mock.patch.object(monkey_oracles, "_sha256_file", lambda path: None):
            self.assertEqual(monkey_oracles.notes_tree(root), {"kept.md": "unreadable"})

    def test_a_new_oracle_has_no_evidence_and_no_end_and_a_slow_run_waits_longer(self) -> None:
        oracle = monkey_oracles.NotesConvergence(mock.Mock(), Path("/hub"), Path("/local"))
        self.assertEqual((oracle.evidence, oracle.end_by, dict(oracle.outcomes)), ({}, None, {}))
        with mock.patch.object(monkey_oracles.time, "monotonic", lambda: 100.0), \
                mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            self.assertEqual(oracle._wait_end(10.0), 120.0)
            oracle.end_by = 110.0
            self.assertEqual(oracle._wait_end(10.0), 110.0)
            oracle.end_by = 130.0
            self.assertEqual(oracle._wait_end(10.0), 120.0)

    def test_the_outcomes_count_every_check(self) -> None:
        def stopped(world):
            world.state = "stopped"

        def unlinked(world):
            world.linked = False
        for wrong, change, end_by, outcome in (
                ("", None, None, "agreed:3"), ("one way only", None, None, "differ"),
                ("never settles", None, None, "unsettled"), ("never settles", None, 5.0, "out-of-time"),
                ("stopped", stopped, None, "asked the user"), ("", unlinked, None, "unlinked"),
                ("takes no line", None, None, "unlinked")):
            self.assertEqual(self.judge(wrong, change=change, end_by=end_by, checks=2)[1], {outcome: 2}, outcome)

    def test_it_compares_only_once_the_sync_says_synced_with_nothing_waiting(self) -> None:
        def waiting(world):
            world.wrong = "says synced early"
            world.waiting = 1
            world.state = "synced"
        found, outcomes, _, _ = self.judge(change=waiting)
        self.assertEqual(outcomes, {"differ": 1}, "synced with a note waiting is not yet synced; once it says "
                                                  "none is, the folders are compared")

    def test_a_change_on_one_side_only_is_reported_with_which_side_has_it(self) -> None:
        found, outcomes, oracle, _ = self.judge("one way only")
        self.assertEqual(outcomes, {"differ": 1})
        self.assertEqual(found, [("remote", "the notes are synced and the hub's differ from this machine's in "
                                            "1 file(s): mine.md (only on this machine)")])
        self.assertIn("notes-trees.json", oracle.evidence)
        found, _, _, _ = self.judge("loses a folder")
        self.assertIn("Hub 1/inside.md (only on the hub)", found[0][1])

    def test_a_note_with_different_text_on_each_side_is_reported(self) -> None:
        def edit(world):
            world.wrong = "says synced early"
            (world.local / "plan.md").write_text("edited here\n")
            (world.local / "mine.md").unlink()
            (world.hub / "Hub 1" / "inside.md").unlink()
        found, _, _, _ = self.judge(change=edit)
        self.assertEqual(found[0][1], "the notes are synced and the hub's differ from this machine's in 1 file(s): "
                                      "plan.md (differs)")

    def test_a_sync_that_never_settles_is_reported_after_the_whole_window(self) -> None:
        found, outcomes, oracle, clock = self.judge("never settles")
        self.assertEqual(outcomes, {"unsettled": 1})
        self.assertEqual(found, [("remote", "the notes did not sync within 90 s (state syncing, 2 waiting: Syncing)")])
        self.assertGreaterEqual(clock.now, 90.0)
        self.assertIn("notes-sync.json", oracle.evidence)

    def test_only_synced_with_nothing_waiting_is_settled(self) -> None:
        def syncing_with_none_waiting(world):
            world.waiting = 0

        def synced_with_one_waiting(world):
            world.state, world.waiting = "synced", 1
        found, outcomes, _, _ = self.judge("never settles", change=syncing_with_none_waiting)
        self.assertEqual(outcomes, {"unsettled": 1})
        found, outcomes, oracle, _ = self.judge("never settles", change=synced_with_one_waiting, slow=2.0)
        self.assertEqual(found, [("remote", "the notes did not sync within 180 s (state synced, 1 waiting: Syncing)")])
        self.assertEqual(oracle.evidence, {"notes-sync.json": json.dumps(
            {"state": "synced", "waiting": 1, "problems": [], "text": "Syncing"}, indent=1).encode()})

    def test_the_evidence_of_a_difference_is_both_trees_and_the_message_names_four_files(self) -> None:
        def many(world):
            world.wrong = "says synced early"
            for name in "abcdef":
                (world.local / f"{name}.md").write_text(name)
            (world.local / "mine.md").unlink()
            (world.hub / "Hub 1" / "inside.md").unlink()
        found, _, oracle, _ = self.judge(change=many)
        self.assertEqual(found, [("remote", "the notes are synced and the hub's differ from this machine's in "
                                            "6 file(s): a.md (only on this machine), b.md (only on this machine), "
                                            "c.md (only on this machine), d.md (only on this machine)")])
        hub, local = monkey_oracles.notes_tree(oracle.hub), monkey_oracles.notes_tree(oracle.local)
        self.assertEqual(oracle.evidence, {"notes-trees.json": json.dumps(
            {"hub": hub, "local": local}, indent=1, sort_keys=True).encode()})
        self.assertLess(list(local).index("plan.md"), len(local), "the trees are not empty")
        oracle.app.running = False
        self.assertEqual((oracle.check(), oracle.evidence), ([], {}), "evidence is of the last check only")

    def test_a_sync_with_more_to_do_after_the_difference_is_not_a_verdict(self) -> None:
        for wrong in ("syncs again after", "waits again after", "asks after"):
            def start(world, wrong=wrong):
                world.wrong = wrong
                (world.local / "new.md").write_text("typed meanwhile\n")
                world.ticks = 2
            found, outcomes, _, _ = self.judge(change=start, checks=2)
            self.assertEqual((found, outcomes.get("moved on")), ([], 2 if wrong != "asks after" else 1), wrong)

    def test_a_wait_the_job_cut_short_is_no_verdict(self) -> None:
        found, outcomes, _, _ = self.judge("never settles", end_by=5.0)
        self.assertEqual((found, outcomes), ([], {"out-of-time": 1}))

    def test_a_sync_that_asked_the_user_is_not_compared(self) -> None:
        def stopped(world):
            world.state = "stopped"
        def problem(world):
            world.problems = [{"row": "held", "text": "2 notes are held"}]
        for change in (stopped, problem):
            found, outcomes, oracle, _ = self.judge("stopped", change=change)
            self.assertEqual((found, outcomes), ([], {"asked the user": 1}))
            self.assertEqual(oracle.app.lines, [], "a sync that waits for the user is not set going again")

    def test_notes_that_are_not_linked_or_an_app_that_is_gone_judge_nothing(self) -> None:
        def unlinked(world):
            world.linked = False
        def dead(world):
            world.running = False
        self.assertEqual(self.judge(change=unlinked)[:2], ([], {"unlinked": 1}))
        self.assertEqual(self.judge("does not answer")[:2], ([], {"unlinked": 1}))
        self.assertEqual(self.judge("takes no line")[:2], ([], {"unlinked": 1}))
        self.assertEqual(self.judge(change=dead)[:2], ([], {}))

    def test_folders_that_differ_while_the_sync_went_on_are_not_a_verdict(self) -> None:
        def start(world):
            world.wrong = "syncs again after"
            (world.local / "new.md").write_text("typed meanwhile\n")
            world.ticks = 2
        found, outcomes, _, _ = self.judge(change=start)
        self.assertEqual((found, outcomes), ([], {"moved on": 1}))


class _ColdStartApp:
    """An app that starts from a control spec as the product does, or one thing
    wrong; a plain start forgets the spec's settings."""

    def __init__(self, work: Path, wrong: str = "") -> None:
        self.work = work
        self.project = work / "project"
        self.wrong = wrong
        self._extra_args = ["--size", "800x600"]
        self.front = str(self.project)
        self.log_path = work / "app.log"
        self.log_path.write_text("")
        self.values = {"editor.tab_size": "4", "editor.wrap": "off"}
        self.saved = dict(self.values)
        self.breakpoints: dict = {}
        self.functions: dict = {}
        self.tabs: list[str] = []
        self.running = True
        self.starts: list[list[str]] = []

    def alive(self) -> bool:
        return self.running

    def query(self, what, args=None):
        if self.wrong == "does not answer":
            raise monkey_oracles.q.QaFailure("no answer")
        if what == "status":
            return {"projectRoot": self.front}
        if what == "settings":
            return [{"id": key, "value": value} for key, value in self.values.items()]
        if what == "tabs":
            return [{"kind": "settings"}, {"path": None}] + [{"path": path} for path in self.tabs]
        if what == "function-breakpoints":
            return list(self.functions.values())
        assert what == "breakpoints", what
        files: dict = {}
        for (file, line), row in self.breakpoints.items():
            files.setdefault(file, []).append({"line": line, **row})
        return [{"file": file, "breakpoints": rows} for file, rows in files.items()]

    def restart(self, between=None, record: bool = True) -> None:
        assert record is False, "the row of the cold start redoes its restarts in a replay"
        self.starts.append(list(self._extra_args))
        self.values = dict(self.saved)
        self.front = str(self.project)
        if self.wrong == "does not start":
            self.running = False
            return
        if "--control-spec" not in self._extra_args:
            return
        spec = json.loads(Path(self._extra_args[-1]).read_text())
        lines = []

        def say(command: str, ok: bool = True) -> None:
            if self.wrong == "answers nothing for commands" and command in spec.get("commands", []):
                return
            row = {"ok": ok, "applied": command}
            if not ok and self.wrong != "refuses without a reason":
                row["error"] = "unknown"
            lines.append(json.dumps(row))
        for key, value in spec.get("settings", {}).items():
            known = key in self.values or self.wrong == "takes any setting"
            if known and self.wrong != "ignores settings":
                self.values[key] = value
            if known and self.wrong == "keeps settings":
                self.saved[key] = value
            say(f"set-setting {key} {value}", known)
        for want in spec.get("breakpoints", []):
            row = {"enabled": want.get("enabled", True), "verified": False}
            for option in ("condition", "hitCondition", "logMessage"):
                if option in want and not (self.wrong == "drops conditions" and option == "condition"):
                    row[option] = want[option]
            if self.wrong != "sets no breakpoints":
                self.breakpoints[(str(self.project / want["file"]), want["line"])] = row
        for want in spec.get("functionBreakpoints", []):
            enabled = want.get("enabled", True) or self.wrong == "enables every function breakpoint"
            row = {"name": want["name"], "enabled": enabled, "verified": False}
            if "condition" in want:
                row["condition"] = want["condition"]
            if not (self.wrong == "forgets a function breakpoint" and want["name"] != "main"):
                self.functions[want["name"]] = row
        for name in spec.get("open", []):
            if self.wrong != "opens nothing":
                self.tabs.append(str(self.project / name))
        for command in spec.get("commands", []):
            say(command, command != "no-such-command")
        self.log_path.write_bytes(b"starting \xff\n{not json \"applied\"\n" + "\n".join(lines).encode()
                                  + b"\n{\"ok\":true,\"event\":\"not an applied line\"}\n")


class ColdStartSpecTest(unittest.TestCase):
    SPEC = {"settings": {"editor.tab_size": "8", "editor.wrap": "word", "no.such_setting": "1"},
            "open": ["src/main.cpp", "README.md"],
            "breakpoints": [{"file": "src/main.cpp", "line": 5, "condition": "argc > 1", "hitCondition": "3",
                             "logMessage": "at {argc}"},
                            {"file": "src/main.cpp", "line": 7, "enabled": False}],
            "functionBreakpoints": [{"name": "main"}, {"name": "run_1", "condition": "x > 0", "enabled": False}],
            "commands": ["sidebar-show git", "no-such-command"]}

    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def judge(self, wrong: str = ""):
        app = _ColdStartApp(Path(tempfile.mkdtemp(dir=self.tmp.name)), wrong)
        oracle = monkey_oracles.ColdStartSpec(app)
        found = oracle.run(json.loads(json.dumps(self.SPEC)))
        return [detail for kind, detail in found if kind == "state"], dict(oracle.outcomes), app

    def test_a_start_that_applies_the_spec_is_clean_and_the_app_is_left_on_a_plain_start(self) -> None:
        found, outcomes, app = self.judge()
        self.assertEqual((found, outcomes), ([], {"applied": 1}))
        self.assertEqual(app.starts[0][:2] + app.starts[0][2:4], ["--size", "800x600", "--control", "--control-spec"])
        self.assertEqual(app.starts[1], ["--size", "800x600"], "the second start is a plain one")
        self.assertEqual(app._extra_args, ["--size", "800x600"])
        self.assertEqual(json.loads(Path(app.starts[0][-1]).read_text()), self.SPEC)

    def test_each_way_of_not_applying_the_spec_is_reported(self) -> None:
        for wrong, said in (
                ("ignores settings", "a control spec set editor.tab_size to 8 and it is '4'"),
                ("takes any setting", "a control spec's setting the app does not have was taken: no.such_setting"),
                ("keeps settings", "a control spec's setting outlived its start: editor.tab_size is '8', was '4'"),
                ("answers nothing for commands", "a control spec's entry was not answered: sidebar-show git"),
                ("refuses without a reason", "was answered without a verdict or a reason"),
                ("sets no breakpoints", "a control spec's breakpoint is not set: src/main.cpp:5"),
                ("drops conditions", "a control spec's breakpoint src/main.cpp:5 is "),
                ("forgets a function breakpoint", "a control spec's function breakpoint is not set: run_1"),
                ("enables every function breakpoint", "a control spec's function breakpoint run_1 is "),
                ("opens nothing", "a control spec's file is not open: src/main.cpp")):
            found, outcomes, _ = self.judge(wrong)
            self.assertEqual(outcomes, {"disagreed": 1}, wrong)
            self.assertTrue(any(said in detail for detail in found), f"{wrong}: {found}")

    def test_the_settings_before_are_read_in_the_project_the_start_opens(self) -> None:
        # Soak d68248c44dad: another project was in front, with its own
        # editor.wrap, and the app starts on the run's.
        app = _ColdStartApp(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        app.values = {**app.values, "editor.wrap": "word"}
        app.front = "/another/project"
        oracle = monkey_oracles.ColdStartSpec(app)
        self.assertEqual(oracle.run(json.loads(json.dumps(self.SPEC))), [])

    def test_a_disabled_breakpoint_left_enabled_is_reported(self) -> None:
        found = monkey_oracles.ColdStartSpec.judge(
            {"breakpoints": [{"file": "a.c", "line": 2, "enabled": False}]}, Path("/p"), {}, set(), {},
            [{"file": "/p/a.c", "breakpoints": [{"line": 2, "enabled": True}]}], [], [])
        self.assertEqual(len(found), 1)
        self.assertIn("a.c:2 is {'line': 2, 'enabled': True}", found[0])

    def test_the_answers_are_read_from_the_apps_output_whatever_else_is_in_it(self) -> None:
        app = _ColdStartApp(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        oracle = monkey_oracles.ColdStartSpec(app)
        app.log_path.write_bytes(b'noise \xff "applied"\n{broken "applied"\n{"ok":true,"applied":"save"}\n'
                                 b'{"ok":false,"kind":"applied"}\n{"ok":true,"event":"x"}\n')
        self.assertEqual(oracle._applied(), {"save": {"ok": True, "applied": "save"},
                                             "": {"ok": False, "kind": "applied"}})
        app.log_path = None
        self.assertEqual(oracle._applied(), {})

    def test_the_spec_is_written_in_the_runs_folder_under_its_own_name(self) -> None:
        _, _, app = self.judge()
        self.assertEqual(Path(app.starts[0][-1]), app.work / "cold-start-spec.json")

    def test_a_spec_without_settings_is_judged_and_the_outcomes_count(self) -> None:
        app = _ColdStartApp(Path(tempfile.mkdtemp(dir=self.tmp.name)))
        oracle = monkey_oracles.ColdStartSpec(app)
        self.assertEqual((oracle.run({"open": ["a.txt"]}), oracle.run({})), ([], []))
        app.wrong = "opens nothing"
        oracle.run({"open": ["b.txt"]})
        oracle.run({"open": ["b.txt"]})
        app.wrong = "does not start"
        oracle.run({})
        app.running = True
        oracle.run({})
        app.running, app.wrong = True, "does not answer"
        oracle.run({})
        oracle.run({})
        self.assertEqual(dict(oracle.outcomes), {"applied": 2, "disagreed": 2, "did not start": 2, "no answer": 2})

    def test_every_unanswered_setting_is_reported_and_a_file_without_breakpoints_is_none(self) -> None:
        found = monkey_oracles.ColdStartSpec.judge(
            {"settings": {"a.one": "1", "b.two": "2"}, "breakpoints": [{"file": "a.c", "line": 2}]}, Path("/p"), {},
            {"a.one", "b.two"}, {}, [{"file": "/p/a.c"}], [], [])
        self.assertEqual(found, ["a control spec's entry was not answered: set-setting a.one 1",
                                 "a control spec's entry was not answered: set-setting b.two 2",
                                 "a control spec's breakpoint is not set: a.c:2"])

    def test_the_spec_is_drawn_from_exactly_these_choices(self) -> None:
        class Scripted:
            def __init__(self, chances, pick):
                self.chances, self.pick, self.calls = list(chances), pick, []

            def random(self):
                return self.chances.pop(0)

            def choice(self, options):
                self.calls.append(("choice", options))
                return options[self.pick % len(options)]

            def randint(self, low, high):
                self.calls.append(("randint", low, high))
                return high if self.pick else low

            def sample(self, population, count):
                self.calls.append(("sample", list(population), count))
                return list(population)[:count]
        files = ["src/", "a.c", "", "b.c", "c.c"]
        bare = Scripted([0.5, 0.8, 0.6], 0)
        self.assertEqual(monkey_oracles.cold_start_spec(bare, files), {
            "settings": {"editor.tab_size": "2", "no.such_setting": "1"}, "open": ["a.c"],
            "commands": ["sidebar-show git", "no-such-command"]})
        self.assertEqual(bare.calls, [("choice", ("2", "3", "8")), ("randint", 1, 2),
                                      ("sample", ["a.c", "b.c", "c.c"], 1),
                                      ("choice", ("sidebar-show git", "sidebar-show search", "toggle-terminal"))])
        full = Scripted([0.49, 0.79, 0.59], 5)
        options = ({}, {"condition": "argc > 1"}, {"hitCondition": "3"}, {"logMessage": "at {argc}"},
                   {"enabled": False}, {"condition": "n == 2", "hitCondition": "2", "logMessage": "n"})
        self.assertEqual(monkey_oracles.cold_start_spec(full, files), {
            "settings": {"editor.tab_size": "8", "no.such_setting": "1", "editor.wrap": "off"},
            "open": ["a.c", "b.c"], "commands": ["toggle-terminal", "no-such-command"],
            "breakpoints": [{"file": "c.c", "line": 9, "condition": "n == 2", "hitCondition": "2",
                             "logMessage": "n"}] * 3,
            "functionBreakpoints": [{"name": "main"}, {"name": "run_9", "condition": "x > 0", "enabled": False}]})
        self.assertEqual(full.calls[4:], [("choice", ("word", "off")), ("randint", 1, 3)]
                         + [("choice", ["a.c", "b.c", "c.c"]), ("randint", 1, 9), ("choice", options)] * 3
                         + [("randint", 1, 9)])

    def test_an_app_that_does_not_start_or_answer(self) -> None:
        found, outcomes, _ = self.judge("does not start")
        self.assertEqual((found, outcomes), (["the app did not start from a control spec"], {"did not start": 1}))
        self.assertEqual(self.judge("does not answer")[:2], ([], {"no answer": 1}))

    def test_the_spec_drawn_names_the_projects_files_and_every_section_sooner_or_later(self) -> None:
        sections = set()
        options = set()
        for seed in range(80):
            spec = monkey_oracles.cold_start_spec(random.Random(seed), ["src/main.cpp", "README.md", ""])
            self.assertEqual(spec, monkey_oracles.cold_start_spec(random.Random(seed), ["src/main.cpp", "README.md", ""]))
            sections |= set(spec)
            self.assertLessEqual(set(spec["open"]), {"src/main.cpp", "README.md"})
            self.assertIn("no-such-command", spec["commands"])
            self.assertIn("no.such_setting", spec["settings"])
            for row in spec.get("breakpoints", []):
                options |= set(row)
                self.assertIn(row["file"], ("src/main.cpp", "README.md"))
        self.assertEqual(sections, {"settings", "open", "commands", "breakpoints", "functionBreakpoints"})
        self.assertEqual(options, {"file", "line", "condition", "hitCondition", "logMessage", "enabled"})
        self.assertEqual(monkey_oracles.cold_start_spec(random.Random(1), [])["open"], ["README.md"])


class _SleptClock:
    """Time that passes only while an oracle sleeps."""

    def __init__(self) -> None:
        self.now = 0.0

    def monotonic(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += seconds


class _SleptTime(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.clock = _SleptClock()
        for name in ("monotonic", "sleep"):
            patch = mock.patch.object(monkey_oracles.time, name, getattr(self.clock, name))
            patch.start()
            self.addCleanup(patch.stop)


MIRROR_SETTLED = {"state": "ready", "filesPending": 0}
SECOND_FOLDER = {"notes.txt": "notes 5\n", "src/a.cpp": "int a5 = 0;\n"}


def _refuse_unless(wanted: bool, what: str) -> None:
    if not wanted:
        raise AssertionError(what)


class _MirrorWorld:
    """An app with one remote project, that opens, closes and removes a second."""

    def __init__(self, root: Path, wrong: str):
        self.wrong = wrong
        self.host = root / "host" / "fixture"
        self.mirror = root / "mirrors" / "main"
        self.second = root / "mirrors" / "second"
        self.theirs = self.host.parent / "qa-mirror-5"
        self.front, self.folder = self.mirror, self.host
        self.connected, self.unsent = True, False
        self.typed = ""
        self.lines: list[str] = []
        self.notices = ["the oldest notice", "an older notice", "another"]
        self.host.mkdir(parents=True)
        self.mirror.mkdir(parents=True)
        (self.mirror / "notes.txt").write_text("the run's own\n")

    def alive(self) -> bool:
        return not self.wrong.startswith("dies") or not self.lines

    def query(self, what: str, args=None):
        if what == "notifications":
            return [{"message": text} for text in self.notices]
        _refuse_unless(what == "status", what)
        closed = "project-close" in self.lines
        if (self.wrong == "busy" and self.lines) or (self.wrong == "busy after the close" and closed):
            raise monkey_oracles.q.QaFailure("no answer")
        if self.wrong == "nothing in front after the close" and closed:
            return {"projectRoot": None}
        pending = {"filesPending": 1} if self.wrong == "never settles" and self.lines else {}
        return {"projectRoot": str(self.front),
                "remote": {**MIRROR_SETTLED, **pending, "hostRoot": str(self.folder)}}

    def send_line(self, line: str, record: bool = True) -> None:
        _refuse_unless(record is False, "an oracle's own lines are not recorded")
        self.lines.append(line)
        verb = line.split(" ", 1)[0]
        if self.wrong in (f"refuses {verb}", f"dies refusing {verb}"):
            raise monkey_oracles.q.QaFailure(f"{verb} refused")
        if self.wrong in (f"ignores {verb}", "dies"):
            return
        if verb == "remote-open":
            self._open(Path(line.rsplit(":", 1)[1]))
        elif verb == "remote-disconnect":
            self.connected = False
        elif verb == "type":
            self.typed = shlex.split(line)[1]
        elif verb == "save":
            notes = self.second / "notes.txt"
            notes.write_text(self.typed + notes.read_text())
            self.unsent = not self.connected
        elif verb == "project-close":
            self.front, self.folder = self.mirror, self.host
        elif verb == "remote-remove-mirror":
            _refuse_unless(shlex.split(line)[1] == str(self.second), line)
            self._remove(line.endswith(" discard"))

    def _open(self, folder: Path) -> None:
        if folder == self.host:
            self.front, self.folder = self.mirror, self.host
            return
        there = {str(path.relative_to(folder)): path.read_text() for path in folder.rglob("*") if path.is_file()}
        _refuse_unless(there == SECOND_FOLDER, str(there))
        shutil.copytree(folder, self.second)
        if self.wrong == "sends nothing":
            (self.second / "notes.txt").unlink()
        self.front, self.folder = self.second, folder

    def _remove(self, discard: bool) -> None:
        if self.unsent and not discard and self.wrong != "loses":
            if self.wrong != "silent":
                self.notices.append(f"Kept the mirror of qa-local:{self.theirs}: 1 change")
            return
        shutil.rmtree(self.second)
        if self.wrong == "deletes the host's":
            shutil.rmtree(self.theirs)


class MirrorRemovalTest(_SleptTime):
    def judge(self, how: str, wrong: str = ""):
        """The findings, the outcomes (each counted twice: once before) and the world."""
        world = _MirrorWorld(self.root / f"{how}-{len(list(self.root.iterdir()))}", wrong)
        oracle = monkey_oracles.MirrorRemoval(world, world.mirror, world.host, "qa-local")
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            self.assertEqual(oracle.outcomes, collections.Counter())
            before = collections.Counter(MIRROR_OUTCOMES)
            oracle.outcomes = before.copy()
            found = oracle.run(how, 5)
        self.assertFalse(world.theirs.exists(), "the second folder is cleared away")
        return found, dict(oracle.outcomes - before), world

    def test_a_mirror_with_everything_sent_goes_and_the_hosts_folder_stays(self) -> None:
        found, outcomes, world = self.judge("plain")
        self.assertEqual((found, outcomes), ([], {"plain: removed": 1}))
        self.assertFalse(world.second.exists())
        self.assertEqual(world.lines, [f"remote-open qa-local:{world.theirs}", "project-close",
                                       f"remote-remove-mirror {world.second}", "remote-reconnect",
                                       f"remote-open qa-local:{world.host}"])
        self.assertEqual(world.front, world.mirror, "the run's own project is in front again")

    def test_an_unsent_save_is_kept_until_it_is_discarded(self) -> None:
        found, outcomes, world = self.judge("unsent")
        self.assertEqual((found, outcomes), ([], {"unsent: removed": 1}))
        self.assertEqual(world.lines[1:-2], [
            "remote-disconnect", f"open {world.second / 'notes.txt'}", "goto 1:1",
            "type " + monkey_oracles.q.quote_arg("never sent 5 "), "save", "project-close",
            f"remote-remove-mirror {world.second}", f"remote-remove-mirror {world.second} discard"])

    def test_each_way_to_be_wrong_is_found(self) -> None:
        for how, wrong, outcome, finding in (
                ("unsent", "loses", "text lost", ("data", "a mirror was removed with a save in it that never reached "
                                                          "the host, and nobody asked to discard it")),
                ("unsent", "silent", "not told", ("remote", "120 s after a mirror with an unsent save was to be "
                                                            "removed, no notice says it was kept")),
                ("plain", "ignores remote-remove-mirror", "not removed",
                 ("remote", "a closed project's mirror is still there 120 s after it was removed: ['another']")),
                ("plain", "deletes the host's", "plain: removed",
                 ("data", "removing a mirror changed the host's folder: ['notes.txt', 'src/a.cpp']")),
                ("plain", "refuses remote-remove-mirror", "not made",
                 ("remote", "a mirror could not be removed: remote-remove-mirror refused"))):
            self.assertEqual(self.judge(how, wrong)[:2], ([finding], {outcome: 1}), wrong)

    def test_what_never_came_about_is_counted_and_not_judged(self) -> None:
        for how, wrong, outcome in (
                ("plain", "ignores remote-open", "not opened"), ("plain", "busy", "not opened"),
                ("plain", "never settles", "not opened"), ("plain", "sends nothing", "not opened"),
                ("unsent", "ignores type", "not typed"), ("plain", "ignores project-close", "not closed"),
                ("plain", "busy after the close", "not closed"),
                ("plain", "nothing in front after the close", "not closed"),
                ("plain", "dies", "not opened"), ("plain", "dies refusing remote-open", "not made"),
                ("plain", "refuses remote-reconnect", "plain: removed")):
            self.assertEqual(self.judge(how, wrong)[:2], ([], {outcome: 1}), wrong)

    def test_an_unsettled_project_is_left(self) -> None:
        with mock.patch.dict(MIRROR_SETTLED, {"filesPending": 2}):
            found, outcomes, world = self.judge("plain")
        self.assertEqual((found, outcomes, world.lines), ([], {"not settled": 1}, []))


MIRROR_OUTCOMES = ("not settled", "not made", "not opened", "not typed", "not closed", "text lost", "not told",
                   "not removed", "plain: removed", "unsent: removed")


class _SocketWorld:
    def __init__(self, path: Path | None, clock: _SleptClock, back_at: float | None, dies: bool):
        self.path, self.clock, self.back_at, self.dies = path, clock, back_at, dies

    def alive(self) -> bool:
        return not self.dies

    def control_socket_path(self) -> str | None:
        return str(self.path) if self.path is not None else None

    def _connect(self, path: str, timeout: float):
        _refuse_unless(timeout == 1.0, "a connect to a hung app ends")
        if self.back_at is not None and self.clock.now >= self.back_at:
            Path(path).touch()
        if not Path(path).exists():
            raise FileNotFoundError(path)
        return mock.Mock()


class ControlSocketGoneTest(_SleptTime):
    def judge(self, back_at: float | None, path: bool = True, dies: bool = False):
        self.clock.now = 0.0
        socket = self.root / "control.sock"
        socket.touch()
        oracle = monkey_oracles.ControlSocketGone(_SocketWorld(socket if path else None, self.clock, back_at, dies))
        oracle.outcomes.update(("back", "not back", "no socket"))
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            found = oracle.run()
        return found, {name: count for name, count in oracle.outcomes.items() if count != 1}

    def test_the_socket_is_listened_at_again_or_that_is_the_finding(self) -> None:
        self.assertEqual(self.judge(2.0), ([], {"back": 2}))
        self.assertEqual(self.judge(None), ([("state", "the control socket's file was deleted and 30 s later nothing "
                                                       "listens at its path")], {"not back": 2}))
        self.assertEqual(self.judge(None, dies=True), ([], {"not back": 2}), "a crash is found elsewhere")
        self.assertEqual(self.judge(None, path=False), ([], {"no socket": 2}))


class _CommitWorld:
    """The Changes view over a real repository: Ctrl+Enter runs git commit."""

    PLACES = {"button:git/commit": "pointer click 20.0 33.0", "field:git/subject": "pointer click 120.0 33.0",
              "button:prompt/Commit Anyway": "pointer click 220.0 33.0"}

    def __init__(self, project: Path, git, wrong: str):
        self.project, self.git, self.wrong = project, git, wrong
        self.shown = False
        self.fields, self.asks = wrong == "field alone", False
        self.lines: list[str] = []
        self.notices = [] if wrong == "first" else ["An older commit hook failed"]
        self.message = ""

    def alive(self) -> bool:
        return not self.wrong.startswith("dies") or self.lines[-1:] not in (["key ctrl+enter"], [self.message])

    def elements(self, prefix: str = ""):
        there = {"button:git/commit": self.shown and self.wrong not in ("no button", "field alone"),
                 "field:git/subject": self.fields, "button:prompt/Commit Anyway": self.asks}
        rows = [{"name": name, "rect": [10 + 100 * i, 30, 20, 6]} for i, name in enumerate(there)]
        for row in rows:
            if self.wrong == "disabled":
                row["enabled"] = False
        return [row for row in rows if there[row["name"]] and row["name"].startswith(prefix)]

    def query(self, what: str, args=None):
        if what == "status":
            return {"projectRoot": "/elsewhere" if self.wrong == "elsewhere" else str(self.project)}
        _refuse_unless((what, args) == ("notifications", {"recent": True}), "a notice on the screen may have faded")
        return [{"seq": seq, "message": text} for seq, text in enumerate(self.notices, 1)]

    def send_line(self, line: str, record: bool = True) -> None:
        _refuse_unless(record is False, "an oracle's own lines are not recorded")
        self.lines.append(line)
        if line.startswith("type "):
            self.message = line
            if self.wrong in ("refused", "dies refusing"):
                raise monkey_oracles.q.QaFailure("no")
        elif line == "git-refresh":
            self.shown = "sidebar-show git" in self.lines
        elif line == self.PLACES["button:git/commit"]:
            self.fields = True
        elif line == self.PLACES["button:prompt/Commit Anyway"]:
            self.asks = False
            self._commit()
        elif line == "key ctrl+enter":
            self.asks = self.wrong == "asks"
            if not self.asks:
                self._commit()

    def _commit(self) -> None:
        hook = self.project / ".git/hooks/pre-commit"
        _refuse_unless(hook.stat().st_mode & 0o777 == 0o755, "a hook runs only when it may")
        self.git("commit", "-q", "-m", "x", *(["--no-verify"] if self.wrong == "skips the hook" else []))
        if self.wrong == "unstages":
            self.git("reset", "-q")
            hook.unlink()
        self.notices.append({"silent": "Saved", "short": "Commit hook failed"}.get(
            self.wrong, "pre-commit: qa refuses this"))


class RefusedCommitTest(_SleptTime):
    def judge(self, wrong: str = "", before=None):
        """The findings, the outcomes (each counted twice: once before) and the world."""
        project = self.root / f"p{len(list(self.root.iterdir()))}"
        project.mkdir()
        git = project_git(project)
        git("init", "-q", "-b", "main")
        (project / ".gitignore").write_text("*.txt\n")
        git("add", ".gitignore")
        git("commit", "-q", "-m", "first")
        if before:
            before(project, git)
        world = _CommitWorld(project, git, wrong)
        oracle = monkey_oracles.RefusedCommit(world, project, git)
        self.assertEqual(oracle.outcomes, collections.Counter())
        counted = collections.Counter(COMMIT_OUTCOMES)
        oracle.outcomes = counted.copy()
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            found = oracle.run(7)
        return found, dict(oracle.outcomes - counted), world

    def test_a_refused_commit_is_told_and_leaves_what_was_staged(self) -> None:
        for wrong in ("", "asks", "short", "first"):
            found, outcomes, world = self.judge(wrong)
            self.assertEqual((found, outcomes), ([], {"refused": 1}), wrong)
            self.assertFalse((world.project / ".git/hooks/pre-commit").exists(), "the hook is taken away again")
            self.assertEqual(world.git("log", "--format=%s"), "first")
            self.assertEqual(world.lines, [
                "sidebar-show git", "git-refresh", world.PLACES["button:git/commit"],
                world.PLACES["field:git/subject"], 'type "qa: refused by the hook"', "key ctrl+enter",
                *([world.PLACES["button:prompt/Commit Anyway"]] if wrong == "asks" else [])])

    def test_each_way_to_be_wrong_is_found(self) -> None:
        for wrong, outcome, finding in (
                ("skips the hook", "committed", ("data", "a commit the pre-commit hook refuses was made")),
                ("silent", "not told", ("state", "a commit the pre-commit hook refused: 40 s later no notice says so")),
                ("unstages", "unstaged", ("data", "a commit the pre-commit hook refused left its file unstaged")),
                ("refused", "not made", ("state", "a commit could not be made: no"))):
            self.assertEqual(self.judge(wrong)[:2], ([finding], {outcome: 1}), wrong)

    def test_what_never_came_about_is_counted_and_not_judged(self) -> None:
        for wrong, outcome in (("no button", "no message field"), ("disabled", "no message field"),
                               ("field alone", "no message field"), ("dies", "app died"),
                               ("elsewhere", "another project in front"), ("dies refusing", "not made")):
            self.assertEqual(self.judge(wrong)[:2], ([], {outcome: 1}), wrong)

    def test_a_project_with_its_own_hook_no_repository_or_a_conflict_is_left(self) -> None:
        def own_hook(project: Path, git) -> None:
            (project / ".git/hooks").mkdir(exist_ok=True)
            (project / ".git/hooks/pre-commit").write_text("mine")

        def conflict(project: Path, git) -> None:
            for branch, text in (("other", "theirs"), ("main", "ours")):
                git("switch", "-q", *(["-c"] if branch == "other" else []), branch)
                (project / ".gitignore").write_text(text + "\n")
                git("commit", "-q", "-am", text)
            git("merge", "-q", "other")

        for before in (own_hook, conflict, lambda project, git: shutil.rmtree(project / ".git")):
            found, outcomes, world = self.judge(before=before)
            self.assertEqual((found, outcomes, world.lines), ([], {"not a repository to commit in": 1}, []))
            if before is own_hook:
                self.assertEqual((world.project / ".git/hooks/pre-commit").read_text(), "mine")


COMMIT_OUTCOMES = ("refused", "committed", "not told", "unstaged", "not made", "no message field", "app died",
                   "another project in front", "not a repository to commit in")


class _NotesMachine:
    """One app linked to a hub's folder, with a table of what both last agreed on;
    it syncs whenever it is looked at."""

    def __init__(self, root: Path, hub: Path, wrong: str, second: bool):
        self.work, self.hub, self.wrong, self.second = root, hub, wrong, second
        self.notes = root / "data" / "microide" / "notes"
        self.agreed: dict[str, str] = {}
        self.linked = not second
        self.opened: list[str] = []
        self.lines: list[str] = []

    def alive(self) -> bool:
        return not (self.wrong.startswith("dies") and "notes-delete" in self.lines)

    def ui(self):
        if self.linked and self.wrong != "unsettled":
            self._sync()
        off = {"off by the state": {"state": "syncing", "waiting": 0}, "off by the count": {"state": "synced", "waiting": 1}}
        return {"notesSync": off.get(self.wrong, {"state": "synced", "waiting": 0}) if self.linked and
                self.wrong != "unsettled" else None}

    def send_line(self, line: str, record: bool = True) -> None:
        _refuse_unless(record is False, "an oracle's own lines are not recorded")
        if self.wrong == "answers no more" and "notes-delete" in self.lines:
            raise monkey_oracles.q.QaFailure("no answer")
        self.lines.append(line)
        words = shlex.split(line)
        if words[:2] == ["set-setting", "notes.sync_host"]:
            _refuse_unless(words[2] in ("", "qa-local"), line)
            self.linked = bool(words[2])
        elif words[0] == "open":
            self.opened.append(Path(words[1]).name)
        elif line == "notes-delete" and self.wrong in ("refuses the delete", "dies refusing", "answers no more"):
            raise monkey_oracles.q.QaFailure("no")
        elif line == "notes-delete" and self.wrong != "deletes nothing":
            _refuse_unless(not self.linked, "the delete is made apart")
            (self.notes / self.opened[-1]).unlink()
        elif line != "notes-sync":
            _refuse_unless(line == "notes-delete", line)

    @staticmethod
    def _held(folder: Path) -> dict[str, str]:
        return {path.name: path.read_text() for path in folder.glob("*.md")}

    def _put(self, name: str, text: str | None) -> None:
        for folder in (self.hub, self.notes):
            if text is None:
                (folder / name).unlink(missing_ok=True)
            else:
                folder.mkdir(parents=True, exist_ok=True)
                (folder / name).write_text(text)

    def _sync(self) -> None:
        hub, mine = self._held(self.hub), self._held(self.notes)
        if self.wrong == "never links" and self.second:
            return
        for name in sorted(set(hub) | set(mine) | set(self.agreed)):
            base, ours, theirs = self.agreed.get(name), mine.get(name), hub.get(name)
            if ours == theirs or ours == base:
                merged = theirs
            elif theirs == base:
                merged = ours
            else:
                merged = self._both_changed(name, base, ours, theirs)
            self._put(name, merged)
        self.agreed = self._held(self.notes)

    def _both_changed(self, name: str, base: str | None, ours: str | None, theirs: str | None) -> str | None:
        if ours is None or theirs is None:
            return None if self.wrong in ("a delete wins", "loses two") else ours or theirs
        if ours.startswith(base or "") and theirs.startswith(base or ""):
            return theirs if self.wrong == "drops an append" else theirs + ours[len(base or ""):]
        copy = name.replace(".md", " (conflict, qa).md")
        if self.wrong == "keeps the copy here":
            (self.notes / f".{copy}.txt").write_text(ours)
        elif self.wrong not in ("keeps no copy", "loses two"):
            self._put(copy, ours)
        return theirs


class SecondNotesClientTest(_SleptTime):
    def judge(self, wrong: str = "", first: str = ""):
        """The findings, what was counted beyond one of each before, and the oracle."""
        root = self.root / f"n{len(list(self.root.iterdir()))}"
        (root / "hub").mkdir(parents=True)
        if self.has_notes:
            (root / "first" / "data" / "microide" / "notes").mkdir(parents=True)
        self.first = _NotesMachine(root / "first", root / "hub", first or wrong, False)
        self.other = _NotesMachine(root / "other", root / "hub", wrong, True)

        @contextlib.contextmanager
        def launch():
            if wrong == "does not start":
                raise monkey_oracles.q.QaFailure("no window")
            yield self.other
        oracle = monkey_oracles.SecondNotesClient(self.first, root / "hub", self.first.notes, "qa-local", launch)
        self.assertEqual((oracle.outcomes, oracle.evidence), (collections.Counter(), {}))
        oracle.evidence = {"of an earlier run": b""}
        counted = collections.Counter(("met", "apart", "text lost", "not made", "not settled", "not deleted"))
        oracle.outcomes = counted.copy()
        with mock.patch.object(monkey_oracles.q, "SLOW_FACTOR", 2.0):
            found = oracle.run(4)
        self.assertTrue(self.first.linked or not self.first.alive() or wrong == "answers no more", "the run's app is linked again")
        return found, dict(oracle.outcomes - counted), oracle

    def test_notes_already_here_are_built_on(self) -> None:
        self.has_notes = True
        self.assertEqual(self.judge()[:2], ([], {"met": 1}))

    has_notes = False

    def test_two_machines_that_keep_everything_are_clean(self) -> None:
        found, outcomes, oracle = self.judge()
        self.assertEqual((found, outcomes, oracle.evidence), ([], {"met": 1}, {}))
        self.assertEqual({path.name: path.read_text() for path in oracle.hub.iterdir()}, {
            "two-4-appended.md": "both have this\nappended here\nappended there\n",
            "two-4-edited.md": "both have this\nedited there\n",
            "two-4-rewritten.md": "rewritten here\n",
            "two-4-rewritten (conflict, qa).md": "rewritten there\n"})
        self.assertEqual(self.first.opened, ["two-4-edited.md", "two-4-rewritten (conflict, qa).md"],
                         "the copy is opened, so its problem row does not stop the run's later checks")

    def test_each_way_to_be_wrong_is_found(self) -> None:
        for wrong, outcome, finding, kept in (
                ("drops an append", "text lost", ("data", "two machines changed the notes two-4-* apart and synced, and "
                                                          "no note holds: appended there"), "notes-kept.txt"),
                ("keeps no copy", "text lost", ("data", "two machines changed the notes two-4-* apart and synced, and no "
                                                        "note holds: rewritten there"), "notes-kept.txt"),
                ("a delete wins", "text lost", ("data", "two machines changed the notes two-4-* apart and synced, and no "
                                                        "note holds: edited there"), "notes-kept.txt"),
                ("keeps the copy here", "apart", ("remote", "180 s on, the notes differ after two machines changed them "
                                                            "apart"), "notes-trees.json"),
                ("never links", "apart", ("remote", "180 s on, the notes were never the same on two linked machines"),
                 "notes-trees.json"),
                ("loses two", "text lost", ("data", "two machines changed the notes two-4-* apart and synced, and no "
                                                    "note holds: rewritten there, edited there"), "notes-kept.txt"),
                ("answers no more", "not made", ("remote", "two machines could not share the notes: no"), None),
                ("does not start", "not made", ("remote", "two machines could not share the notes: no window"), None),
                ("refuses the delete", "not made", ("remote", "two machines could not share the notes: no"), None)):
            found, outcomes, oracle = self.judge(wrong)
            self.assertEqual((found, outcomes), ([finding], {outcome: 1}), wrong)
            self.assertEqual(list(oracle.evidence), [kept] if kept else [], wrong)
            if kept == "notes-trees.json":
                trees = json.loads(oracle.evidence[kept])
                self.assertEqual(trees, {"hub": monkey_oracles.notes_tree(oracle.hub),
                                         "here": monkey_oracles.notes_tree(oracle.local),
                                         "there": monkey_oracles.notes_tree(self.other.notes)})
                self.assertIn("two-4-appended.md", trees["here"])
                self.assertTrue(oracle.evidence[kept].startswith(b'{\n "here": {'), "readable as it is")
            elif kept:
                self.assertEqual(oracle.evidence[kept].decode(), "".join(
                    path.read_text() for path in sorted(oracle.hub.iterdir())))

    def test_what_never_came_about_is_counted_and_not_judged(self) -> None:
        for wrong, first, outcome in (("", "unsettled", "not settled"), ("", "off by the state", "not settled"),
                                      ("", "off by the count", "not settled"), ("", "deletes nothing", "not deleted"),
                                      ("", "dies refusing", "not made")):
            self.assertEqual(self.judge(wrong, first)[:2], ([], {outcome: 1}), first)


if __name__ == "__main__":
    unittest.main()
