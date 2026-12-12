## MODIFIED Requirements

### Requirement: Bordered buttons ratchet to zero
Workspace chrome SHALL draw no bordered text button. The count of sites that drew one reached zero with this change, so the bordered style is deleted, and an architecture rule SHALL fail any unit under `src/workspace` that draws one again, the primitives header included.

#### Scenario: A new bordered button
- **WHEN** a change adds a bordered text button to a header
- **THEN** the architecture test fails and names the site

#### Scenario: The style defined again
- **WHEN** a change defines the bordered button paint again in the primitives header
- **THEN** the architecture test fails, because no unit is exempt

#### Scenario: Actions over code
- **WHEN** a merge conflict's actions or a compare row's actions are shown over the text
- **THEN** each is a plain text action on a neutral fill, with no border
