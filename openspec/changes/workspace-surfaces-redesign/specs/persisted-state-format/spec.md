## ADDED Requirements

### Requirement: The Settings tab persists in the session

A project session SHALL record an open Settings tab in its group and position as an editor tab record of kind `settings` with no path and no buffer fields. Restore SHALL rebuild it as the Settings tab, keep the active tab it was, and keep at most one Settings tab per project however many records name one.

#### Scenario: Settings comes back where it was
- **WHEN** a session is saved with a file tab and then the active Settings tab in one group, and the project reopens
- **THEN** the group SHALL hold the file's tab followed by the Settings tab, and the Settings tab SHALL be the active one

#### Scenario: A second Settings record is dropped
- **WHEN** a saved session names a Settings tab in two records
- **THEN** restore SHALL rebuild the first and skip the second

### Requirement: The Keyboard Shortcuts tab persists in the session

A project session SHALL record an open Keyboard Shortcuts tab in its group and position as an editor tab record of kind `shortcuts` with no path and no buffer fields. Restore SHALL rebuild it as the Keyboard Shortcuts tab and keep at most one per project however many records name one.

#### Scenario: Shortcuts comes back where it was
- **WHEN** a session is saved with a file tab and then the Keyboard Shortcuts tab in one group, and the project reopens
- **THEN** the group SHALL hold the file's tab followed by the Keyboard Shortcuts tab

#### Scenario: A second Shortcuts record is dropped
- **WHEN** a saved session names a Keyboard Shortcuts tab in two records
- **THEN** restore SHALL rebuild the first and skip the second
