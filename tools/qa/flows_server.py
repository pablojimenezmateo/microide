"""The host server and who else talks to it: a phone, a notes-only link, an editor
of another release, a program that sends nonsense, and the command line.

Each flow starts a server of its own (the binary built with the app) in a home of
its own and speaks to it over `server_wire`; what is checked is the answer, the
host's files and processes, and that the server serves the next client after."""

from __future__ import annotations

import contextlib
import fcntl
import os
import signal
import socket
import subprocess
from pathlib import Path
from typing import Any, Callable, Iterator

import microide_qa as q
import server_wire as wire
from server_client import ServerClient, server_beside
from flows_common import step

COMMAND_SECONDS = 30.0
NOTES = ".local/share/microide/notes"


class HostServer:
    """A server in `home`, reached as an editor on another machine reaches it:
    through `microide-server attach`, which starts it when none runs."""

    def __init__(self, app: q.App, home: str = "h"):
        self.app = app
        self.binary = server_beside(app)
        self.home = app.work / home
        self.home.mkdir(mode=0o700)
        self.sockets = self.home / "s"
        inherited = {key: value for key, value in app.tool_env.items() if not key.startswith("XDG_")}
        self.env = {**inherited, "HOME": str(self.home), "MICROIDE_SERVER_SOCKET_DIR": str(self.sockets)}

    def run(self, *arguments: str, env: dict[str, str] | None = None) -> subprocess.CompletedProcess:
        return subprocess.run([self.binary, *arguments], env=self.env if env is None else env, capture_output=True,
                              text=True, errors="replace", timeout=COMMAND_SECONDS * q.SLOW_FACTOR)

    def attach(self, *arguments: str) -> ServerClient:
        return ServerClient([self.binary, "attach", *arguments], self.env)

    @contextlib.contextmanager
    def editor(self, *arguments: str, **hello: Any) -> Iterator[ServerClient]:
        """A client that has said hello, as a desktop editor unless `hello` says otherwise."""
        with self.attach(*arguments) as client:
            answer = client.hello(**{"profile": "desktop", **hello})
            if "result" not in answer:
                raise q.QaFailure(f"the server refused the hello {hello}: {answer}")
            yield client

    def log(self) -> str:
        path = self.sockets / "server.log"
        return path.read_text() if path.is_file() else ""

    def pid(self) -> int:
        with self.attach() as client:
            return int(client.result("server/status")["pid"])

    def __enter__(self) -> "HostServer":
        return self

    def __exit__(self, *exc: object) -> None:
        if (self.sockets / "server.sock").exists():
            with contextlib.suppress(subprocess.TimeoutExpired):
                self.run("stop")
                self.app.wait_until(lambda: not self.accepts(), 10.0, "the host server to end")

    def accepts(self) -> bool:
        for path in self.sockets.glob("*.sock"):
            with socket.socket(socket.AF_UNIX) as probe:
                if probe.connect_ex(str(path)) == 0:
                    return True
        return False


def _refused(app: q.App, client: ServerClient, cases: list[tuple[str, Any, str]]) -> None:
    for method, params, why in cases:
        said = client.refusal(method, params)
        app.expect(why in said, f"{method} {str(params)[:120]} is refused with {why!r}", f"{said!r}")


def _gone(pid: int) -> bool:
    try:
        return Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()[0] == "Z"
    except (FileNotFoundError, ProcessLookupError):
        return True


def flow_server_refuses_bad_requests(app: q.App) -> None:
    """Every request a client can get wrong is refused with what is wrong with it,
    touches nothing, and leaves the connection usable."""
    assert app.project is not None
    root = str(app.project)
    before = {path: path.read_bytes() for path in app.project.rglob("*") if path.is_file() and ".git" not in path.parts}
    desktop = {"protocol": wire.PROTOCOL, "min_protocol": wire.PROTOCOL, "release": "qa", "profile": "desktop"}
    with HostServer(app) as host, host.attach() as client:
        _refused(app, client, [("server/hello", {**desktop, **wrong}, why) for wrong, why in (
            ({"protocol": 0}, "protocol must be a positive integer"),
            ({"min_protocol": "9"}, "min_protocol must be a positive integer"),
            ({"release": "x" * 65}, "release must be a string of at most 64 bytes"),
            ({"root": 7}, "root must be a string"),
            ({"root": root, "named_root": "notes"}, "by path or by name, not both"),
            ({"min_protocol": wire.PROTOCOL + 1}, "min_protocol is above protocol"),
            ({"profile": "tablet"}, "profile must be desktop or mobile"),
            ({"settings": {"backfill_inflight_bytes": -1}}, "backfill_inflight_bytes must be a non-negative"),
            ({"settings": {"max_manifest_files": "many"}}, "max_manifest_files must be a non-negative"),
            ({"named_root": "photos"}, "serves no root named photos"),
            ({"protocol": 6, "min_protocol": 6, "profile": None}, "protocol 6"),
            ({"protocol": 8, "min_protocol": 8}, "protocol 8"),
        )] + [("server/hello", "hello", "hello must be an object")])
        no_workspace = "no workspace: send server/hello with a root"
        _refused(app, client, [(method, {}, no_workspace) for method in (
            "tree/manifest", "watch/subscribe", "git/subscribe", "search/run", "object/fetch", "file/read", "file/write",
            "file/upload", "fs/op", "state/get")])
        app.expect("result" in client.hello(profile="desktop", root=root), "the same connection then opens a project")

        sized = {"root": root, "cwd": root, "rows": 24, "columns": 80}
        _refused(app, client, [
            ("no/such", {}, "unknown method no/such"),
            ("git/metadata", {"root": "relative"}, "root must be an absolute path"),
            ("proc/spawn", [], "params must be an object"),
            ("proc/spawn", {"argv": []}, "argv must be a non-empty array"),
            ("proc/spawn", {"argv": ["echo", "a\0b"]}, "without NUL bytes"),
            ("proc/spawn", {"argv": [""]}, "argv[0] is empty"),
            ("proc/spawn", {"argv": ["true"], "cwd": "src"}, "cwd must be an absolute host path"),
            ("proc/spawn", {"argv": ["true"], "env": ["A=1"]}, "env must be an object"),
            ("proc/spawn", {"argv": ["true"], "env": {"A=B": "1"}}, "env entries must be NAME"),
            ("proc/attach", {"handle": 12345, "stdout": 0, "stderr": 0}, "no process with that handle"),
            ("proc/attach", {"handle": 1}, "bad proc/attach"),
            ("term/open", [], "params must be an object"),
            ("term/open", {**sized, "root": "src"}, "root must be an absolute path"),
            ("term/open", {**sized, "cwd": "src"}, "cwd must be an absolute path"),
            ("term/open", {**sized, "command": 1}, "command must be a string"),
            ("term/open", {**sized, "shell": "bash"}, "shell must be an argv array"),
            ("term/open", {**sized, "shell": ["bash", "a\0b"]}, "strings without NUL"),
            ("term/open", {**sized, "shell": ["bash"] + ["x" * 60000] * 40}, "shell"),
            ("term/open", {**sized, "rows": 0}, "must be positive and bounded"),
            ("term/open", {**sized, "scrollback_lines": 10**9}, "must be positive and bounded"),
            ("term/attach", {"handle": 1}, "an attach carries its rows and columns"),
            ("term/attach", {"handle": 999, "rows": 24, "columns": 80}, "no such terminal"),
            ("term/scrollback", {"handle": 999, "before": 5, "count": 5}, "no such terminal"),
            ("term/open-url", {"handle": 1, "url": "file:///etc/passwd"}, "an http(s) URL"),
            ("term/edit", {"handle": 1, "path": "relative"}, "an absolute path with at most 1 MiB"),
            ("term/edit-done", {}, "a token"),
            ("object/fetch", {"objects": [{}] * 4097}, "an array of at most 4096"),
            ("file/read", {"path": "README.md"}, "needs an absolute path"),
            ("file/write", {"path": "README.md"}, "needs a path and an expect"),
            ("file/write", {"path": "../out.txt", "expect": "absent"}, ""),
            ("file/upload", {"name": "a/b"}, "needs a file name"),
            ("file/upload", {"name": "n" * 300}, "is 300 bytes"),
            ("fs/op", {"op": "chmod", "path": "README.md"}, "needs a known op"),
            ("state/put", {"key": "session", "text": "x" * (513 * 1024)}, "at most 512 KiB"),
            ("state/get", {"key": "../session"}, "a key of [a-z0-9-]"),
            ("search/run", {}, ""),
        ])
        client.send(wire.REQUEST, 9000, b"not json")
        app.expect("malformed request" in str(client.answer(9000)), "a request that is no JSON is refused")
        for body in (b"not json", b'{"method":7}', b'{"method":"op/cancel","params":{"id":-4}}',
                     b'{"method":"op/cancel","params":{"id":99}}', b'{"method":"proc/signal","params":{"handle":5}}',
                     b'{"method":"term/close","params":{"handle":5}}', b'{"method":"term/ack","params":{"handle":5}}',
                     b'{"method":"term/detach","params":{"handle":5}}', b'{"method":"proc/end","params":{"handle":5}}'):
            client.send(wire.NOTIFICATION, 0, body)
        app.expect(client.result("term/edit-done", {"token": 77}) == {"delivered": False}, "an edit nobody asked for is not delivered")
        app.expect(client.result("term/edit", {"handle": 77, "path": "/tmp/x", "text": ""}) == {"delivered": False},
                   "an edit from a terminal that is gone is not delivered")
        app.expect(client.result("link/ping", {"n": 1}) == {"n": 1}, "the connection still answers")
    after = {path: path.read_bytes() for path in app.project.rglob("*") if path.is_file() and ".git" not in path.parts}
    app.expect(before == after, "no refused request touched the project", f"{sorted(set(before) ^ set(after))[:5]}")
    step(app, "the refusals")


def flow_server_drops_broken_peers(app: q.App) -> None:
    """A peer whose bytes are no frames, or whose terminal input is no input, is cut
    off, with the reason in the server's log; the others keep their connection."""
    assert app.project is not None
    with HostServer(app) as host, host.editor(root=str(app.project)) as steady:
        broken = {
            "a payload over the 64 MiB ceiling": wire.HEADER.pack(0xFFFFFFFF, wire.REQUEST, 0, 1),
            "an unknown type": wire.HEADER.pack(0, 999, 0, 1),
            "an unknown lane": wire.HEADER.pack(0, wire.REQUEST, 7, 1),
            "malformed term input": wire.encode(wire.TERM_INPUT, 1, b"\xff\xff\xff"),
        }
        for reason, sent in broken.items():
            with host.attach() as client:
                app.expect("result" in client.hello(profile="desktop"), "a client says hello")
                client.write(sent)
                app.expect(client.answer(1) == {"closed": True}, f"a peer that sends {reason} is cut off")
            app.wait_until(lambda: reason in host.log(), 5.0, f"the server's log to say {reason!r}")
        app.expect(steady.result("link/ping", 5) == 5, "another client's connection is untouched")
    step(app, "the broken peers")


def _terminal_text(client: ServerClient) -> bytes:
    return b"".join(frame.payload for frame in client.heard if frame.type == wire.TERM_FRAME)


def _type(client: ServerClient, handle: int, seq: int, text: bytes) -> None:
    """Bytes typed into a terminal: one event of kind Bytes (TerminalInputEvent::Kind)."""
    client.send(wire.TERM_INPUT, handle, bytes((5, seq, len(text))) + text)


def flow_server_phone(app: q.App) -> None:
    """The phone's profile: it lists the open projects' folders, opens a terminal in
    one, reads its output back, takes the size of a shell the desktop has open and
    closes its own; what it was not offered is refused, and a phone of another
    release is told the server's instead of being cut off."""
    assert app.project is not None
    root = str(app.project)
    with HostServer(app) as host, host.editor(root=root) as desktop:
        with host.attach() as old:
            answer = old.request("server/hello", {"protocol": 8, "min_protocol": 8, "release": "1.0", "profile": "mobile"})
            told = answer.get("result") or {}
            app.expect(told.get("protocol") == wire.PROTOCOL and not told.get("capabilities"),
                       "a phone of an older release learns which protocol the host speaks", f"{answer}")
        with host.editor(profile="mobile") as phone:
            app.expect(phone.result("term/folders") == {"roots": [root]}, "the phone is shown the open project's folder")
            app.expect(phone.result("term/list")["terminals"] == [], "and no terminal yet")
            for method in ("proc/spawn", "file/read", "server/status", "fs/op"):
                app.expect("not offered" in phone.refusal(method, {}), f"{method} is not offered to a phone")
            phone.notify("server/shutdown")
            phone.send(wire.PROC_STDIN, 1, b"x")

            opened = phone.result("term/open", {"root": root, "rows": 24, "columns": 80, "shell": ["sh"]})
            _type(phone, opened["handle"], 1, b"pwd; echo co''lumns $(tput cols)\n")
            app.wait_until(lambda: b"columns 80" in _terminal_text(phone), 8.0, "the phone's shell to answer")
            app.expect(str(host.home).encode() in _terminal_text(phone), "a terminal with no folder named starts in the home")
            listed = desktop.result("term/list")["terminals"]
            app.expect([row["handle"] for row in listed] == [opened["handle"]], "the desktop sees the phone's terminal", f"{listed}")

            desk = desktop.result("term/open", {"root": root, "cwd": root, "rows": 40, "columns": 120, "shell": ["sh"]})
            app.expect(phone.result("term/attach", {"handle": desk["handle"], "rows": 20, "columns": 50})["credit_bytes"] >= 0,
                       "the phone attaches to the desktop's terminal")
            phone.notify("term/claim-size", {"handle": desk["handle"]})
            _type(phone, desk["handle"], 2, b"echo si''ze $(stty size)\n")
            app.wait_until(lambda: b"size 20 50" in _terminal_text(desktop), 8.0, "the shared shell to take the phone's size")
            phone.notify("term/detach", {"handle": desk["handle"], "end_if_last": True})
            _type(desktop, desk["handle"], 1, b"echo ba''ck $(stty size)\n")
            app.wait_until(lambda: b"back 40 120" in _terminal_text(desktop), 8.0, "the desktop to get its size back")
            pid = next(row["pid"] for row in desktop.result("term/list")["terminals"] if row["handle"] == opened["handle"])
            phone.notify("term/close", {"handle": opened["handle"]})
            app.wait_until(lambda: _gone(pid), 8.0, "the phone's shell to end when it closes it")
            left = [row["handle"] for row in desktop.result("term/list")["terminals"]]
            app.expect(left == [desk["handle"]], "and the desktop's to stay", f"{left}")
    step(app, "a phone")


def flow_server_processes(app: q.App) -> None:
    """Programs an editor runs on the host: input, output, exit code and signals reach
    it; one that cannot start says 127; one kept through a lost link is attached to
    again from where the output stopped, and ends when nobody comes back for it."""
    def exits(client: ServerClient) -> dict[int, dict]:
        return {frame.body()["params"].get("handle", frame.id): frame.body()["params"] for frame in client.heard
                if frame.type == wire.NOTIFICATION and frame.body().get("method") == "proc/exit"}

    def output(client: ServerClient, handle: int) -> bytes:
        return b"".join(f.payload for f in client.heard if f.type == wire.PROC_STDOUT and f.id == handle)

    with HostServer(app) as host:
        with host.editor("--keep-grace-ms", "1500") as client:
            cat = client.result("proc/spawn", {"argv": ["sh", "-c", "cat; echo $QA_SET:$HOME; exit 3"], "cwd": "/tmp",
                                               "env": {"QA_SET": "yes", "HOME": None}})
            client.send(wire.PROC_STDIN, cat["handle"], b"typed\n")
            client.notify("proc/stdin_close", {"handle": cat["handle"]})
            app.wait_until(lambda: cat["handle"] in exits(client), 8.0, "the program to end")
            app.expect(output(client, cat["handle"]) == b"typed\nyes:\n", "its input and environment reached it",
                       f"{output(client, cat['handle'])!r}")
            app.expect(exits(client)[cat["handle"]].get("code") == 3, "and its exit code came back", f"{exits(client)}")
            for argv, cwd, code in ((["/no/such/program"], "/", 127), (["true"], "/no/such/folder", 127),
                                    (["/etc/hostname"], "/", 126)):
                handle = client.result("proc/spawn", {"argv": argv, "cwd": cwd})["handle"]
                app.wait_until(lambda: handle in exits(client), 8.0, f"{argv} to be reported")
                app.expect(exits(client)[handle].get("code") == code, f"{argv} in {cwd} exits {code}", f"{exits(client)[handle]}")
            stubborn = client.result("proc/spawn", {"argv": ["sh", "-c", "trap 'echo caught' USR1; echo up; while :; do sleep 0.05; done"]})
            app.wait_until(lambda: output(client, stubborn["handle"]) == b"up\n", 8.0, "the program to be up")
            client.notify("proc/signal", {"handle": stubborn["handle"], "signal": "USR1"})
            app.wait_until(lambda: b"caught" in output(client, stubborn["handle"]), 8.0, "the signal to reach it")
            client.notify("proc/signal", {"handle": stubborn["handle"], "signal": "NONSENSE"})
            client.notify("proc/signal", {"handle": stubborn["handle"], "signal": "KILL"})
            app.wait_until(lambda: exits(client).get(stubborn["handle"], {}).get("signal") == 9, 8.0, "KILL to end it")
            ended = client.result("proc/spawn", {"argv": ["sleep", "1000"]})
            client.notify("proc/end", {"handle": ended["handle"]})
            app.wait_until(lambda: _gone(ended["pid"]), 8.0, "proc/end to end a program")

            kept = client.result("proc/spawn", {"argv": ["sh", "-c", "echo first; read line; echo second; sleep 1000"],
                                                "keep_on_detach": True})
            dropped = client.result("proc/spawn", {"argv": ["sleep", "1000"]})
            app.wait_until(lambda: output(client, kept["handle"]) == b"first\n", 8.0, "the kept program's first line")
        app.wait_until(lambda: _gone(dropped["pid"]), 8.0, "a program that is not kept to end with its link")
        app.expect(not _gone(kept["pid"]), "a kept one lives through it")
        with host.editor() as again:
            said = again.refusal("proc/attach", {"handle": kept["handle"], "stdout": 10**6, "stderr": 0})
            app.expect("offset outside the output" in said, "an attach past the output is refused", said)
            again.result("proc/attach", {"handle": kept["handle"], "stdout": len(b"first\n"), "stderr": 0})
            again.send(wire.PROC_STDIN, kept["handle"], b"go\n")
            app.wait_until(lambda: output(again, kept["handle"]) == b"second\n", 8.0, "the rest of its output, once")
        app.wait_until(lambda: _gone(kept["pid"]), 15.0, "a kept program nobody came back for to end")
    step(app, "the host's programs")


def flow_server_terminal_editor(app: q.App) -> None:
    """`$EDITOR FILE` in a host terminal, as `git commit` runs it: the attached editor
    is asked, and what it answers is written; unchanged, new and unwritable files, a
    terminal left while the edit waits, and a file the editor cannot take, which the
    host's own editor opens."""
    assert app.project is not None
    with HostServer(app) as host:
        tools = host.home / "bin"
        tools.mkdir()
        own = tools / "sensible-editor"
        own.write_text('#!/bin/sh\necho "$@" >> "$HOME/own-editor.txt"\n')
        own.chmod(0o755)
        host.env["PATH"] = f"{tools}:{host.env['PATH']}"
        work = host.home / "work"
        work.mkdir()
        with host.editor(root=str(app.project)) as client:
            handle = client.result("term/open", {"root": str(app.project), "cwd": str(work), "rows": 24, "columns": 80,
                                                 "shell": ["sh"]})["handle"]
            tokens = iter(range(1, 100))
            typed = iter(range(1, 100))

            def edit(arguments: str, answer: dict[str, str] | None, code: int) -> None:
                """Runs $EDITOR and answers it (None: it never asks); waits for its exit code."""
                number = next(typed)
                _type(client, handle, number, f'"$EDITOR" {arguments}; echo do\'\'ne{number}=$?\n'.encode())
                if answer is not None:
                    token = next(tokens)
                    app.wait_until(lambda: client.result("term/edit-done", {"token": token, **answer})["delivered"], 8.0,
                                   f"$EDITOR {arguments} to ask the attached editor")
                app.wait_until(lambda: f"done{number}={code}".encode() in _terminal_text(client), 8.0,
                               f"$EDITOR {arguments} to end with {code}")

            (work / "message").write_text("subject\n")
            inode = (work / "message").stat().st_ino
            edit("+3 message", {"text": "a longer subject\n"}, 0)
            app.expect((work / "message").read_text() == "a longer subject\n" and (work / "message").stat().st_ino == inode,
                       "the answer is written into the same file")
            app.expect(str(work / "message").encode() in _terminal_text(client), "the editor was told which file")
            edit("--wait message", {"text": ""}, 0)
            app.expect((work / "message").read_text() == "", "an emptied file is emptied")
            edit("-w -- -new.txt", {"text": "new\n"}, 0)
            app.expect((work / "-new.txt").read_text() == "new\n", "a file that was not there is made")
            edit("untouched.txt", {"text": ""}, 0)
            edit("untouched.txt", {}, 0)
            app.expect(not (work / "untouched.txt").exists(), "one left empty is not")
            (work / "fixed").write_text("fixed\n")
            (work / "fixed").chmod(0o444)
            edit("fixed", {"text": "changed\n"}, 1)
            app.expect((work / "fixed").read_text() == "fixed\n" and b"cannot write" in _terminal_text(client),
                       "a file it may not write is left, and said so")
            (work / "latin").write_bytes(b"caf\xe9\n")
            (work / "large").write_bytes(b"x" * (1024 * 1024 + 1))
            for arguments in ("latin", "large", "-R message", "message fixed", "."):
                edit(arguments, None, 0)
            asked = (host.home / "own-editor.txt").read_text().splitlines()
            app.expect(asked == ["latin", "large", "-R message", "message fixed", "."],
                       "what the editor cannot take goes to the host's own", f"{asked}")

            alone = {**host.env, "MICROIDE_TERMINAL_HANDLE": "99"}
            helper = host.sockets / "microide-edit"
            app.expect(subprocess.run([helper, "gone.txt"], env=alone, cwd=work).returncode == 0
                       and (host.home / "own-editor.txt").read_text().endswith("gone.txt\n"),
                       "with no editor in the terminal the host's own is used")
            bare = subprocess.run([helper, "gone.txt"], env={**alone, "PATH": "/nonexistent", "EDITOR": str(helper)}, cwd=work,
                                  capture_output=True, text=True)
            app.expect(bare.returncode == 127 and "it has no editor of its own" in bare.stderr, "and with none it says so",
                       bare.stderr)
            waiting = subprocess.Popen([helper, "message"], env={**host.env, "MICROIDE_TERMINAL_HANDLE": str(handle)}, cwd=work,
                                       stderr=subprocess.PIPE, text=True)
            app.wait_until(lambda: _terminal_text(client).count(str(work / "message").encode()) >= 3, 8.0, "a last edit to ask")
            client.notify("term/detach", {"handle": handle, "end_if_last": False})
            said = waiting.communicate(timeout=COMMAND_SECONDS)[1]
            app.expect(waiting.returncode == 1 and "the editor that had it open left the terminal" in said,
                       "an edit ends when its editor leaves the terminal", said)
    step(app, "the terminal's editor")


def flow_server_notes_link(app: q.App) -> None:
    """A link limited to the notes (`attach --scope background`): it reads and writes
    the host's notes and nothing else -- no project, no terminal, no program, and not
    the inside of a git repository the notes are kept in."""
    assert app.project is not None
    with HostServer(app) as host:
        notes = host.home / NOTES
        with host.attach("--scope", "background") as link:
            hello = {"protocol": wire.PROTOCOL, "min_protocol": wire.PROTOCOL, "release": "qa", "profile": "desktop"}
            only = "only syncs notes"
            app.expect(only in link.refusal("server/hello", {**hello, "root": str(app.project)}), "a project is refused")
            for method in ("proc/spawn", "term/open", "server/status", "file/read", "link/scope"):
                app.expect(only in link.refusal(method, {}), f"{method} is refused")
            answer = link.request("server/hello", {**hello, "named_root": "notes"})
            named = (answer.get("result") or {}).get("named_root") or {}
            app.expect(named.get("path") == str(notes) and bool(named.get("machine_id")), "the notes are served", f"{answer}")
            offered = answer["result"]["capabilities"]
            app.expect("term" not in offered, "no terminal is offered", f"{offered}")

            def write(path: str, text: bytes) -> dict:
                link.send(wire.WRITE_DATA, link._next + 1, text)
                return link.request("file/write", {"path": path, "expect": "absent"})
            app.expect("result" in write("one.md", b"# one\n") and (notes / "one.md").read_text() == "# one\n",
                       "a note is written on the host")
            app.expect("result" in link.request("fs/op", {"op": "mkdir", "path": "Work"}), "a folder is made")
            app.expect("result" in link.request("fs/op", {"op": "rename", "path": "one.md", "to": "Work/one.md"})
                       and (notes / "Work/one.md").is_file(), "a note is moved")
            (notes / "Repo").mkdir()
            subprocess.run(["git", "init", "-q", str(notes / "Repo")], env=host.env, check=True)
            head = (notes / "Repo/.git/HEAD").read_text()
            for path in ("Repo/.git/hooks/post-checkout", "Repo/.GIT/config", "HEAD"):
                said = str(write(path, b"#!/bin/sh\n").get("error"))
                app.expect("-32002" in said, f"writing {path} is refused", said)
            said = link.refusal("fs/op", {"op": "delete", "path": "Repo/.git"})
            app.expect(bool(said) and (notes / "Repo/.git/HEAD").read_text() == head, "and so is deleting it", said)
        for arguments in (("--scope", "everything"), ("--scope",)):
            ran = host.run("attach", *arguments)
            app.expect(ran.returncode == 2 and "usage:" in ran.stderr, f"attach {arguments} is refused", ran.stderr)
        with host.attach() as plain:
            app.expect("unknown link scope" in plain.refusal("link/scope", {"scope": "everything"}), "an unknown scope is refused")
            opened = plain.hello(profile="desktop", named_root="notes")
            app.expect("result" in opened, "a full link opens the notes too")
            with host.attach() as other:
                said = str(other.hello(profile="desktop", root=str(notes)).get("error"))
                app.expect("open on this host as a project and as the notes folder" in said, "the open notes are no project", said)
    step(app, "a notes link")


def flow_server_command_line(app: q.App) -> None:
    """`microide-server` as a person runs it on the host: what it prints and exits
    with when nothing runs, when it does, and when it cannot start -- an unusable
    socket folder is named with what is wrong with it, and is left as it was."""
    with HostServer(app) as host:
        def ran(arguments: tuple[str, ...], code: int, says: str, env: dict[str, str] | None = None) -> None:
            result = host.run(*arguments, env=env)
            text = result.stdout + result.stderr
            app.expect(result.returncode == code and says in text, f"microide-server {' '.join(arguments)} exits {code} and "
                       f"says {says!r}", f"{result.returncode} {text[:300]!r}")
        for arguments in ((), ("dance",), ("start", "--idle-timeout-ms", "soon"), ("start", "--keep-grace-ms", "-1"),
                          ("status", "--verbose")):
            ran(arguments, 2, "usage: microide-server")
        for verb in ("stop", "status"):
            ran((verb,), 1, "no microide-server is running at ")
        ran(("status", "--json"), 1, "no microide-server is running at ")
        homeless = {key: value for key, value in host.env.items() if key not in ("HOME", "MICROIDE_SERVER_SOCKET_DIR")}
        ran(("status",), 1, "no socket directory ($HOME unset", env=homeless)
        ran(("open-url", "https://example.org"), 1, "not in a microide terminal")
        ran(("open-url", "https://example.org"), 1, "no editor is attached", env={**host.env, "MICROIDE_TERMINAL_HANDLE": "7"})

        real = host.home / "real"
        real.mkdir(mode=0o700)
        (host.home / "link").symlink_to(real)
        (host.home / "file").write_text("mine\n")
        (host.home / "open").mkdir()
        (host.home / "open").chmod(0o777)
        (host.home / "locked").mkdir(mode=0o500)
        for folder, why in (("relative", "must be an absolute path"), (f"{host.home}/{'d' * 120}", "-byte AF_UNIX limit"),
                            (f"{real}/../real", "may not contain '..'"), (f"{host.home}/link", "is a symlink"),
                            (f"{host.home}/file", "is not a directory"), (f"{host.home}/open", "has mode 0777"),
                            (f"{host.home}/open/s", "not writable by its group"), (f"{host.home}/locked/s", "cannot create")):
            ran(("start", "--socket-dir", folder), 1, why)
        app.expect(not list(real.iterdir()) and (host.home / "file").read_text() == "mine\n", "a refused folder is left alone")
        (host.home / "locked").chmod(0o700)

        ran(("start",), 0, "microide-server started at ")
        ran(("start",), 0, "microide-server already running at ")
        first = host.pid()
        ran(("status", "--json"), 0, f'"pid": {first}')
        ran(("stop",), 0, "microide-server stopped")
        app.wait_until(lambda: _gone(first), 10.0, "the stopped server to end")

        host.sockets.mkdir(exist_ok=True)
        with open(host.sockets / "server.lock", "a") as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            ran(("start",), 1, "the server did not come up; see ")
            app.wait_until(lambda: "holds the server lock and does not answer" in host.log(), 10.0, "its log to say why")

        ran(("start", "--on-demand", "--idle-timeout-ms", "300"), 0, "microide-server started at ")
        with host.editor() as client:
            idle = int(client.result("server/status")["pid"])
        app.wait_until(lambda: _gone(idle), 15.0, "a server started on demand to end when nobody uses it")
        app.expect("idle with no clients and no workspaces: exiting" in host.log(), "its log says it was idle")

        (host.sockets / "server.log").write_bytes(b"x" * (1024 * 1024 + 1))
        ran(("start",), 0, "microide-server started at ")
        host.pid()
        app.wait_until(lambda: (host.sockets / "server.log.1").is_file() and len(host.log()) < 10000, 5.0,
                       "a full log to be put aside")
    step(app, "the server's command line")


def flow_server_hangs(app: q.App) -> None:
    """A server that is stopped where it stands: the command line gives up on it and
    says so, instead of waiting for ever."""
    with HostServer(app) as host:
        pid = host.pid()
        os.kill(pid, signal.SIGSTOP)
        try:
            for verb in ("status", "stop"):
                result = host.run(verb)
                app.expect(result.returncode == 1 and "the server did not answer" in result.stderr, f"{verb} gives up",
                           f"{result.returncode} {result.stderr!r}")
            result = host.run("attach", "--scope", "background")
            app.expect(result.returncode == 1 and "did not limit the link" in result.stderr,
                       "a notes link is not opened on a server that did not limit it", f"{result.stderr!r}")
        finally:
            os.kill(pid, signal.SIGCONT)
        app.wait_until(lambda: _gone(pid), 10.0, "the stop it was asked for to be carried out")
    step(app, "a server that hangs")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "server-refuses-bad-requests": flow_server_refuses_bad_requests,
    "server-drops-broken-peers": flow_server_drops_broken_peers,
    "server-phone": flow_server_phone,
    "server-processes": flow_server_processes,
    "server-terminal-editor": flow_server_terminal_editor,
    "server-notes-link": flow_server_notes_link,
    "server-command-line": flow_server_command_line,
    "server-hangs": flow_server_hangs,
}
