# Proposal

## Why

The host keeps working when the user walks away from the PC: coding agents run in
host terminals and, once notes sync lands, an agent writes notes (a daily briefing)
into the host's notes folder. Away from a PC none of it can be seen or steered. A
phone client that shows exactly those two things, the synced notes and the host
terminals, closes that gap without bringing the IDE to a phone.

## What Changes

A new Android app, `microide` for Android, in `android/` of this repository. It is a
companion, not a port: notes and host terminals only.

- **Hosts and sign-in.** A saved list of hosts, each with an address, an optional
  single jump host and the app's own ssh keys. The app carries its own ssh client.
  Keys are made on the phone and never leave it. A host's key is pinned on first
  connect and a changed key is refused.
- **Two keys with different reach.** A *terminal key*, unlocked by fingerprint or
  PIN, can do everything the phone does. A *background key*, usable whenever the
  phone has been unlocked since boot, is restricted on the host to notes sync and
  terminal activity events; it cannot read or type into a terminal.
- **Terminals** (first deliverable). One list of every terminal on a host, grouped
  by folder; open any of them, including one a PC still has in a tab: the terminal
  takes the phone's size and the PC shows that it is in use elsewhere and takes it
  back on a click or a key. New terminals start in a known folder with the login
  shell or a saved command. A link that drops reattaches.
- **Terminal attention** (a setting, off by default). While enabled the phone keeps
  one restricted link per host and notifies when a terminal rings its bell or goes
  quiet after output.
- **Notes** (after desktop notes sync lands). A full local copy as plain files,
  synced with the same engine and rules as a PC: offline edits, silent merges,
  conflict copies. Notes open rendered; Edit switches to the text. Folders as on the
  desktop. Deleted notes go to an in-app Recently deleted list for 30 days. Share
  to a note from other apps; photos become attachments. Periodic background sync on
  any network.
- **Reminders** (after desktop reminders travel). Synced reminders ring as Android
  notifications with the app closed, with Snooze and Open; they can be set, changed
  and removed on the phone.
- **Protocol.** The phone's part of the wire protocol gets a compatibility window
  so a sideloaded app that is a few releases behind, or ahead, still connects. The
  desktop stays lockstep with its server. The phone never installs or upgrades a
  server.
- **Server and desktop changes this needs:** a client profile and a scope in the
  handshake, a server-wide terminal listing, an explicit size claim, who holds a
  terminal shown on the desktop, and an activity subscription that attaches to
  nothing.

Not in scope: code editing, compare, merge, git, search, language servers,
debugging, plugins, browsing project files, port forwarding, installing the server
from the phone, tablets and foldables, Android older than 13, a store listing, iOS.

## Capabilities

### New Capabilities

- `android-client`: the app's hosts, keys, unlock rules and background work.
- `android-terminals`: listing, opening, driving and starting host terminals on the
  phone, and attention notifications.
- `android-notes`: the phone's notes copy, sync, reading and editing, capture,
  Recently deleted and reminders.

### Modified Capabilities

- `remote-server-protocol`: a client profile with its own compatibility window; a
  link scope enforced by the server.
- `remote-terminal`: an explicit size claim; the desktop shows a terminal held by
  another client; a server-wide listing; activity events without attaching.
- `product-vision`: a companion Android client limited to notes and host terminals.

## Impact

- New: `android/` (Gradle, Kotlin, Jetpack Compose), `src/mobile/` (the C++ bridge
  over `microide_kernel`), an embedded ssh library, lanes `android-build` and
  `android-qa`, a JDK, the Android SDK/NDK and an emulator image on the dev machine.
- Changed: `src/server` (terminal table, hello, scope), `src/project/remote`
  (protocol, a link that is not a spawned `ssh`), the desktop's host terminal tabs.
- Depends on `notes-folders-and-sync` phases 2 and 3 for the notes and reminders
  halves. The terminals half depends on nothing unfinished.
- Releases: the APK is built and signed by the user's own script run; nothing here
  publishes anything.
