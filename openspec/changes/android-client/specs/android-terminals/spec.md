## ADDED Requirements

### Requirement: Every terminal on a host is listed
For a connected host the Terminals place SHALL list every terminal of the user's server, grouped by the folder it belongs to, each with its command, working directory, whether it is running, and the device that holds it if another client does.

#### Scenario: Terminals of two projects
- **WHEN** the host has two terminals under one project folder and one under another
- **THEN** the list shows two groups named after the folders, with two rows and one row

### Requirement: Opening a terminal takes it over
Opening a terminal SHALL attach to it and claim its size, so the program is resized to the phone's screen before the user types. This SHALL apply equally to a terminal another client has attached.

#### Scenario: An agent running in a PC's tab
- **WHEN** a PC has a host terminal open in a tab and the user opens that terminal on the phone
- **THEN** the phone shows the terminal at the phone's width with its scrollback, and the PC's tab says it is in use on the phone

### Requirement: The terminal is driven with a phone keyboard
The terminal view SHALL take input from the soft keyboard and a hardware keyboard, and SHALL offer a key row with Esc, Tab, Ctrl, Alt, the arrows, Home, End, PgUp and PgDn, with Ctrl and Alt staying armed for the next key. It SHALL support paste, text selection with copy, opening a tapped link, and changing the font size.

#### Scenario: Interrupting a program
- **WHEN** the user taps Ctrl in the key row and then types `c`
- **THEN** the program receives Ctrl+C

### Requirement: A new terminal starts in a known folder
Starting a terminal SHALL ask for one of the folders the host's server knows, or the home directory, and then for the login shell or one of the commands the user saved for that host.

#### Scenario: Starting a saved command
- **WHEN** the user picks a project folder and a saved command
- **THEN** a terminal running that command in that folder appears in the folder's group and opens

### Requirement: Closing a terminal asks first
Closing a terminal from the phone SHALL ask once and then end its process on the host. Leaving the terminal view SHALL NOT end it.

#### Scenario: Going back to the list
- **WHEN** the user leaves a terminal's view without closing it
- **THEN** the terminal keeps running on the host and stays in the list

### Requirement: A dropped link reattaches
When the link to a host drops or the phone's network changes, the app SHALL reconnect and reattach the open terminal without losing output produced meanwhile, and SHALL show that it is reconnecting. Input typed while disconnected SHALL be dropped, not queued.

#### Scenario: Wi-Fi to mobile data
- **WHEN** the phone leaves Wi-Fi while a terminal is open and a program keeps printing
- **THEN** the view shows reconnecting, then the output printed in between, with no user action

### Requirement: Attention is notified without holding the terminal
With terminal attention on, the phone SHALL notify when a terminal of a watched host rings its bell or goes quiet for the set time after producing output, one notification per terminal. Watching SHALL NOT attach to a terminal, resize it or receive its output. Tapping the notification SHALL open the terminal after the unlock.

#### Scenario: An agent waiting for an answer
- **WHEN** an agent in a host terminal prints a question and waits, the app is closed and attention is on
- **THEN** the phone shows one notification naming that terminal, and the PC's view of the terminal is unchanged

#### Scenario: Attention off
- **WHEN** the setting is off
- **THEN** the app holds no link for it and shows no ongoing notification
