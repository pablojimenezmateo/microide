"""A host for the app's remote projects without an sshd: `remote.ssh_command` is the
unit tests' stand-in for ssh (tests/fixtures/remote/fake-ssh), so a flow decides what
the host's ssh, login shell and server do -- ask for a password, hang, answer nonsense."""

from __future__ import annotations

import contextlib
import json
import os
import shlex
import subprocess
import sys
import time
from pathlib import Path
from typing import Any, Callable

import microide_qa as q
from server_client import server_beside

HERE = Path(__file__).resolve().parent
FAKE_SSH = HERE.parents[1] / "tests" / "fixtures" / "remote" / "fake-ssh"
SERVER = ".local/share/microide/server/microide-server"


class StandInHost:
    """One host: its home, a project in it, and what its programs are."""

    def __init__(self, app: q.App, name: str = "stand-in"):
        self.app, self.name = app, name
        self.home = app.work / name
        self.root = self.home / "project"
        self.tools = self.home / "bin"
        self.rules = self.home / "answers.json"
        self.home.mkdir(mode=0o700)
        self.tools.mkdir()
        self.root.mkdir()
        (self.root / "main.txt").write_text("from the host\n")
        self.spec = f"{name}:{self.root}"
        self.connects_with()

    def folder(self, relative: str) -> Path:
        """A folder in the host's home, each level the user's alone whatever the umask."""
        path = self.home
        for part in Path(relative).parts:
            path /= part
            path.mkdir(mode=0o700, exist_ok=True)
        return path

    def connects_with(self, *environment: str) -> None:
        """The app's ssh is this host's from now on, with fake-ssh's `environment` switches."""
        words = ["env", f"FAKE_SSH_HOME={self.home}", f"PATH={self.tools}:{os.environ['PATH']}", *environment, str(FAKE_SSH)]
        self.set("remote.ssh_command", shlex.join(words))

    def set(self, setting: str, value: str) -> None:
        reply = self.app.send("set-setting", setting, value)
        self.app.expect(bool(reply.get("ok")), f"{setting} is set", f"{reply}")

    def program(self, name: str, script: str) -> None:
        """A program of the host's own, before the system's."""
        path = self.tools / name
        path.write_text(f"#!/bin/sh\n{script}\n")
        path.chmod(0o755)

    def answers(self, *rules: dict[str, Any]) -> None:
        """The host's server answers through `altered_server.py`, which applies `rules`."""
        self.rules.write_text(json.dumps(rules))
        self.set("remote.server_command", shlex.join([sys.executable, str(HERE / "altered_server.py"), str(self.rules),
                                                      server_beside(self.app)]))

    def open(self) -> None:
        """Opens the project anew: one that was open is closed, so nothing of an
        earlier attempt is left."""
        if self.remote():
            self.app.send("project-close")
            self.app.wait_until(lambda: not self.remote(), 10.0, "the host's project to close")
        reply = self.app.send("remote-open", self.spec)
        self.app.expect(bool(reply.get("ok")), f"{self.spec} is opened", f"{reply}")

    def remote(self) -> dict[str, Any]:
        return self.app.query("status").get("remote") or {}

    def until(self, state: str, seconds: float = 30.0) -> dict[str, Any]:
        self._await(lambda now: now.get("state") == state, seconds, f"the host to be {state!r}")
        return self.remote()

    def _await(self, condition: Callable[[dict[str, Any]], bool], seconds: float, what: str) -> None:
        deadline = time.monotonic() + seconds * q.SLOW_FACTOR
        now = self.remote()
        while not condition(now):
            if time.monotonic() > deadline:
                raise q.QaFailure(f"timed out waiting for {what}; it is {now}")
            time.sleep(0.05)
            now = self.remote()

    def fails(self, why: str, seconds: float = 30.0) -> None:
        """The connection ends with `why`, in the words the user reads."""
        self._await(lambda now: why in now.get("error", ""), seconds, f"the connection to fail with {why!r}")

    def control_file(self, suffix: str = "") -> Path:
        """The ssh connection's socket path (fake-ssh's switches are files beside it)."""
        found = [path for path in (self.app.work / "run" / "microide-ssh").glob("m-*") if "." not in path.name]
        if len(found) != 1:
            raise q.QaFailure(f"expected one ssh connection, found {found}")
        return found[0].with_name(found[0].name + suffix)

    def __enter__(self) -> "StandInHost":
        return self

    def __exit__(self, *exc: object) -> None:
        with contextlib.suppress(q.QaFailure):
            self.app.send("remote-disconnect", self.name)
        installed = self.home / SERVER
        server = str(installed) if installed.exists() else server_beside(self.app)
        environment = {key: value for key, value in self.app.tool_env.items() if not key.startswith("XDG_")}
        with contextlib.suppress(subprocess.TimeoutExpired):
            subprocess.run([server, "stop"], env={**environment, "HOME": str(self.home)}, capture_output=True, timeout=20)
