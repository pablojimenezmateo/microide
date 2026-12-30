"""A remote project whose host does not do as it should, over a stand-in for ssh
(`stand_in_host`): it asks for a password, has no server and no room for one, stops
where it stands, or answers with what no server sends. What is checked is what the
user is told, that the app goes on, and that the same project opens once the host is
well again."""

from __future__ import annotations

import os
import signal
from pathlib import Path
from typing import Callable

import microide_qa as q
from flows_common import messages, step, terminal_tabs
from stand_in_host import SERVER, StandInHost


def _works(app: q.App, host: StandInHost) -> None:
    """The project is connected and an edit made on the host arrives."""
    host.until("ready")
    app.wait_until(lambda: host.remote().get("files", 0) >= 1 and host.remote().get("filesPending") == 0, 15.0,
                   "the project's files to be here")
    mirror = Path(app.query("status")["projectRoot"])
    (host.root / "main.txt").write_text("changed on the host\n")
    app.wait_until(lambda: (mirror / "main.txt").read_text() == "changed on the host\n", 15.0, "a change on the host to arrive")


def flow_host_open_refused(app: q.App) -> None:
    """A folder named wrongly is refused before anything is connected to, and a host
    that cannot be reached is reported in ssh's words."""
    with StandInHost(app) as host:
        for spec, why in (("nowhere", "expected [user@]host[:port]:/absolute/path"), (":/tmp", "expected [user@]host"),
                          ("a b@host:/tmp", "the user name may contain only letters"), ("host:0:/tmp", "the port must be a number"),
                          ("host:99999999:/tmp", "the port must be a number"), ("host:2x:/tmp", "the port must be a number"),
                          ("host::/tmp", "the port must be a number"), ("-oProxy:/tmp", "the host may contain only letters"),
                          ("h:/a\nb", "contains a control character")):
            reply = app.send("remote-open", spec)
            app.expect(not reply.get("ok") and why in str(reply), f"{spec!r} is refused with {why!r}", f"{reply}")
        app.expect(not (app.work / "run/microide-ssh").exists(), "nothing was connected to")
        host.set("remote.ssh_command", "sh -c 'echo no route to host > \"$0\"; exit 255'")
        host.spec = f"someone@{host.name}:2222:{host.root}/"
        host.open()
        host.fails(f"ssh could not connect to someone@{host.name}:2222")
        app.expect(host.remote()["hostRoot"] == str(host.root), "the folder's name is tidied", f"{host.remote()}")
        host.connects_with()
        host.spec = f"{host.name}:{host.root}"
        host.open()
        _works(app, host)
    step(app, "folders that cannot be opened")


def flow_host_sign_in(app: q.App) -> None:
    """A host that wants a password: ssh is shown in a terminal, `Show the sign-in
    terminal` brings it back, a shell opened meanwhile waits, and once signed in the
    project connects by itself."""
    with StandInHost(app) as host:
        gate = host.home / "answer-the-prompt"
        host.program("ssh-prompt", f'case "$*" in *BatchMode*) ;; *) echo "Password:"; '
                                   f'while [ ! -e {gate} ]; do sleep 0.05; done ;; esac\nexec "$@"')
        host.connects_with("FAKE_SSH_NEEDS_AUTH=1", "ssh-prompt")
        host.open()
        waiting = host.until("needs-auth")
        app.expect(f"authenticate to {host.name}" in waiting["message"], "the user is asked to sign in", f"{waiting}")
        app.wait_until(lambda: "Password:" in str(app.query("terminal-output")), 10.0, "ssh's prompt in a terminal")
        tabs = len(terminal_tabs(app))
        app.expect(bool(app.send("remote-sign-in").get("ok")) and len(terminal_tabs(app)) == tabs,
                   "asking for the sign-in terminal shows the one there is")
        app.send("panel-tab", "1")
        app.wait_until(lambda: f"authenticate to {host.name} in the ssh tab" in str(app.query("terminal-output")), 10.0,
                       "the project's own shell to say what it waits for")
        gate.touch()
        _works(app, host)
        app.expect(not app.send("remote-sign-in", host.name).get("ok"), "there is nothing left to sign in to")
    step(app, "signing in to a host")


def flow_host_server_install(app: q.App) -> None:
    """A host without a server: not installed when the user said so, on a machine
    nobody built one for, or in a folder that cannot be written -- each said, with the
    command that does it by hand -- and installed once it can be."""
    with StandInHost(app) as host:
        host.set("remote.server_socket_dir", "relative/sockets")
        host.open()
        host.fails("remote.server_socket_dir must be an absolute path")
        host.set("remote.server_socket_dir", "")

        def again(why: str) -> None:
            host.open()
            host.fails(why)
            app.expect(not (host.home / SERVER).exists(), "nothing was installed")

        host.set("remote.server_command", "/opt/none/microide-server")
        again("remote.server_command (/opt/none/microide-server) was not found on stand-in")
        host.set("remote.server_command", "")
        host.set("remote.server_install", "false")
        again("no microide-server on stand-in; install it with: ")
        app.expect("remote-copy-command" not in host.remote()["error"] and "uname" not in host.remote()["error"]
                   and "< " in host.remote()["error"], "the command to install it by hand is whole", f"{host.remote()}")
        app.expect(bool(app.send("remote-copy-command", host.name, "install").get("ok"))
                   and bool(app.send("remote-copy-command", host.name, "linger").get("ok")), "it can be copied")
        host.set("remote.server_install", "true")
        host.program("uname", "echo vax")
        again("this build has no microide-server for vax")
        host.program("uname", "exit 1")
        again("could not read the architecture of stand-in (uname -m)")
        (host.tools / "uname").unlink()
        host.folder(".local").chmod(0o500)
        again("installing the server failed: ")
        (host.home / ".local").chmod(0o700)
        app.send("remote-reconnect", host.name)
        _works(app, host)
        app.expect(os.access(host.home / SERVER, os.X_OK), "the server is installed")
    step(app, "installing a server")


def flow_host_ssh_hangs(app: q.App) -> None:
    """The ssh connection every window shares stops answering: the one microide
    started is ended and replaced, one it did not start is left and named."""
    with StandInHost(app) as host:
        host.open()
        _works(app, host)
        master = int(host.control_file(".master-pid").read_text())
        app.send("remote-disconnect", host.name)
        host.until("disconnected")
        host.control_file(".hung").touch()
        app.send("remote-reconnect", host.name)
        _works(app, host)
        app.expect(int(host.control_file(".master-pid").read_text()) != master, "a new ssh connection replaced it")
        app.expect(not Path(f"/proc/{master}").exists(), "the hung one was ended")

        app.send("remote-disconnect", host.name)
        host.until("disconnected")
        host.control_file(".pid").unlink()
        host.control_file(".hung").touch()
        master = int(host.control_file(".master-pid").read_text())
        app.send("remote-reconnect", host.name)
        host.fails("does not answer, and microide did not start it")
        app.expect(Path(f"/proc/{master}").exists(), "an ssh nobody knows is not killed")
        os.kill(master, signal.SIGKILL)
        app.send("remote-reconnect", host.name)
        host.until("ready")

        app.send("remote-disconnect", host.name)
        host.until("disconnected")
        host.control_file(".dead").touch()
        app.send("remote-reconnect", host.name)
        host.until("ready")
    step(app, "an ssh that hangs")


def flow_host_wrong_hello(app: q.App) -> None:
    """A server whose first answer is no hello, or that of a release this one cannot
    talk to: each is said in words that name what is wrong, and with the answer put
    right the same project connects."""
    with StandInHost(app) as host:
        for answer, why in (
            ({"raw": "not json"}, "malformed"), ({"result": 7}, "hello reply must be an object"),
            ({"error": "too tired"}, "too tired"), ({"hang_up": True}, "closed"),
            ({"set": {"protocol": "nine"}}, "protocol must be a positive integer"),
            ({"set": {"min_protocol": 10}}, "min_protocol is above protocol"),
            ({"set": {"capabilities": "term"}}, "capabilities must be an array"),
            ({"set": {"capabilities": [7]}}, "a capability must be a short string"),
            ({"set": {"session_survival": True}}, "session_survival must be an object"),
            ({"set": {"named_root": "notes"}}, "named_root must be an object"),
            ({"set": {"named_root": {"name": 3}}}, "name must be a string"),
            ({"set": {"protocol": 99, "min_protocol": 99, "release": "99.0"}}, "99.0"),
            ({"set": {"protocol": 2, "min_protocol": 2, "release": "0.1"}}, "0.1"),
        ):
            host.answers({"method": "server/hello", **answer})
            host.open()
            host.fails(why)
        host.answers({"method": "server/hello", "set": {"release": "99.0", "session_survival":
                                                        {"kill_user_processes": True, "linger": False}}})
        host.open()
        _works(app, host)
        app.wait_until(lambda: any("ends your processes when you log out" in text for text in messages(app)), 10.0,
                       "the user to be told that the host ends what they leave running")
    step(app, "a server that says hello wrongly")


def flow_host_wrong_files(app: q.App) -> None:
    """A server that lists files no project can hold, or sends others than it was
    asked for: reported as a failed sync, with nothing written outside the mirror."""
    def row(path: str) -> str:
        name = path.encode()
        return "00" + f"{len(name):02x}" + name.hex() + "00" + "05" + "a403" + "00" + "11" * 32

    with StandInHost(app) as host:
        for method, answer, why in (
            ("tree/manifest", {"rows": "01" + row("../outside.txt")}, "a path outside the folder it serves"),
            ("tree/manifest", {"rows": "01" + row("/outside.txt")}, "a path outside the folder it serves"),
            ("tree/manifest", {"rows": "02" + row("b.txt") + row("a.txt"), "set": {"rows": 2}}, "not sorted and unique"),
            ("tree/manifest", {"rows": "ffffffffff"}, "malformed manifest rows"),
            ("tree/manifest", {"set": {"rows": 5}}, "did not match its own row count"),
            ("tree/manifest", {"result": 7}, "did not match its own row count"),
            ("tree/manifest", {"raw": "nope"}, "malformed response"),
            ("tree/manifest", {"error": "the list is lost"}, "the list is lost"),
            ("object/fetch", {"result": {"objects": []}}, "answer does not match the request"),
            ("object/fetch", {"rows": "09" + b"junk".hex()}, "object data for no object"),
            ("object/fetch", {"rows": "00" + b"other bytes".hex()}, "do not match their hash"),
            ("object/fetch", {"error": "the disk is gone"}, "the disk is gone"),
        ):
            host.answers({"method": method, **answer})
            host.open()
            app.wait_until(lambda: any(why in text for text in [*messages(app), host.remote().get("error", "")]), 20.0,
                           f"{method} answered with {answer} to be reported as {why!r}")
            app.expect(not list(app.work.rglob("outside.txt")) and not Path("/outside.txt").exists(),
                       "nothing is written outside the mirror")
            mirror = Path(app.query("status")["projectRoot"])
            app.expect(not (mirror / "main.txt").exists(), "a file whose bytes never came is not in the mirror")
        host.answers()
        host.open()
        _works(app, host)
    step(app, "a server that sends the wrong files")


def flow_host_away_changes(app: q.App) -> None:
    """What changed on both sides while the host was away: conflicts named and settled
    each way, most of the files deleted there held until the user agrees, and what
    nobody else touched simply crosses."""
    with StandInHost(app) as host:
        for number in range(130):
            (host.root / f"n{number:03}.txt").write_text(f"file {number}\n")
        for name in ("ours", "theirs", "gone-there", "gone-here"):
            (host.root / f"{name}.txt").write_text("as it was\n")
        host.open()
        _works(app, host)
        mirror = Path(app.query("status")["projectRoot"])
        app.wait_until(lambda: (mirror / "n129.txt").exists() and (mirror / "theirs.txt").exists(), 15.0, "every file to be here")
        app.send("remote-disconnect", host.name)
        host.until("disconnected")

        for name in ("ours", "theirs", "gone-there"):
            (mirror / f"{name}.txt").write_text("written here\n")
        for name in ("ours", "theirs", "gone-here"):
            (host.root / f"{name}.txt").write_text("written there\n")
        (host.root / "gone-there.txt").unlink()
        (mirror / "gone-here.txt").unlink()
        (host.root / "new-there.txt").write_text("new there\n")
        for number in range(128):
            (host.root / f"n{number:03}.txt").unlink()
        app.expect(bool(app.send("remote-reconnect", host.name).get("ok")), "Reconnect is taken")
        host.until("ready")
        app.wait_until((mirror / "new-there.txt").exists, 20.0, "the new file to arrive")
        app.wait_until(lambda: host.remote().get("conflicts") == 3 and host.remote().get("heldDeletes") == 128, 10.0,
                       "three conflicts and the held deletes to be counted")
        told = str(messages(app))
        app.expect("would delete 128 files" in told and "3 files changed locally and on stand-in" in told, "the user is told of both", told)
        app.expect((mirror / "n000.txt").exists(), "nothing is deleted unasked")
        app.expect((host.root / "ours.txt").read_text() == "written there\n", "nothing is overwritten unasked")
        app.expect((mirror / "gone-here.txt").read_text() == "written there\n", "a file deleted here and written there comes back")

        def settle(name: str, side: str) -> None:
            reply = app.send("remote-resolve", str(mirror / name), side)
            app.expect(bool(reply.get("ok")), f"{name} is settled with {side}", f"{reply}")

        settle("ours.txt", "local")
        settle("theirs.txt", "remote")
        settle("gone-there.txt", "local")
        app.wait_until(lambda: host.remote().get("conflicts") == 0, 10.0, "no conflict to be left")
        app.wait_until(lambda: (host.root / "ours.txt").read_text() == "written here\n"
                       and (host.root / "gone-there.txt").exists(), 10.0, "the versions kept here to reach the host")
        app.expect((mirror / "theirs.txt").read_text() == "written there\n", "the host's version is here")
        app.expect(bool(app.send("remote-apply-deletes").get("ok")), "the deletes are agreed to")
        app.wait_until(lambda: not (mirror / "n000.txt").exists() and host.remote().get("heldDeletes") == 0, 10.0,
                       "the files deleted on the host to go")
        app.expect((mirror / "n129.txt").exists(), "and only those")
    step(app, "changes made while the host was away")


def flow_host_away_new_files(app: q.App) -> None:
    """Files that another program of this computer makes in the mirror while the host is
    away are on the host once it is back, with the project never closed; one the host
    made meanwhile under the same name is a conflict, and both versions stay."""
    with StandInHost(app) as host:
        host.open()
        _works(app, host)
        mirror = Path(app.query("status")["projectRoot"])
        for round_ in range(2):
            app.send("remote-disconnect", host.name)
            host.until("disconnected")
            made = f"build/out-{round_}/report.txt"
            (mirror / made).parent.mkdir(parents=True)
            (mirror / made).write_text(f"built {round_}\n")
            (mirror / f"both-{round_}.txt").write_text("made here\n")
            (host.root / f"both-{round_}.txt").write_text("made there\n")
            app.expect(bool(app.send("remote-reconnect", host.name).get("ok")), "Reconnect is taken")
            host.until("ready")
            app.wait_until((host.root / made).exists, 20.0, "the file made here to reach the host")
            app.wait_until(lambda: host.remote().get("conflicts") == round_ + 1, 10.0, "the file made on both sides to be a conflict")
            app.expect((host.root / made).read_text() == f"built {round_}\n", "with what is in it")
            app.expect((host.root / f"both-{round_}.txt").read_text() == "made there\n"
                       and (mirror / f"both-{round_}.txt").read_text() == "made here\n", "neither side's file is overwritten")
        reply = app.send("remote-resolve", str(mirror / "both-0.txt"), "local")
        app.expect(bool(reply.get("ok")), "the first is settled for this side", f"{reply}")
        app.wait_until(lambda: (host.root / "both-0.txt").read_text() == "made here\n", 10.0, "the version kept here to reach the host")
        app.expect((host.root / "both-1.txt").read_text() == "made there\n", "and the other waits")
    step(app, "files made here while the host was away")


def flow_host_terminal(app: q.App) -> None:
    """A shell on the host: `$EDITOR` there opens the file here and returns once its tab
    is closed, a file dropped on the terminal is put on the host and its path typed,
    and a server that dies and is started again gets a new shell."""
    with StandInHost(app) as host:
        host.open()
        _works(app, host)
        app.send("focus", "panel")

        def said(text: str) -> bool:
            return text in app.query("terminal-output").get("text", "").split("\n")

        app.type("cd; echo at-$PWD\n")
        app.wait_until(lambda: said(f"at-{host.home}"), 15.0, "the shell on the host to answer")
        app.type(f'$EDITOR {host.root}/main.txt; echo "edited-$?"\n')
        app.wait_until(lambda: (app.active_tab() or {}).get("title") == "main.txt", 15.0, "the file to open here")
        app.expect(not said("edited-0"), "the command on the host waits")
        app.send("focus", "editor")
        app.key("ctrl+a")
        app.type("edited here\n")
        app.key("ctrl+s")
        app.wait_until(lambda: not app.buffer().get("dirty"), 10.0, "the text to be saved")
        app.key("ctrl+w")
        app.wait_until(lambda: said("edited-0"), 15.0, "the command to return once the tab is closed")
        app.expect((host.root / "main.txt").read_text() == "edited here\n", "by then the host has the text")
        step(app, "$EDITOR on the host", 0.3)

        dropped = app.work / "a picture's name.txt"
        dropped.write_text("dropped bytes\n")
        app.send("focus", "panel")
        app.type("cat ")
        app.drop(*app.terminal_point(app.ui()["terminal"]["firstRow"], 1), dropped)
        app.settle(1.5)
        app.type("\n")
        app.wait_until(lambda: said("dropped bytes"), 10.0, "the dropped file to be read on the host")
        app.type("kill -9 $PPID\n")
        app.wait_until(lambda: said("[the host's server restarted: the shell ended; Enter starts a new one]"), 30.0,
                       "the terminal to say that the server, and the shell with it, is gone")
        lines = app.query("terminal-output").get("text", "").rstrip("\n").split("\n")
        # The echo of the kill itself may die with the server that was to send it.
        app.expect(lines[-1].endswith("Enter starts a new one]") and "dropped bytes" in lines[:-1],
                   "below everything the shell printed", f"{lines[-5:]}")
        app.key("Return")
        app.wait_until(lambda: terminal_tabs(app)[0]["panes"][0]["running"], 15.0, "Enter to start a new shell")
        app.type("echo again-$((40+2))\n")
        app.wait_until(lambda: said("again-42"), 15.0, "the new shell to answer")
    step(app, "a terminal on the host")


def flow_host_damaged_mirror(app: q.App) -> None:
    """The record of what a mirror holds, cut short or overwritten while the app was
    not running: the project says so and touches nothing, and removing the mirror
    starts it over from the host."""
    with StandInHost(app) as host:
        host.open()
        _works(app, host)
        mirror = Path(app.query("status")["projectRoot"])
        meta = mirror.parent / "meta"
        def harm(contents: Callable[[bytes], bytes]) -> Callable[[], None]:
            def rewrite() -> None:
                for record in (meta / "state", meta / "state.bak"):
                    record.write_bytes(contents(record.read_bytes()))
            return rewrite

        for damage in (lambda whole: whole[:len(whole) // 2], lambda _: b"junk" * 40, lambda _: b""):
            app.restart(between=harm(damage))
            host.open()
            app.wait_until(lambda: any(f"{meta / 'state'} is unreadable" in said for said in messages(app)), 15.0,
                           "the unreadable record to be named")
            app.wait_until(lambda: host.remote().get("state") == "sync-failed", 10.0, "the status to say that the sync failed")
            app.expect("is unreadable" in host.remote().get("error", ""), "and why", f"{host.remote()}")
            app.expect((mirror / "main.txt").read_text() == "changed on the host\n", "the files here are as they were")
            app.expect((host.root / "main.txt").read_text() == "changed on the host\n", "and those on the host")
        app.send("project-close")
        app.wait_until(lambda: not host.remote(), 10.0, "the project to close")
        (host.root / "main.txt").write_text("from the host\n")
        reply = app.send("remote-remove-mirror", str(mirror), "discard")
        app.expect(bool(reply.get("ok")), "the mirror is removed", f"{reply}")
        app.wait_until(lambda: not mirror.exists(), 10.0, "the mirror to be gone")
        host.open()
        _works(app, host)
    step(app, "a damaged mirror")


FLOWS: dict[str, Callable[[q.App], None]] = {
    "host-open-refused": flow_host_open_refused,
    "host-sign-in": flow_host_sign_in,
    "host-server-install": flow_host_server_install,
    "host-ssh-hangs": flow_host_ssh_hangs,
    "host-wrong-hello": flow_host_wrong_hello,
    "host-away-changes": flow_host_away_changes,
    "host-away-new-files": flow_host_away_new_files,
    "host-terminal": flow_host_terminal,
    "host-damaged-mirror": flow_host_damaged_mirror,
    "host-wrong-files": flow_host_wrong_files,
}
