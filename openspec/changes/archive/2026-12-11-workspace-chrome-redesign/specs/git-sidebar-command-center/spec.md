## MODIFIED Requirements

### Requirement: Git Sidebar Is Grouped By Workflow State
The Changes panel SHALL present repository state as a header (branch with ahead/behind counts) followed by grouped sections for Conflicts, Staged, Changed, Untracked, and Outgoing entries when those sections contain data, and, for a remote project, Host Conflicts (files the mirror holds in conflict with the host) and Changed on Host when those contain data.

#### Scenario: Repository has conflicts and staged files
- **WHEN** the repository snapshot contains unmerged entries and staged entries
- **THEN** the Changes panel SHALL render separate Conflicts and Staged sections with counts and SHALL NOT flatten both into one changed-files list

#### Scenario: Repository snapshot is stale
- **WHEN** the current repository snapshot is marked stale
- **THEN** the Changes panel SHALL show that refresh is pending or needed while continuing to display the last known rows

#### Scenario: A remote project with host conflicts
- **WHEN** a remote project has one mirror conflict and three files changed on the host
- **THEN** the Changes panel shows a Host Conflicts section with one row and a Changed on Host section with three rows, after the git sections
