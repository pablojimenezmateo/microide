# Spec Delta

## ADDED Requirements

### Requirement: Every prepared frame is verified

With the redraw verifier on, the application SHALL compare the retained scene with
a full render after every prepared frame, including a frame that derived no
damage, and SHALL report a difference on that frame with the reason `no-damage`.

#### Scenario: A unit whose key misses an input is reported on its own frame
- **WHEN** state a surface paints changes, a frame is prepared, and no unit's
  fingerprint changes
- **THEN** the verifier reports a stale frame for that frame, not for a later one

#### Scenario: A change with no frame request can be checked
- **WHEN** the QA driver sends `verify-redraw` and no frame is owed
- **THEN** a frame is prepared and verified, and the response says whether it was stale
