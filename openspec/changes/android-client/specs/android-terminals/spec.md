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
The terminal view SHALL take input from the soft and a hardware keyboard, and SHALL offer one scrollable key row with the keys a soft keyboard lacks: Esc, Tab, Ctrl, Alt, Shift, the arrows, Home, End, PgUp, PgDn, Ins, Del, F1 to F12, `|` `/` `-` `~`, and a key that shows or hides the soft keyboard. The bytes SHALL be the desktop's for the same key. It SHALL support paste, selection with copy, link taps and font size.

#### Scenario: Interrupting a program
- **WHEN** the user taps Ctrl in the key row and then types `c`
- **THEN** the program receives Ctrl+C

### Requirement: Modifiers in the key row are sticky
One tap on Ctrl, Alt or Shift SHALL arm it for the next key, from the row or the soft keyboard; a second tap SHALL lock it until a third tap. Armed and locked SHALL look different. Modifiers SHALL combine with each other and with row keys. Arrows, PgUp, PgDn and Del SHALL repeat while held. With a hardware keyboard the row SHALL hide unless the user chose to show it.

#### Scenario: A locked modifier stays
- **WHEN** the user taps Ctrl twice, then types `a` and taps Left
- **THEN** the program receives Ctrl+A and Ctrl+Left, and Ctrl is still locked

#### Scenario: Shift with a row key
- **WHEN** the user taps Shift and then Tab
- **THEN** the program receives back-tab (`CSI Z`)

### Requirement: Reading scrollback is not moved by output
While the user reads the scrollback, new output, older history arriving and the scrollback cap trimming SHALL keep the same lines on screen. Typing or pasting SHALL return to the end. A paste SHALL be bracketed when the program asked for it, and a newline inside a paste SHALL NOT act as Enter per line.

#### Scenario: Output while scrolled back
- **WHEN** the user has scrolled back and the program prints more lines
- **THEN** the lines on screen stay the same until the user types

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

#### Scenario: Ending a terminal while the link is down
- **WHEN** the user confirms ending a terminal while its host is not connected
- **THEN** the question stays open and says the terminal cannot be ended now, the terminal stays open, and nothing ends it later

### Requirement: A dropped link reattaches
When the link to a host drops or the phone's network changes, the app SHALL reconnect and reattach the open terminal without losing output produced meanwhile, and SHALL show that it is reconnecting. Nothing typed blind SHALL run long after it was typed: keys typed during a drop SHALL be held and sent on reattach only when the link returns within the detach grace (2 s, the desktop's rule as well); after a longer drop everything typed during it SHALL be dropped, and the terminal SHALL say so where the drop ends.

#### Scenario: Wi-Fi to mobile data
- **WHEN** the phone leaves Wi-Fi while a terminal is open and a program keeps printing
- **THEN** the view shows reconnecting, then the output printed in between, with no user action

#### Scenario: Typing into a long drop
- **WHEN** the link is down for longer than the grace and the user types a command meanwhile
- **THEN** the command does not run after the reattach, and a line where the drop ends says what was typed was not sent

### Requirement: Attention is notified without holding the terminal
With terminal attention on, the phone SHALL notify when a terminal of a watched host rings its bell or goes quiet for the set time after producing output, one notification per terminal. Watching SHALL NOT attach to a terminal, resize it or receive its output. Tapping the notification SHALL open the terminal after the unlock.

#### Scenario: An agent waiting for an answer
- **WHEN** an agent in a host terminal prints a question and waits, the app is closed and attention is on
- **THEN** the phone shows one notification naming that terminal, and the PC's view of the terminal is unchanged

#### Scenario: Attention off
- **WHEN** the setting is off
- **THEN** the app holds no link for it and shows no ongoing notification
