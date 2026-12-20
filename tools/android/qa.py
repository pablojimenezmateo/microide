#!/usr/bin/env python3
"""The android-qa lane: the app on an emulator against a private sshd.

Boots the AVD headless with its data wiped, runs the instrumentation tests, then
drives the flows that were run by hand for tasks 3.3b and 3.4b through adb and
uiautomator, against an sshd this script starts on a free loopback port (the
emulator reaches it as 10.0.2.2) with the real microide-server installed in its
HOME, and a second sshd as a jump host to it. Whatever happens, the emulator and
the sshds it started are stopped.

    tools/android/qa.py --server PATH --sshd PATH [--out DIR] [--serial SERIAL]

--serial drives an emulator that is already running and leaves it running; it
skips the boot and the instrumentation tests, for working on the flows.
"""

import argparse
import getpass
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from pathlib import Path

PACKAGE = "dev.pjimenez.microide"
PIN = "1111"
AVD = "mspike33"
EMULATOR_PORT = 5594
EMULATOR_UNIT = "android-qa-emu"
UNLOCK_PROMPT = "Unlock the terminal key"
UNLOCK_WINDOW_SECONDS = 60
DEFAULT_WINDOW_SECONDS = 300
HANG_SECONDS = 3
STOP_BOUND_SECONDS = 5
ROOT = Path(__file__).resolve().parents[2]
SDK = Path(os.environ.get("ANDROID_HOME", Path.home() / "Android/sdk"))
ADB = SDK / "platform-tools/adb"
STATE = Path.home() / ".cache/microide-android-qa"


class Failure(Exception):
    pass


def log(text):
    print(f"android-qa: {text}", flush=True)


def run(argv, **kwargs):
    return subprocess.run(argv, check=True, text=True, capture_output=True, **kwargs).stdout


class Device:
    def __init__(self, serial, out):
        self.serial = serial
        self.out = out
        self.shots = 0
        self.unlocked_at = time.monotonic()

    def adb(self, *args, check=True):
        result = subprocess.run([str(ADB), "-s", self.serial, *args], text=True, capture_output=True)
        if check and result.returncode != 0:
            raise Failure(f"adb {' '.join(args)} failed: {result.stderr.strip()}")
        return result.stdout

    def shell(self, command, check=True):
        return self.adb("shell", command, check=check)

    def nodes(self):
        for _ in range(5):
            self.shell("uiautomator dump /sdcard/qa-window.xml >/dev/null 2>&1", check=False)
            text = self.shell("cat /sdcard/qa-window.xml", check=False)
            if text.startswith("<?xml"):
                break
            time.sleep(0.5)
        else:
            raise Failure("uiautomator could not read the window")
        found = []
        root = ET.fromstring(text)
        parents = {child: parent for parent in root.iter() for child in parent}
        for node in root.iter("node"):
            label = node.get("text") or node.get("content-desc") or ""
            bounds = [int(n) for n in re.findall(r"\d+", node.get("bounds", ""))]
            field = node.get("class") == "android.widget.EditText"
            chosen = any(holder is not None and "true" in (holder.get("checked"), holder.get("selected"))
                         for holder in (node, parents.get(node)))
            if (label or field) and len(bounds) == 4:
                found.append({"text": label, "bounds": bounds, "selected": chosen, "field": field})
        return found

    def shown(self):
        return [node["text"] for node in self.nodes()]

    def screenshot(self, name):
        self.shots += 1
        path = self.out / f"{self.shots:02d}-{name}.png"
        with open(path, "wb") as image:
            subprocess.run([str(ADB), "-s", self.serial, "exec-out", "screencap", "-p"], stdout=image, check=False)
        return path

    def find(self, predicate, what, timeout=30):
        deadline = time.monotonic() + timeout
        while True:
            for node in self.nodes():
                if predicate(node["text"]):
                    return node
            if time.monotonic() > deadline:
                shot = self.screenshot("missing")
                raise Failure(f"{what} is not shown (screenshot {shot}); on screen: {self.shown()}")
            time.sleep(0.4)

    def wait(self, text, timeout=30):
        return self.find(lambda shown: shown == text, repr(text), timeout)

    def wait_start(self, prefix, timeout=30):
        return self.find(lambda shown: shown.startswith(prefix), f"text starting {prefix!r}", timeout)

    def absent(self, predicate, what):
        if any(predicate(text) for text in self.shown()):
            shot = self.screenshot("unexpected")
            raise Failure(f"{what} is still shown (screenshot {shot})")

    def tap_node(self, node):
        left, top, right, bottom = node["bounds"]
        self.shell(f"input tap {(left + right) // 2} {(top + bottom) // 2}")
        time.sleep(0.6)

    def tap(self, text, timeout=30):
        self.tap_node(self.wait(text, timeout))

    def fill(self, index, value):
        fields = [node for node in self.nodes() if node["field"]]
        if len(fields) <= index:
            raise Failure(f"no field {index}; on screen: {self.shown()}")
        self.type_into(fields[index], value)

    def type_into(self, node, value):
        self.tap_node(node)
        self.shell("input keyevent KEYCODE_MOVE_END")
        self.shell("input keyevent " + " ".join(["KEYCODE_DEL"] * 24))
        self.shell(f"input text {value}")
        time.sleep(0.3)

    def hide_keyboard(self):
        if "mInputShown=true" in self.shell("dumpsys input_method", check=False):
            self.back()

    def scroll(self, down=True):
        width, height = (int(n) for n in re.findall(r"\d+", self.shell("wm size").splitlines()[-1]))
        start, end = (height * 3 // 4, height // 3) if down else (height // 3, height * 3 // 4)
        self.shell(f"input swipe {width // 2} {start} {width // 2} {end} 400")
        time.sleep(0.6)

    def reveal(self, predicate, what):
        self.hide_keyboard()
        for _ in range(4):
            for node in self.nodes():
                if predicate(node["text"]):
                    return node
            self.scroll()
        return self.find(predicate, what, timeout=0)

    def fill_below(self, heading, index, value):
        self.hide_keyboard()
        for _ in range(4):
            nodes = self.nodes()
            tops = [node["bounds"][3] for node in nodes if node["text"] == heading]
            fields = [node for node in nodes if node["field"] and tops and node["bounds"][1] >= tops[0]]
            if len(fields) > index:
                self.type_into(fields[index], value)
                return
            self.scroll()
        raise Failure(f"no field {index} under {heading!r}; on screen: {self.shown()}")

    def back(self):
        self.shell("input keyevent KEYCODE_BACK")
        time.sleep(0.6)

    def unlock_if_asked(self, timeout=4):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if UNLOCK_PROMPT in self.shown():
                self.enter_pin()
                return True
            time.sleep(0.4)
        return False

    def enter_pin(self):
        self.wait(UNLOCK_PROMPT)
        time.sleep(1.0)
        self.shell(f"input text {PIN}")
        self.shell("input keyevent KEYCODE_ENTER")
        self.unlocked_at = time.monotonic()
        time.sleep(1.5)

    def cancel_prompt(self):
        self.wait(UNLOCK_PROMPT)
        time.sleep(1.0)
        for _ in range(3):
            self.back()
            if UNLOCK_PROMPT not in self.shown():
                return
        raise Failure("the unlock prompt does not close on Back")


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
        self.fingerprint = run(["ssh-keygen", "-lf", str(self.dir / "host_ed25519.pub")]).split()[1]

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

    def drop_connections(self):
        for pid in self.sessions():
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass

    def pause(self):
        os.kill(self.process.pid, signal.SIGSTOP)
        self.drop_connections()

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


class Emulator:
    def __init__(self):
        self.serial = f"emulator-{EMULATOR_PORT}"
        self.started = False

    def start(self):
        running = subprocess.run(["pgrep", "-a", "qemu-system"], text=True, capture_output=True).stdout.strip()
        if running:
            raise Failure(f"an emulator is already running; one at a time:\n{running}")
        environment = [f"--setenv=ANDROID_SDK_ROOT={SDK}", f"--setenv=ANDROID_AVD_HOME={Path.home() / 'Android/avd'}",
                       f"--setenv=ANDROID_EMULATOR_HOME={Path.home() / '.android'}", "--setenv=PATH=/usr/bin:/bin"]
        run(["systemd-run", "--user", "--quiet", "--collect", f"--unit={EMULATOR_UNIT}", *environment,
             str(SDK / "emulator/emulator"), "-avd", AVD, "-no-window", "-no-audio", "-no-boot-anim", "-wipe-data",
             "-no-snapshot", "-gpu", "swiftshader_indirect", "-no-metrics", "-port", str(EMULATOR_PORT),
             "-memory", "3072", "-cores", "4"])
        self.started = True
        deadline = time.monotonic() + 300
        while True:
            booted = subprocess.run([str(ADB), "-s", self.serial, "shell", "getprop", "sys.boot_completed"],
                                    text=True, capture_output=True).stdout.strip()
            if booted == "1":
                return
            if time.monotonic() > deadline:
                raise Failure("the emulator did not boot in 5 minutes")
            time.sleep(2)

    def stop(self):
        if not self.started:
            return
        subprocess.run(["systemctl", "--user", "stop", EMULATOR_UNIT], capture_output=True)
        deadline = time.monotonic() + 60
        while subprocess.run(["systemctl", "--user", "is-active", "--quiet", EMULATOR_UNIT]).returncode == 0:
            if time.monotonic() > deadline:
                subprocess.run(["systemctl", "--user", "kill", "--signal=SIGKILL", EMULATOR_UNIT])
                break
            time.sleep(1)
        log("the emulator is stopped")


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


def instrumentation_tests(device):
    log("instrumentation tests")
    environment = dict(os.environ, ANDROID_SERIAL=device.serial)
    result = subprocess.run(["./gradlew", "--no-daemon", "--console=plain", "connectedDebugAndroidTest"],
                            cwd=ROOT / "android", env=environment)
    if result.returncode != 0:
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
    device.tap("Save")
    device.wait("Hosts")
    device.tap("qa")
    block = device.wait_start("ssh-ed25519 ")["text"]
    sshd.authorize(block if block.endswith("\n") else block + "\n")


def check_terminal_key(device):
    device.tap("Terminal key")
    device.unlock_if_asked()


def trust(device, sshd):
    device.wait("First connection to the host. It offers this key:")
    device.wait(sshd.fingerprint)
    device.tap("Trust this key")
    ready(device)


def host_flows(device, sshd):
    add_host(device, sshd)
    log("hosts: trust")
    check_terminal_key(device)
    trust(device, sshd)

    log("hosts: changed key")
    old = sshd.fingerprint
    sshd.stop()
    sshd.new_host_key()
    logins = sshd.logins()
    sshd.start()
    check_terminal_key(device)
    device.wait("The key of the host changed. Nothing was sent to it.", timeout=60)
    device.find(lambda text: f"Trusted: {old}" in text and f"Offered: {sshd.fingerprint}" in text,
                "the trusted and the offered fingerprints")
    if sshd.logins() != logins:
        raise Failure("the phone logged in to a host whose key changed")

    log("hosts: forget")
    device.tap("Edit")
    device.tap("Forget the host key…")
    device.tap("Forget")
    device.wait("The host key is forgotten; the next connection shows the key the host offers.")
    device.absent(lambda text: text.startswith("host key SHA256:"), "the forgotten host key")
    device.tap("Back")
    device.wait("Edit")

    log("hosts: re-trust")
    check_terminal_key(device)
    trust(device, sshd)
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


def connection_flows(device, sshd):
    log("connection: connect")
    device.wait("Not connected.")
    device.tap("Connect")
    device.unlock_if_asked()
    device.wait("Connected.", timeout=60)
    device.back()
    device.wait("Connected.")
    device.tap("qa")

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
    device.tap_node(device.reveal(lambda text: text == "Save", "'Save'"))
    device.wait("Hosts")
    device.tap("qaj")
    block = device.reveal(lambda text: text.startswith("restrict,port-forwarding,permitopen="), "the jump host's lines")
    jump.authorize(block["text"] if block["text"].endswith("\n") else block["text"] + "\n")
    for _ in range(4):
        device.scroll(down=False)

    log("jump: trust both hops")
    check_terminal_key(device)
    device.wait("First connection to the jump host. It offers this key:", timeout=60)
    device.wait(jump.fingerprint)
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


def ready(device):
    device.find(lambda text: text.startswith("Ready: microide ") and text.endswith(", with the terminal key."),
                "a ready check with the terminal key", timeout=60)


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
    parser.add_argument("--out", type=Path, default=ROOT / "build/android-qa", help="screenshots of failures")
    parser.add_argument("--serial", help="drive this running emulator; skip the boot and the instrumentation tests")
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
        prepare_device(device)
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
