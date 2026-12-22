## ADDED Requirements

### Requirement: A mobile client has its own compatibility window
`server/hello` SHALL carry the client's profile, `desktop` or `mobile`. For the `mobile` profile the server SHALL accept clients, and the client SHALL accept servers, whose protocol differs within a window of at least three minor releases. A protocol change that touches no method of the mobile profile SHALL NOT narrow that window. The `desktop` profile's range is unchanged.

#### Scenario: A phone two releases behind
- **WHEN** the desktop upgraded the host's server twice since the phone app was installed, and the methods the phone uses changed only by additions
- **THEN** the phone's handshake succeeds

#### Scenario: Outside the window
- **WHEN** the phone app is older than the server's mobile minimum
- **THEN** the handshake fails with a message that the app is too old and names both release versions

### Requirement: The mobile profile's methods are a tested list
The methods the mobile profile may call SHALL be one named list, and a test SHALL replay recorded sessions of every protocol version in the window against the current server and the current mobile client against recorded replies of every server in the window.

#### Scenario: A field renamed in a listed method
- **WHEN** a change renames a reply field of a method on the list
- **THEN** the compatibility test fails

### Requirement: A link's scope is set by the host and enforced by the server
A link started with the background scope SHALL be allowed the notes root's sync methods and the terminal activity subscription, and the server SHALL refuse every other method with an error naming the scope. The scope SHALL come from the server process's own command line and SHALL NOT be settable or widened by the client. An attach whose server does not confirm the scope SHALL end before relaying anything from its client.

#### Scenario: A background link asks for a terminal
- **WHEN** a client on a background-scope link sends `term/open` or attaches to a terminal
- **THEN** the server refuses, and no terminal is created, attached or resized

#### Scenario: A client claims a wider scope
- **WHEN** a client on a background-scope link names another scope in its hello
- **THEN** the link keeps the background scope

#### Scenario: The running server is older than the scope
- **WHEN** `attach --scope background` connects to a running server that does not know the scope
- **THEN** the attach ends with a message and the client's hello never reaches the server

### Requirement: A background link reaches nothing but the notes
Content frames outside the background scope SHALL be dropped. The link SHALL open no root by path. It SHALL NOT change a path with a `.git` or `HEAD` component, or a path below a folder that holds a `HEAD`. The server SHALL run no git in the notes root.

#### Scenario: A background link sends input to a process
- **WHEN** a client on a background-scope link sends a stdin frame with the handle of a process the desktop runs
- **THEN** the process does not receive it

#### Scenario: A repository planted in the notes
- **WHEN** the notes folder holds a git repository whose configuration names a command, and a background link fetches a note against an older version
- **THEN** the command does not run

#### Scenario: A bare repository planted in the notes
- **WHEN** a client on a background-scope link writes `trips/HEAD`, or writes `config` into a folder of the notes that holds a `HEAD`
- **THEN** the server refuses the change
