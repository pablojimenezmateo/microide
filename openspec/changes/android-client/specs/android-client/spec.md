## ADDED Requirements

### Requirement: The app shows notes and host terminals and nothing else
The Android app SHALL offer two places, Notes and Terminals, plus hosts and settings. It SHALL NOT offer code editing, compare, merge, git, project search, language servers, debugging, plugins or browsing a project's files.

#### Scenario: A project file is not reachable
- **WHEN** the user looks for a way to open a source file of a host project
- **THEN** the app offers none; a terminal in that project's folder is the only way in

### Requirement: Hosts are saved with an optional jump host
The app SHALL keep a list of hosts, each with an address, port, user and an optional single jump host, and SHALL connect with its own ssh client, directly or through that jump host. One host MAY be marked as the notes hub.

#### Scenario: A host behind a bastion
- **WHEN** a saved host names a jump host and the user opens its terminals
- **THEN** the app connects to the jump host, reaches the host through it, and lists the host's terminals

### Requirement: A host's key is pinned on first connect
The first connection to a host or jump host SHALL show its key fingerprint and connect only after the user accepts it. A later connection whose host key differs SHALL be refused with both fingerprints shown, and SHALL NOT offer a one-tap way to continue.

#### Scenario: The host key changed
- **WHEN** a pinned host answers with a different key
- **THEN** nothing is sent to it, the app says the key changed and shows the old and new fingerprints, and the host stays disconnected until the user re-pins it from the host's settings

### Requirement: Keys are made on the phone and never leave it
The app SHALL create its ssh keys on the device, store their private halves encrypted by hardware-backed keys, exclude them from device backup, and offer no way to export a private key. It SHALL show the public halves as `authorized_keys` lines to copy.

#### Scenario: Setting up a host
- **WHEN** the user opens a host's page
- **THEN** the app shows, under "On <host>", one block of two `authorized_keys` lines to add on that host, the terminal key's plain and the background key's restricted to its forced command, and a check that connects with each key and reports what it may do

#### Scenario: Setting up a host behind a jump host
- **WHEN** the user opens the page of a host reached through a jump host
- **THEN** the app also shows, under "On <jump host>", a block of two lines that let each key only forward to that host's address and port, with no shell, no command and no pty, and through a jump set up with exactly that block both keys complete their check while neither can run a command, open a shell or forward anywhere else

### Requirement: The background key cannot reach a terminal
The app SHALL use two keys. The terminal key SHALL require the user's fingerprint or PIN, valid for a settable window. The background key SHALL work once the phone has been unlocked since boot, and its `authorized_keys` line SHALL force a background-scope server link (see `remote-server-protocol`). Notes sync and terminal attention SHALL use the background key only.

#### Scenario: A phone taken while unlocked
- **WHEN** someone holds the unlocked phone and opens a terminal after the unlock window has passed
- **THEN** the app asks for the fingerprint or PIN, and without it no terminal link is opened

#### Scenario: Notes open without unlocking
- **WHEN** the user opens the app to read a note
- **THEN** the note opens with no fingerprint or PIN prompt

### Requirement: The phone never installs or upgrades a server
The app SHALL NOT upload, install or upgrade the host server. A host with no server, or with one outside the compatibility window, SHALL be reported with which side is too old and what to do.

#### Scenario: A host that never ran microide
- **WHEN** the user connects to a host with no server installed
- **THEN** the app says so and that opening the host once from microide on a PC installs it

### Requirement: Background work exists only for what is switched on
Periodic notes sync SHALL be a setting, on by default. Terminal attention SHALL be a setting, off by default. With a setting off, the app SHALL hold no link, service, alarm or scheduled job for that feature.

#### Scenario: Everything off
- **WHEN** both settings are off, no note has a reminder and the app is closed
- **THEN** the app runs nothing and holds no connection
