## ADDED Requirements

### Requirement: A failure is reported once
A failed operation SHALL produce one notification: a sentence saying what did not happen and why, with at most two plain text actions and no filled button, one of which SHALL be `Details` when the operation wrote to an output channel. Writing to an output channel SHALL NOT open or focus its panel tab. A state that persists (a host link down, a file changed on disk, a stale merge) SHALL be a banner or a status-bar segment and SHALL NOT also be a notification.

#### Scenario: Push with no remote
- **WHEN** `git push` fails because the repository has no remote
- **THEN** one error notification reads that the push failed because there is no remote, with `Add Remote…` and `Details`, and the Git output tab stays closed until `Details` is pressed

#### Scenario: Info notifications expire
- **WHEN** an info notification without actions is posted
- **THEN** it dismisses itself after 4 s
