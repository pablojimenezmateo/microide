# Design

## Context

Decided with the user on 2026-12-19, in five rounds of questions:

| question | answer |
| --- | --- |
| what the phone does | read and edit notes; watch and type into host terminals |
| how it reaches a host | ssh over the internet; per host, direct or through one jump host |
| sign-in | a key made on the phone |
| notes on the phone | a full local copy, offline edits, the desktop's sync rules |
| which terminals | every terminal on the host, grouped by folder |
| a terminal a PC still holds | the phone takes it over; the PC shows it and takes it back |
| attention | bell, or quiet after output |
| hosts | several; one of them is the notes hub |
| capture | share to a note, photos into a note |
| stack | Kotlin and Jetpack Compose over the existing C++ kernel |
| background | reminders always; periodic notes sync on by default; terminal attention off by default |
| note view | rendered, tap to edit |
| versions | a compatibility window for the phone's part of the protocol |
| deleted notes | in-app Recently deleted, 30 days |
| unlock | fingerprint/PIN for terminals and key use; notes open without it |
| new terminal | a known folder, then the login shell or a saved command |
| devices | Android 13+, phones only |
| order | terminals first |
| background sync network | any network |
| reminders | ring, snooze and set |
| dev setup | SDK, NDK and emulator installed on the dev machine |
| repo and install | same repo, sideloaded signed APK |

Facts from the code that shape the design:

- `microide_kernel` is SDL-free and holds the wire protocol, `MirrorSyncEngine`,
  `NotesLibrary`, `NotesSyncPolicy`, `NoteReminders`, `MergeModel` and the terminal
  model. `RemoteServerClient::ConnectFds(read_fd, write_fd)` already takes a byte
  stream; only `RemoteHostSession` owns a spawned `ssh` (master, uname probe,
  binary upload, attach command).
- The server already lets several clients attach to one terminal, with the pty at
  the size of the client that typed last (`remote-terminal`: "Two clients share
  one pty at the size of the one typing"). The desktop simply does not offer a
  terminal another client holds.
- `server/hello` already carries a protocol version and a minimum on both sides.
- The desktop installs and upgrades the server; client and server ship together.

## Goals / Non-Goals

**Goals**

- One sync engine, one protocol, one set of note rules for PC and phone.
- A phone that is stolen while unlocked cannot type into a host.
- Usable on a mobile network: drops are normal, reattaching is automatic.
- No battery cost for features that are off; the costly one is off by default.
- A phone app a few releases behind or ahead still connects.

**Non-Goals**

- Anything the proposal lists as not in scope.
- Exposing the notes to other Android apps as files.
- A terminal multiplexer on the phone (splits, several panes on screen).

## Decisions

### D1. Native UI over the C++ kernel

`android/` is a Gradle project: Kotlin, Jetpack Compose, `minSdk 33`, ABIs
`arm64-v8a` and `x86_64` (the emulator). `libmicroide_mobile.so` is `microide_kernel`
plus `src/mobile/`, a bridge with a small C ABI that JNI wraps. The bridge exposes
coarse objects, not kernel types: a host link, a terminal session (screen snapshot
and damage, input, resize), a notes store (list, read, write, the file operations),
a notes sync (status, events), reminders (parse, label, next due).

`src/mobile/` builds on Linux too, so its tests run in `microide_kernel_tests`
without an emulator. Kotlin holds no sync, merge, name-validation or reminder
logic of its own.

Rejected: a Kotlin rewrite (two implementations of the sync rules to keep
identical), the SDL app on Android (a desktop UI on a touch screen).

The application id is `dev.pjimenez.microide` (the user's domain, decided
2026-12-19). It cannot change once the app is installed anywhere.

### D2. ssh in process, behind the byte-stream seam

There is no `ssh` binary to spawn. The app embeds an ssh library and hands the
kernel a connected channel through `ConnectFds`. A new kernel type, a link that is
given its stream, replaces `RemoteHostSession` on the phone: it runs the server's
attach command on an exec channel and nothing else (no uname probe, no upload).

The library is chosen by the spike (task group 1) between a native one (libssh2)
and a JVM one bridged by a socketpair. It must do: ed25519 keys, one jump host
(`direct-tcpip`), host-key pinning with the fingerprint shown, keepalive, an exec
channel with a clean exit status.

Outcome (spike, 2026-12-19; details under *Spike outcome* below): **libssh 0.12**
over **OpenSSL 3.5 LTS**, native, in `src/mobile/`, shipped as its own
`libssh.so` (LGPL-2.1) beside `libmicroide_mobile.so`. libssh2 1.11.1 passed the
same tests; it lost on its update story. The JVM option was not built: an ssh
link in Kotlin could not be tested in `microide_kernel_tests` on Linux (D1) and
would add a JNI hop for every byte.

The phone never installs or upgrades the server. A host with no server, or one
outside the window (D4), is reported with what to do: open the host once from
microide on a PC.

### D3. Two keys, and the host enforces the difference

Background work must not need a fingerprint, and a key that works without one must
not be able to type into a host. So the app makes two ed25519 keys per install:

- the **terminal key**: its private half is encrypted by a Keystore key that
  requires user authentication, with a validity window (setting, default 5 min);
- the **background key**: encrypted by a Keystore key usable after first unlock.

The host restricts the background key in `authorized_keys` with a forced command,
`microide-server attach --scope background`, and `restrict`. The setup screen
shows both `authorized_keys` lines as one block to copy. The server enforces the
scope: a `background` link can sync the notes root and subscribe to terminal
activity, and every other method is refused. The scope comes from the command
line of the attach process, never from the client's hello.

The phone opens notes links and the attention link with the background key and
terminal links with the terminal key. Keys are excluded from Android backup.

A jump host gets its own block, never the host's. On the jump both keys are only
a way through: each line is
`restrict,port-forwarding,permitopen="<host>:<port>",command="exit 1"`. `restrict`
takes away the pty, agent and X11 forwarding and every forward, `port-forwarding`
gives back local forwarding, `permitopen` narrows it to the one host, and the forced
`exit 1` ends any session: `restrict` alone leaves `ssh jump <command>` running. The
host's own lines would not work there (the background key's forced command and
`restrict` forbid the forward) and would give the phone a shell on the bastion it
never needs. sshd compares `permitopen` with the name the client asks for, without
resolving it; the phone asks for exactly the address it saved, so the line matches,
and an IPv6 address is bracketed. A host with a jump shows both blocks on its page,
"On <host>" and "On <jump host>".

Rejected: one key for everything (a background-usable key that can type), asking
for a fingerprint on every background sync (impossible while the app is closed).

### D4. A compatibility window for the mobile profile

`server/hello` gains `profile` (`desktop` by default, `mobile`). The server keeps
a second minimum, the oldest mobile protocol it accepts, and the mobile client
keeps its own minimum for servers. The rule: a protocol bump that does not change
a method the mobile profile uses does not raise the mobile minimum, and a change
to such a method is additive for at least three minor releases.

The window opens at the first released app. Until then no phone and no server
that met one exists, so both mobile minimums equal the protocol version and rise
with it.

The mobile profile's methods are a named list in the kernel,
`kMobileProfileMethods`; the bridge has no list of its own. After a mobile hello
the server admits only those methods on that connection: the peer holds the list
as a span chosen at the hello (empty, every method, for a desktop), checks it
before dispatch, answers any other request with one fixed error ("the method is
not offered to this client") and drops and counts any other notification. This
is not a security boundary: the phone logs in over ssh as the user and could run
anything in a shell. It makes the phone's protocol contract real -- the server
cannot come to depend on the phone calling more than the list, and a buggy or
outdated app cannot reach the file, process or status methods
(`MobileProfile/APhoneIsServedOnlyItsMethods`). `server/status` stays out of the
list on purpose: its `processes` rows carry other clients' command lines; the
phone asks `term/folders` for the folders to start a terminal in.
`tests/MobileProfileTests.cpp` records one hello-and-session of
the current phone client with the current server, frame by frame, into
`tests/fixtures/remote/mobile/<protocol>/client.jsonl` and `server.jsonl`. Ids are
renumbered in the list's order: the heartbeat's first ping leaves at once and
races the hello, so the raw ids and order are not stable. The server serves
`link/ping` without a hello by design (pinned in
`RemoteServer/APhoneOutsideTheWindowIsAnsweredAndGivenNothing`). The fields that
differ between runs or hosts (`kVolatileKeys`) are blanked by type (a number to
0, a string to "recorded", a boolean to false), so the decoders still read them:

| field | where | why it varies |
| --- | --- | --- |
| `release` | hello, both ways | the build's version string |
| `daemon_epoch` | hello reply | a fresh token per server start |
| `clock` | `link/ping` and its reply | the client's milliseconds since its link started |
| `ephemeral_ports` | hello reply | the host's `ip_local_port_range` |
| `session_survival` | hello reply | the host's logind `KillUserProcesses` and the user's linger |

- `APhoneInTheWindowIsServed` replays each client recording in the window to the
  current server, and every request is served.
- `ThePhoneTalksToAServerInTheWindow` answers the current client from each server
  recording; its hello and its heartbeat succeed.
- `TheRecordingsAreCurrent` records twice and requires the two to be equal, so a
  new volatile field is caught when it is added. It then requires the recording
  to equal the kept one for the current protocol, and the kept directories to be
  exactly the window. Each kept recording must ask for exactly the listed
  methods.

So a wire change to the phone's session, a new method in the list, or a
minimum's move fails it until the recordings are updated on purpose. The failure
names the command: `MICROIDE_RECORD_MOBILE_FRAMES=<the fixture directory>
microide_kernel_tests MobileProfile/TheRecordingsAreCurrent`.

Outside the window either side says which is too old and what to update. The
desktop profile is unchanged: lockstep.

### D5. Terminals: list everything, claim the size, show who holds it

- **Listing.** A `mobile` or `desktop` link asks for every terminal of the user's
  server: handle, root, command, working directory, running or exited, attached
  clients with their device names. The phone groups by root, most recent first.
- **Taking over.** Opening a terminal attaches and sends a size claim, which acts
  as input does today: the pty takes the claimant's size. This is the existing
  "size follows the keyboard" rule with one new way to trigger it, so reading an
  agent's output on a narrow phone does not need a keystroke first.
- **The desktop.** A host terminal's tab whose pty is at another client's size
  says so in its status line (`In use on <device>`) and claims the size back on a
  click or a key. The desktop's rule of not adopting a terminal another client
  holds is unchanged.
- **The view.** The kernel's terminal model keeps the screen and scrollback; the
  bridge hands Kotlin a snapshot plus damaged rows, drawn on a canvas with the
  desktop's font. Input: the soft keyboard, a hardware keyboard, paste, selection,
  link taps, pinch to resize the font. Scrollback pages from the server as on the
  desktop; while the user reads it, the view stays on the same lines as output
  arrives, older history fills in or the cap trims (the kernel's row space, the one
  the desktop uses), and typing or pasting returns to the end.
- **The key row.** One scrollable row above the soft keyboard holds what a soft
  keyboard lacks, most used first: a key that shows or hides the soft keyboard
  (the row stays), Esc, Tab, Ctrl, Alt, Shift, the arrows, Home, End, PgUp, PgDn,
  Paste, `|` `/` `-` `~`, Ins, Del, then F1 to F12. Ctrl, Alt and Shift are
  sticky: one tap arms the modifier for the next key, from the row or the soft
  keyboard; a second tap locks it until a third. Armed is a light neutral fill,
  locked a strong one. Arrows, PgUp, PgDn and Del repeat while held. Kotlin sends
  only key ids and modifier bits; every byte comes from the kernel's key encoder,
  so the phone sends what the desktop sends in both cursor modes. With a hardware
  keyboard the row hides unless the header's "Key row" toggle shows it.
- **Starting and closing.** New: pick a root the server knows, or home, then the
  login shell or a command saved per host. Close asks, then ends the
  process for every device; while the host is not connected it is refused, and
  nothing is queued. Known limit: until the heartbeat notices a dead network the
  link still counts as connected, so an end sent in those seconds can be lost; the
  terminal is listed again after the reconnect.
- **Links.** The app heartbeat and resume already handle drops; a network change
  reconnects and reattaches without losing output.

### D6. Attention without attaching

The server gains a subscription: for every terminal, an event when it rings the
bell and when it has gone quiet for the subscriber's quiet time after producing
output. Events carry the handle, title and reason, never output. Subscribing
attaches to nothing and changes no size.

With the setting on, a foreground service (Android requires its ongoing
notification) holds one background-scope link per host, with a relaxed heartbeat,
and posts one notification per terminal. Tapping it opens the terminal, which
asks for the fingerprint. With the app open the same events mark rows in the
list. With the setting off no link and no service exist.

### D7. Notes: the desktop's files, engine and rules

- **Storage.** `files/notes/` in app-private storage, the same plain tree as a PC,
  with `.sync/` beside it. All file operations go through `NotesLibrary`, so
  names, attachments and moves follow the desktop's rules exactly.
- **Sync.** `MirrorSyncEngine` with the notes policy, over a background-scope link
  to the hub host. Same outcomes as a PC: union on first link, silent merges,
  conflict copies named with the device's name, edit beats delete, the mass
  delete hold (shown in the app as a question with Delete them and Keep).
- **The seams a phone answers differently.** The trash is an in-app folder with
  the original path and date, shown as Recently deleted and emptied after 30
  days, when the notes open. A restored note brings back the deleted attachments
  it links and never replaces another: a taken name gets a number. The folder
  has the desktop trash's layout (`files/`, `info/`), so one mover
  writes both; the caller names the folder (`NotesSyncLink::Config::trash`). The
  machine name is the device's name, editable. The phone has no machine id: the
  id only tells a machine that it is itself the hub, which a phone never is.
- **The connection.** `NotesSyncLink` holds a `NotesHubConnection`: connect,
  disconnect, the client connection, and four states (connecting, ready, needs
  the user, offline). The desktop makes it over `RemoteHostSession`, the phone
  over `RemoteStreamLink`. The engine, the notes policy, the hub record, the
  push delay, the holds and the lock are in `NotesSyncLink`, once.
- **On the screen.** The phone's notes open without a hub, a key or a network;
  the link is attached to them at start, without an unlock, and again when a
  host is saved or removed, since either can change the hub. One wake pipe tells
  the app that the sync's state or the files changed. The list's first line is
  the sync's state and opens its page. The wording follows the desktop's; a note
  kept twice is listed until the user has seen it.
- **Changes.** `NoteChanges` holds the steps the desktop and the phone share:
  the name refusals, what a move or a delete tells the link, the search over the
  tree. A delete moves the note, and the attachments only it used, to Recently
  deleted.
- **When.** On opening the app, after an edit settles, on pull-to-refresh, live
  while the app is open (the hub's watch), and about hourly while closed on any
  network. An attachment over 5 MB waits for Wi-Fi in the background and syncs
  on any network while the app is open.
- **While closed.** The platform's `JobScheduler` runs one periodic job (an
  hour, any network, kept over a reboot); the app has no service of its own for
  it, holds no wake lock and adds no library. The job is scheduled only while
  the setting is on, a host is the notes hub and the background key exists, so
  a phone that cannot sync is never woken; the app checks this each time it
  leaves the screen and the job checks it again when it starts. A run links the
  notes afresh, waits until the link is no longer syncing, and ends; with the
  app on screen it does nothing, since the sync is live. The notes of a process
  that is still alive are used rather than opened twice, and a run of its own
  gives way when the app is opened.
- **Off the screen.** A stopped app holds no link. When the activity stops (not
  for a rotation) the open editors save, the link is kept until it is no longer
  syncing, and then it is ended (`mi_notes_unlink`): ending a link first sends
  what still waits, within the link's quit budget. Back on the screen the notes
  are linked again, which is the sync on opening the app. The hourly job of a
  process that is still alive links the same notes for its run and ends the
  link with it. So the only link a phone holds off the screen is the one a sync
  in progress needs.
- **The 5 MB rule.** The sync engine takes one option, `transfer_waits(bytes)`:
  a pull that waits is not planned and a push that waits is not read, from the
  sizes it already holds, so the rule costs no request. The phone tells the
  bridge two facts (`mi_notes_sync_under`: in the background or not, on Wi-Fi
  or not) and the bridge holds the limit. Wi-Fi means the Wi-Fi transport and
  not metered: a hotspot marked metered counts as mobile data. The size is the
  file's, whatever its kind. What waited goes at the next sync that may carry
  it; leaving the background or reaching Wi-Fi starts one.
- **Reading and editing.** The tree as on the desktop (folders by name, notes
  newest first), a filter over the whole tree. A note opens rendered; task
  checkboxes can be ticked there. Edit shows the text with a small toolbar; it
  saves when typing pauses and when the editor is left.
  A save names the text the edit began from, so a pull in between is merged; a
  clash leaves the pulled text in the note and the phone's in a conflict copy,
  named as sync names one.
- **Capture.** A share target appends text, a link or an image to the quick note
  or a chosen note. Camera and gallery pictures are stored as attachments by
  `NotesLibrary`, and the editor puts their link at the cursor. Android's picture
  picker and camera app do the work, so the app asks for no permission. Only
  `content:` addresses are read, so a share cannot name the app's own files.

### D8. Reminders

After reminders travel as files, the phone reads them from the synced tree. Every
decision is C++ shared with the desktop: the parser, labels, choices, preview and
ring wording (`project/NoteReminders`), and what setting, removing, snoozing,
seeing and ringing make of a reminder's record, the claim of a ring, and a
reminder's move with its note (`project/NoteReminderFiles`).

Kotlin has one step, `carryOut(round)`: `mi_notes_ring_due` claims what is due and
answers the unseen reminders and the next due time; the step then posts, leaves or
takes down one notification per note and arms the one alarm for the next due time.
The step is idempotent, so it runs whenever something may have changed: after the
notes open, when the app comes to the screen, after a change made in the app, after
a sync that brought files (before a background sync reports that it is over), at the
alarm, and at a reboot, an app update, a change of clock or time zone and a grant of
exact alarms.

- One alarm for all notes, exact when the user allows it (`SCHEDULE_EXACT_ALARM`,
  off by default from Android 14), inexact otherwise. The app says once that
  reminders may ring late, with the way to the setting. Android ends the app and
  drops its exact alarms when the user takes the permission back, and tells it
  nothing: the next start or background sync arms the inexact one.
- No reminder, no cost: `ReminderReceiver` is disabled in the manifest and enabled
  only while a reminder is pending or unseen, so without one no reboot or clock
  change starts the app.
- The alarm, Snooze 15 min and a dismissal use the open app's notes, or open the
  notes for the moment without a link. The file they write is synced later.
- A reminder overdue at a reboot or a start rings at once. A desktop waits there for
  its first sync; the phone may have no network for days, and a ring that a PC
  already acknowledged is taken down by the next sync.
- An unseen reminder whose notification is gone (a reboot) is shown again silently.
- `POST_NOTIFICATIONS` is asked for when the user sets a reminder. When
  notifications are off the app says that reminders cannot be shown.
- A deleted note's reminder goes to the phone's Recently deleted with it, unlisted,
  and comes back with it, as the desktop's Undo does.

### D9. Building and testing here

A JDK, the Android command-line tools, platform, NDK and an x86_64 emulator image
go under the user's home on the dev machine. The emulator runs headless on KVM.

- `android-build`: assemble, lint, JVM unit tests, the bridge's tests on Linux.
- `android-qa`: flows on the emulator against a private loopback sshd (the
  emulator reaches the dev machine at `10.0.2.2`), driven by instrumentation
  tests and screenshots: connect, jump host, list, open, type, drop and reattach,
  take over from a desktop client, and later the notes flows against two clients.

Neither lane joins the soak at first. The APK is built and signed by a script the
user runs; nothing publishes it.

### D10. Signing the APK

The release key is a plain Android keystore file (PKCS12, as `keytool` makes by
default) that the user creates and keeps outside the repository. Its password is
typed at signing time. Nothing wraps it in GPG, and nothing stores the password.

`tools/android/sign-apk.py <keystore>` signs the release APK:
- The keystore path is its one argument. It has no default, so no path inside the
  repository and nothing under `~/.gnupg` is ever read, listed or assumed.
- It builds the unsigned release APK (`assembleRelease`; the app declares no
  signing config), aligns it with `zipalign`, and signs it with `apksigner sign
  --ks <keystore> --ks-pass stdin --v4-signing-enabled false`. The key's password
  is the keystore's: PKCS12 has one. No v4 `.idsig` is written: a sideloaded
  install does not read it. apksigner runs on `$JAVA_HOME/bin/java`, the JDK
  gradle uses.
- The password is read from the terminal without echo (`getpass`) and written to
  apksigner's standard input through a pipe. It is never on a command line, in
  the environment of a child, or in a file. The script holds it only in its own
  process and waits for apksigner to exit before it returns.
- A missing or unreadable keystore, or a wrong password, ends the script with
  apksigner's own message and no signed APK. Signing is the script's only job,
  so it fails rather than skipping.
- It prints the signed APK's path and the signing certificate's SHA-256 digest
  (`apksigner verify --print-certs`). The digest is public, and it is the value
  the user compares when installing an update.

The script's test never touches real key material:
- it links a minimal APK with `aapt2` and makes a throwaway keystore with
  `keytool -genkeypair`, both in a temporary directory;
- it signs with the throwaway password; the APK verifies, and the printed
  digest is the keystore certificate's;
- a wrong password fails with apksigner's reason and leaves no APK;
- a password piped in is read as one line;
- with a stand-in apksigner that records what it was given, it checks that the
  password reached it on stdin and appears in neither its arguments nor its
  environment.
The user makes the real keystore; no agent creates, reads or moves it.

## Spike outcome (task group 1, 2026-12-19)

Evidence, scripts and logs stay under `build/wt-android/build/` (spike code, thrown
away); the toolchain is recorded in `dev-docs/platform/android-dev-setup.md`.

### The kernel on bionic (1.2)

`microide_kernel` compiles and links for `arm64-v8a` and `x86_64` at API 33 with
three source fixes, all kept:

| call | difference | fix |
| --- | --- | --- |
| `copy_file_range` | declared by bionic from API 34 only | `DurableFile`: below 34 the call is ENOSYS, so the existing read/write copy runs, as on a kernel without the call |
| `std::from_chars(long double)` | absent from libc++ (the NDK's C++ library) | `Parse`: an out-of-range real is told apart by its decimal magnitude (below one: a signed zero; otherwise rejected), no wider type needed; test `Parse/RealTellsUnderflowFromOverflowByMagnitude` |
| `file_clock` duration | `__int128` in libc++, so `std::to_string` is ambiguous | `TransientFileStore`: nanoseconds by `duration_cast` |

Build-only: CMake accepts Android as a kernel-only host and takes the pinned PCRE2
as the static server does (to be replaced by the `src/mobile` target in 3.1);
`CMAKE_CXX_SCAN_FOR_MODULES=OFF` with the NDK.

The x86_64 build runs on the emulator: the kernel link probe passes, and of the
1292 kernel tests 1088 pass. The 205 that fail need what a phone never has or
runs: the host server (89 of the mirror fault matrix, the server and terminal
families: the server refuses `/data` as a socket parent), `git`, the `ssh`
binary (`RemoteHostSession`), a control socket. Every test of the terminal model
(152), `NotesLibrary` (27), `RemotePeer`, frames, `MirrorStore`, persistence, JSON
and parsing passes.

What differs at run time, and the seam each needs:

- **Hard links are refused by SELinux** (shell domain on the emulator; the app's
  own domain is untested). `LocalTreeOps` then replaces a file by setting the old
  one aside first, and a kill in between leaves the destination only under its
  staged name: `LocalWriteFaultMatrix/EveryCrashPointOfAnOverwritingTreeOpLeavesTheOldOrTheNewTree`
  fails at step 0. Notes sync applies overwrites through this path. Seam: a
  crash-safe replace that does not need `linkat` (the same gap exists on a
  desktop filesystem without hard links). First thing the app's own tests check.
- **A filesystem AF_UNIX socket cannot be bound** (shell domain). Only the
  control channel binds one; the phone has none.
- **No `HOME`, no XDG directories** (`HOME=/`, read-only). `AppDirectories`,
  `NotesLibrary` and `platform::MovePathToTrash` resolve from the environment;
  on the phone the bridge passes the app's files directory, the notes root and
  the Recently deleted folder explicitly (D7).
- **The machine name** is `localhost` from `gethostname`; it comes from the
  device's name (D7).
- Not exercised: the app's seccomp filter (the shell has none) over
  `syscall(SYS_renameat2)` and the other raw calls; the app's SELinux domain.
  Both are checked by the first instrumentation tests (3.1).

### The ssh library (1.3)

Both native candidates were cross-built with OpenSSL 3.5.10 and driven from the
emulator by the same harness against two private sshds on this machine: a host
on `127.0.0.1` and `127.0.0.2`, and a jump host allowed to forward only to
`127.0.0.2`, which the emulator cannot reach directly. Each case ran with each
library:

| case | libssh2 1.11.1 | libssh 0.12.2 |
| --- | --- | --- |
| builds on bionic | unmodified | two fixes: `GLOB_TILDE` (ssh_config `Include`, unused; off at configure) and `S_IWRITE` (one line) |
| ed25519 key made on the device | through OpenSSL (no key generation API) | `ssh_pki_generate_key` |
| unpinned host: fingerprint shown, refused before auth | yes | yes |
| changed host key: both fingerprints, refused before auth | yes | yes |
| one jump, pinned at both hops | our code: `direct-tcpip` channel, socketpair, pump thread | built in (`SSH_OPTIONS_PROXYJUMP`, per-hop verify and auth callbacks) |
| exec: exit 7, stderr kept apart, killed by TERM, 127 for a missing server | yes | yes |
| keepalive | `keepalive@openssh.com`, answered | client side only `SSH_MSG_IGNORE` |
| `server/hello` and `server/status` through `ConnectFds`, direct and through the jump | yes | yes |
| size added, arm64 stripped, OpenSSL included | 4.50 MB | 4.65 MB |
| licence | BSD-3 | LGPL-2.1: its own `.so` |
| releases | last 2024-10-16; fixes land on master unreleased | 0.12.0 2026-02, 0.12.1 and 0.12.2 2026-07 (security releases); 0.11 maintained beside it |

libssh is the choice: a security dependency must have releases to pin, and libssh
ships security releases on two maintained branches while libssh2 has not released
in 26 months. It also does key generation itself, and could do the jump (the app
runs the jump hop itself instead: see "The jump hop"). Its missing
answered keepalive costs nothing: the link's own heartbeat (`RemotePeer` pings)
already finds a dead link end to end, through any jump.

**Pin and update.** `libssh-0.12.2.tar.xz`
(`49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f`, signed by the
libssh release key `88A2 28D8 9B07 C2C7 7D0C 7809 03D5 DF8C FDD3 E8E7`) and
`openssl-3.5.10.tar.gz`
(`809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03`, signed by
`C46E D3F2 CBEF DA1F DAAD A442 64ED 7B1D CCE7 1CB2`), fetched by URL and SHA-256
as the pinned PCRE2 is, the two bionic fixes as a patch beside them. An update is
a commit that changes URL, hash and patch and passes `android-build` and
`android-qa`; the trigger is a libssh security release (libssh.org feed) or an
OpenSSL advisory rated Moderate or higher. OpenSSL 3.5 is supported until
2030-04.

### The link that is given its stream (1.4)

From the emulator the harness ran the server's attach command (the desktop's
chain: the installed server, else `microide-server` on `PATH`, else exit 127)
on an exec channel, joined the channel to one end of a socketpair with a pump
thread, and handed the other end to `RemoteServerClient::ConnectFds` (one fd for
both directions, which the transport supports and then owns). `server/hello`
answered protocol 7 and the host's daemon epoch, `server/status` its pid, and
closing the client ended the attach with exit status 0, directly and through the
jump.

In the kernel this is a link beside `RemoteHostSession`, SDL-free and testable on
Linux:

- It is given an **opener**: a function that, given the attach command, returns a
  connected stream (an fd) and a way to read the remote exit status, or an error.
  `src/mobile` implements it with libssh (pins, keys, the jump, the pump thread);
  a Linux test implements it with a socketpair to a server it starts.
- It runs the hello through `ConnectFds`, then keeps the link: on a closed link it
  opens again with backoff and the terminals reattach.
- It reports what the phone shows: connecting, ready, reconnecting, offline, too
  old or too new (from the hello, D4), and no server (exit 127 before a hello),
  each with what to do.
- It shares the attach command with `RemoteHostSession`, so the two cannot drift.

What `RemoteHostSession` does that the phone must not: spawn `ssh` and hold a
ControlMaster (control directory, master checks, killing a hung master), wait for
interactive auth, probe `uname -m`, upload, install or upgrade the server, offer
`loginctl enable-linger`, forward ports, stop the server, and read `~/.ssh/config`.

## The bridge, hosts and keys (3.1, 3.3, 3.4)

### Build

`MICROIDE_MOBILE_BRIDGE` is off by default on the desktop and forced on for
Android. With it off a configure fetches and builds nothing new. The pure parts
of `src/mobile` (`HostsRecord`, `AuthorizedKeys`) are the `microide_mobile_core`
object library, built in every configure and tested in `microide_kernel_tests`.
With the option on, `cmake/MobileBridge.cmake` builds OpenSSL and libssh from
their pinned, hash-checked releases (the bionic fixes in
`cmake/patches/libssh-bionic.patch`) and then:

- on Android, `libmicroide_mobile.so`: the kernel, the core, the ssh parts and
  the JNI glue, with only `mi_*` and `Java_*` exported; `libssh.so` (LGPL-2.1)
  ships beside it with OpenSSL linked into it statically;
- on the desktop, `microide_mobile_tests`: the same sources against private
  sshds and the real `microide-server`.

The Gradle project in `android/` (AGP 9.5, Kotlin 2.5, Compose, compileSdk 37.2,
minSdk 33) builds the native side through AGP's CMake support from the
repository's root `CMakeLists.txt`, with the SDK's CMake 4.4.5 and its staging
directory under `build/android-cxx`. On Android the kernel and core objects are
built with hidden visibility and the library links with a version script
(`cmake/microide_mobile.map`), so it exports the 21 `mi_*` and `Java_*` entry
points and nothing else; `libssh.so` links OpenSSL with `--exclude-libs,ALL` and
`--gc-sections`, so no OpenSSL symbol is exported from it. Release sizes, arm64:
`libmicroide_mobile.so` 0.92 MB, `libssh.so` 3.93 MB.

### What the app's own domain allows (first instrumentation tests)

On the API 33 emulator, as `untrusted_app`: `linkat` in the app's files fails
with `EACCES` (SELinux), so a replace there takes the exchange path of
`LocalTreeOps`; `renameat2` with `RENAME_EXCHANGE` and with `RENAME_NOREPLACE`
returns under the app's seccomp filter and renames in place (the inode moves).
`FileCallsInTheAppDomainTest` calls the kernel's own `platform/FsOps.cpp` through a
test-only library (`android/probe`), so it fails if either stops being true.

### The C ABI

`src/mobile/MobileBridge.h`. Every call takes and returns JSON text
(`{"ok": true, ...}` or `{"ok": false, "error": ...}`), freed by `mi_free`.
Hosts: `mi_hosts_list`, `mi_hosts_put` (a new host's id is 16 random bytes),
`mi_hosts_remove`, `mi_hosts_pin`, `mi_hosts_forget_key`. Keys: `mi_keys_create`,
`mi_keys_rewrap`, `mi_keys_list`, `mi_authorized_keys`, `mi_jump_authorized_keys`
(the block for one host's jump host), `mi_key_check`. A call
that needs the private key takes a `MiTransform` callback, never key bytes, and
no call returns key bytes: Kotlin cannot read a private key back through the
ABI. Kotlin holds no rule about hosts or keys; it shows what the bridge returns
and owns only the Keystore keys, which only Android can.

### Where the keys live and who unwraps them

Each key is made on the device by libssh (`ssh_pki_generate_key`, ed25519) and
stored in the app's `noBackupFilesDir/keys/`. The app sets `allowBackup="false"`
and data extraction rules that exclude every domain from cloud backup and from
device transfer, so neither keys nor hosts leave the phone that way:

- `<kind>.pub`: the public line, `ssh-ed25519 ...`;
- `<kind>.key`: one line naming the Keystore key that wraps it, then
  `iv || AES-256-GCM(ciphertext || tag)` of the OpenSSH private key text.

The Keystore keys are AES-256-GCM, made and held by Android Keystore (the TEE or
StrongBox); their material never reaches the app. `microide.background` is
usable after first unlock. `microide.terminal.<seconds>` requires user
authentication (strong biometric or the device credential) and stays usable for
`<seconds>` after it (60, 300 by default, or 900); the name carries the window.

Only `src/mobile/JniBridge.cpp` wraps and unwraps. Kotlin hands it the Keystore
key as an opaque `SecretKey`; the glue calls `javax.crypto.Cipher` with it. On
unwrap the plaintext passes through one JVM `byte[]`, which the glue zeroes, into
`SecretBytes` in native memory, which is wiped when the link has authenticated
and the check returns. On make, the private key text is wiped as soon as it is
wrapped.

Changing the window makes a Keystore key with the new window, unwraps with the
old, wraps with the new, and writes the key file naming the new Keystore key in
one atomic replace; only then is the old Keystore key deleted. A crash at any
point leaves a file that names a Keystore key that opens it. Because an
auth-bound AES key needs the user for encryption too, making the terminal key
and changing its window each ask for an unlock first.

### Host keys

A pin is the host key's type and its SHA-256 fingerprint as `ssh-keygen -l`
prints it (`ssh-ed25519 SHA256:…`). The link asks a pinned hop for the pinned
type first, so a host that also has a key of another type is not reported as
changed. It is checked at each hop (the jump host, then the host) before any
authentication; a refusal names the hop, the pinned and the offered key, and
the file that holds the offered type of key on the host, and nothing is sent.
An unpinned hop is refused the same way, with an empty pinned key, and the app
offers to trust the offered key. A pin is replaced only after it is
forgotten, and editing a host keeps a hop's pin only while its address and port
stay the same.

### The background scope (2.3)

- **Who sets it.** `attach --scope background` asks the server for the scope
  (`link/scope`) and waits for the answer before it relays the first byte of its
  client. A running server that does not know the request ends the attach, so an
  older one never serves the key unlimited. The scope only narrows: once set, no
  later request on the connection is offered that could change it, a hello's
  profile does not replace it, and no other value exists.
- **What it admits** (`kBackgroundScopeAdmission`): `server/hello`, `link/ping`,
  `op/cancel`, `tree/manifest`, `watch/subscribe`, `object/fetch`, `file/write`
  with its content, and `fs/op`. The hello may name the root `notes` or none, never
  a path, or any folder of the host could be opened as a project. `file/read` stays
  out because it reads any path of the host. 2.7 adds the attention subscription.
- **Content frames are admitted by type too**, for a phone as well. A process takes
  stdin from any connection that knows its handle, so a gate on methods alone let a
  background link type into the desktop's processes.
- **No git in the notes.** The key can write into the notes folder, and git runs
  commands a repository's own `config` names (`core.fsmonitor`, even for `git show`).
  So the server never runs git in the notes hub, and a background link may not
  write, create, rename or delete a path with a `.git` component, which would
  otherwise wait for the next git the user or the desktop runs there. A bare
  repository has no `.git`: git takes any folder with `HEAD`, `objects` and `refs`
  for one and reads its `config`. It needs `HEAD`, so a background link may not
  make a path named `HEAD`, nor change anything below a folder that holds one. The
  cost: a phone cannot change notes in a folder with a file named `HEAD`.
- **Known limit.** A background link can change any other file in the notes, also
  one the host runs: a script the user keeps there, or a hook folder their own git
  config points into the notes. That is what editing notes means; a machine whose
  notes hold such files trusts the phone's background key with them.
- The hello's capabilities say what the link offers: `tree` and `watch` only. The key
  check reads them. It asks for a plain attach with the background key too: asking
  for the scope itself would hide a line that lacks the forced command.

## The link that is given its stream (3.2)

- **The attach command** is built in one kernel place,
  `project/remote/RemoteServerCommand` (`ServerChainCommand`): `RemoteHostSession`,
  the link, the key check and the background key's forced command all use it.
- **The seam.** `RemoteStream` is a connected fd plus the remote exit status;
  `StreamOpener` turns the attach command into one or a `StreamRefusal`, which is
  *lasting* (a host key that is not the pinned one, a refused key) or not (no
  route, a timeout). It is given the attempt's `StreamCancel` (below). The phone's
  opener is `mobile::OpenLinkStream` (libssh); the
  kernel tests' opener runs the command under `sh` on a socket pair.
- **One hello, two users.** `AttachOverStream` runs the hello through `ConnectFds`
  and sorts the outcome: ready, no server (exit 127 before a hello), incompatible,
  or failed with the last line the attach wrote to stderr. The key check runs it
  once; `RemoteStreamLink` keeps it.
- **The link** (`RemoteStreamLink`) has one thread that sleeps on a condition
  variable: no timer, nothing per frame. Its states are connecting, ready,
  reconnecting (with why the link was lost), offline (with why, retried with
  backoff from 1 s to 30 s), refused, no server, incompatible and stopped. Refused,
  no server and incompatible are not retried: nothing changes them until the user
  acts, and `Connect()` tries again. Its `RemoteConnection` hands every new client
  to the terminals that track it, as `RemoteHostSession` does on the desktop.
  `Stop()` detaches the terminals and releases the stream even while a terminal
  still holds the old client.
- **Stop and close end an attempt in flight at once.** The link gives each attempt
  a `StreamCancel` with the attach command; `Stop()` and the destructor cancel the
  attempt under way, and an attempt that was cancelled reports nothing (the link
  says stopped next). An opener gives the cancel a duplicate of the socket it waits
  on (`ShutDownOnCancel`), and a cancel does nothing but `shutdown` that duplicate,
  under the cancel's lock: nothing that can block runs there, so `Stop()` never
  waits on an opener. The registration owns the duplicate, and releasing it takes
  the same lock, so a duplicate is never shut down once it is closed, and the
  original, which libssh owns and closes, is never touched (a number libssh closed
  and the system reused is never hit). The phone's opener connects the socket
  itself (non-blocking, within the open's one budget) and hands it to libssh
  (`SSH_OPTIONS_FD`); through a jump host it does the same for the jump's session
  (see "The jump hop"). The shutdown wakes whatever waits on that socket:
  the connect, the key exchange, the login, the channel, the hello and the wait for
  the exit status. Measured on Linux against a listener whose accept queue is full
  (connects are dropped), one that never answers, both directly and behind a jump
  host, and a server that never answers hello: Stop reaches stopped and closing
  the link returns in under 10 ms (the tests bound it at 1 s); before, both waited
  for the attempt to time out (up to 75 s directly and 120 s through a jump,
  measured before the open had one budget). Name resolution keeps
  the platform's own lookup (`getaddrinfo`), which nothing can cut: on the API 33
  emulator, with its one name server forwarding to an address that never answers, it
  gives up after 10.0 s. It runs on one of 4 pool threads (`HostLookup`), and the
  attempt waits for its answer together with the cancel and the budget, so a hung
  lookup ends its attempt at once and then ends by itself (TD-2026-12-20-478).
  `src/mobile` is the phone's ssh client, built only into
  `libmicroide_mobile`, so the desktop's network-free rule
  (`CheckCoreIsNetworkFree`) does not scan it.
- **A dropped connection is noticed at once.** When the ssh session ends, the
  pump shuts its end of the socket pair, so the client reads end of stream instead
  of waiting for three unanswered pings (about 6 s).
- **Incompatible** says which side is too old and what to update. The phone's
  hello says `"profile": "mobile"` (the desktop's says `desktop`; a hello without
  one, or with any other value, is invalid params) and carries the phone's own minimum for servers
  (`kMinServerProtocolForMobile`) as its `min_protocol`. The server answers a mobile
  hello with its `min_protocol` for that profile (`kMinMobileClientProtocol`) and
  does not refuse one outside that window. It replies with only its release,
  protocol and that minimum, and registers no root and no settings, so a later
  root-bound request is refused as on a connection that never said hello ("no
  workspace"). The phone then judges both directions with both releases in hand:
  "this app … is too old for the host's microide-server …: update the app", or
  "the host's microide-server … is too old for this app …: open the host once from
  microide on a PC to update it". A server from before this refuses the hello with
  no reply to judge. The phone then says only what it knows: "the host's
  microide-server refused this app …: update the app and microide on the PC to the
  same release". The desktop profile keeps its refusal and its words: lockstep.
  The profile adds no protocol version of its own.

## The jump hop

libssh's own jump (`SSH_OPTIONS_PROXYJUMP`) runs the jump on a detached thread that
calls the app's verify and authenticate callbacks; when the host's session gave up
first, the open returned and freed what those callbacks still wrote to (a
use-after-free the jump's timing decides). The app runs the hop itself instead:

- **One owner per session at a time.** The opener's thread connects to the jump
  host, checks its pinned key, authenticates and opens the `direct-tcpip` channel
  to the host, all as plain calls with plain results. It then starts a pump thread
  for that channel and never touches the jump's session again; the host's session
  reads the other end of the pump's socket pair (`SSH_OPTIONS_FD`). The opener's
  thread owns the host's session until the stream's own pump starts.
- **Nothing outlives the open but what the stream joins.** Both pumps belong to the
  stream; it stops the stream's pump, frees the host's session (whose goodbye still
  crosses the jump), then stops the jump's pump and frees the jump's session.
- **The pumps** block in one poll on their session and their end of the pair, with
  an event descriptor to stop them: no wakeup while idle (before, the stream's pump
  woke once a second). A write that cannot finish blocks the pump (backpressure
  both ways, no busy loop); while the host's session is quiet the pump keeps
  answering the jump's own traffic. The end of either side reaches the other: a
  jump that ends shuts the pair, and the host's session ends with an error. A
  pump writes to its pair with `send(MSG_NOSIGNAL)`: a pair whose other end is
  gone is a routine end, never a signal, whatever the process does with SIGPIPE.
  Stopping a pump shuts its pair down before joining it, so a pump blocked on a
  pair nobody reads fails that write and ends, and it shuts the session's socket
  down too, so one inside `ssh_channel_write` waiting for the host's window
  fails that write instead of waiting the 15 s a stalled write is given.
- **One budget for the whole open** (`kOpenBudget`, 30 s): the jump's connect,
  key exchange, login and channel, then the host's, each wait only what is left
  of it. Before, each step had 15 s of its own.
- **What the open's budget does not cover, and why those numbers.** The budget
  ends when the stream is open; two waits come after it, each with a bound of
  its own and each ended at once by the attempt's cancel:
  - The hello waits 30 s (`RemoteServerClient::Handshake`). It is the same call
    with the same bound the desktop makes, and it is the first thing a server
    answers that the `attach` command may have just started on a slow host, so it
    is not given the little that an open through a jump leaves of its own 30 s.
    It is not the only bound: the link's heartbeat pings from the moment the
    stream is up, and a host that answers nothing at all is declared dead after
    three missed pings (2 s apart). The 30 s is what a host gets that is alive
    but slow to say hello. An attempt therefore takes at most the open's 30 s
    plus the hello's 30 s, and leaving the screen ends either.
  - A stalled write waits 15 s (`kStalledWriteSeconds`, the session's timeout
    once its pump runs). It bounds one thing: a pump inside `ssh_channel_write`
    while the host's window stays shut, which no poll interrupts. Closing does
    not wait for it: stopping a pump shuts its session's socket down, and the
    write fails at once. The number therefore only decides when a host that
    stopped reading is given up while its screen stays open, and the session
    ends with an error the link reconnects from. It is not shorter because a
    stalled write is also what a slow uplink looks like, and ending the session
    on it loses the terminal's connection; it is not tied to the open's budget
    because it starts after the open, once per write.
- **A question on an open link** (`mi_link_terminals`, `mi_link_folders`) and a
  **key check** (`mi_key_check`) take a `MiCancel`, as the connect does: leaving
  the screen that asked ends them. A link question otherwise waits `kAskBudget`
  (30 s, the client's default for a call) and, on a host that went silent, the
  heartbeat's three missed pings; a cancelled question reports "cancelled", as a
  cancelled open does at whatever step it was in.
- Measured on Linux through a loopback jump: a keystroke's echo is unchanged
  (median 75–121 µs against 80–115 µs before); the pumps make no wakeups while
  idle.

## Connection state per host (3.5)

- **One link per host, opened by the user.** Connect on the host's page unlocks the
  terminal key (the prompt only when the window has passed) and opens the bridge's
  link (`mi_link_open`). The app keeps it in its `ViewModel` (`HostLinks`), so it
  outlives the page and a rotation; Disconnect stops it (state stopped, Connect
  starts it again), removing the host closes it.
- **The key is unwrapped once, for the link's life.** The link holds the private key
  it unwrapped at Connect (wiped when the link is closed) and reconnects with it
  after the unlock window has passed: a drop on a train would otherwise wait for
  the fingerprint each time. The window still guards every new link and every key
  check.
- **Each attempt reads the saved host again**, so a key trusted after a refusal, an
  edited address or a removed host take effect at the next Connect.
- **No polling.** The link's listener writes one byte to a pipe; the app watches its
  read end on the main looper and reads the status (`mi_link_status`, which drains
  the pipe) when it wakes. A ready or stopped link wakes nothing.
- **What the screens say.** The host's page shows the state with what to do; the
  hosts list shows the same first line under each host that has a link. Offline
  says why and the clock time of the next attempt (computed once when the state
  arrives, so nothing ticks); Try now asks at once. Refused points at the key check
  on the same page, which shows the host key to trust or the lines the host lacks.
  No server carries the kernel's text (open the host once from microide on a PC);
  incompatible carries the kernel's text, which names the side to update.

## The look

The app reads as microide, not as stock Material, and follows the desktop's design
system with sizes for a finger. `guidelines/android-ui.md` is its catalogue: the
colour roles and how a Gradle task generates them from the desktop's themes
(`assets/themes/dark-soft.theme`, the desktop's default, and `light.theme`), the
tones, the five type roles, the size tokens, every control of `ui/theme/` with its
states, the rules (one filled primary action per surface, plain text actions, a
toggle as a neutral fill, the accent bar for the chosen one only, square corners, a
destructive action that ends in "…" and asks first, drawn marks, 48 dp touch
targets) and the unit tests that hold them. The app follows the system's dark or
light setting.

The chrome font is the desktop's one font, JetBrains Mono Regular from
`assets/fonts`, packaged as an asset with its SIL OFL 1.1 text (`OFL.txt`, which
now ships beside it on the desktop too: the licence asks every copy to carry it).

## Risks / Trade-offs

- **The kernel on bionic.** Some calls may be missing or differ (`renameat2`,
  timerfd, inotify limits, `/etc/machine-id`, the desktop trash). The spike
  compiles the kernel for Android first and lists what needs a seam.
- **An ssh library is a security dependency.** One more thing to keep patched.
  The spike records the choice, its version pin and how it is updated.
- **The compatibility window slows wire changes** to the methods the phone uses.
  It is limited to a named list and three minor releases.
- **The attention service costs battery** and shows a permanent notification. It
  is off by default and measured before it ships.
- **Exact alarms need a permission** the user can revoke; without it reminders are
  inexact, and the app says so once.
- **Two keys mean two lines to install** on each host. The setup screen makes it
  one copy and verifies both by connecting.
- **A phone taking a terminal over resizes a program** a PC user may be looking
  at. The PC says who holds it; one click takes it back.

## Migration Plan

Nothing existing migrates. The server and desktop changes (D4, D5, D6, the scope
of D3) ship in a desktop release before the first APK; an older server is simply
outside the window and reported as such.

## Open Questions

- Whether the quiet time for attention defaults to 30 s or longer (settled by
  using it).
