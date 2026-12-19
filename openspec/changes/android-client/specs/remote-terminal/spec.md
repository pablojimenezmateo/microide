## ADDED Requirements

### Requirement: A client can list every terminal of the server
A client SHALL be able to ask for all terminals of the user's server regardless of root: handle, root, command, working directory, whether it has exited, and the attached clients with their device names.

#### Scenario: A terminal held by another client
- **WHEN** one client has a terminal attached and a second client asks for the listing
- **THEN** the listing includes that terminal and names the first client's device

### Requirement: An attached client can claim the size
An attached client SHALL be able to claim a terminal's size without sending input; the pty SHALL then take that client's size exactly as it does when that client types (see "Two clients share one pty at the size of the one typing").

#### Scenario: Reading on a narrower client
- **WHEN** a second, narrower client attaches and claims the size while the first has typed last
- **THEN** the pty is resized to the second client's size before any input from it

### Requirement: The desktop shows a terminal that another client holds
While a host terminal's pty is at another client's size, the desktop's pane SHALL say `In use on <device>` in its status line and keep showing the output. A click or a key in that pane SHALL claim the size back.

#### Scenario: Taking a terminal back
- **WHEN** the phone holds a terminal and the user clicks its pane on the PC
- **THEN** the pty returns to the PC pane's size and the status line is cleared

### Requirement: Activity can be watched without attaching
A client SHALL be able to subscribe to activity for the server's terminals with a quiet time. The server SHALL send an event when a terminal rings its bell and when it has produced output and then none for the quiet time, carrying the handle, title and reason and no output. A subscription SHALL NOT attach to a terminal or change its size, and SHALL cost nothing when no client holds one.

#### Scenario: Quiet after output
- **WHEN** a terminal prints for a minute and then nothing for the subscriber's quiet time
- **THEN** the subscriber receives one quiet event for that terminal, and none again until it has printed more
