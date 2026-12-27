# Tasks

Phases are shippable in order. Phases 1-4 depend on nothing unfinished; phase 5
needs `notes-folders-and-sync` phase 2 landed, phase 6 needs its phase 3.

## 1. Spike (decides D1, D2; no product code kept unless it is the real thing)

- [x] 1.1 Install a JDK, the Android command-line tools, a platform, the NDK and an x86_64 emulator image under the user's home; record versions and sizes in `dev-docs/`
- [x] 1.2 Compile `microide_kernel` for `arm64-v8a` and `x86_64` Android; list every call that is missing or behaves differently and the seam each needs
- [x] 1.3 Choose the ssh library: connect from the emulator to a private loopback sshd directly and through one jump, ed25519 key, pinned host key, exec the server's attach command, exit status
- [x] 1.4 Hand the channel to `RemoteServerClient::ConnectFds`; complete `server/hello` from the emulator
- [x] 1.5 Write the outcome into design.md (library, version pin, seams, what a link that is given its stream looks like) and stop for review

## 2. Server and protocol groundwork (desktop repo, no Android code)

- [x] 2.1 `profile` in `server/hello`; the mobile minimum on the server and the server minimum on the mobile client; messages that say which side is too old
- [x] 2.2 The mobile profile's method list in the kernel and the recorded-frames compatibility test, both directions
- [x] 2.3 `attach --scope background`: the scope comes from the attach process, the server refuses every method outside it, drops content frames outside it, opens no root by path and runs no git in the notes; tests for each refused family, a negative control for each way round it
- [x] 2.4 Server-wide terminal listing: `term/list` returns the rows `server/status` sends, through one encoder and one decoder (`ToJson(ServerTerminal)`, `ServerTerminalsFromJson`); the phone lists through `mi_link_terminals`
- [ ] 2.4b Needs protocol 8 (after notes): a device name required in every hello, desktop included (its machine name); the attached clients' device names in each row
- [x] 2.5 The size claim; the pty takes the claimant's size as it does for input (`term/claim-size`, `RemoteTerminalChannel::ClaimSize`)
- [ ] 2.6 Desktop: a host terminal at another client's size says `In use on <device>` and claims the size back on a click or a key; `remote.py` scenario with two clients
- [ ] 2.7 The activity subscription: bell and quiet-after-output events, no output, no attach, no size change; idle cost measured with `remote.py W/X`
- [ ] 2.8 Specs `remote-server-protocol`, `remote-terminal`; fuzz the new decoders
- [ ] 2.9 Lane turn; land in a desktop release
- [ ] 2.10 After desktop notes sync lands: the kernel's `server/hello` request and reply decoders refuse a missing field instead of reading it as empty or absent; client and server ship in lockstep, so no peer needs that tolerance

## 3. The app's base

- [x] 3.1 `android/` Gradle project, `src/mobile/` bridge with its C ABI and JNI wrapper, lanes `android-build` and `android-qa`
  - [x] 3.1a `MICROIDE_MOBILE_BRIDGE`, pinned OpenSSL and libssh with the bionic patch, `microide_mobile_core` in `microide_kernel_tests`, `microide_mobile_tests`
  - [x] 3.1b The C ABI (`src/mobile/MobileBridge.h`) and the JNI glue that wraps and unwraps through the Keystore
  - [x] 3.1c The Gradle project builds, the first instrumentation tests pass on the emulator (hard links, `renameat2`, the seccomp filter in the app's domain; the bridge with a Keystore key)
  - [x] 3.1d Lane `android-build`
  - [x] 3.1e Lane `android-qa`
  - [x] 3.1f The look: the desktop's theme roles (generated from `assets/themes`), its font with its licence, its action styles, following the system's dark or light setting; no colour in a screen (unit test)
- [x] 3.2 The link that is given its stream (kernel), tested on Linux against a real server
- [x] 3.3 Hosts: add, edit, remove; address, port, user, optional jump host; host-key pinning and the changed-key refusal
  - [x] 3.3a In the bridge: the hosts record, its rules and the pin checks, tested on Linux
  - [x] 3.3b The screens, driven on the emulator by `android-qa`: add, trust, changed key, forget, re-trust
- [ ] 3.4 Keys: make both keys, Keystore wrapping, the unlock window, the `authorized_keys` block, a check that connects with each key and reports its scope
  - [x] 3.4a In the bridge: both keys, Keystore wrapping, the unlock window, the `authorized_keys` block, a check that connects with each key and completes `server/hello` (its opener calls `ConnectFds` directly: replaced by 3.2)
  - [x] 3.4b The keys screen and the unlock prompt, driven on the emulator by `android-qa`: make keys, a shorter window behind its own unlock, a window change behind the prompt, a check after the window
  - [x] 3.4c The check reports the key's scope: it asks for a plain attach with either key, reads from the hello what the host lets it do, and a key whose line gives it another scope is not ready
  - [x] 3.4d A jump host's own `authorized_keys` block: both keys may only forward to the host, run nothing, open no shell; tested on Linux through a jump set up with exactly that block
  - [x] 3.4e The jump hop runs on the app's threads, not libssh's detached one (a use-after-free when the host's session gave up first): one owner per session, pumps the stream joins, one budget for the whole open; `microide_mobile_tests` run in the `asan` and `tsan` lanes
- [x] 3.5 Connection state per host: connecting, ready, reconnecting, offline, refused, incompatible, no server, stopped, with what to do; driven by `android-qa`
  - [x] 3.5b Stop and close end an attempt in flight at once: the link cancels the attempt (`StreamCancel`), the phone's opener owns its socket and shuts it down; kernel tests for Stop and close during an opener that blocks, phone tests against black-holing endpoints directly and behind a jump host

## 4. Terminals (first usable version)

- [ ] 4.1 The terminal list grouped by root, with command, directory, state and who holds it
  - Done: attach with a size claim, leave by detaching; the list grouped by root, newest first, each row its directory under the root, its command and whether it ended. Open: who holds it (the device names of 2.4b)
- [ ] 4.2 The terminal view: snapshot and damage through the bridge, the desktop's font, scrollback paging
- [ ] 4.3 Input: soft keyboard, the key row with sticky modifiers, hardware keyboard, paste, selection, link taps, font size
- [x] 4.3a A bell on the visible terminal is one short haptic, no sound; one per bell burst (from ConnectBot's bell routing)
- [ ] 4.4 Open with a size claim; rotate and resize; background and foreground the app
- [x] 4.5 New terminal (root or home, login shell or saved command) and close with a question. `term/folders` (the server's workspace roots, sorted; `server/status` stays off the phone: its process rows carry command lines), saved commands per host in the hosts record, the folder-then-command page, Close asking once. `term/open` carries a required `root` (the picked folder, empty for Home), so the terminal is listed under it on the phone and the desktop and a desktop that opens the project adopts it. `term/close` now always ends a shell and `term/detach` carries a required `end_if_last` the server decides under its table lock, so a desktop tab close keeps its meaning and the phone's Close ends the shell for every client. `CheckThePhoneCallsOnlyItsListedMethods` keeps the phone's terminal code to the list
- [x] 4.5a The server admits only `kMobileProfileMethods` after a mobile hello (one fixed refusal; notifications dropped and counted), and the list gains `term/ack` and `term/scrollback`, which the phone already sent. Not a security boundary: the phone logs in as the user
- [x] 4.6 Drop, network change and reattach without losing output. the phone's channel is tracked on its link's connection, so a reconnect reattaches with a resume point (the desktop's path); typing during a drop follows the desktop's 2 s grace
- [x] 4.6a The pinned host key records its type with its fingerprint, and the link offers that type first (SSH_OPTIONS_HOSTKEYS), so a host that adds a key type is not reported as changed; the first-connection text names the offered type's file. Phone only: the desktop uses OpenSSH's known_hosts, which is keyed by type (from ConnectBot's per-algorithm known hosts)
- [ ] 4.7 Attention: the setting, the foreground service, one notification per terminal, the same marks in the list; battery measured over a working day and recorded
  - The UI counts as visible by ProcessLifecycleOwner start/stop, not by service binding; a bell or attention mark on the visible terminal is 4.3a's haptic, elsewhere a notification
  - One notification per terminal, tagged by terminal, alerting once, private with a public version, grouped under a summary, with Mark seen and Mute; rebuilt from the posted notifications after a process restart
  - The trigger is the host's attention marks (OSC 7501) as well as BEL
  - The foreground service runs only while at least one terminal is watched and stops as soon as none is (no idle grace). Its type is the user's decision at publish time: remoteMessaging is what ConnectBot ships with; dataSync is capped at 6 hours a day from Android 15
- [ ] 4.8 QA flows on the emulator against a private sshd, with a desktop client attached to the same terminal
- [ ] 4.9 Signed APK (D10), after the android-client series lands:
  - [x] 4.9a `tools/android/sign-apk.py <keystore>`: assembleRelease, zipalign,
    apksigner with `--ks-pass stdin`. The password is typed without echo and goes
    to apksigner through a pipe only. The script prints the APK path and the
    certificate's SHA-256.
  - [x] 4.9b Its test: a throwaway keystore in a temp dir; the signed APK
    verifies; the password reaches a stand-in apksigner on stdin only, never in
    its argv or environment.
  - [ ] 4.9c Install notes in `dev-docs/platform/`: making the keystore
    (keytool, the user's own step), signing, sideloading, checking the digest.
  - [ ] 4.9d The first version to the user: the user signs it with their own
    keystore.
  - [ ] 4.9e Later: shrink the release APK with R8 (`isMinifyEnabled` and
    keep rules for the classes the JNI bridge names). Measured on 2026-12-20,
    the signed release APK is 38.7 MB: classes.dex 14.1 MB and classes2.dex
    11.0 MB unminified, libssh.so 4.3 MB (x86_64) and 3.9 MB (arm64-v8a),
    libmicroide_mobile.so 1.4 MB (x86_64).
- [ ] 4.10 Later: IME composing text (CJK), right-to-left text, TalkBack beyond tapping the row's keys, arm64 builds and a real phone

## 5. Notes (after desktop notes sync has landed)

- [x] 5.1 Storage and the phone's seams: Recently deleted, machine id, machine name. Storage, the Recently deleted folder and the link without a machine id came with 5.2 and 5.6. Added here: the bridge test of a delete that arrives from the hub (listed with its folder and day, restored at its path), and a device without a name is called by its model instead of syncing under an empty machine name
- [x] 5.2 Sync over a background-scope link; status line; the mass delete hold; conflict copies
- [x] 5.3 The tree, the filter, folders (new, rename, move, delete)
- [x] 5.4 The rendered view, tickable checkboxes, images from attachments
- [x] 5.5 The editor, its toolbar, saving on pause and on leaving
- [x] 5.6 Recently deleted: list, restore, 30-day removal
- [x] 5.7 Share target; camera and gallery attachments
- [x] 5.8 Periodic background sync; the 5 MB Wi-Fi rule. `JobScheduler`, not WorkManager (no library, no service of ours); scheduled only with the setting on, a hub and the background key; `transfer_waits` in the sync engine and `mi_notes_sync_under` in the bridge; the setting is Sync while closed on the Notes sync page
- [x] 5.9 QA flows with a PC client and the phone on one hub: both edit, merge, conflict copy, delete both ways, offline edits. `tools/android/two_machines.py` in the `android-qa` lane, the PC being this tree's desktop app (`tools/android/pc_client.py`); also a sync with the app closed, through the periodic job

## 6. Reminders (after desktop reminders travel)

- [ ] 6.1 Read reminders from the synced tree; exact alarms; re-arm after sync, edit and boot
- [ ] 6.2 The notification with Snooze 15 min and Open Note; acknowledging writes the reminder's file
- [ ] 6.3 Set, change and remove on the phone with the desktop's parser and preview
- [ ] 6.4 QA: a reminder set on a PC rings on the phone with the app closed; a snooze on the phone moves it on the PC

## Workflow follow-up

- [x] Application id: `dev.pjimenez.microide` (decided by the user)
- [ ] `product-vision` amended in the same change as phase 2
- [x] The APK version follows the microide version
- [ ] The CHANGELOG gets an Android section (with 4.9)
