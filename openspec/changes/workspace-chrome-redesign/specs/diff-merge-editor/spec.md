## MODIFIED Requirements

### Requirement: Merge Resolver Provides Required Actions
For text conflicts, merge tabs SHALL support accept current, accept incoming, accept both current first, accept both incoming first, edit result manually, reset result hunk, jump to next unresolved conflict, mark file resolved, reopen result file, show raw conflict markers, and copy branch-side snippet. The previous and next conflict actions SHALL move among unresolved conflicts, wrapping, while any remain, and among all conflicts once none remain. The merge header SHALL show these as one line: the conflict position and counts, previous and next glyphs, Base and Resolved text toggles that show their on state as a neutral fill, an overflow glyph whose menu holds Open Result File, and Save as the one filled button.

#### Scenario: Accept both current first
- **WHEN** a text conflict is selected and the user accepts both with current first
- **THEN** the result hunk SHALL contain current-side text followed by incoming-side text and the conflict SHALL be marked resolved

#### Scenario: Reset result hunk
- **WHEN** the user resets a resolved hunk
- **THEN** the result hunk SHALL return to its initial unresolved or auto-picked state and the remaining conflict count SHALL update

#### Scenario: Next skips resolved conflicts
- **WHEN** conflicts 1 and 3 of 3 are unresolved, conflict 1 is selected and the user activates Next
- **THEN** conflict 3 is selected, and Next again selects conflict 1

### Requirement: Diff Review Navigation And Copy Actions
Compare tabs SHALL support next/previous changed file, next/previous hunk, open working-tree file at corresponding line, copy file path, copy hunk as patch, and copy file patch actions where the underlying target supports them. In a review, the next and previous hunk actions SHALL move among hunks that are not reviewed, wrapping, while any remain, and among all hunks once none remain, by the same rule as the merge header's arrows. The review header SHALL be one line: the path and sides, the position as "Change N of M" with the reviewed count, previous and next glyphs, and a Reviewed text toggle.

#### Scenario: Open corresponding line
- **WHEN** the user invokes open-file on a visible added line in a working-tree compare
- **THEN** MicroIDE SHALL open the working-tree file at the corresponding new-side line

#### Scenario: Copy hunk as patch
- **WHEN** a hunk is selected and the user invokes copy-hunk
- **THEN** MicroIDE SHALL place a patch for that hunk on the clipboard using repository-relative paths

#### Scenario: Next skips reviewed changes
- **WHEN** changes 1 and 3 of 3 are not reviewed, change 1 is selected and the user activates Next
- **THEN** change 3 is selected, the header reads "Change 3 of 3", and Next again selects change 1

#### Scenario: Everything is reviewed
- **WHEN** all three changes are reviewed and change 1 is selected
- **THEN** Next selects change 2

### Requirement: Merge Result State Is Visible
Merge tabs SHALL show file path, selected conflict index, total conflict count, remaining unresolved conflict count, and remaining conflicted file count when known, as "Conflict N of M · K unresolved · F files". An invalid result SHALL say that conflict markers remain. A stale result SHALL show a banner naming its cause: when the Git index's conflict state changed, "Git's conflict state for this file changed" with Reload; when the result file changed on disk after the merge opened, "The merge result changed on disk after this merge opened" with Reload and Keep my edits. Reload SHALL reopen the resolver from the current index and disk. Keep my edits SHALL accept the in-app result as authoritative, so the next save overwrites the file on disk. Both SHALL be `ActionId`s (`merge-reload`, `merge-keep-my-edits`) and SHALL be drawn as plain text actions.

#### Scenario: Result edited manually
- **WHEN** the user edits the result pane manually
- **THEN** the merge tab SHALL mark the result dirty and SHALL not claim the file is resolved until validation succeeds

#### Scenario: Result changed outside microide
- **WHEN** another program writes the merge result file while the merge tab is open
- **THEN** the banner shows the on-disk cause with Reload and Keep my edits, Keep my edits clears the banner, and the next save writes the in-app result

### Requirement: Mark Resolved Is Validated
Before a merge file is marked resolved, MicroIDE SHALL verify that the result is saved, conflict markers are absent unless explicitly overridden, expected result file existence matches the conflict decision, external modifications have not invalidated the open result, the Git index still represents the same conflict generation, and line endings are preserved or intentionally normalized.

#### Scenario: Conflict markers remain
- **WHEN** the user attempts to mark a file resolved while conflict markers remain in the result
- **THEN** MicroIDE SHALL block the action, jump to the first marker when requested, and offer an explicit override path rather than silently marking resolved

#### Scenario: Index changed under resolver
- **WHEN** the Git index conflict state changes after the merge tab opens
- **THEN** mark-resolved SHALL fail with a stale conflict state, the stale banner SHALL be shown, and its Reload SHALL refresh the resolver

### Requirement: Diffs And Merges In A Split Stay In Their Pane
With the editor split into groups, a compare or merge tab SHALL lay out, paint and take pointer input inside the pane of the group it belongs to, as an editor does; every other pane SHALL keep showing its own front tab, and a compare or merge in a pane without focus SHALL still be painted there. A click into such a pane SHALL focus it; the wheel SHALL scroll the pane under the pointer without moving focus. The find widget SHALL float over the focused pane. The debug toolbar SHALL float over the focused pane only while the debug pane is closed; while it is open the toolbar is in its header.

#### Scenario: A merge opened beside an editor
- **WHEN** a merge tab is active in one group of a split and an editor in another
- **THEN** the editor SHALL stay visible and usable in its pane, and no merge control SHALL lie outside the merge's pane
