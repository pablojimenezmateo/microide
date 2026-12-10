## ADDED Requirements

### Requirement: A failure is reported once
A failed operation SHALL produce one notification: a sentence saying what did not happen and why, with at most two actions, one of which SHALL be `Details` when the operation wrote to an output channel. Writing to an output channel SHALL NOT open or focus its panel tab. A state that persists (a host link down, a file changed on disk, a stale merge) SHALL be a banner or a status-bar segment and SHALL NOT also be a notification.

#### Scenario: Push with no remote
- **WHEN** `git push` fails because the repository has no remote
- **THEN** one error notification reads that the push failed because there is no remote, with `Add Remote…` and `Details`, and the Git output tab stays closed until `Details` is pressed

#### Scenario: Info notifications expire
- **WHEN** an info notification without actions is posted
- **THEN** it dismisses itself after 4 s

### Requirement: Dismissed notifications can be reread
The host SHALL keep the last 50 dismissed notifications in memory, and a `Notifications` command SHALL list them, newest first, in the picker.

#### Scenario: Rereading a dismissed toast
- **WHEN** the user dismissed a warning and later runs `Notifications`
- **THEN** the warning is listed with its time, and choosing it runs nothing but shows its full text and actions
