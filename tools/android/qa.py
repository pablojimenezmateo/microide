#!/usr/bin/env python3
"""The android-qa lane: the app on an emulator against a private sshd.

Boots the AVD headless with its data wiped, runs the instrumentation tests, then
drives the flows that were run by hand for tasks 3.3b and 3.4b through adb and
uiautomator, against an sshd this script starts on a free loopback port (the
emulator reaches it as 10.0.2.2) with the real microide-server installed in its
HOME, and a second sshd as a jump host to it. Whatever happens, the emulator and
the sshds it started are stopped.

    tools/android/qa.py --server PATH --sshd PATH --desktop PATH [--out DIR] [--serial SERIAL]

--serial drives an emulator that is already running and leaves it running; it
skips the boot and the instrumentation tests, for working on the flows.
--only-tests runs the instrumentation tests and none of the flows.

The instrumentation tests run under stall.py's bounds: a user not unlocked soon
after boot, no test started, or no test event for minutes stops the run and says
which.
"""

import argparse
import getpass
import os
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

from device import ADB, Device, Emulator, Failure, PIN, log, run
from pc_client import PcClient
from stall import TestEvents, unlocked_within
from two_machines import two_machine_flows

PACKAGE = "dev.pjimenez.microide"
UNLOCK_WINDOW_SECONDS = 60
DEFAULT_WINDOW_SECONDS = 300
HANG_SECONDS = 3
STOP_BOUND_SECONDS = 5
ROOT = Path(__file__).resolve().parents[2]
STATE = Path.home() / ".cache/microide-android-qa"


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Sshd:
    def __init__(self, sshd, server, directory=STATE, forwarding=False):
        self.sshd = sshd
        self.server = server
        self.dir = directory
        self.forwarding = forwarding
        self.home = self.dir / "home"
        self.port = free_port()
        self.process = None

    def prepare(self):
        self.stop_leftover()
        shutil.rmtree(self.dir, ignore_errors=True)
        installed = self.installed_server()
        installed.parent.mkdir(parents=True)
        for path in [self.dir, *installed.parents]:
            if self.dir in path.parents or path == self.dir:
                path.chmod(0o700)
        installed.symlink_to(self.server)
        (self.dir / "authorized_keys").write_text("")
        self.new_host_key()
        (self.dir / "sshd_config").write_text(
            f"ListenAddress 127.0.0.1\nPort {self.port}\nHostKey {self.dir / 'host_ed25519'}\n"
            f"AuthorizedKeysFile {self.dir / 'authorized_keys'}\nAllowUsers {getpass.getuser()}\n"
            "PasswordAuthentication no\nKbdInteractiveAuthentication no\nPubkeyAuthentication yes\n"
            f"StrictModes no\nUsePAM no\nPidFile {self.dir / 'sshd.pid'}\nLogLevel VERBOSE\n"
            f"SetEnv HOME={self.home}\nAllowTcpForwarding {'yes' if self.forwarding else 'no'}\n")

    def stop_leftover(self):
        pid_file = self.dir / "sshd.pid"
        if not pid_file.exists():
            return
        pid = int(pid_file.read_text().strip() or 0)
        try:
            cmdline = Path(f"/proc/{pid}/cmdline").read_bytes()
        except OSError:
            return
        if str(self.dir / "sshd_config").encode() in cmdline:
            os.kill(pid, signal.SIGTERM)

    def new_host_key(self):
        for name in ("host_ed25519", "host_ed25519.pub"):
            (self.dir / name).unlink(missing_ok=True)
        run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "android-qa", "-f", str(self.dir / "host_ed25519")])
        key_type = (self.dir / "host_ed25519.pub").read_text().split()[0]
        fingerprint = run(["ssh-keygen", "-lf", str(self.dir / "host_ed25519.pub")]).split()[1]
        self.pin = f"{key_type} {fingerprint}"

    def start(self):
        self.process = subprocess.Popen(
            [str(self.sshd), "-D", "-f", str(self.dir / "sshd_config"), "-E", str(self.dir / "sshd.log")],
            start_new_session=True)
        deadline = time.monotonic() + 10
        while not (self.dir / "sshd.pid").exists():
            if time.monotonic() > deadline or self.process.poll() is not None:
                raise Failure(f"the private sshd did not start: {self.log()}")
            time.sleep(0.1)

    def sessions(self):
        children = {}
        for stat in Path("/proc").glob("[0-9]*/stat"):
            try:
                fields = stat.read_text().rsplit(")", 1)[1].split()
            except OSError:
                continue
            children.setdefault(int(fields[1]), []).append(int(stat.parent.name))
        found, pending = [], [self.process.pid]
        while pending:
            for child in children.get(pending.pop(), []):
                found.append(child)
                pending.append(child)
        return found

    def background_links(self):
        found = 0
        for pid in self.sessions():
            try:
                arguments = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
            except OSError:
                continue
            found += arguments[:1] != [b"sh"] and b"--scope" in arguments and b"background" in arguments
        return found

    def drop_connections(self):
        for pid in self.sessions():
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass

    def pause(self):
        os.kill(self.process.pid, signal.SIGSTOP)
        self.drop_connections()

    def resume(self):
        os.kill(self.process.pid, signal.SIGCONT)

    def installed_server(self):
        return self.home / ".local/share/microide/server/microide-server"

    def stop(self):
        if self.process is None:
            return
        self.drop_connections()
        try:
            os.kill(self.process.pid, signal.SIGCONT)
            os.killpg(self.process.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
        self.process.wait(timeout=10)
        self.process = None
        (self.dir / "sshd.pid").unlink(missing_ok=True)

    def stop_server(self):
        environment = {key: value for key, value in os.environ.items()
                       if key not in ("MICROIDE_SERVER_SOCKET_DIR", "MICROIDE_TERMINAL_HANDLE")}
        environment["HOME"] = str(self.home)
        subprocess.run([str(self.server), "stop"], env=environment, capture_output=True, timeout=30)

    def authorize(self, block):
        (self.dir / "authorized_keys").write_text(block)

    def log(self):
        path = self.dir / "sshd.log"
        return path.read_text() if path.exists() else ""

    def logins(self):
        return self.log().count("Accepted publickey")


def prepare_device(device):
    for setting in ("window_animation_scale", "transition_animation_scale", "animator_duration_scale"):
        device.shell(f"settings put global {setting} 0")
    set_pin(device)


def set_pin(device):
    device.shell(f"locksettings clear --old {PIN}", check=False)
    device.shell(f"locksettings set-pin {PIN}")
    device.unlocked_at = time.monotonic()
    device.shell("input keyevent KEYCODE_WAKEUP")
    device.shell("wm dismiss-keyguard", check=False)


def watched(argv, cwd, environment, events, follow):
    process = subprocess.Popen(argv, cwd=cwd, env=environment, start_new_session=True)
    reader = subprocess.Popen(follow, stdout=subprocess.PIPE, text=True, start_new_session=True)
    lines = threading.Thread(target=lambda: [events.saw(line) for line in reader.stdout], daemon=True)
    lines.start()
    try:
        while process.poll() is None:
            reason = events.stalled()
            if reason:
                os.killpg(process.pid, signal.SIGTERM)
                process.wait()
                raise Failure(f"the instrumentation tests stalled: {reason}")
            time.sleep(1)
        return process.returncode
    finally:
        reader.terminate()
        reader.wait()
        lines.join(timeout=5)
        reader.stdout.close()


def instrumentation_tests(device):
    log("instrumentation tests")
    environment = dict(os.environ, ANDROID_SERIAL=device.serial)
    subprocess.run(["./gradlew", "--no-daemon", "--console=plain", "assembleDebug", "assembleDebugAndroidTest"],
                   cwd=ROOT / "android", env=environment, check=True)
    device.adb("logcat", "-c", check=False)
    follow = [str(ADB), "-s", device.serial, "logcat", "-v", "brief", "TestRunner:I", "*:S"]
    result = watched(["./gradlew", "--no-daemon", "--console=plain", "connectedDebugAndroidTest"],
                     ROOT / "android", environment, TestEvents(), follow)
    if result != 0:
        dump = device.out / "main-thread-on-failure.txt"
        dump.write_text(device.adb("logcat", "-d", "-s", "MainThreadOnFailure:E", check=False))
        raise Failure(f"the instrumentation tests failed; the main thread at each failure is in {dump}")


def install_fresh(device):
    apk = ROOT / "android/app/build/outputs/apk/debug/app-debug.apk"
    subprocess.run(["./gradlew", "--no-daemon", "--console=plain", "assembleDebug"], cwd=ROOT / "android", check=True)
    device.adb("uninstall", PACKAGE, check=False)
    device.adb("install", str(apk))
    device.shell(f"am start -W -n {PACKAGE}/.MainActivity")
    device.wait("Hosts")


def make_keys(device):
    log("keys: make both keys")
    device.tap("Keys")
    device.tap("Make keys")
    device.unlock_if_asked()
    device.wait("Both keys are made. Each host's page shows the lines to add on it.")
    device.back()


def add_host(device, sshd):
    log("hosts: add")
    device.tap("Add host")
    for index, value in enumerate(["qa", "10.0.2.2", str(sshd.port), getpass.getuser()]):
        device.fill(index, value)
    device.tap_below("Save")
    device.wait("Hosts")
    device.tap("qa")
    block = device.wait_start("ssh-ed25519 ")["text"]
    sshd.authorize(block if block.endswith("\n") else block + "\n")


def check_terminal_key(device):
    device.tap("Terminal key")
    device.unlock_if_asked()


def trust(device, sshd):
    device.wait("First connection to the host. It offers this key:")
    device.wait(sshd.pin)
    device.tap("Trust this key")
    ready(device)


def host_flows(device, sshd):
    add_host(device, sshd)
    log("hosts: trust")
    check_terminal_key(device)
    trust(device, sshd)

    log("hosts: background key")
    device.tap("Background key")
    ready(device, "background key, which only syncs notes")

    log("hosts: changed key")
    old = sshd.pin
    sshd.stop()
    sshd.new_host_key()
    logins = sshd.logins()
    sshd.start()
    check_terminal_key(device)
    device.wait("The key of the host changed. Nothing was sent to it.", timeout=60)
    device.find(lambda text: f"Trusted: {old}" in text and f"Offered: {sshd.pin}" in text,
                "the trusted and the offered keys")
    if sshd.logins() != logins:
        raise Failure("the phone logged in to a host whose key changed")

    log("hosts: forget")
    device.tap("Edit")
    device.tap_below("Forget the host key…")
    device.tap("Forget")
    device.wait("The host key is forgotten; the next connection shows the key the host offers.")
    device.absent(lambda text: text.startswith("host key ssh-"), "the forgotten host key")
    device.tap("Back")
    device.wait("Edit")

    log("hosts: re-trust")
    check_terminal_key(device)
    trust(device, sshd)
    device.tap("Back")


def toggle_notes_hub(device):
    device.tap("qa")
    device.tap("Edit")
    device.tap_below("Notes hub")
    device.tap_below("Save")
    device.wait("Edit")
    device.tap("Back")
    device.wait("Hosts")


def wait_for_file(path, text, timeout=30):
    deadline = time.monotonic() + timeout
    while not path.exists() or path.read_text() != text:
        if time.monotonic() > deadline:
            raise Failure(f"{path} does not hold {text!r}")
        time.sleep(0.2)


def wait_until_gone(path, timeout=30):
    deadline = time.monotonic() + timeout
    while path.exists():
        if time.monotonic() > deadline:
            raise Failure(f"{path.name} is still on the hub after {timeout} s")
        time.sleep(0.2)


def notes_list_flows(device, hub):
    log("notes: the list, a new note, rename, move, delete")
    device.tap("New note")
    device.fill(1, "draft")
    device.tap("Create")
    device.wait("draft")
    wait_for_file(hub / "draft.md", "")

    device.tap("draft")
    device.tap("Manage")
    device.tap("Rename")
    device.fill(0, "idea")
    device.tap("Rename")
    device.tap("idea")
    device.tap("Manage")
    device.tap("Move")
    device.tap("Work")
    wait_for_file(hub / "Work/idea.md", "")

    device.tap("Work")
    device.tap("idea")
    device.tap("Manage")
    device.tap("Delete")
    device.wait("plan")
    wait_until_gone(hub / "Work/idea.md")
    kept = device.shell(f"run-as {PACKAGE} ls files/recently-deleted/files")
    if "idea.md" not in kept:
        raise Failure(f"the deleted note is not in Recently deleted: {kept!r}")

    log("notes: a deleted note is restored")
    device.tap("Back")
    device.tap("Deleted")
    device.tap("Restore")
    device.wait("Nothing was deleted in the last 30 days.")
    wait_for_file(hub / "Work/idea.md", "")
    device.tap("Back")
    device.tap("Work")

    log("notes: a task ticked on the phone reaches the hub")
    (hub / "Work/list.md").write_text("- [ ] milk\n")
    device.tap("list", timeout=60)
    device.tap("milk")
    wait_for_file(hub / "Work/list.md", "- [x] milk\n")

    log("notes: an edit is saved while typing stops, and on leaving")
    device.tap("Edit")
    device.fill(0, "bread")
    wait_for_file(hub / "Work/list.md", "bread")
    device.tap("Back")
    device.wait("bread")
    device.tap("Back")
    device.tap("Back")

    log("notes: text shared from another app lands in the quick note")
    device.shell(f"am start -W -n {PACKAGE}/.MainActivity -a android.intent.action.SEND -t text/plain"
                 " --es android.intent.extra.TEXT shared-words")
    device.tap("Add to the quick note")
    device.wait("shared-words")
    wait_for_file(hub / "notes.md", "shared-words\n")
    device.tap("Back")


def end_in_background(device, timeout=30):
    device.shell("input keyevent KEYCODE_HOME")
    deadline = time.monotonic() + timeout
    while device.shell(f"pidof {PACKAGE}", check=False).strip():
        if time.monotonic() > deadline:
            raise Failure("Android does not end the app in the background")
        device.shell(f"am kill {PACKAGE}")
        time.sleep(0.5)


def refused_save_flow(device, work):
    log("notes: text that could not be saved comes back after Android ended the app")
    (work / "kept.md").write_text("begun\n")
    device.tap("Notes")
    device.tap("Work")
    device.tap("kept", timeout=60)
    device.tap("Edit")
    device.shell(f"run-as {PACKAGE} chmod 500 files/notes/Work")
    device.fill(0, "mine")
    device.wait_start("Could not save the note")
    device.tap("Back")
    device.wait("“kept” is not saved. Open it to try again.")
    end_in_background(device)
    device.shell(f"run-as {PACKAGE} chmod 700 files/notes/Work")
    device.shell(f"run-as {PACKAGE} sh -c 'echo theirs > files/notes/Work/kept.md'")
    device.shell(f"am start -W -n {PACKAGE}/.MainActivity")
    device.wait_start("This note changed elsewhere in the same place.")
    device.wait("theirs")
    wait_for_file(work / "kept.md", "theirs\n", timeout=60)
    deadline = time.monotonic() + 60
    while [copy.read_text() for copy in work.glob("kept (conflict*.md")] != ["mine"]:
        if time.monotonic() > deadline:
            raise Failure(f"the text typed before the app ended is not kept: {sorted(work.iterdir())}")
        time.sleep(0.2)
    for _ in ("the folder", "the notes", "the hosts"):
        device.tap("Back")
    device.wait("Hosts")


def notes_flows(device, sshd, pc):
    log("notes: sync with the hub")
    work = sshd.home / ".local/share/microide/notes/Work"
    folder = sshd.home
    for part in work.relative_to(sshd.home).parts:
        folder = folder / part
        folder.mkdir(mode=0o700, exist_ok=True)
    (work / "plan.md").write_text("from the hub\n")
    toggle_notes_hub(device)
    device.tap("Notes")
    device.tap("Synced with qa.", timeout=60)
    held = device.shell(f"run-as {PACKAGE} cat files/notes/Work/plan.md")
    if held.strip() != "from the hub":
        raise Failure(f"the phone's copy of the hub's note is {held!r}")

    log("notes: a note made on the phone reaches the hub")
    device.shell(f"run-as {PACKAGE} sh -c 'echo from the phone > files/notes/phone.md'")
    device.tap("Sync now")
    wait_for_file(work.parent / "phone.md", "from the phone\n")
    device.tap("Back")
    notes_list_flows(device, work.parent)
    device.tap("Back")
    refused_save_flow(device, work)
    with pc:
        two_machine_flows(device, sshd, pc, PACKAGE, end_in_background)

    log("notes: no hub")
    toggle_notes_hub(device)
    device.tap("Notes")
    device.wait("Not syncing: No host is the notes hub.")
    device.tap("Back")


def disconnect_hung_attempt(device, hung, flow):
    hung.pause()
    device.tap("Connect")
    device.unlock_if_asked()
    device.wait("Connecting…")
    time.sleep(HANG_SECONDS)
    device.wait("Connecting…")
    disconnect = device.wait("Disconnect")
    asked = time.monotonic()
    device.tap_node(disconnect)
    device.wait("Disconnected.", timeout=STOP_BOUND_SECONDS)
    log(f"{flow}: disconnected {time.monotonic() - asked:.1f} s after the tap, the screen read included")
    hung.stop()
    hung.start()


def save_user(device, user):
    device.tap("Edit")
    device.fill(3, user)
    device.tap_below("Save")
    device.wait("Edit")


def connection_flows(device, sshd):
    log("connection: connect")
    device.wait("Not connected.")
    device.tap("Connect")
    device.unlock_if_asked()
    device.wait("Connected.", timeout=60)
    device.back()
    device.wait("Connected.")
    device.tap("qa")

    log("connection: a host edited to be reached another way is not shown as connected")
    save_user(device, "someone")
    device.wait("Not connected.")
    save_user(device, getpass.getuser())
    device.tap("Connect")
    device.unlock_if_asked()
    device.wait("Connected.", timeout=60)

    log("connection: a drop while the host does not answer")
    sshd.pause()
    device.wait("Reconnecting: the peer closed the connection.")
    device.wait("Nothing to do: it reconnects by itself.")

    log("connection: the host is down")
    sshd.stop()
    device.wait_start("Offline: ", timeout=60)
    device.wait("Check the phone's network and that the host is up; it keeps trying.")
    device.back()
    device.wait_start("Offline: ")
    device.tap("qa")

    log("connection: the host is up again; try now")
    sshd.start()
    device.tap("Try now")
    device.wait("Connected.", timeout=60)

    log("connection: disconnect")
    device.tap("Disconnect")
    device.wait("Disconnected.")

    log("connection: Disconnect ends an attempt the host never answers")
    disconnect_hung_attempt(device, sshd, "connection")

    log("connection: no server")
    sshd.installed_server().unlink()
    device.tap("Connect")
    device.wait("The host has no microide server: open it once from microide on a PC.", timeout=60)
    sshd.installed_server().symlink_to(sshd.server)

    log("connection: a changed host key is refused")
    sshd.stop()
    sshd.new_host_key()
    sshd.start()
    logins = sshd.logins()
    device.tap("Connect")
    device.wait("Refused: The host's key is not the pinned one.", timeout=60)
    device.wait_start("Check the terminal key below")
    if sshd.logins() != logins:
        raise Failure("the link logged in to a host whose key changed")
    device.back()
    device.wait("Refused: The host's key is not the pinned one.")


def jump_flows(device, sshd, jump):
    log("jump: add a host behind a jump host")
    device.tap("Add")
    for index, value in enumerate(["qaj", "127.0.0.1", str(sshd.port), getpass.getuser()]):
        device.fill(index, value)
    device.hide_keyboard()
    device.tap("Through a jump host")
    for index, value in enumerate(["10.0.2.2", str(jump.port), getpass.getuser()]):
        device.fill_below("Jump host", index, value)
    device.tap_below("Save")
    device.wait("Hosts")
    device.tap("qaj")
    block = device.reveal(lambda text: text.startswith("restrict,port-forwarding,permitopen="), "the jump host's lines")
    jump.authorize(block["text"] if block["text"].endswith("\n") else block["text"] + "\n")
    for _ in range(4):
        device.scroll(down=False)

    log("jump: trust both hops")
    check_terminal_key(device)
    device.wait("First connection to the jump host. It offers this key:", timeout=60)
    device.wait(jump.pin)
    device.tap("Trust this key")
    trust(device, sshd)

    log("jump: connect")
    logins = jump.logins()
    device.tap("Connect")
    device.unlock_if_asked()
    device.wait("Connected.", timeout=60)
    if jump.logins() == logins:
        raise Failure("the link did not go through the jump host")
    device.tap("Disconnect")
    device.wait("Disconnected.")

    log("jump: Disconnect ends an attempt the jump host never answers")
    disconnect_hung_attempt(device, jump, "jump")


def ready(device, key="terminal key, which opens terminals"):
    device.find(lambda text: text.startswith("Ready: microide ") and text.endswith(f", with the {key}."),
                f"a ready check with the {key}", timeout=60)


def chosen_window(device):
    chosen = [node["text"] for node in device.nodes() if node["selected"] and node["text"].endswith(" min")]
    return chosen[0] if chosen else None


def expect_window(device, label, why):
    deadline = time.monotonic() + 10
    while chosen_window(device) != label:
        if time.monotonic() > deadline:
            raise Failure(f"{why}: the chosen window is {chosen_window(device)}, not {label}")
        time.sleep(0.4)


def window_flows(device):
    log("keys: a shorter window asks for the unlock its own key needs")
    device.tap("Keys")
    since = time.monotonic() - device.unlocked_at
    if since > DEFAULT_WINDOW_SECONDS - 30:
        raise Failure(f"the flows took {since:.0f} s since the last unlock; this step needs it inside the 5 min window")
    time.sleep(max(0.0, UNLOCK_WINDOW_SECONDS + 15 - since))
    device.tap("1 min")
    device.enter_pin()
    expect_window(device, "1 min", "the shortest window")

    log("keys: window change behind the prompt")
    time.sleep(UNLOCK_WINDOW_SECONDS + 15)
    device.tap("5 min")
    device.cancel_prompt()
    device.wait("The window changes once you unlock the terminal key.")
    expect_window(device, "1 min", "a cancelled unlock")
    device.tap("5 min")
    device.enter_pin()
    expect_window(device, "5 min", "the unlock")

    log("keys: a check after the window")
    device.tap("1 min")
    device.unlock_if_asked()
    expect_window(device, "1 min", "back to the shortest window")
    device.back()
    time.sleep(UNLOCK_WINDOW_SECONDS + 15)
    device.tap("qa")
    device.tap("Terminal key")
    device.cancel_prompt()
    device.wait("The terminal key stays locked until you unlock it.")
    device.tap("Terminal key")
    device.enter_pin()
    ready(device)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--server", required=True, type=Path, help="the microide-server the private host runs")
    parser.add_argument("--sshd", required=True, type=Path, help="the sshd binary for the private host")
    parser.add_argument("--desktop", required=True, type=Path, help="the microide binary of the PC on the same hub")
    parser.add_argument("--out", type=Path, default=ROOT / "build/android-qa", help="screenshots of failures")
    parser.add_argument("--serial", help="drive this running emulator; skip the boot and the instrumentation tests")
    parser.add_argument("--only-tests", action="store_true", help="run the instrumentation tests and none of the flows")
    args = parser.parse_args()
    for name in ("MICROIDE_SERVER_SOCKET_DIR", "MICROIDE_TERMINAL_HANDLE"):
        os.environ.pop(name, None)
    shutil.rmtree(args.out, ignore_errors=True)
    args.out.mkdir(parents=True)

    emulator = Emulator()
    sshd = Sshd(args.sshd.resolve(), args.server.resolve())
    jump = Sshd(args.sshd.resolve(), args.server.resolve(), STATE.with_name(STATE.name + "-jump"), forwarding=True)
    status = 0
    try:
        if args.serial:
            device = Device(args.serial, args.out)
        else:
            emulator.start()
            device = Device(emulator.serial, args.out)
        unlocked_within(lambda: device.shell("dumpsys user", check=False))
        prepare_device(device)
        if args.only_tests:
            instrumentation_tests(device)
            log("the instrumentation tests passed")
            return status
        if not args.serial:
            instrumentation_tests(device)
        sshd.prepare()
        sshd.start()
        jump.prepare()
        jump.start()
        install_fresh(device)
        set_pin(device)
        make_keys(device)
        host_flows(device, sshd)
        window_flows(device)
        device.tap("Back")
        notes_flows(device, sshd, PcClient(args.desktop.resolve(), sshd, args.out))
        device.tap("qa")
        connection_flows(device, sshd)
        jump_flows(device, sshd, jump)
        log("all flows passed")
    except (Failure, subprocess.CalledProcessError) as error:
        log(f"FAILED: {error}")
        status = 1
    finally:
        jump.stop()
        sshd.stop()
        sshd.stop_server()
        if args.serial:
            device.shell(f"locksettings clear --old {PIN}", check=False)
        emulator.stop()
    return status


if __name__ == "__main__":
    sys.exit(main())
