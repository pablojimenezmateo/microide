"""The phone and a PC on one hub: both edit, a merge, a conflict copy, a delete
each way, edits made offline, and a sync while the app is closed.

Every step waits for what it expects on the hub, on the PC and on the phone, with
a bound; nothing waits a fixed time."""

import subprocess
import time
from pathlib import Path

from device import ADB, Failure, log

FOLDER = "Both"
SYNC_JOB = 1
SYNC_LINE_STARTS = ("Synced with", "Syncing with", "Offline:", "Not syncing", "Starting to sync", "The hub removed")
SYNC_LINE_HOLDS = (" to reach ", " kept twice.")


def is_sync_line(text):
    return text.startswith(SYNC_LINE_STARTS) or any(part in text for part in SYNC_LINE_HOLDS)


class Phone:
    def __init__(self, device, package):
        self.device = device
        self.package = package

    def _run(self, command, text=None):
        return subprocess.run([str(ADB), "-s", self.device.serial, "shell", f"run-as {self.package} sh -c '{command}'"],
                              input=text, text=True, capture_output=True)

    def text(self, relative):
        read = self._run(f'cat "files/notes/{relative}"')
        return read.stdout if read.returncode == 0 else None

    def holds(self, relative):
        return self._run(f'test -f "files/notes/{relative}"').returncode == 0

    def write(self, relative, text):
        written = self._run(f'cat > "files/notes/{relative}"', text)
        if written.returncode != 0:
            raise Failure(f"the phone could not write {relative}: {written.stderr.strip()}")

    def copies(self, relative):
        path = Path(relative)
        listed = self._run(f'ls "files/notes/{path.parent}"').stdout.splitlines()
        names = [name for name in listed if name.startswith(f"{path.stem} (conflict") and name.endswith(path.suffix)]
        return sorted(self.text(str(path.parent / name)) for name in names)

    def recently_deleted(self):
        return self._run("ls files/recently-deleted/files").stdout.split()

    def sync(self):
        self.device.tap_node(self.device.find(lambda shown: shown in ("Sync now", "Try again"), "Sync now", 60))

    def running(self):
        return bool(self.device.shell(f"pidof {self.package}", check=False).strip())


class Machines:
    def __init__(self, sshd, hub, pc, phone):
        self.sshd = sshd
        self.hub = hub
        self.pc = pc
        self.phone = phone

    def texts(self, relative):
        on_hub = self.hub / relative
        return {"hub": on_hub.read_text() if on_hub.is_file() else None,
                "PC": self.pc.text(relative),
                "phone": self.phone.text(relative)}

    def copies(self, relative):
        on_hub = self.hub / relative
        return {"hub": sorted(copy.read_text() for copy in on_hub.parent.glob(f"{on_hub.stem} (conflict*{on_hub.suffix}")),
                "PC": self.pc.copies(relative),
                "phone": self.phone.copies(relative)}

    def wait(self, what, read, wanted, timeout=90):
        deadline = time.monotonic() + timeout
        while True:
            held = read()
            if all(value == wanted for value in held.values()):
                return
            if time.monotonic() > deadline:
                raise Failure(f"{what}: wanted {wanted!r} everywhere, the machines hold {held}")
            time.sleep(0.3)

    def everywhere(self, relative, text, timeout=90):
        self.wait(relative, lambda: self.texts(relative), text, timeout)

    def nowhere(self, relative, timeout=90):
        self.wait(f"{relative} deleted", lambda: self.texts(relative), None, timeout)

    def sync_both(self):
        self.pc.sync()
        self.phone.sync()


def offline(sshd, change):
    sshd.pause()
    try:
        change()
    finally:
        sshd.resume()


def merge_flow(machines):
    log("two machines: both edit one note, the edits merge")
    note = f"{FOLDER}/merge.md"
    machines.pc.write(note, "one\ntwo\nthree\n")
    machines.everywhere(note, "one\ntwo\nthree\n")

    def both_edit():
        machines.pc.write(note, "ONE\ntwo\nthree\n")
        machines.phone.write(note, "one\ntwo\nTHREE\n")
    offline(machines.sshd, both_edit)
    machines.sync_both()
    machines.everywhere(note, "ONE\ntwo\nTHREE\n")
    machines.wait(f"copies of {note}", lambda: machines.copies(note), [], timeout=5)


def conflict_flow(machines, device):
    log("two machines: both change the same line, the phone's text is kept in a copy")
    note = f"{FOLDER}/clash.md"
    machines.pc.write(note, "same\n")
    machines.everywhere(note, "same\n")

    def both_edit():
        machines.pc.write(note, "the PC's\n")
        machines.phone.write(note, "the phone's\n")
    offline(machines.sshd, both_edit)
    machines.pc.sync()
    hub_note = machines.hub / note
    deadline = time.monotonic() + 60
    while hub_note.read_text() != "the PC's\n":
        if time.monotonic() > deadline:
            raise Failure(f"the PC's edit did not reach the hub: {hub_note.read_text()!r}")
        time.sleep(0.3)
    machines.phone.sync()
    machines.everywhere(note, "the PC's\n")
    machines.wait(f"copies of {note}", lambda: machines.copies(note), ["the phone's\n"])
    device.wait("Kept twice")
    device.tap("Got it")


def delete_flows(machines, device):
    log("two machines: a note deleted on the PC goes to the phone's Recently deleted")
    from_pc, from_phone = f"{FOLDER}/from-pc.md", f"{FOLDER}/from-phone.md"
    machines.pc.write(from_pc, "made on the PC\n")
    machines.pc.write(from_phone, "deleted on the phone\n")
    machines.everywhere(from_pc, "made on the PC\n")
    machines.everywhere(from_phone, "deleted on the phone\n")
    machines.pc.delete(from_pc)
    machines.pc.sync()
    machines.nowhere(from_pc)
    if "from-pc.md" not in machines.phone.recently_deleted():
        raise Failure(f"the note the PC deleted is not in Recently deleted: {machines.phone.recently_deleted()}")
    device.tap("Back")
    device.tap("Deleted")
    device.wait("from-pc")
    device.tap("Back")

    log("two machines: a note deleted on the phone leaves the hub and the PC")
    device.tap(FOLDER)
    device.tap("from-phone")
    device.tap("Manage")
    device.tap("Delete")
    machines.nowhere(from_phone)
    device.wait("merge")


def offline_flow(machines, device):
    log("two machines: edits made offline on both arrive when the hub is back")
    typed, written = f"{FOLDER}/typed.md", f"{FOLDER}/written.md"
    machines.pc.write(typed, "")
    machines.everywhere(typed, "")
    device.tap("typed", timeout=60)
    device.tap("Edit")

    def both_edit():
        device.fill(0, "typed-offline")
        device.tap("Back")
        device.wait("typed-offline")
        machines.pc.write(written, "written offline\n")
    offline(machines.sshd, both_edit)
    device.tap("Back")
    device.tap("Back")
    device.tap_node(device.find(is_sync_line, "the sync line", 60))
    machines.sync_both()
    machines.everywhere(typed, "typed-offline")
    machines.everywhere(written, "written offline\n")


def run_periodic_sync(machines, device, package, note, app_is):
    hub_note = machines.hub / note
    deadline = time.monotonic() + 60
    while not hub_note.is_file():
        if time.monotonic() > deadline:
            raise Failure("the PC's note did not reach the hub")
        time.sleep(0.3)
    ran = device.shell(f"cmd jobscheduler run -f {package} {SYNC_JOB}", check=False)
    if "Running job" not in ran:
        raise Failure(f"the periodic sync is not scheduled with the app {app_is}: {ran.strip()!r}")


def closed_app_flow(machines, device, end_in_background, package):
    log("two machines: a note written while the app is closed is there before it opens")
    note = f"{FOLDER}/briefing.md"
    end_in_background(device)
    machines.pc.write(note, "written overnight\n")
    run_periodic_sync(machines, device, package, note, "closed")
    machines.everywhere(note, "written overnight\n")
    device.shell(f"am start -W -n {package}/.MainActivity")
    device.wait("Hosts")
    device.tap("Notes")
    device.tap(FOLDER)
    device.wait("briefing")
    device.tap("Back")
    device.tap("Back")


def await_background_links(sshd, wanted, what):
    deadline = time.monotonic() + 60
    while (found := sshd.background_links()) != wanted:
        if time.monotonic() > deadline:
            raise Failure(f"{what}: the hub has {found} background link(s) from the phone, not {wanted}")
        time.sleep(0.3)


def stopped_app_flow(machines, device, package):
    log("two machines: off the screen the app holds no link, and its hourly sync links for the run only")
    note = f"{FOLDER}/stopped.md"
    sshd = machines.sshd
    await_background_links(sshd, 1, "with the app on the screen")
    device.shell("input keyevent KEYCODE_HOME")
    await_background_links(sshd, 0, "with the app off the screen")
    if not device.shell(f"pidof {package}", check=False).strip():
        raise Failure("Android ended the app at once, so the flow would not see a stopped app")
    machines.pc.write(note, "written while the app was stopped\n")
    run_periodic_sync(machines, device, package, note, "stopped")
    machines.everywhere(note, "written while the app was stopped\n")
    await_background_links(sshd, 0, "after the run")
    device.shell(f"am start -W -n {package}/.MainActivity")
    device.wait("Hosts")
    await_background_links(sshd, 1, "with the app back on the screen")


def reminder_flow(machines, device, end_in_background, package):
    log("two machines: a reminder set on the PC rings on the phone with the app closed, a snooze there reaches the PC")
    note = f"{FOLDER}/reminded.md"
    reminder = f".reminders/{note}"
    device.shell(f"pm grant {package} android.permission.POST_NOTIFICATIONS")
    machines.pc.write(note, "call the plumber\n")
    machines.everywhere(note, "call the plumber\n")
    end_in_background(device)
    machines.pc.command("open", str(machines.pc.notes / note))
    machines.pc.command("notes-remind", "2m")
    due = machines.pc.reminder(note)["due"]
    machines.pc.sync()
    run_periodic_sync(machines, device, package, reminder, "closed")
    machines.wait(f"the phone holds {reminder}", lambda: {"phone": machines.phone.holds(reminder)}, True)
    end_in_background(device)
    device.shell("cmd statusbar expand-notifications")
    device.wait_start("Reminder: reminded", timeout=180)
    device.tap_notification_action("Snooze 15 min")
    device.shell("cmd statusbar collapse")
    device.shell(f"am start -W -n {package}/.MainActivity")
    device.wait("Hosts")
    machines.wait("the PC's reminder is snoozed", lambda: {"PC": machines.pc.reminder(note).get("due", 0) > due}, True)


def two_machine_flows(device, sshd, pc, package, end_in_background):
    hub = sshd.home / ".local/share/microide/notes"
    machines = Machines(sshd, hub, pc, Phone(device, package))
    pc.link()
    device.tap("Notes")
    device.tap_node(device.find(is_sync_line, "the sync line", 60))
    merge_flow(machines)
    conflict_flow(machines, device)
    delete_flows(machines, device)
    offline_flow(machines, device)
    device.tap("Back")
    device.tap("Back")
    device.wait("Hosts")
    stopped_app_flow(machines, device, package)
    closed_app_flow(machines, device, end_in_background, package)
    device.wait("Hosts")
    reminder_flow(machines, device, end_in_background, package)
