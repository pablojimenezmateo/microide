# Spec Delta

## ADDED Requirements

### Requirement: A reading view tab persists in the session
A project session SHALL record an open reading view tab, with its group, its position and the path of its document, under a record tag of its own and with no buffer fields. Restore SHALL rebuild it as the reading view of that document, SHALL keep at most one per document, and SHALL drop a record whose document has no source tab in the restored session.

#### Scenario: The view comes back beside its source
- **WHEN** a session is saved with `README.md` in one group and its reading view in a second, and the project reopens
- **THEN** the first group SHALL hold `README.md` and the second its reading view

#### Scenario: A view without its source
- **WHEN** a saved session names a reading view of `plan.md` and no source tab of `plan.md`
- **THEN** the record SHALL be dropped and no tab SHALL be created for it

#### Scenario: A session read by a build without the reading view
- **WHEN** a build that does not know the reading view's record tag reads a session that holds one
- **THEN** it SHALL skip the record under the existing `Forward And Backward Compatibility Rules` and SHALL restore every other tab
