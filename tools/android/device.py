"""The emulator and the device under test, driven through adb (tools/android/qa.py)."""

import os
import re
import subprocess
import time
import xml.etree.ElementTree as ET
from pathlib import Path

PIN = "1111"
AVD = "mspike33"
EMULATOR_PORT = 5594
EMULATOR_UNIT = "android-qa-emu"
UNLOCK_PROMPT = "Unlock the terminal key"
SDK = Path(os.environ.get("ANDROID_HOME", Path.home() / "Android/sdk"))
ADB = SDK / "platform-tools/adb"


class Failure(Exception):
    pass


def log(text):
    print(f"android-qa: {text}", flush=True)


def run(argv, **kwargs):
    return subprocess.run(argv, check=True, text=True, capture_output=True, **kwargs).stdout


def in_view(node):
    left, top, right, bottom = node["bounds"]
    return right > left and bottom > top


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
        if not in_view(node):
            raise Failure(f"{node['text']!r} is out of view and cannot be tapped")
        left, top, right, bottom = node["bounds"]
        self.shell(f"input tap {(left + right) // 2} {(top + bottom) // 2}")
        time.sleep(0.6)

    def tap(self, text, timeout=30):
        self.tap_node(self.wait(text, timeout))

    def tap_notification_action(self, title, timeout=30):
        drawn = title.casefold()
        self.tap_node(self.find(lambda shown: shown.casefold() == drawn, f"the notification action {title!r}", timeout))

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
                if predicate(node["text"]) and in_view(node):
                    return node
            self.scroll()
        return self.find(predicate, what, timeout=0)

    def tap_below(self, text):
        self.tap_node(self.reveal(lambda shown: shown == text, repr(text)))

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
