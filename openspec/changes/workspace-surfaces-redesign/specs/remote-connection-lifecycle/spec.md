## MODIFIED Requirements

### Requirement: Connection states are visible and recoverable
The client SHALL track Disconnected, Connecting, NeedsAuth, StartingServer, Installing, Ready, Reconnecting and Offline. A dead link SHALL move Ready to Reconnecting, which SHALL attach with resume. A status-bar segment SHALL show a host glyph, the host and the state, in a tone that matches the state, and `Remote: Show Status` SHALL show the details. A down link (Offline, or Disconnected after a failure) SHALL show the `HostDisconnected` banner across the editor column with Reconnect and Copy ssh command, and SHALL NOT also post a notification, open a panel tab or print the error on the welcome page. NeedsAuth SHALL make the segment actionable: clicking it SHALL focus the ssh sign-in terminal tab. Installing and StartingServer progress SHALL show in the segment. The banner and segment state SHALL clear when the state does. No state SHALL animate.

#### Scenario: A laptop wakes on a new network
- **WHEN** the link is declared dead and connectivity returns
- **THEN** the client reconnects, every host terminal resumes from its offset, the segment returns from `reconnecting` to the host name alone, and no banner remains

#### Scenario: Connection refused
- **WHEN** opening a remote project fails with connection refused
- **THEN** the segment reads the host with `disconnected` in the error tone, the banner offers Reconnect and Copy ssh command, and no toast or panel tab reports the same failure
