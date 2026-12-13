# Spec Delta

## MODIFIED Requirements

### Requirement: Built-in Workflows Remain Host-Owned

Editor, compare, merge, search, git, terminal, diagnostics, and notes flows SHALL remain built-in, host-owned product features. Plugins MAY contribute data, commands, registries, and structured requests through narrow host APIs, but SHALL NOT replace or reimplement these workflows.

The most validated end-to-end workflow SHALL remain the native diff/merge/git path:
open repository, inspect changes, diff files, resolve merge conflicts, then stage/commit.

#### Scenario: Plugin attempts to replace diff rendering
- **WHEN** a plugin is installed that declares itself as a replacement compare or merge renderer
- **THEN** the host SHALL ignore that replacement and continue to render compare and merge through the built-in pipeline, surfacing plugin contributions only through the existing contribution registries

#### Scenario: Notes stay local files
- **WHEN** the user keeps notes for a project
- **THEN** they are Markdown files in a folder on the user's machine that any other program can read, and microide offers no account, sync or sharing for them
