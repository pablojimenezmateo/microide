## MODIFIED Requirements

### Requirement: The terminal's outward signals reach the client
`term/event` SHALL carry the window title, the bell, OSC 7 working-directory reports (as host paths, mapped by the client), OSC 52 clipboard writes, and the terminal's OSC 7501 program status table. A clipboard write SHALL be applied by the client under the same policy a local terminal uses. The program status table SHALL be sent whole, to each client only when it changed since what that client was last sent, and to a client on attach; the client SHALL validate every record and refuse a frame that carries an invalid one.

#### Scenario: A program sets the tab title
- **WHEN** a program in a host terminal sets the title with OSC 0
- **THEN** the client's terminal tab shows that title

#### Scenario: A host agent blocks
- **WHEN** a program in a host terminal reports `state=blocked` with OSC 7501
- **THEN** the client's Agents view lists it as a remote agent that needs the user, and an unchanged table is not sent again
