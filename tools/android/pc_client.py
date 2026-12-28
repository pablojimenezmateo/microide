"""A PC on the phone's hub: the desktop app on a private display, its notes linked
to the private sshd of tools/android/qa.py through a key and an ssh config of its own."""

import contextlib
import getpass
import sys
import time
from pathlib import Path

from device import Failure, log, run

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/qa"))

import microide_qa as q  # noqa: E402

HUB_NAME = "qa-hub"


class PcClient:
    def __init__(self, binary, sshd, out):
        self.binary = binary
        self.sshd = sshd
        self.out = out
        self.state = sshd.dir / "pc"
        self.app = None
        self.stack = contextlib.ExitStack()

    def __enter__(self):
        self.state.mkdir(mode=0o700, exist_ok=True)
        key = self.state / "client_ed25519"
        if not key.exists():
            run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "android-qa-pc", "-f", str(key)])
        authorized = self.sshd.dir / "authorized_keys"
        public = key.with_suffix(".pub").read_text()
        if public not in authorized.read_text():
            authorized.write_text(authorized.read_text() + public)
        config = self.state / "ssh_config"
        config.write_text(
            f"Host {HUB_NAME}\n  HostName 127.0.0.1\n  Port {self.sshd.port}\n  User {getpass.getuser()}\n"
            f"  IdentityFile {key}\n  IdentitiesOnly yes\n  UserKnownHostsFile {self.state / 'known_hosts'}\n"
            "  StrictHostKeyChecking accept-new\n  BatchMode yes\n")
        project = self.state / "project"
        project.mkdir(exist_ok=True)
        self.app = self.stack.enter_context(q.App.launch(
            project=project, binary=self.binary, shots=self.out / "pc", keep_home=True,
            extra_args=["--set", "remote.ssh_command", f"ssh -F {config}"]))
        self.notes = Path(self.app.env["XDG_DATA_HOME"]) / "microide" / "notes"
        self.notes.mkdir(parents=True, exist_ok=True)
        return self

    def __exit__(self, *exc):
        self.stack.close()

    def command(self, *words):
        reply = self.app.send(*words)
        if not reply.get("ok"):
            raise Failure(f"the PC refused {' '.join(words)}: {reply}")

    def link(self):
        log("notes: a PC links to the same hub")
        self.command("set-setting", "notes.sync_host", HUB_NAME)
        self.synced(timeout=120)

    def sync_state(self):
        return self.app.query("ui").get("notesSync") or {}

    def synced(self, timeout=60):
        deadline = time.monotonic() + timeout
        while True:
            state = self.sync_state()
            if state.get("state") == "synced" and state.get("waiting", 1) == 0:
                return
            if time.monotonic() > deadline:
                raise Failure(f"the PC's notes are not synced: {state}")
            time.sleep(0.3)

    def sync(self):
        self.command("notes-sync")

    def write(self, relative, text):
        path = self.notes / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        self.sync()

    def delete(self, relative):
        self.command("open", str(self.notes / relative))
        self.command("notes-delete")

    def text(self, relative):
        path = self.notes / relative
        return path.read_text() if path.is_file() else None

    def reminder(self, relative):
        held = self.app.query("note-clock")["reminders"]
        return next((reminder for reminder in held if reminder["note"] == relative), {})

    def copies(self, relative):
        path = self.notes / relative
        return sorted(copy.read_text() for copy in path.parent.glob(f"{path.stem} (conflict*{path.suffix}"))
