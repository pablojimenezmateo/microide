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

### Requirement: A client can ask which folders to start a terminal in
`term/folders` SHALL answer `{roots}`: the absolute roots of the workspaces the server's clients have open, from the same source as `server/status`'s `workspaces`, without duplicates and sorted, and nothing else about them.

#### Scenario: Two desktops on two projects
- **WHEN** two desktop clients have `/srv/app` and `/srv/docs` open and the phone asks for the folders
- **THEN** the answer is exactly `["/srv/app", "/srv/docs"]`

## MODIFIED Requirements

### Requirement: The pty and the terminal model live on the host
`term/open {root, cwd, shell, rows, cols}` SHALL create a pty on the host owned by the server and run the shell in it, with the terminal model parsing its output on the host. `root` SHALL be required, an absolute path or empty: the terminal belongs to the workspace it names and to none when it is empty, whatever root its client's hello gave. The replies of `term/open` and `term/attach` SHALL both carry the terminal's `credit_bytes`, and every client SHALL acknowledge in step with it, whoever opened the terminal; a reply without it is a failed open or attach. `term/resize` SHALL resize it; `term/colors` SHALL give it the client's terminal colours (foreground, background and the sixteen palette colours), sent on attach and on every change, from which the host SHALL answer OSC 4, 10 and 11 and report a switch between dark and light; a cell's palette entry SHALL cross the wire as the entry, for the client to colour. Each leaving method SHALL have one meaning, decided by the server under its terminal table's lock: `term/close` SHALL end the shell whoever else is attached, and the other attached clients SHALL see it end; `term/detach {handle, end_if_last}` SHALL detach only the sending client and, when `end_if_last` is true and no client remains attached, end the shell. `end_if_last` SHALL be required: a `term/detach` without it is ignored. Closing a desktop tab SHALL send `term/detach` with `end_if_last` true (closing a tab on one machine does not end a shell someone is using on another); every other detach SHALL send it false. A terminal its client leaves before the host has named it SHALL be ended unless another client is attached, however it was left: nobody can have recorded it. A dropped link SHALL NOT signal the shell or anything it runs.

#### Scenario: A build in a host terminal survives a lid close
- **WHEN** a host terminal is running a long command and the client machine suspends for ten minutes
- **THEN** the command is still running on resume and its output since the suspension is shown after reattach

#### Scenario: A terminal the phone starts in a project
- **WHEN** the phone starts a terminal in a listed folder
- **THEN** the terminal is listed under that folder on the phone and the desktop, and a desktop with that project open adopts it as a tab

#### Scenario: A terminal the phone starts at home
- **WHEN** the phone starts a terminal in Home
- **THEN** the terminal belongs to no workspace and no project adopts it

#### Scenario: Closing a tab while the phone watches
- **WHEN** the phone is attached to a terminal and the user closes its tab on the PC
- **THEN** the shell keeps running and the phone keeps showing it

#### Scenario: Ending a terminal from the phone
- **WHEN** the desktop has a terminal open in a tab and the user closes that terminal on the phone
- **THEN** the shell ends on the host and the desktop's tab shows that it ended
