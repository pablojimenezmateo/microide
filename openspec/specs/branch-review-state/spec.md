# branch-review-state Specification

## Purpose

Define branch review memory: reviewed files and hunks and optional notes for branch
compare workflows. State is project-scoped,
kept on the machine that made it, and rendered from prebuilt view-model fields; a remote
project's also follows the user to their other machine (remote-connection-lifecycle,
"A review follows the user between machines").

## Requirements

### Requirement: Branch Review Tracks Reviewed Files And Hunks
MicroIDE SHALL support local branch-review state that records reviewed files and reviewed hunks for a repository/base/head review target. A change is reviewed or not, and nothing else: one mark per change decides it, keyed to the change's text, so a mark follows its change when the lines around it move and a change whose text differs from what was marked is not reviewed. A file SHALL be reviewed exactly when every change in it is; marking a file reviewed marks each of its changes, and unmarking any change unmarks the file. The Changes row, the review's header count, the tab's check, the change's control and its gutter check SHALL all read that one state.

#### Scenario: File marked reviewed
- **WHEN** the user marks a file reviewed in branch review mode
- **THEN** MicroIDE SHALL record the file review against the current repository, base ref, head identity, path, and diff generation

#### Scenario: A mark follows its change's text on every surface
- **WHEN** the user marks a file of three changes reviewed, then edits one change, adds a new change above the others, commits, and runs the review again
- **THEN** the two unchanged changes SHALL show as reviewed at their new lines, the edited and the new change SHALL show as not reviewed, and the file's row, tab and header count SHALL show the file as not reviewed

#### Scenario: An outside edit unmarks a file on every surface at once
- **WHEN** a reviewed file of an open review is changed and committed outside the IDE while another file's diff is in front
- **THEN** once the file's diff is reloaded, its tab, its Changes row and the other diff's file count SHALL show it as not reviewed before its diff is shown, and SHALL still agree when it is

#### Scenario: A restored review tab carries its mark before it is opened
- **WHEN** the IDE restarts with a review's tabs restored and one of their files reviewed
- **THEN** that file's tab SHALL show the check before the tab is visited, and the other's SHALL NOT

### Requirement: Review State Is Local Only
Branch review state SHALL be local project data. MicroIDE SHALL NOT require hosted provider auth, network calls, or pull-request metadata to mark files or hunks reviewed.

#### Scenario: Offline branch review
- **WHEN** the user reviews a local branch without network access
- **THEN** reviewed markers and notes SHALL continue to work

### Requirement: Review Notes Leave The Review As References
MicroIDE SHALL offer the notes of a review as text, one line per note ordered by path and then line (a change's note before a line comment starting on the same line): `path:start[-end]: text` for a hunk's note, naming the hunk's lines in the new file, and for a line comment, naming its lines where they are now; `path (removed line[s] start[-end]): text` for a hunk that only removes lines and for a comment on removed lines; `path: text` for a file's note. Paths SHALL be relative to the repository, and a note's line breaks SHALL be flattened to spaces. `copy-review-comments [path]` SHALL put that text on the clipboard and `term-insert-review-comments [path]` SHALL type it into the running terminal as one paste. The review SHALL be the active compare tab's when it takes review marks, and otherwise the repository's review touched last. Both SHALL cover every file of the review, not only the active tab's, unless a path narrows them to that file or the files under that directory (matched by whole path components), and SHALL be unavailable when there are no such notes ("No unsent review comments"). Both SHALL take only the notes not sent yet, and a note SHALL be stamped sent only once its text has reached the clipboard or the terminal; editing a note's text SHALL make it unsent again, and saving the same text SHALL NOT. A sent note SHALL be drawn in the muted text colour and its row SHALL read "Comment · sent". The sent stamp SHALL persist with the note and roam with it. The Git menu SHALL offer both, labelled with the count of unsent notes, and the git view's context menu SHALL offer them for an entry, a directory, or the Outgoing header (the whole review).

#### Scenario: Notes on two files go back to the agent
- **WHEN** the user notes a hunk in each of two files of a review and runs `term-insert-review-comments`
- **THEN** the terminal receives two lines, each `path:line: note`, in path order, as one paste

#### Scenario: Notes are copied with no diff in front
- **WHEN** the user has noted hunks in a review, switches to an editor tab, and opens the Git menu
- **THEN** Copy Review Comments SHALL be enabled, show the note count, and copy that review's notes

#### Scenario: A comment is placed against the file as it is before it is sent
- **WHEN** a comment was written on line 9 of a file, the file's diff tab is closed, three lines are added above the comment's line outside the IDE, and the user runs `copy-review-comments`
- **THEN** the command SHALL return at once, the file's diff SHALL be read off the shell thread (no tab is opened), the comment's place SHALL be written back, and the clipboard SHALL then receive `path:12: text`; a file whose diff tab is open and loaded SHALL be placed from that tab without a read, and when every file is, the text SHALL be delivered before the command returns

#### Scenario: Sending while comments are being placed
- **WHEN** the user runs a send command again while an earlier one is still reading diffs
- **THEN** the second SHALL be refused with "Review comments are already being sent" and the first SHALL finish as it would have

#### Scenario: A send that cannot finish says so and sends nothing
- **WHEN** a file's diff cannot be read, or no terminal is running by the time the comments are placed
- **THEN** nothing SHALL be sent or stamped sent, and a notification SHALL say why ("Review comments not sent: the diff of <file> could not be read", "No terminal is running to take the notes")

#### Scenario: Leaving the project drops a send in flight
- **WHEN** the project is closed or another is opened over it while diffs are being read for a send
- **THEN** the read in flight SHALL NOT be waited for, no further file SHALL be read, and nothing SHALL be sent or stamped sent

#### Scenario: A sent comment is not sent again
- **WHEN** the user copies a review's two comments, copies again, then edits one comment and copies a third time
- **THEN** the first copy takes both, the second takes none and says "No unsent review comments", and the third takes only the edited comment, while the other's row reads "Comment · sent" in the muted colour

### Requirement: Review Marks And Notes Are Made On The Diff
A compare tab that takes review marks SHALL show, on the first row of the hunk under the pointer or holding the selection, a button that marks it reviewed (or unmarks it when it is reviewed) and, while the hunk has no note, a Comment button; a marked hunk SHALL keep a badge naming its status on that row. A hunk's note SHALL show as a row under its last row (a file's note at the top) with Edit and Delete buttons. Comment and Edit SHALL open a one-line prompt seeded with the note that writes the note of the review, file and hunk identity the prompt was opened on, whatever the diff's selection or content does while it is open; an empty entry SHALL delete the note. The compare header SHALL show how many of the review's files are reviewed and a button that marks every hunk of the file reviewed (or unmarks them); a change's own mark SHALL show only in its gutter, and every compare tab with changes SHALL offer Previous Change and Next Change buttons. Buttons SHALL be laid out by one function each that paint, click, hover, cursor shape and the control channel's `ui` query share.

#### Scenario: A hunk is marked from the diff
- **WHEN** the user clicks Mark Reviewed on a hunk
- **THEN** the hunk SHALL be marked reviewed and its row SHALL show the Reviewed badge, and the header's count of reviewed files SHALL NOT change until the file is reviewed

#### Scenario: A comment keeps its hunk while the diff moves
- **WHEN** the user opens Comment on one hunk and the selection moves to another before the comment is saved
- **THEN** the note SHALL be attached to the hunk the prompt was opened on

### Requirement: A Comment Can Name Lines Of A Change
A compare tab that takes review marks SHALL offer Add Review Comment from its context menu (a right-click anywhere in the diff's rows), from Ctrl+K C, and from the palette as "Git: Add Review Comment" (`add-review-comment`). It SHALL comment on the caret's line, or on the selected lines when the selection is in the caret's change, cut to that change; a change that only removes lines SHALL be commented on whole, on its removed lines. With the caret outside a change it SHALL open nothing, keep the keyboard where it is, type nothing into the file for the chord's keys, and say on the status bar "Review comments go on changed lines". The prompt's title SHALL name the lines ("Comment on lines 12-14", "Comment on line 12", "Comment on removed lines 3-4"). The prompt SHALL sit clear of the lines it comments on, above them or below them, whichever has room for it, so they stay in view while the comment is written. A change SHALL take any number of line comments beside its own note; the same lines again SHALL open their comment to edit, and an empty entry SHALL delete it. A line comment SHALL keep its change's identity, its side, its first line's offset in the change, its line count and a hash of its lines' text, and SHALL be shown as a row under its last line. It SHALL be placed on its change as a hunk note is, then at its offset when its lines' text is still there, else at the first offset in the change where that text is; when the text is nowhere in the change it SHALL stay at its offset, on the change's other side when its own side has no lines left there, and read "Comment · code changed", and when no change is there any more it SHALL be detached as a hunk note is. A comment SHALL never be hidden, and SHALL be sent with the line it is drawn at: every placement that puts it somewhere other than its stored lines SHALL write that place back to the comment, keeping the text it was written on so it still reads "Comment · code changed", without making a sent comment unsent. A right-click inside the selection SHALL keep the selection; elsewhere it SHALL move the caret first.

#### Scenario: A comment on three lines of a change
- **WHEN** the user selects lines 11-13 of a change spanning lines 10-13, right-clicks in the selection and picks Add Review Comment
- **THEN** the prompt reads "Comment on lines 11-13", the comment is drawn under line 13, and Copy Review Comments gives `calc.txt:11-13: text`

#### Scenario: A line comment follows its text inside its change
- **WHEN** a line is added to a change above a comment's lines
- **THEN** the comment SHALL show under the same text at its new line, its stored lines SHALL be written back, and a sent comment SHALL stay sent

#### Scenario: A comment whose code changed stays where it is sent
- **WHEN** the line a comment was written on is edited, deleted, or edited while lines above it are added, and the review is run again
- **THEN** the comment SHALL be drawn reading "Comment · code changed" under the line that replaced it (for a deleted line, under the removed line), the comment command on that line SHALL open it to edit, and Copy Review Comments SHALL name that line (`path:12: text`, or `path (removed line 9): text`)

#### Scenario: A selection reaching out of the change is cut to it
- **WHEN** the selection runs from a context line into a change and the caret is in the change
- **THEN** the comment SHALL name only the change's lines the selection covers

#### Scenario: The caret is outside every change
- **WHEN** the user presses Ctrl+K C on a context line
- **THEN** no prompt opens and the status bar says "Review comments go on changed lines"

### Requirement: Review Notes Attach To File Or Hunk Identity
MicroIDE SHALL allow optional local notes attached to reviewed files or hunks. Notes SHALL be associated with the same repository/base/head/path/hunk identity used for reviewed markers.

#### Scenario: Note survives tab close
- **WHEN** the user adds a note to a hunk, closes the compare tab, and reopens the same branch review
- **THEN** the note SHALL be restored for the matching hunk identity

#### Scenario: A note stays in sight when its hunk changes
- **WHEN** the hunk a note was written on has different content at the same position, or at another position where it covers the same lines of the base
- **THEN** the note SHALL still show under that hunk, marked as written before the edit, and saving it SHALL re-attach it to the hunk as it stands without leaving a second note

#### Scenario: A note follows a hunk whose lines moved
- **WHEN** an edit elsewhere in the file moves a hunk's lines without changing its content
- **THEN** the hunk's note SHALL show under the hunk at its new position, and that position SHALL be written back to the note (its lines, not the text it was written on, so a hunk whose content changed still reads "code changed"): the note SHALL be sent with the hunk's lines as they are now

#### Scenario: A note whose hunk is gone is detached, not hidden
- **WHEN** no hunk of the file's diff matches a hunk note by position, by content, or by the lines of the base it covers
- **THEN** the note SHALL show reading "Comment (change gone)" under the line of the diff where its change was (the base line its change started at, followed through the current diff; at the top of the diff when the change was above the first base line or the file is binary), with the new-side line there as its line; it SHALL remain editable and deletable there, and SHALL be counted and exported with the review's other notes

#### Scenario: A comment whose change is gone is sent with the line where the change was
- **WHEN** a comment is written on an added line, the addition is deleted, three lines are added above it, and the review is run again
- **THEN** the comment SHALL be drawn under the line its addition followed, three lines further down than before, Copy Review Comments SHALL name that line (`path:15: text`), and unchanged lines that would be hidden around it SHALL be shown

### Requirement: Marking A File Reviewed Marks Its Hunks In One Pass
Marking or unmarking a whole file SHALL record or remove every hunk of the file's diff and the file's own mark in a single pass over the review state (no per-hunk re-resolve of the file), and each hunk SHALL keep an entry of its own so a later edit shows as changed on the hunk it touched.

#### Scenario: A large file does not evict other files' marks
- **WHEN** a file with more hunks than the per-target hunk-entry bound is marked reviewed
- **THEN** every hunk of that file SHALL read reviewed, and hunks marked on their own in other files SHALL stay marked: past the bound, the entries dropped first SHALL be those of files marked whole, whose hunks fall back to the file's mark

### Requirement: Review State Can Be Cleared And Pruned
MicroIDE SHALL support clearing review state for the active branch-review target and pruning obsolete review records by repository and review-target identity using bounded retention policy.

#### Scenario: User clears active target review state
- **WHEN** the user requests clear-review-state for the active branch-review target
- **THEN** reviewed markers and notes for that target SHALL be removed without affecting unrelated targets

#### Scenario: Obsolete records are pruned
- **WHEN** persisted review records exceed configured retention bounds
- **THEN** MicroIDE SHALL prune oldest obsolete records by review-target key while preserving current target state

### Requirement: Review Markers Render From View Models
Review marker rendering SHALL consume prebuilt view-model fields. Render translation units SHALL NOT query persistence, Git state, or review services during paint. A file is reviewed when every change in it is. A reviewed file SHALL show a drawn check in its diff tab's leading slot in place of the diff glyph, and on its Changes row left of the status letter, in every section where the file has a row, in the colour of the status letter. The Changes rows SHALL show the marks of the review of the active diff tab, otherwise of the project's most recent review.

#### Scenario: A reviewed file is checked in its tab, its row and the header
- **WHEN** a branch review shows a.cpp and b.cpp and the user marks a.cpp reviewed
- **THEN** a.cpp's tab and its Outgoing row show the check, b.cpp's do not, and both files' headers read "1 of 2 files reviewed"

#### Scenario: A file with rows in two sections is checked in both
- **WHEN** a reviewed file is listed under Changed and under Outgoing
- **THEN** both rows show the check, and the row's text stays the file's name

#### Scenario: File list shows reviewed markers
- **WHEN** the branch review file list renders files with mixed review status
- **THEN** the renderer SHALL paint reviewed and unreviewed indicators from row view-model fields

#### Scenario: A review file's Changes row shows the review's tab
- **WHEN** a branch review is open and the user opens a review file's row in Changes
- **THEN** MicroIDE SHALL activate that file's review tab, or open the review's diff of the file if its tab was closed, and SHALL NOT open a second diff of the file

### Requirement: A Review Says What It Opened In One Sentence
Opening a review (of a branch, a commit, the merge conflicts or the checkpoint) SHALL post one sentence in the toast voice: "Reviewing" and the number of files open for review, newly opened or kept from the last run, with what they changed from ("Reviewing 3 files changed from main"), or the one file by name when there is one ("Reviewing src/main.cpp, changed from main"). It SHALL then add, only when not zero, the tabs it closed from the last review, the tabs it kept for their unsaved changes, and the files it did not open past its cap. With nothing to review it SHALL say so ("No differences from main", "No changes in HEAD", "No merge conflicts", "No changes since the checkpoint"). No message SHALL carry a command id.

#### Scenario: A rerun after a file stopped differing
- **WHEN** a branch review of `feature` had two files open and the user runs it again after one of them matches `feature`
- **THEN** the toast reads "Reviewing a.txt, changed from feature; closed 1 from the last review"

### Requirement: Starting A Review Replaces The Last One
Starting a review SHALL close every diff tab another review opened (any tab stamped with a review kind that is not this review's kind and refs) whose content is saved. A tab with unsaved changes SHALL stay open and be counted in the review's sentence ("kept 1 with unsaved changes"). A tab of the same kind, refs and path SHALL be reused, not reopened. Closing a review's tabs SHALL NOT lose its marks or comments: they belong to the review's target, so running the review again shows them.

#### Scenario: Branch, then checkpoint, then branch again
- **WHEN** the user marks a file reviewed in a branch review of two files, runs Review Changes Since Checkpoint (one file changed since), then runs the branch review again
- **THEN** the checkpoint review shows only its one tab and says "closed 2 from the last review", the branch review shows its two tabs again with the file still reviewed, and a branch tab with unsaved changes stays open through the next review and is counted

### Requirement: Stepping Through A Review Crosses Its Files
Next File in Review and Previous File in Review SHALL show the review's next or previous file in the review's order, activating its tab or opening it, at its first change (Previous: at its last change). Next Change on a file's last change SHALL go to the next file's first change, and Previous Change on a file's first change to the previous file's last change. Nothing SHALL wrap: at either end the step stays and the status bar says "Last change in this review", "First change in this review", "Last file in this review" or "First file in this review"; a diff no review opened says "Last change in this file" or "First change in this file". A diff that is still loading SHALL show no change fact in its header, never "No changes". When a review's diff tab becomes active while Changes is the sidebar's view, the file's row in the review's section SHALL be selected and revealed only if out of view.

#### Scenario: Next Change runs on into the next file
- **WHEN** a branch review shows a.cpp (two changes) and b.cpp (one change), and the user presses Next Change on a.cpp's second change
- **THEN** b.cpp shows with its change selected, a further Next Change stays there and the status bar says "Last change in this review", and Previous Change goes back to a.cpp's second change

#### Scenario: The Changes view follows the review's tab
- **WHEN** a review's diff tab becomes active while Changes is the sidebar's view
- **THEN** the file's row in the review's section (Outgoing for a branch or commit review) is selected, and the list scrolls only if that row is out of view; a tab that became active while another view was shown leaves the Changes selection as it was

#### Scenario: A loading diff claims no count
- **WHEN** a review's tab is still loading its diff
- **THEN** its header shows the review's kind and the file's position, and no change position or "No changes"

### Requirement: A Diff Tab Knows The Review That Opened It
A review of a branch, a commit or the changes since the checkpoint SHALL stamp every diff tab it opens or keeps with its kind (branch, commit, checkpoint) and with the review's list of files. The tab SHALL keep both across a session restart: the kind is part of the tab's session record, and the list SHALL be collected again off the shell thread from the same source the review used (the working tree against the base, the commit's changes, the working tree against the checkpoint). The header, the file position and the file navigation SHALL read the stamp; a tab's kind SHALL NOT be inferred from its refs. A review's files SHALL be ordered as the Changes tree orders a section, folders before files and each level in byte order, through the one comparator both use; the review SHALL open its tabs in that order.

#### Scenario: A branch review's files in tree order
- **WHEN** the branch changes `README.md`, `src/b.cpp` and `src/a.cpp` and the user runs Review Branch against `main`
- **THEN** the review opens `src/a.cpp`, `src/b.cpp`, `README.md` in that order, every tab lists those three files in that order, and after a restart the restored tabs still say "Branch review" and list the same files

### Requirement: A Review's Header Names The Review
A diff tab's header SHALL be one line of facts, kept whole from the most important: the kind of review and its refs ("Branch review · main → Working tree", "Commit review · a1b2c3d", "Checkpoint review · checkpoint → Working tree", the working side named as the pane title names it), the file's position in the review ("File 2 of 4", when the review has more than one file), the change's position ("Change 1 of 3"), then the review counts in the same "N of M" form ("0 of 3 files reviewed", "0 of 1 file reviewed") and the file's facts (binary, rename, mode, line endings). The header SHALL NOT repeat the file's name: the tab and the path line above it already show it. A fact that does not fit SHALL be left out, never cut, and the review's kind SHALL be drawn as the primary text. A diff that no review opened SHALL name its lens: "Working tree · staged", "· unstaged" or "· staged and unstaged" ("combined" SHALL NOT appear).

#### Scenario: A branch review's header, wide and narrow
- **WHEN** the first change of the first of four files of a branch review of `main` is selected, nothing reviewed yet
- **THEN** the header reads "Branch review · main → Working tree · File 1 of 4 · Change 1 of 1 · 0 of 4 files reviewed", and in a pane too narrow for all of it the reviewed count, then the change, then the file position are left out whole, the kind and range last

### Requirement: The Review Commands Are One Group With One Name Each
The Git menu SHALL offer the reviews as one group: Review Branch, Review Commit…, Review Changes Since Checkpoint and Mark Review Checkpoint, followed by Copy Review Comments and Send Review Comments to Terminal. The command palette SHALL list each under the same name with the "Git: " prefix every Git command carries, and SHALL list one entry per command: the commit picker is the palette's way to review a commit, and `review-commit [commit]` stays a typed and control command without a palette entry of its own. Marking the checkpoint SHALL say "Review checkpoint marked: Review Changes Since Checkpoint shows what changes from here", and a checkpoint review with none marked SHALL say "No checkpoint marked yet (Mark Review Checkpoint marks one)".

#### Scenario: The Git menu's review group
- **WHEN** the user opens the Git menu
- **THEN** it shows Review Branch, Review Commit…, Review Changes Since Checkpoint and Mark Review Checkpoint together, and marking the checkpoint says "Review checkpoint marked: Review Changes Since Checkpoint shows what changes from here"
