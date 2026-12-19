## ADDED Requirements

### Requirement: A companion client for notes and host terminals
MicroIDE MAY ship a companion Android app limited to the user's synced notes and the terminals of their hosts. The companion SHALL reuse the desktop's kernel for sync, protocol and note rules, SHALL NOT grow editor or IDE features, and SHALL NOT change the desktop's priorities or add cost to a desktop that never meets a phone.

#### Scenario: A request for code editing on the phone
- **WHEN** a feature would let the companion edit, compare or search project files
- **THEN** it is out of scope for the companion
