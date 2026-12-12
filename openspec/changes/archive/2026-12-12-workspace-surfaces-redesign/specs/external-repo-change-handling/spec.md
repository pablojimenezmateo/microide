## MODIFIED Requirements

### Requirement: Banner actions are reachable from the control channel
`banner-action <label>` SHALL press the button with that label (case-insensitive) on the active editor tab's banner, or on the host banner across the editor column, exactly as a click does — Compare, Reload and Keep my edits on the changed-on-disk banner, Overwrite and Save As… on the read-only banner, Retry on a failed open, Reconnect and Copy ssh command on the host banner — and SHALL reject naming what is missing when no banner shows or the banner has no such button. A refused `save` SHALL keep naming the banner, so the two together let an agent resolve the conflict it was told about.

#### Scenario: An agent resolves a changed-on-disk refusal
- **WHEN** `save` is refused because the file changed on disk and the agent runs `banner-action Reload`
- **THEN** the buffer holds the on-disk version, the banner is gone, and the next `save` succeeds

#### Scenario: An agent keeps its edits over a changed-on-disk file
- **WHEN** `save` is refused because the file changed on disk and the agent runs `banner-action Keep my edits` and then `save`
- **THEN** the banner is gone, the save writes the buffer over the external content, and the tab is clean

#### Scenario: Nothing to press
- **WHEN** `banner-action Reload` runs with no banner on the active tab
- **THEN** it is rejected with "the active tab shows no banner"
