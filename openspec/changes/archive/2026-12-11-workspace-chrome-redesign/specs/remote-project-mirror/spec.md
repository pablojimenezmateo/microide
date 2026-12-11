## MODIFIED Requirements

### Requirement: Changed on Host lists what the host changed
The Changes panel SHALL show, for a remote project, a Changed on Host section listing the files the host changed since the user last cleared it, each comparable against the version the mirror held before, and `remote-clear-changes` SHALL empty it. `remote-changes` and the "N files changed on host" row's Show button SHALL open Changes with that section selected.

#### Scenario: Agents rewrite files while the user works
- **WHEN** host processes change 40 files over a minute
- **THEN** one row reports the count (replaced in place as it grows), Show opens Changes at the Changed on Host section with the 40 paths, and opening one compares the before and after
