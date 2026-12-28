# Changelog

All notable changes to microide are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project aims to follow semantic versioning. microide is a stable, actively developed
project (see [README](README.md)); versions track meaningful shipped work.

## [Unreleased]

### Android

- **A companion app for the phone (Android 13 or later).** You build and sign it
  yourself: `dev-docs/platform/android-install.md`. It connects over SSH with keys
  that stay in the phone's keystore, directly or through a jump host.
  - **Terminals:** open, start and end the terminals of a host, the same ones the
    desktop shows, and pick them up again after a lost connection.
  - **Notes:** read, edit, move, delete and restore them offline, add pictures, share
    text into them, and sync them through the computer your desktops sync with.
  - **Reminders:** set, change and remove them. They ring with the app closed and
    offline, with Snooze 15 min and Open Note.

### Added

- **Undo right after deleting a note or a folder.** The notification of a
  delete in Notes offers Undo, which moves the note back from the trash with
  its attachments and its reminder, or the folder with everything in it. With
  notes sync on, a delete that already reached the other machines comes back
  there too as the same note. The offer lasts as long as the notification, or
  until the next delete; older deletions are in the desktop trash.

### Changed

- **One `+` button in Notes for notes and folders.** It opens a menu with New
  Note and New Folder and replaces the `⋯` button that held only New Folder.
  Both create at the top level, whatever is selected: with only folders in the
  list there was no way to make another one beside them. A right click on the
  empty area offers the same; a folder's own menu still creates inside it.
  `notes-new` and `notes-new-folder` take a folder, `/` for the top level.
- **What notes sync needs from you is listed under its status line.** Held
  removals, refused saves, conflict copies and the rest are rows of the Notes
  place, with their actions in the context menu, and stay until they are solved.
  One notice replaces the separate ones; with several problems it counts them and
  its `Show`, or `notes-sync-problems`, opens the rows.
- **The first sync of many notes no longer waits for the hub once per note.** Up
  to 64 notes, or 1 MiB, are sent together; each is still checked and answered on
  its own. New files in a remote project go the same way.
- **Note History keeps your own saves too, by age.** Saving a note keeps the text
  it replaces, at most once every 10 minutes (`notes.history_interval_minutes`),
  with sync on or off; sync keeps every text it replaces. Versions stay 90 days
  (`notes.history_days`) instead of the last 16, and older ones are removed at
  the next start.

### Fixed

- **A tracked file under a skipped directory follows the host however many
  there are.** The host server polled the members of directories its watch
  skips (a tracked `build/` or `node_modules/`), 4,096 paths at most, and said
  nothing about the rest: an edit to a file past the cut reached the client
  only at the next full listing. The watch now follows those members by events
  and the poll is gone, so there is no cut and no timer.
- **Overwriting a file by a move or a create replaces it in one step on every
  filesystem.** Where neither hard links nor an atomic exchange exist (some
  network and FUSE mounts), the old file was moved aside first, and a crash
  between the two steps left the name missing. The old file is now copied
  aside and the new one renamed over it.
- **Two windows on one notes folder ring a reminder once.** Both showed the
  toast and the desktop notification. The window that rings is now the one that
  marked the reminder as rung on disk; the other shows the attention dot.
- **A very large note syncs again.** Since sync began keeping the text it
  replaces, a note over 512 MiB was never updated from the hub and was reported
  as "cannot read it": the version was read as editor text, which has that
  limit. The version is now a copy of the note's bytes, of any size or encoding.
- **Note History keeps the text a sync replaces again.** Once a sync had replaced
  a reminder or a picture, or had to merge a note, a file of the sync took the
  name of the folder the versions are kept in, and no earlier version of any note
  was kept on that machine from then on.

- Typing or moving with many carets on one very long line no longer freezes the window when the
  line holds a tab or a letter outside ASCII; the whole line was measured again for every caret.

- The line that says a terminal program exited is always plain text.

- Resizing the terminal while a full-screen program runs no longer moves the
  prompt into older output.

- Erased text in the terminal leaves no underline or strikethrough.

- Coloured status lines in the terminal reach the right edge.

- Scrolling back in a pager that keeps the main screen (`less -X`) moves the
  text down instead of overwriting the top line.

- The highlighted bracket pair follows a change of language and highlighting
  that arrives late.

- Collapsed folds stay on their function after edits in several places, and
  deleting a collapsed function no longer collapses the one above it.

- In a wrapped line, moving down after typing keeps the column of the caret.

- When a debugger fails to start, the message says why.

- The last output of a debugged program is shown, and a normal end is not
  reported as an unexpected exit, when the debugger exits right after it.

- A plugin surface anchored inside a collapsed fold no longer leaves an empty
  gap.

- A collapsed fold of more than 8192 lines stays collapsed when a visible line
  changes.

- A plugin that offers several commands for a language server needs each of
  them, and not `sh`, in its list of allowed programs.

- The selected breakpoint in the debugger stays selected when rows are added or
  removed above it, and when its line moves or its file is renamed.

- The exception breakpoints a debugger turns on by default are on, also after a
  session with a debugger that has none.

- Python debugging with debugpy starts; the session waited forever for an
  adapter that waited for the launch request.

- A snippet with a brace in the default of a variable keeps its text after that
  variable.

- A regex match that includes the line break is marked on empty lines and with
  soft wrap on.

- Tab over a selection inserts the spaces up to the next tab stop from where the
  selection starts, whichever end holds the caret.

- With soft wrap on, up and down keep the column of the caret after the pane
  changed its width.

- Formatting a file keeps the caret at the start of a selection made upwards.

- Moving, copying, joining, indenting, commenting and sorting lines keeps the
  same text selected at every caret, with the caret at the end it was on.

- Moving a line up or down past a collapsed fold passes the whole fold; the line
  used to land inside it, out of sight.

- In the merge view of a rebase or cherry-pick, the side with the commit being
  applied is no longer labelled "upstream".

- Highlights of the symbol under the caret come back as soon as the setting is
  turned on again, and none appear while it is off.

- The selected variable in the debugger stays selected when the values above it
  are loaded.

- Expanding a row in a plugin's sidebar keeps the list on screen and the row
  selected; the list went blank until the plugin answered and the first row was
  selected.

- Parameter hints highlight the right signature when an earlier plugin had none
  to show.

- Refreshing the project's files, or changing which ones are excluded, takes
  effect while a build or another program keeps writing files; the scan was
  thrown away and started again without end, with one core busy.

- The status bar no longer shows a language server at work for ever, or stops
  showing it too early, when a project is switched before an answer arrives.

- The git panel says so when git cannot compare the branch with its base,
  instead of showing that nothing is outgoing.

- The dividers of the merge view start below its toolbar. They were drawn through the toolbar's
  text, and pressing a button where one passed resized the columns instead.
- Typing in a merge result that reaches 1,000 (or 10,000) lines no longer leaves the rows above
  drawn at their old place: the line-number columns get wider then, and every row is repainted.
- The file finder keeps the selected row on its file when files are created or
  deleted while it is open; it went back to the first row.

- A watch opened in the debugger stays open when the program stops again.

- A plugin command with more than 4096 arguments is refused instead of running
  without the last ones.

- Changing the tab size no longer moves a scrolled view with soft wrap to other
  lines.

- A closing brace typed with several carets dedents each of their lines, as it
  does with one caret.

- Enter between a pair of quotes adds one line instead of an indented block.

- Language servers are told only of the kinds of file change each of their
  watchers asks for.

- Requests to a language server that is being stopped are always answered, and
  an answer that stops another server no longer corrupts the list of stopped
  ones.

- Switching a plugin on or off also changes the language servers and debug
  adapters of the other open projects, when they are shown again.

- Language servers that ask for the text of a saved file receive it.

- A language server that runs several tasks at once is shown as ready only when
  the last one has ended.

- With two debug sessions, a breakpoint that one of them placed is no longer
  shown as unverified because the other has no such code.

- When Git cannot list the files of a review, its diff says so instead of
  looking like a review of one file.

- When a debug adapter refuses to restart a stopped program, its stack is shown
  again instead of a program that seems to run.

- Continue in a program whose threads the debug adapter cannot list leaves it
  shown as stopped, instead of as running for good.

- When a debug adapter takes more than six seconds to answer Continue or a step,
  the program is no longer shown as stopped at the old line.

- Breakpoints restored from a record that names a line or a file twice no longer
  double up or go missing.

- **Sync replaces a note only when its text is kept in Note History.** Where the
  version could not be written, the note was replaced all the same and nothing
  said so; now it stays, a row counts the notes that wait, and a merge keeps a
  conflict copy instead. The phone's sync status counts them too.
- **Every note that sync cannot move to the trash is told**, not only the first
  one: after that was dismissed, later failures stayed silent until the notes
  were linked again.
- **Renaming or moving a note loses none of its versions.** Where the new name had
  versions of its own, one of two replaced in the same instant was deleted, and so
  was a version that could not be moved.
- **Replacing a note with an earlier version cannot overwrite what sync brings in
  at that moment.** The replace is refused and says so.

- A plugin hook can edit an open file other than the active one, as documented.

- `ctx.editor.apply_edits` refuses a list with an unusable edit instead of
  applying the rest of it.

- A merge notices when another program writes its result file, also when the
  file did not exist before.

- A completion that deletes text no longer inserts its label instead.

- A language server's rename, quick fix or edit applies whole or not at all: a
  very large one is no longer cut short, and one with a part that cannot be
  applied changes nothing.

- Undo and redo while a save is being written no longer leave the saved file
  marked as unsaved.

- A language server that asks which folders are open is told the project's
  folder; the editor said it could be asked and then answered with an error.

- Semantic highlighting from a language server that sends only the token types
  the editor lists, such as gopls: the list was empty, so nothing was sent.

- When a language server crashes, whatever was waiting for its answer is told at
  once. The status bar could stay on "LSP: Working..." for half a minute.

- A plugin status item added with `progress = -1` shows no progress bar, as the
  plugin guide says and as `ctx.status.update` already did; it showed an empty
  one.

- Quick fixes from a language server that looks them up by the error's code
  (TypeScript's does): the request now returns each diagnostic with the code,
  source and data the server sent. They were dropped, so the server had nothing
  to look up.

- **A language server that cannot run is not started over and over.** One that is
  missing or crashes was started again on almost every frame; now it gets five
  starts in three minutes.

- **"Show more" in the variables also stops when a debugger answers with the same
  full page again.**

- **A completion of several lines is indented like the line it is accepted on**,
  unless the language server says it indented the text itself.

- **Plugins use your settings from the start.** The path set for clangd, the
  TypeScript and .NET servers or Prettier was ignored until plugins were
  reloaded.

- **Code lenses move with their line** when the editor scrolls sideways.

- **Language servers are told of edits in whole characters**; a change from é to
  è could be sent as half of one.

- **A syntax file whose rules contain themselves no longer crashes the app**; it
  is refused with a message.

- **Code lenses and other plugin marks on one line keep the plugin's order.**

- **Alt+click keeps the selections of all carets**, and Shift+click over another
  caret makes one selection.

- **Combining accents are drawn on the last visible letter**, and lines of
  stacked marks fill the row.

- **Breakpoints follow a file or folder that is renamed**, with their
  conditions.

- **No language server starts while they are switched off**, not even one a
  plugin asks to start early.

- **Switching semantic colours, inlay hints or code lenses on or off reaches
  every open file and project**, not only the file being edited.

- **Language servers start again when they are switched back on**; it took a
  plugin reload or a restart.

- **Semantic colours, inlay hints and code lenses appear in the files open at
  startup** and after a language server restarts, without an edit.

- **Snippets of several lines are indented like the line they start on.**

- **Line commands keep a closed fold whole** when the selection ends on it; its
  hidden lines were left behind.

- **Plugins hear of every restored file, once its text is there.** Some were
  never announced, others before they were read.

- **"Show more" in the variables stops** with a debugger that always answers with
  the whole list; it kept adding the same values.

- **Hovering a word while debugging never runs it as a debugger command** in
  adapters that have no hover support of their own.

- **Debug sessions of two projects no longer share a number**, which is what
  their debug consoles are found by.

- **A file with a very long name can be deleted.** With a name over 245 bytes
  the move to the trash was refused. It now has a shorter name there, and comes
  back under its own.

- Plugins that were loaded while you worked in another project hear of the files
  already open in a project when you return to it, once.

- **A plugin cannot wait for tools without end.** One call has two minutes for
  all the tools it runs; each tool had two minutes of its own.

- **Plugins keep working after switching back to an open project.** Their
  commands, sidebars and hooks were dead there until the plugins were reloaded.

- **Two projects on one host no longer rescan its ports on every change.** Each
  file that changed in either of them asked the host again which ports it listens
  on. Each connection now asks once.
- **A project that chose the default tab size, indent, font size or wrap keeps
  it** after a restart, instead of taking the user's own value.
- **A file dialog that fails says so** instead of doing nothing.
- **Quitting asks before it drops an edit the session cannot keep.** Unsaved text
  comes back at the next start, but a file over 64 MB is left out of what is
  stored, and a full disk stores nothing: both were lost without a question.
- **Completions keep the server's order.** A list where only some items carry a
  sort key came out in an arbitrary order.
- **Language servers of a remote project keep running.** They were told to watch
  a process of this computer; a server that did, such as Pyright, exited when it
  did not find it on the host.
- **Fixes that run a language server command work.** The command was looked up
  among microide's own commands, and left out when the fix also had an edit.
- **A fix changes the files that are not open too.** Its edits to them were
  silently left out.
- **A fix that only creates, renames or deletes a file works.** It was listed
  and did nothing.
- **Removing a language server gives its languages back.** A server that had
  handled the language before was not used again.
- **A language server restarts when its sandbox changes.** It kept running with
  the limits it was started with.
- **A busy language server catches up with your edits.** An edit its full queue
  refused was never sent again, and its answers were about older text.
- **Late semantic colours are not drawn on edited text.** An answer that arrived
  after an edit coloured the wrong characters until the next save.
- **A rename or fix is applied once.** A language server that sends its edit in
  both of the protocol's forms had it applied twice.
- **A language server gets the nested settings it asks for.** Asked for a
  section like `python.analysis`, microide answered that there was none.
- **Every selection is highlighted.** With several carets, or a box selection,
  only the main one's selection was visible.
- **A syntax plugin can match a backslash before `<` or `>`.** The pair was read
  as a word boundary.
- **Wrong colours do not outlive a tab switch.** Leaving a tab while its colours
  were being worked out lost the answer, and nothing asked again.
- **Colours stay right after a jump into a long file.** Lines inside a long
  comment or string could keep the colours guessed before the file was read.
- **Turning plugins off and on quickly is safe.** The list of disabled plugins
  could change while the plugins were being loaded, which could crash.
- **A disabled plugin leaves nothing on screen.** Its decorations, code lenses,
  previews and ghost text stayed until the project was closed.
- **A pause is not repeated later.** Pausing a program that stopped at a
  breakpoint at the same moment paused it again after Continue.
- **Two variables holding one object both open.** The second stayed on
  "loading…" and its values appeared under the first, as Python's debugger
  reports them.
- **Expand Selection takes a whole word with accents.** In `cafés` it stopped at
  the accented letter.
- **Toggle Block Comment keeps two selections on one line.** The second one ended
  up on the wrong characters, so typing over the words damaged the markers.
- **A completion that is no valid snippet is inserted as it is.** Accepting one
  like `$1000000` deleted the word you had typed and inserted nothing.
- **A plugin that waits for a slow tool is not stopped for it.** A tool that ran
  longer than 750 ms used up the time limit of the plugin's own code.
- **An underline across an inlay hint reaches its end.** It was as short as if
  the hint were not there.
- **A plugin's syntax is used for extensions microide knows.** The built-in
  language of `.ts` or `.m` always won.
- **Turning line numbers off hides them.** The gutter got narrower, but the
  numbers were still drawn in it.
- **A breakpoint stays with its line when you press Enter in front of it.** It
  stayed behind on the new empty line.
- **Restart restarts the session you are looking at.** With several sessions it
  could replace it with the program that was started last.
- **A watched value asks only for the children it has.** The number the adapter
  gave was dropped, and a page of 200 was asked for every time.
- **A variable set to a new value shows its new children.** After an empty list
  was set to a full one it could not be expanded.
- **A breakpoint change reaches every debug session.** Only the active one heard
  of it, and the others stopped at the old places.
- **A second Stop ends a program that ignores the first.** Every Stop asked it
  politely again.
- **A debug session that cannot start leaves the current one in view.** Another
  session became the active one.
- **Every thread shows as running after Continue.** With a debug adapter that
  does not say which threads resumed, the others still looked stopped.
- **Breakpoints look unverified again when the program ends.** After Stop they
  did; after a program that ran to its end they kept the adapter's answers.
- **Pasted text is inserted as it is.** Pasting a single bracket or quote added
  its partner, and pasting a line break added indentation. The same goes for an
  accepted ghost text, an inserted note, and a middle-click paste.
- **Up and Down keep the caret's column after Replace All.** With tabs or wide
  characters on the line the caret jumped to another column, also at the other
  carets after deleting a selection.
- **A read-only view cannot be edited with several carets.** Typing, deleting,
  deleting lines and Replace All changed its text.
- **Undoing past a save marks the file as unsaved.** A save in the middle of a
  larger step was forgotten, and the undone file looked saved.
- **A merge result of one line can be saved.** When the file had no line
  break, saving could be refused because its line endings "differ".
- **Highlighting is right in both panes of a split file.** After an edit in one
  pane, an edit further down in the other kept colours from before the first.
- **Deleting lines at several carets keeps the caret in its place.** It moved
  down by the number of lines deleted above it.
- **Home and End drop the selection in a text field.** When the caret already
  was at that end, the text stayed selected and the next key replaced it.

- **A value can be edited in the debugger's Watch section.** The box opened but
  took no typing. A click in the box, in Watch or Variables, now places the caret
  instead of starting over.
- **Search results mark the right text on lines with accents.** The highlight sat
  too far right when a line had letters such as "é" before the match.

- **Editing a setting works like any other text box.** A value longer than its
  box follows the caret, a click in the box places the caret instead of throwing
  away what you typed, and selected text is highlighted. The filters of Settings
  and Keyboard Shortcuts highlight their selection too, and a click in the
  Settings filter places its caret.

- **Hovering works below a fold, on wrapped lines and beside inlay hints.** The
  hover text, problems, debug values and code lenses belonged to another line
  there. Hovering a file in the pane without the focus asks its language server.

- **A click in an edited file lands where you click.** It was still moved by the
  inlay hints that disappear while the file has unsaved changes, and suggestions
  now open at the caret on a line with hints.

- **A merge scrolls to the end of the longest side.** It stopped at the end of
  the result, so what the other side added below could not be seen.

- **A merge's sides show tabs at the tab width.** They drew a tab as one column,
  so tab-indented code did not line up with the result and wrapped in the wrong
  places.

- **The highlighted occurrences of a word follow a fold and the caret.** After
  folding a block, words that came into view were not highlighted.

- **A very long commit message no longer costs the project its settings.** A
  message with a first line over 8 KB, or over 1 MB in all, was saved and then
  refused at the next start, together with the project's settings and review
  notes.

- **Mail addresses and folders are followed in the Markdown reading view.** A
  click on `<me@example.com>` said the file was not found, and a link to a folder
  was refused as a program.

- **Opening a place in a large file goes there.** A search result, a problem, a
  test, a stack frame, a definition or a link opened while its file was still
  loading left the caret at the top. When the file could not be opened, the
  caret moved in the file that was in front instead.

- **"Save" on closing a tab keeps what is typed while the file is written.** The
  tab closed when the write ended, with the newer text in it.

- **Closing a project asks about unsaved text in every pane.** With the editor
  split, only the tabs of the focused pane counted.

- **A right click acts on the pane under the pointer.** On the line numbers of a
  pane without the focus it opened the menu of the other pane's line, a
  comparison beside a focused file got the file's menu, and a file beside a
  focused comparison got none.

- **Return accepts a completion while the list is being refreshed.** For a
  moment the list on screen was empty underneath, and the key did nothing.

- **A diff stays the same tab when it is refreshed.** Each refresh, such as after
  a commit, moved it to the end of the recent tabs, and a save still waiting for
  the formatter was dropped.

- **The language server always knows the file in front.** A tab that came to the
  front because another one was closed or moved could show no problems until it
  was edited, and a large file that was still loading was sent as an empty one.

- **A rename or fix from the language server changes a file open in a diff once.**
  It changed the text in the diff and also wrote the file under it.

- **Replace All in the project search keeps your place in open files.** The caret,
  folds and breakpoints of an open file were lost, and the language server kept
  the old text. A file with unsaved text in a diff is now replaced there, as in
  an editor tab; it was written on disk under the unsaved text.

- **A changed plugin syntax is shown in every pane**, not only the focused one.

- **Cancel in "Commit With Warnings" cancels.** It committed anyway. Cancel in
  "Open Folder on Host" opened the folder.

- **Amending a commit that has warnings works.** After "Commit Anyway" the
  question whether to amend closed by itself, and nothing was amended.

- **Replace All in a file replaces exactly what is highlighted.** With "Regex" and
  "Whole Word" both on it also changed parts of longer words. In a file with more
  than 100,000 matches, "Match Case", "Whole Word" and "Find in Selection" left
  the rest unreplaced, and typing on in the search field missed matches.

- **A merge opened from a conflicted file keeps its final newline.** The result
  dropped the newline at the end of the file.

- **A conflict in a file with Windows line endings opens unresolved.** The merge
  editor took it for one already resolved with both sides.

- **The search panel keeps what you typed when you click another field.** A
  replacement was lost by a click on the search field or by Find in Files.

- **Text fields take the mouse everywhere.** With the find bar open, a click on
  the notes filter or the commit message did not move the keyboard there, and
  the shortcuts filter neither took it from the sidebar nor let a drag select.
  A press on the edge of a window button no longer drags the window.

- **A menu is as wide as its own entries need.** It could keep the width of the
  menu shown before it.

- **In a narrow window the sidebar takes its own clicks and scrolling.** They went
  to the Settings, Keyboard Shortcuts or Markdown tab it floats over.

- **A code lens runs for its own file.** Clicked in a pane without the focus, its
  command ran for the file in the other pane.

- **A link in the terminal is clickable over its whole width.** The area was half
  a character too far to the left.

- **"Scrollback lines" applies to the terminals of every open project**, not only
  the one in front.

- **Only the left mouse button presses the buttons of the unsaved-changes
  question.** A right click on Discard discarded.

- **Files closed with their pane can be reopened** like any other closed file.

- **Deleting a folder closes only the tabs of files in it.** With more than one
  of its files open it could close a tab beside them.

- **A file renamed while it loads opens under its new name.**

- **A completion, code action or parameter hint answer that comes late** no
  longer opens a list that was closed, or replaces another one opened meanwhile.

- **Back, Forward and Next Problem return to the exact character.** On a line
  with accents or other wide characters before the caret they landed too far to
  the right, and a `reveal` into a large file still loading landed too far left.

- **Staging one line keeps it in its place.** A new line staged by itself next
  to an already staged one could land above it in the index.

- **Git messages say what happened.** Switching to a branch level with its
  upstream, or popping a stash on one, said "Already up to date". Creating a
  branch that exists now says so. On a desktop in another language git's
  answers are understood too, and the check for conflict markers before a
  commit works with `color.ui=always` or an external diff tool.

- **Reviewing a branch or commit that git cannot read**, such as a mistyped
  name, says so and leaves the open review alone. It said that nothing had
  changed and closed the review's tabs.

- **Find in the terminal keeps its place.** The selected match stays on its line
  while old lines scroll out of the history. Matches of the old lines are gone
  after a full-screen program opens or the terminal is reset or restarted.

- **A breakpoint in a `--control-spec` file is set as the file says**, also when
  the project already has one there. A function breakpoint saved as disabled was
  turned on by a spec that disables it.

- **Terminal sequences with an unknown private prefix are ignored** instead of
  being run as the ordinary sequence.

- **A commit message kept from the last session is no longer lost** when a setting
  or a review mark is saved before the commit form is opened.

- **Text typed into a merge result survives a restart** when one of the files the
  merge was opened from is gone. It comes back as an unsaved file.

- **Renaming a package with a language server** that renames its folder no longer
  drops the edits to the files in it, and a rename that could not change or save
  every file says so.

- **The git view and the branch name stay after a project opens.** The refresh
  that fills the file tree's git marks right after the first frame emptied them.

- **A commit in one project while another project's still runs** no longer leaves
  the first one shown as running for good. Closing and opening the commit form
  does not allow a second commit beside a running one, and a message typed while
  a commit runs is kept.

- **A commit asked for while git's status was still being read** is made in the
  project it was asked in. Switching project meanwhile could commit the draft
  open in the other project, and closing the commit form did not call it off.

- **Switching project while git's status is being read** no longer shows the
  project you left as the new one's status for a moment.

- **Removing a remote project's mirror while a push, pull or search still runs
  on its host** no longer risks a crash.

- **An include or exclude box that ends in `\` keeps its last entry.**

- **`.editorconfig` and `.gitignore` files that start with a byte-order mark**,
  as Visual Studio writes them, are read from their first line. Settings under
  an `.editorconfig` section microide cannot use no longer apply to the section
  above it.

- **Older lines of a host terminal load again after a lost connection.** If the
  link dropped while they were loading, the terminal took that for the end of
  its history. Lines that arrive while a typed key is still underlined no
  longer leave that key in the wrong row, and a very fast answer no longer
  shows a typed letter twice.

- **A long image or copy no longer spills onto the terminal.** Escape strings
  over 16 KB used to print their remainder as text; they are now skipped to
  their end. Escapes the terminal does not know no longer leave a stray letter.

- **A review note on added lines stays on them.** When those lines were edited,
  the note moved to the first added block of the file or came loose.
- **A review note is still shown when the last change of its file is gone.** It
  is listed as detached instead of disappearing.
- **Unmarking one change in a review keeps the others marked.** In a very large
  review it could unmark other changes of the same file.
- **A change unmarked in a review stays unmarked.** It came back as reviewed when
  an identical change of the file had been marked and then reverted.
- **Undo restores an edit made at several carets inside a larger step.** Accepting
  a suggestion with several carets and then undoing it restored only the first
  one, and deletions that met other edits of the same step could come back in
  the wrong place.

- **A save no longer replaces a change that arrived while it was being
  written.** In a remote project, a change made on the host could reach your
  copy just after a save had checked the file and before it was written. The
  save then replaced it, on the host too, without a word. It is now refused,
  with the "changed on disk" banner, and your text stays in the editor. A
  replace across the project and a restored note version leave such a file
  alone too, and say so.
- **A settings file that cannot be read is no longer replaced by defaults.**
  microide used to start with defaults and then save them over the file, so
  every setting was lost. The same happened to a project's settings, tabs and
  unsaved text, breakpoints, and the lists of open and recent projects. A file
  that could not be read, or that a newer version wrote, is now left alone and
  you are told which one and why; a damaged file is kept beside the original
  under a dated name, and the copy from the save before is used when there is
  one.

- **A remote project or your notes no longer read as synced while files the
  host deleted are still being removed here.** After a large delete on the
  host, such as a branch switch, the status said it was done while thousands
  of files were still going.

- **Saving a file keeps who may read it.** While a private file was being
  saved, its new text could be read by other users of the computer for a
  moment. A file shared through a group lost that group when someone other
  than its owner saved it, on this computer; on a remote host it lost it on
  every save. A private note moved to a folder where its attachments had to be
  renamed became readable by others.

- **microide shows its own font when it starts in a project with an `assets`
  folder.** It took that folder for its own.

- **Moving or trashing a folder to another disk can no longer lose files.** When
  part of the original could not be deleted, the copy was deleted as well.
- **A program's last output is kept.** What a debug adapter or language server
  said just before it exited could be dropped.
- **Language servers and other programs on a host survive a lost connection
  better.** What was typed or sent during the outage now arrives before what
  came after it, an input that ended during it ends on the host too, and a
  program is not mistaken for another one after the host's server restarted.
  A connection with very many requests waiting no longer freezes.

- **A remote project no longer misses changes on the host.** An edit to a
  tracked file inside an ignored folder was lost when a commit followed at once,
  or while other files kept changing; and one failed listing by git lost every
  change it was about.

- **A remote project says "synced" only when every file has arrived.** When the
  connection broke during a sync, the next one could leave a file to the
  download that had just failed, and nobody fetched it.

- **An open file is followed again after its folders are made anew**, as a
  branch switch does; sometimes changes to it went unnoticed.

- **A remote project no longer says it is syncing for ever** after a large file
  was opened, or deleted on the host, before the sync had come to it.

- **Opening a file from the host that takes more than a minute to arrive** no
  longer risks a crash.

- **A program on a host gets all of its input.** When a language server,
  formatter or other tool on the host did not read for a second, or answered
  while it was still reading, the rest of what microide sent it was dropped
  without a word, and typing in that host's terminals stopped meanwhile. A
  slow connection could also miss the last output of a program that had ended.

- **A host terminal that the host refuses at once says so and starts again on
  Enter.** Rarely, it looked like a running terminal that took no typing.

- **A relative path in an `XDG_*` variable is ignored**, as the standard asks,
  instead of being read from whatever folder microide was started in.

## [3.1.0] - 2026-12-16

Four built-in themes, with Soft Dark the new default, and themes you write
yourself as files; a branch review you can step through file by file and mark,
with comments on lines; notes, with a reading view for Markdown, findable from
Quick Open; and a rail badge that no longer covers its icon.

### Added

- **`--control=socket` starts the control channel for a driver that uses the
  socket alone.** Like `--control` it does not depend on the `control.enabled`
  setting and runs until the app exits, but it mirrors nothing to stdout.
- **Note reminders.** Right-click a note to be reminded about it in 15
  minutes, in an hour, tomorrow at 9:00, or at a time you type (`14:30`,
  `tomorrow 9am`, `2h`, `2026-12-24 9:00`, `every weekday 9:00`) with a live
  preview; `notes-remind [when]` and `notes-remind-clear` do the same from the
  command line. A pending reminder shows a clock and its time on the note's
  row. When it is due you get a desktop notification with the note's first
  line and a toast with `Open Note` and `Snooze 15 min`, and the row and the
  Notes rail item stay marked until you open the note. A reminder due while
  microide was closed rings once at the next start, saying when it was due.
- **Notes folders.** The Notes place is one tree of folders you own, the same
  in every project: nest folders to any depth, keep notes at the root, and
  create, rename, move (`Move to Folder…`, `notes-move`) and delete notes and
  folders; deleting a folder that holds notes asks first. A collapsed folder
  is never read, and which folders are expanded is kept per project. The
  filter and Go to Note search every folder. Moving a note takes the
  attachments only it uses and copies shared ones. Deleting a note or a
  folder first writes any unsaved edits of the notes being deleted, so the
  copy in the trash holds what their tabs showed.

- **Notes sync.** Set `notes.sync_host` to `[user@]host[:port]` and your
  notes stay in step with that host's own notes folder, over the ssh
  connection remote projects use. A save is pushed 5 seconds later, or at once
  when the window loses focus; quitting waits at most 2 seconds and sends the
  rest next time. The Notes place shows `Synced with <host> · 14:02` (when the
  last sync settled), `Syncing…` or `Offline · N changes waiting`; click it or run `notes-sync` to sync now.
  `Notes Waiting to Sync…` (`notes-sync-waiting`) names each waiting change and opens its note.
  One window syncs a notes folder at a time: a second window on the same
  notes reads `Offline · Another microide window syncs these notes.`, keeps
  its notes usable, and takes over when the first one closes.
  A note the hub refuses to save (its folder there is read-only, the disk is
  full) is not left waiting: the line adds `1 save refused`, and a notice
  names the note and why, with `Retry` and `Replace on Host`, as for a remote
  project's file. A note the hub cannot read is named in a notice until a sync
  can read it.
  Edits to different lines on two machines merge; an edit to the same line
  keeps your text as a conflict copy beside the hub's and tells you. A note
  deleted on one machine goes to the other machines' trash, and a removal of
  20 or more notes at once (over a quarter of them) asks before it applies.
  The hub's notes are its own Notes place, and a program on the hub that
  writes a note reaches every machine. Reminders travel with their notes: one
  set at work rings at home, and one seen or snoozed on one machine is closed
  on the others after their next sync; a machine that was off when it rang
  rings it at start only if the first sync finds it still unseen. Where two
  machines changed a reminder before they synced, the user's change beats a
  ring, and otherwise the later change wins.
- **Note History.** `Note History…` (`notes-history`) lists the last 16
  versions sync replaced in the active note and opens one, read-only, beside
  the note as it is now. A note's versions follow it when it, or its folder,
  is renamed or moved in the Notes place. The comparison offers
  `Restore as a Copy` (`plan (restored).md` beside the note) and
  `Replace With This Version`, which first keeps the note's current text as a
  version, so a replace can itself be undone.

- **Notes.** A Notes place on the rail keeps Markdown notes for each project
  and General ones for none, outside every repository, under
  `~/.local/share/microide/notes/` (`general/` and
  `projects/<project-name>-<hash>/`; a moved project's notes are moved by
  hand). A note saves itself after you stop typing, exactly as typed, and is
  never unsaved work: closing it, switching projects or quitting writes it
  without a prompt, and only a failed write shows its dot. `Ctrl+Shift+B`
  opens the project's quick note from anywhere, a terminal included. Paste an
  image or drop a file onto a note to attach it; deleting a note trashes it
  and the attachments only it linked to. One filter searches names and
  contents, unsaved edits included, and while it has text it also lists the
  matches in every other project's notes. Notes need an open project.
- **Go to Note.** Type `!` in Quick Open (`Ctrl+P`), or run Go to Note…, to
  find a note by name and content, the way the Notes filter does: this
  project's notes first, then General, then other projects'.
- **A reading view for Markdown.** `Ctrl+K V` (Toggle Reading View) opens a
  read-only rendered view of a Markdown file in the group beside it, and
  closes it again; a note, a project file and a remote project's file all
  have one. It shows the buffer as you type, unsaved text included, and
  follows the source's scroll, one way. It draws headings, emphasis, code
  with the editor's colours, lists and tasks, quotes, tables, rules, links
  and images; raw HTML, math, diagrams and footnotes stay text. Local images
  are drawn fitted to the column; web images, and a remote project's images,
  stay links: the view never fetches. A web link opens in the browser, a
  heading link scrolls the view, a Markdown or source file opens as a tab
  (`[parser](src/Parse.cpp:42)` at its line, from a note into its project),
  and an attachment opens in the desktop's program; a link out of the
  project, the notes or the document's folder is refused with a message.
  Hovering a link shows where it goes in the status bar. The view is
  restored with the session and costs nothing while it is not on screen.
  Not in it: selecting or copying text, find, keyboard link navigation,
  scrolling the source from the view, a proportional font, export.

### Changed

- **Notes layout.** The notes folder is one tree of folders the user owns.
  Nothing is converted: `general/` and `projects/<project-name>-<hash>/` from
  an earlier build are listed as folders named `general` and `projects`, and
  are never moved or rewritten. The `Other projects` filter section is gone,
  since every folder is searched, and the quick note `notes` lives at the root.
- **Remote protocol 9.** A host's server can now also serve that host's own
  notes folder, by name, and lists a file it cannot read as unreadable
  instead of leaving it out, so a mirror keeps its copy. A terminal names the
  project it belongs to when it starts, and every client that attaches is told
  how much output it may hold unacknowledged. Client and server
  ship together: the first connection after upgrading restarts the host's
  server, which ends the terminals running on it.

- **A review is something you step through.** A branch review, a review since
  a checkpoint and a commit review each name themselves in their diff header,
  and starting one closes the last review's tabs. Next and Previous File in
  Review (`Shift+Alt+]`, `Shift+Alt+[`) move between its files, Next Change
  runs on into the next file, and at either end the status bar says so
  instead of wrapping. A reviewed file shows a check on its tab and its
  Changes rows. Add Review Comment (`Ctrl+K C`) comments on the caret's line
  or the selected lines of a change, and a comment is sent to the clipboard
  or a terminal once: editing it makes it unsent again.
- **Soft Dark is the default theme.** With no theme saved, microide now
  starts in Soft Dark instead of Dark, and the old name `default` and the old
  dark schemes map to it. Dark is still there under its name: a theme saved as
  `dark` stays Dark. A saved theme whose file is gone falls back to Soft Dark.
  The picker lists Soft Dark, Dark, Light, High Contrast Dark, then your own
  themes.
- **Soft Dark and High Contrast Dark.** Two more built-in themes: Soft Dark,
  a dark theme in softer greys, and High Contrast Dark on black, held to the
  stricter column of the contrast check. A high-contrast theme file that is
  refused at startup falls back to High Contrast Dark rather than Dark.
- **Every built-in theme passes a contrast check.** Text, the accent, syntax,
  the selection and find washes, each diagnostic and diff tone, borders and the
  terminal palette are each held to a minimum contrast, stricter for a
  high-contrast theme, and the check runs again under each of the ten project
  colours, which tint the accent and the selection, current-row and find washes.
  Light is retuned to pass, and Dark's search washes and six of its project
  colours are lighter. Your own theme file that falls short still loads: on
  Reload Themes and when you choose it, a warning names the file, how many pairs
  fail and the first one, and its Details list them all.
- **Themes are files, and one theme is global.** A theme is a `.theme`
  file that sets all 78 colours: the roles, the terminal's colours and the ten
  project colours. The built-ins are Dark, Light, Soft Dark and High Contrast Dark; put a file in
  `~/.config/microide/themes/` to add one, or to replace a built-in by giving
  it the same name, and run `theme-reload` (Reload Themes) after editing
  it. A file with a missing, unknown or repeated key, or a bad colour, is
  refused, and a toast names the file, the line and the key; the theme on
  screen stays until the file is fixed. The theme is now a
  user setting for every project; on the first start, the scheme saved in the
  front project becomes it, with the old names mapped to Dark or Light. The
  picker (Select Theme…) shows theme names. A project keeps the colour it had.
  The 25 micro colour schemes are gone, and plugins can no longer add a theme
  (`ctx.themes.add` fails the plugin's load). Format: `dev-docs/design/themes.md`.
- **The sidebar has a rail.** A 40-pixel strip on the window's left edge lists
  the places (Files, Search, Changes, Outline, Problems, Tests), then the
  plugin views as letter tiles, with Settings at the bottom; what does not fit
  a short window moves into a ⋯ menu, lowest rank first. Each item's tooltip
  names the key that opens it. Changes, Problems and Tests carry a count
  (changed files, errors, failed tests; red while a conflict is open), read
  from totals kept as the data changes, never recounted per frame. The panel
  beside it is titled by the view it shows. "Project" now reads Files and "Source Control" reads Changes.
- **The sidebar ends in a live dock.** While an agent reports status in
  any open project, or the project's host is connected, a one-line dock
  sits under the panel. It reads "N need you" in the attention tone, or
  "N working", and the host with its state. Clicking the line, or
  `dock-toggle`, expands it to the Agents roster, up to 40% of the column.
  A click on an agent brings its terminal forward; a click on a project
  folds its agents. The dock replaces the Agents view: `sidebar-show
  agents` expands it and selects its first row, rows still wrap to the
  column's width, and the row of the terminal you show is highlighted.
  With the dock expanded, `agents-focus` and a row click bring the dock
  along, expanded and at the same width, into the agent's project, even
  one whose sidebar was hidden. With the dock folded, the target project's
  sidebar is left as it was. With a connected host, the expanded dock also lists
  the host, its CPU, memory and disk meters, and a summary row ("server ·
  N terminals · M processes") that opens the Host view. It subscribes to
  the host's activity only while it is expanded and shown, so a folded
  dock costs the host nothing. Folded or expanded is kept per project. With nothing
  to report there is no dock and the panel keeps the full height.
- **The Host list is a panel detail.** It has no rail item and opens only
  on request: from the dock's summary row, `Remote: Show Status` or
  `sidebar-show host`. Its header reads "HOST · <host>" behind a ‹ glyph
  that returns to the last rail place; `sidebar-back` does the same.
- **The Changes header is a branch chip and one commit row.** The branch
  chip shows the branch with its behind and ahead counts. Below it is the
  commit message field and one Commit button. Clicking the field opens the
  commit draft. Commit opens the draft, then commits it; while it is
  disabled, its tooltip says why. Stage All and Discard All are glyphs on
  the Changes section header, shown while the header is hovered or a
  change in it is selected; Discard All still asks first. Both are
  commands too: `git-stage-all` and `git-discard-all`.
- **The Files and Changes headers carry their actions on the title row.**
  Files has a Collapse glyph, and Changes a Sync glyph. Their other
  commands (Refresh, and Fetch, Pull and Push on Changes) are in a ⋯ menu.
  Each glyph's tooltip is its command and shortcut. `tree-collapse-all` is
  a command. The branch button counts the commits ahead and behind.
- **Files is the default sidebar place.** Agents and Host leave the rail.
  `sidebar-show agents`, `host`, `host-changes` and `conflicts` still work.
  A session saved on one of those views restores on Files.
- **Changes lists a remote project's Host Conflicts and Changed on Host.**
  They are sections after the git ones, in the host's order, so the
  conflicts and the host's changes sit beside the repository's.
  `remote-conflicts`, `remote-changes` and their notification buttons open
  Changes at the section.
- **The sidebar and the debug pane run from the menu bar to the status bar.**
  The bottom panel always sits in the editor column, beside them, as a
  maximized panel already did, so opening the terminal no longer shortens the
  sidebar or the debug pane.
- **A project is indexed up to 500,000 files and folders**, up from 50,000,
  before "Project too large to index fully" — the same order as the 500,000
  files a host project's mirror already accepts.
- **Remote: the first connection after this upgrade restarts the host server**
  (protocol 7, and the oldest it accepts is 7), which ends the terminals and
  processes it was running. A host terminal's updates carry the Agents view's
  program status, which a protocol 6 server does not send.
- **Remote: the Host view shows how the host is doing.** `Remote: Show Status`
  now opens with the host's CPU, memory and disk as meters under its connection
  state, each with the host's total (`31.3 / 61.0 GB`, `858 / 935 GB`) and a
  plain bar that is green, yellow when getting full and red when critical, as
  in `htop`; and every row's CPU and memory sit in two right-aligned columns
  that are never cut off; rows say
  only what is unusual (`no tab`, `kept 12 min`, `no client`). It used to list
  only what microide runs there, in rows too long for the sidebar.
  `microide-server status` prints the host's figures on a second line. An older
  host server shows the view without the meters until it is replaced.
- **Remote: a project tab's tooltip says how its connection is**, under the
  `host:/path`: `connected · server 3.0.1 · synced 5125 files`, or `not
  connected` with the reason. Tooltips with several lines show them as lines.
- **A maximized panel takes the editor's room, not the window.** `Maximize
  Panel` (Ctrl+Shift+J) used to cover the sidebar and the status bar and
  restored itself when the sidebar took the keyboard. The sidebar, the debug
  pane and the status bar now stay beside it, so the Agents view and a
  full-size terminal share the window; hide the sidebar (Ctrl+B) for the old
  window-filling terminal. Only the editor taking the keyboard restores the
  panel, and opening a file from the sidebar does that.
- **The Agents view follows you into the agent's project.** Clicking an agent
  of another project shows the Agents view there at the same width, even when
  that project's sidebar was hidden.
- **The merge header is one row.** "Conflict N of M · K unresolved · F
  files" on the left. On the right: previous and next glyphs, Base and
  Resolved toggles, ⋯ (Open Result File, and whatever the width cannot
  show), then Save. Each control is a command you can bind:
  `merge-previous-conflict`, `merge-next-conflict`,
  `merge-next-unresolved`, `merge-toggle-base`, `merge-mark-resolved`,
  `merge-open-result`.
- **Next and previous skip what is done.** In a merge they move among the
  unresolved conflicts while any remain, and in a review among the changes
  not yet reviewed. Both wrap, and once everything is done they step
  through all of them.
- **A stale merge says why, in the banner strip.** When the index changed
  under the merge, Reload reopens the resolver. When another program wrote
  the result file, Reload takes what is on disk, and Keep My Edits keeps the
  merge as you left it (`merge-reload`, `merge-keep-my-edits`).
- **The compare and review header is one row.** The summary, "Change N of
  M · K reviewed", previous and next glyphs, and a Reviewed toggle for the
  whole file. A change's Mark Reviewed and Comment are a check glyph and a
  comment glyph over the line numbers of its first row, never over code.
  The check stays to show the mark, and the code no longer shifts when the
  pointer reaches a change.
- **The debug pane stacks its sections.** Call Stack, Variables, Watch and
  Breakpoints show together. Watch and Breakpoints start collapsed with
  their counts, Watch with an eye and Breakpoints with an octagon, and what
  is collapsed is kept per project. While the pane is open the step toolbar
  sits in its header, with the reason the program paused under it.
- **One look for every button and separator.** A surface has at most one
  filled button; other actions are plain text, and a toggle shows "on" as a
  shaded background. Bordered boxes are gone from the headers and banners.
  Marks are drawn rather than typed, so they match the font at any scale.
  Facts are joined by " · ", path levels by "›", and a direction by "→".
  The compare rows, a merge conflict's actions and the floating debug
  toolbar follow the same rule: no surface draws a bordered button.
- **One quick-open picker.** The palette, Go to File, Go to Symbol and Go
  to Line share one layout. The first character picks the mode: `>`
  commands, none for files, `@` symbols in the file, `#` workspace symbols,
  `:` a line. The header is one row, the field and the count; an empty
  field's placeholder names the mode. The picker is anchored to the window,
  so an open terminal no longer squeezes it, and it is as tall as its rows.
  A row shows the matched characters in the accent, a file's folder after
  its name, and a command's key at the right.
- **Settings is an editor tab.** One User | Project control replaces the
  scope button on every row. A row is the name, a one-line description and
  the control; a modified row carries a dot and offers reset. Categories
  show their counts and there is a Modified filter.
- **Keyboard Shortcuts is a table tab** (Command, Keys, When) with a filter
  that also matches chord text. About opens as a prompt. Help lists them as
  separate items.
- **Editor popups.** Hover shows a highlighted signature, the prose and a
  dim footer naming its source; markdown is rendered, never printed raw.
  Completion has a one-letter kind column and a detail line and opens at
  the start of the word. Signature help sits above the caret line with the
  active parameter underlined. A bolt in the gutter marks a line whose
  diagnostic came with a fix. Rename is an input over the word.
- **An empty answer is a status message.** No completions, no code actions
  and no references say so in the status bar for two seconds; a results tab
  opens only when there are results.
- **Menus hide what can never apply and grey what does not apply now**, with
  the reason in the tooltip instead of after the label. A local project's
  Remote menu and a switched-off debugger's Debug menu (one item, Enable
  Debugger) are short. A context menu leads with what the thing under the
  pointer can do: the language actions in the editor, Find in Folder, Open
  Terminal Here and Reveal in File Manager on a folder, Close on a tab.
- **A failure is said once.** One toast with at most two plain text
  actions, the last being Details, which opens the output channel; an
  output channel no longer opens by itself. A push with no remote offers
  Add Remote… (`git-add-remote <url> [name]`, also in the Git menu).
- **Every lasting state uses the banner strip**: a disconnected host across
  the editor column, a stale merge in its tab, a file changed on disk
  ("Keep my edits"). A banner is a sentence and at most three plain text
  actions.
- **The status bar shows what differs from the default.** The host (remote
  projects) and the branch with a dirty dot on the left; on the right the
  problem counts with their glyphs, the position, the language, then the
  indentation, encoding and line ending only when they are not the
  defaults, and the language server only while it is not ready. Compact
  windows keep the branch, the problems and the position.
- **Remote: the connection is one status segment.** It shows the host and
  its state and opens the Remote menu. Connecting, installing and
  reconnecting no longer post toasts beside it; a lost connection adds the
  banner; and while the host waits for a sign-in the segment brings the ssh
  sign-in terminal forward (`remote-sign-in [host]`).
- **Empty views say what is empty** in one line of the normal tone with at
  most one action, never in red, and hide the header actions that cannot
  work. A folder that is not a repository offers Initialize Repository; an empty
  search says "No matches" once.
- **Tabs.** An editor tab shows its close glyph when active or under the
  pointer and a dot when unsaved; the "*" prefix is gone, and one "N" list
  holds the tabs that do not fit. A terminal tab is titled by its name, else
  the program's title, else its folder, and marks only unseen output and a
  failed last command. Output channels sit after a divider and open only
  when asked.
- **The find widget** keeps its toggles inside the field (`Aa`, `ab`, `.*`
  and an in-selection glyph), counts "3 of 11", turns its border and count
  to the error tone on no results, and discloses Replace. The terminal uses
  the same widget.
- **Problems group by file**, worst first, with a severity glyph, the
  message on up to two lines and `line:col`. **Outline is a tree** that
  follows the caret.
- **Welcome** lists its actions as links with their keys, the folder with
  its path, branch and host, and recent files only when there are any.
- **Sharp at 2x.** Glyph strokes are `max(1, round(scale))` device pixels
  and hairlines stay one device pixel.

### Fixed

- **A diff keeps your text when it is saved while the diff is loading.** Saving
  just as a diff was refreshed or restored could show a placeholder text in place
  of the file until the next refresh, and Alt+O then opened nothing.

- **A folder of a remote project opens on its host.** Opening a folder inside
  a remote project as a project of its own, by dropping it on the window for
  example, opened this machine's cached copy as a local project: its terminals
  and git commands ran here and nothing they did reached the host.

- **A remote project opens in one window at a time.** Two windows on the same
  remote project overwrote each other's record of what had synced. The second
  is now refused and says the project is open in another microide window;
  closing the project or the window there, or a crash, frees it.

- **Two leftovers no longer stay on screen.** With several cursors, one that
  moved from the end of a wrapped row to the start of the next left its old
  mark behind; and the merge view's More Actions button stayed highlighted
  after a click elsewhere closed its menu.

- **A large file's diff stays responsive while the file changes.** When a file
  changed on disk, for example because an agent was writing it, its open diff
  was read and compared again on the main thread. That now happens in the
  background, with the diff you had on screen until the new one is ready.

- **Diffs behind other tabs no longer slow the editor while a file changes.**
  Each change on disk rebuilt every open diff of that file, shown or not. A
  diff that is not in front now refreshes when you go to it; one that carries
  review marks still follows its file, so a reviewed file that changes loses
  its mark at once.

- **Safe mode no longer overwrites your saved work.** Opening a project with
  `--safe-mode` starts it empty, and that empty state then replaced the
  project's stored settings, tabs and unsaved text, the list of open projects,
  and unsaved text that belonged to no project. Safe mode now leaves alone
  everything it did not read, and asks before quitting with unsaved text.

- **The text cursor no longer vanishes when the editor sits idle.** After eight
  seconds without input the cursor stops blinking and is meant to stay
  visible, but if its last blink had hidden it, nothing drew it again until
  the next key or click. Waiting in the background also no longer repaints a
  cursor that has not changed.

- **Linking again over files the host already holds sends none of them back.**
  When a mirror's sync state was gone (notes linked again after their `.sync`
  folder was removed, a remote project's state set aside) every local file was
  pushed to the host one at a time and refused as already there, even when it
  matched the host's copy; on a far link 2000 such notes took minutes. A local
  file the host lists with the same content is now recorded as synced.

- **A save waiting on a formatter or plugin is no longer missed when its tab
  closes.** Closing the tab finishes the pending save first, but in a narrow
  window the save had just finished and was not yet handed over, so it was
  skipped and the file kept its old text.

- **Undo after a save that converts line endings no longer shows the file as
  saved.** With one file open in two tabs, saving all wrote it twice, and the
  second write moved the saved mark to before the conversion: one undo then
  showed a clean tab whose line endings were not the ones on disk. The tab now
  shows as unsaved there.

- **A reading view follows its Markdown file through Save As.** Saving the
  source under another name left the reading view on the old path, reading a
  document no tab held any more. It now shows the file under its new name, as
  it does after a rename, and closes when the new file is not Markdown.

- **Terminals closed from another machine no longer come back as new shells.**
  Reopening a remote project restores its terminals by asking the host which
  of them still exist. When the connection was established before the
  terminals were restored, each one attached at once without asking, and a
  terminal that had been closed elsewhere, or that belonged to a host server
  since restarted, was replaced by a freshly started shell: extra tabs nobody
  opened. A recorded terminal now always waits for the host's list.

- **A file deleted or renamed in a remote project no longer comes back.** A
  live update from the host that was read before it took the delete could
  arrive just after it, and the old name was downloaded again (and, with
  Move to Trash, trashed a second time when the host's own delete arrived).
  An update the host read before it took a delete or rename now leaves that
  path alone, for one file or a whole folder; the same name made again on
  the host afterwards still comes down.
- **Two large files changed on the host at once each keep their own content.**
  In a remote project, every large download streamed into the same temporary
  file, so when a sync and a live update each fetched one at the same time
  the local copy of one could hold the other's bytes, or a mix, and still
  count as up to date. Each large download now has a temporary file of its
  own, a second download into a file in use is refused, and a failed one
  leaves nothing behind.
- **Undo survives a refresh of a diff against git.** When a diff with an
  editable working-tree side was refreshed (after its own save, a commit, a
  stage, a branch switch), its buffer was rebuilt from text and what you had
  typed could no longer be undone. The diff now keeps its buffer whenever it
  already holds what the refresh read.
- **A short debug pane draws no row below its own edge.** A section left with
  no room for a whole row still drew one, over the next section's header or
  under the pane, and a click there reached a row that was not shown. A
  section now shows only the rows it has room for.
- **A remote host that asks for a sign-in at once still gets its sign-in
  terminal.** When the host refused the key before the project was on screen,
  the sign-in terminal was opened in the project being left and was gone once
  the remote project showed; the status bar offered the sign-in but no
  terminal was there. A remote project's state is now acted on only once its
  project is the one shown.
- **An autosave no longer converts line endings or drops what you could
  redo.** With `editor.line_endings` or an `.editorconfig` `end_of_line` that
  differs from the file's own endings, the first autosave converted the
  buffer, and that conversion counted as a new edit: after an undo, Redo had
  nothing left. An autosave now writes the buffer exactly as it is; the
  endings are converted when you save, like the whitespace and final-newline
  fixes. A note, which is always written as typed, keeps its endings too.
- **A machine that was busy for a moment no longer reads a remote link as
  faster than it is.** The receiving side acknowledged a transfer part-way
  through reading what had piled up while it was busy, so those bytes looked
  as if they had just arrived: a 12.5 MB/s link read as 30 MB/s, and more of
  the transfer was let onto the link ahead of a keystroke's echo. It now
  acknowledges once it has read everything that reached it.
- **Replace with several carets leaves one caret.** Replacing a match from
  find and replace (or dropping dragged text) while the editor had several
  carets changed the text under the other carets and left them where they
  were, sometimes past the end of their line or of the file. An edit of one
  range now leaves the one caret at its end; undo brings the others back.
- **Clicking the tab of the project already shown no longer cancels what is
  loading.** It ran the clean-up for leaving a project, which cancelled every
  file read in flight: a file still opening, and the check that follows a
  change on disk, so an unedited tab could keep showing the old content of a
  file that had changed underneath it.
- **Alt+Esc in a terminal sends ESC ESC, as xterm does.** Programs that read
  Meta-Esc, such as emacs or readline's completion, now see it; before, the
  terminal sent a lone ESC and dropped the Alt.
- **Scrolling an editor one way no longer repaints the other scrollbar.** A
  pane's scrollbars were keyed on everything about the pane, so each vertical
  scroll repainted an unchanged horizontal scrollbar, and the reverse.
- **A pane whose only file is gone no longer comes back empty.** Restoring a
  session closed the tabs of files deleted since, but kept their pane, empty,
  beside the others.
- **Turning off Restore Session on Launch no longer loses unsaved text or
  project settings.** Quitting keeps unsaved text for the next start without
  asking, but with the setting off the next start dropped it, after a crash
  as well, and opened its folder without the project's own settings, review
  marks and commit draft, which the next save then wrote away. Now the setting
  decides only whether the last projects, tabs and layout come back: a project
  holding unsaved text reopens with it, and a project's settings always apply.
- **Reopening a remote project on another machine no longer brings back
  terminals that were closed.** A host terminal recorded by this machine's
  last session is reopened only when the host still lists it. One closed from
  another machine is not reopened, and neither is one whose host server
  restarted after the project got newer terminals: those newer terminals come
  back instead. Only when the project has no terminal on the host does a
  recorded one start a fresh shell. The host's row says how many were not
  reopened and why. A link that drops and comes back loses no terminal.
- **Replacing a file is crash-safe on filesystems that refuse hard links.**
  Renaming or creating a file over an existing one through the file tree, or
  through a remote project's mirror, swaps the new file in in one step where
  hard links are refused (as on Android). Before, a crash at the wrong moment
  could leave no file under that name, only a hidden copy of the old one.
- **Merging a remote file after Keep Local.** Keeping the local side of a
  remote file did not keep that text as the version both sides start from, so
  the next change on both sides could not be merged: Merge said the version
  was not kept, and in a synced notes folder the change became a conflict
  copy.
- **A file deleted or renamed in a remote project no longer comes back.** A
  sync that ran at the moment of the delete or rename could take the file
  for one removed outside microide and fetch it again from the host.

- **A rail badge no longer covers its icon.** A two-digit count, and on
  Changes even a one-digit one, painted over the top of the icon; the badge
  now sits above the icon's first drawn row.
- **A Settings or Keyboard Shortcuts tab's path row reads its title.** It
  read "Welcome".
- **A host named after a word in an error is not an install failure.** The
  welcome page and the banner decided "install failed" by finding "install"
  in the error text; the connection now reports it.
- **A terminal alert in an unfocused window posts its own notification.**
  A bell, an OSC 9 / 777 notification or an agent waiting for you posts a
  desktop notification titled with the project and the terminal, with the
  program's text ("Rang the bell" for a bare bell). The window no longer
  flashes, so GNOME's "“Untitled — microide — microide” is ready" notice is
  gone.

- **A host terminal from an older server no longer freezes the window.** 3.0.0
  changed what a host terminal sends without changing the protocol version, so
  it kept using a host server from before that change, read every terminal
  update from it as malformed, and hung the whole window while dropping the
  connection.
- **A host server too old to talk to installs a new one.** When the host's
  server refused the connection as incompatible, microide showed its refusal,
  worded from the server's side ("this microide 2.12.0 is too old"), instead
  of installing a matching server. It installs one now, and names its own
  release to the host.

- **Remote: a project with a file larger than 256 MB no longer drops its
  connection in a loop.** The host server read such a file into its send queue
  as fast as the disk gave it, with nothing holding it to the link's pace, so
  the queue hit its 256 MB bound, the server closed the connection as "the
  peer stopped reading", and the reconnect started the same file again. The
  server now waits for the link to drain before it reads on.

## [3.0.1] - 2026-12-09

A day of fixes from the continuous soak on v3.0.0: stale and needless paint in
the editor, diff and merge panes, and a project switch that waited on the disk.

### Fixed

- **Leaving a project no longer waits for a file still loading.** Switching
  project tabs, or opening another project, with a large file mid-read held the
  window until the read finished. The reads are dropped at once, and a file
  that was loading when its project was left loads when you come back to it
  (it used to stay empty).
- **A diff or merge pane repaints its corner beside the scrollbars.** Dragging
  a divider over a stacked diff or merge could leave the strip under the
  vertical scrollbar showing what was there before.
- **The current-line highlight follows the caret under sticky scroll.** A
  wrapped file whose sticky band could not settle on a height left the
  highlight on a row the caret had left; the band takes its smaller size and
  the pane shows that many pinned rows.
- **A pane squeezed below its first row paints nothing past its edge.** The
  tips of the first row's glyphs showed under a pane too short to hold it.
- **An edit under an open find repaints its own row**, not every row below it,
  and the editor's rows follow a theme change.
- **Text that does not fit is fitted, not cut**: the editor banner's message,
  and a prompt's title and key hint.

### Performance

- **Switching between files that look alike repaints only what differs.** An
  editor pane is keyed on what it paints, not on which document it shows, so
  two tabs with the same text, caret and scroll repaint nothing in the pane.
- **Paint fingerprints mix a word at a time.**

## [3.0.0] - 2026-12-08

This is the release where microide leaves the machine it runs on. A project can
live on a remote host -- its folders, terminals, git, language servers, ports
and browser all reached through a static `microide-server` the editor installs
and updates itself -- and follow you between machines. The terminal becomes a
workbench surface of its own (split panes, an immersive panel, revived
sessions, xterm-faithful drawing) that says when a program or an agent in it
needs you, and a review of a branch, a commit or a checkpoint is now read,
marked and commented where the diff is and handed to the agent from there.

### Added

- **Who needs you, across every project.** Programs in a terminal that report
  their state with OSC 7501 -- an agent waiting for permission or an answer, a
  job that finished or failed, with nested sub-tasks -- are listed in the new
  **Agents** sidebar view, grouped by project tab (local and remote marked as the
  tabs are) with whatever waits on you first. A click, or `agents-focus`, brings
  the project and the terminal forward; a result you have seen dims and sinks.
  The project and terminal tabs carry the needs-you mark, Next Alert walks to
  them, and a program that blocks or finishes while the window is unfocused
  posts a desktop notification. Records from a host's terminal reach the client
  as remote agents; working and blocked records end at the next prompt (OSC 133
  A) or when the program exits.
- **Review a change where you read it.** On a review diff (a branch review, a
  review since a checkpoint, `review-branch <ref>`) the change under the pointer
  -- or holding the selection -- shows **Mark Reviewed** (**Unmark** once it is)
  and **Comment** at the right of its first line, and keeps a **Reviewed** badge
  there once marked. A comment shows as a row under its change with **Edit** and
  **Delete**; Comment and Edit open a one-line prompt pinned to that change, so
  an agent rewriting the file while you type cannot move the comment to
  another. The header counts the review (`2 changes, 1 reviewed`) and offers
  **Mark File Reviewed** / **Unmark File**. A change longer than the view keeps
  its buttons on the view's top line; a narrow pane keeps Mark Reviewed and the
  progress count ahead of the rest; a comment too long for its row shows whole
  in a tooltip.
- **A comment outlives its change.** When the change under a comment is edited
  the comment stays under it, marked *change edited since*; when lines added
  above move the change the comment moves with it; when the change is gone the
  comment shows at the top of the diff (*change gone*) with Edit and Delete.
  None of them used to show while the export still handed them over.
- **Previous Change / Next Change** in every diff's header, and as
  `diff-previous-change` / `diff-next-change` (Git menu, `Alt+[` / `Alt+]`):
  stepping through a diff's changes no longer needs the shortcut to be known.
- **Review comments go to the agent from anywhere.** Git ▸ **Copy Review
  Comments (N)** and **Send Review Comments to Terminal** work with no diff in
  front (the review touched last), and a right-click in the git view hands over
  a file's, a folder's or (on the Outgoing header) the whole review's comments.
  `copy-review-comments` and `term-insert-review-comments` take a path to do the same.
- **The status bar counts a repository's worktrees** (`3 worktrees`) once it
  has linked ones -- where parallel agents work -- and a click opens Git ▸
  Switch Worktree…. A tree whose directory is gone (prunable) is not counted.
- **A review follows you between machines.** The files and hunks marked
  reviewed and the notes taken in a remote project -- a branch review, a review
  since a checkpoint -- are left on its host when you leave the window, and are
  there on the machine that connects next, merged without asking: of each
  review the copy changed last wins, so a review cleared on one machine stays
  cleared on the other. Marking sends nothing by itself. `remote.roam_session`
  turns it off with the open files' list.
- **Git: Review Commit…** (`git-commits`). A pick of the branch's last hundred
  commits -- subject, short hash, age, author -- and Enter opens the review of
  the chosen one (`review-commit <hash>`): what an agent committed while you
  were away is read without copying a hash out of a terminal.
- **Switch Worktree says what waits in each tree.** A row of Git ▸ Switch
  Worktree… now shows how many files the tree has changed and how many commits
  its branch is ahead of and behind its upstream (`3 changed · 2↑ · 1↓`), asked
  of git when the pick opens -- on the host, for a remote project -- so the
  tree an agent left work in is the one you open.
- **Copy Review Notes and Terminal: Insert Review Notes** (`copy-review-comments`,
  `term-insert-review-comments`). The notes taken while reviewing
  (`branch-review-comment`, on a branch review or a review since a checkpoint) --
  every file's, not only the tab in front -- as one line each,
  `src/a.cpp:41-45: this loop leaks the handle`, by path and line: copied, or
  typed into the running terminal as one paste, so what a review found goes
  straight back to the agent that wrote the code.
- **Go to Next Terminal Alert** (`Ctrl+Shift+N`, `term-next-alert`). Brings
  forward the next terminal that rang its bell or sent a notification while
  nobody was looking -- an agent waiting for input -- starting after the active
  terminal tab, then through the other open projects, switching project when it
  has to. A terminal that merely printed is not an alert. With several agents
  across tabs and projects, the one that needs you is one key away.
- **A host program's `$EDITOR` is a tab.** In a remote project's terminal,
  `git commit`, `git rebase -i`, an agent CLI's "edit the prompt in your editor"
  and anything else that runs `$EDITOR` on a file opens that file in an editor
  tab on your machine and waits; closing the tab hands back what you saved and
  the program goes on (`code --wait`). It works for files outside the project
  (`.git/COMMIT_EDITMSG`, a prompt in `/tmp`), survives a dropped link, and ends
  cleanly when you close the project or press Ctrl+C in the terminal. A shell
  profile that sets `EDITOR` or `VISUAL` keeps its editor; several files, a file
  over 1 MiB or not UTF-8, and an older editor attached get the terminal's own
  editor as before. It needs a host server from this release on.
- **A terminal that needs you reaches you in another window.** A bell, or a
  program's notification (OSC 9 / 777 -- an agent's "needs your input"), that
  arrives while the window is not focused now flags the window with the desktop
  until it is focused again, and a notification is also posted as a desktop
  notification naming the project and the terminal. Until now the toast and the
  tab's mark stayed inside the window, and a terminal that was on screen got
  neither. `terminal.alert_when_unfocused` (on by default) turns it off; desktop
  notifications need `notify-send`, at most one a second.
- **Paste a screenshot into a terminal.** Pasting with an image and no text on
  the clipboard saves the image and types its path, as dropping the file does;
  on a host terminal the image is sent to the host first. Pasted images are
  kept for a day under the state directory.
- **Copy Reference and Terminal: Insert Reference** (`Ctrl+Alt+K`). The caret's
  line, or the selection's lines, as `relative/path:line[-line]`: copied
  (`copy-reference`), or typed into the running terminal with the keyboard
  following it there (`term-insert-reference`) -- pointing an agent at code
  without pasting the code.
- **The files open in a remote project follow you between machines.** A remote
  project leaves the list of its open files (their carets, and which one was in
  front) on its host when a tab opens or closes and when its window loses focus
  -- never for a caret that merely moved while you type. A
  machine that connects to the project and finds what another one left is
  offered it once -- "3 files were open on work-laptop, 2 h ago" -- and Open
  Them opens those files beside its own tabs. Nothing is closed, moved or
  replaced; unsaved text, the layout and files outside the project stay where
  they are. The host's terminals already came back on a connect.
  `remote.roam_session` turns it off; it needs a host server from this release
  on (an older one simply offers nothing).
- **Remote: File History…** (`remote-file-history`). The mirror of a remote
  project now remembers every content the host replaced or deleted in a file
  -- sixteen versions a file, with when each was replaced -- and lists them
  for the active file; a version opens read-only against the file as it is
  now, so an agent's overwrite of uncommitted work can be read back and
  copied over. Changed on Host kept only the version before the first change
  and forgot it on Clear or restart; this list survives both. It costs no disk
  of its own: the bytes are the mirror's object store's, and a version the
  store's budget has dropped is no longer offered.
- **Review since a checkpoint.** Mark Review Checkpoint
  (`review-checkpoint-mark`) records the working tree as it is now -- every
  tracked file and every untracked one `.gitignore` does not exclude -- without
  touching the index, the tree or HEAD. Review Changes Since Checkpoint
  (`review-checkpoint`) then opens a compare tab per file that differs from it,
  whatever was committed, amended, rebased or left untracked in between: a file
  created since is listed, an untracked file that did not change is not. The
  checkpoint is a ref of the working tree (`refs/worktree/microide/review-checkpoint`),
  so each linked tree has its own, and it works the same on a host.
- **Git: Switch Worktree…** (`git-worktrees`). A pick of the repository's
  working trees -- directory, branch or detached commit, where it is, locked or
  not -- that opens the chosen one as a project, on the host for a remote
  project. Parallel agents each work in a tree of their own; this is how to get
  to one.
- **A host's free disk space** on each workspace row of the Host view and of
  `microide-server status`, reading `low disk:` when under a tenth of the
  filesystem or 10 GB, whichever is less. An older server shows no figure.

- **Structural diffs, after difftastic.** Compare tabs now read each changed
  hunk as syntax -- identifiers, operators, whole strings and comments, and
  bracketed groups, by the file's language -- and highlight only the tokens that
  are genuinely new. Wrapping code in a new block highlights the block's head and
  closing brace, not every re-indented line; re-wrapping a call highlights
  nothing; changing one argument highlights that argument; editing a comment
  highlights the words that changed. Lines that changed only in indentation or
  line breaks are shown without emphasis (a muted stripe, a muted mark in the
  overview lane) and are still staged and discarded as before. Lines within a
  hunk are paired by the tokens they share, the left side reads as removed and
  the right as added, and new tokens get a stronger fill than their line.

- **Bold and italic text in the terminal use real bold and italic faces** of the
  terminal font (synthesized when the font has none), instead of only brightening
  bold text's colour.
- **Coloured and curly underlines in the terminal.** Programs that underline
  with a colour (SGR 58) or a shape -- curly, dotted, dashed (`CSI 4:3 m` and
  its siblings), as helix and neovim mark diagnostics -- now draw that way, on
  local and remote terminals. An older host server keeps working (its
  underlines take the text's colour) until the editor updates it as usual.
- **Select All in the terminal.** `Ctrl+Shift+A` (as in gnome-terminal and
  Konsole), the terminal's context menu, or `term-select-all` selects the whole
  transcript, ending at the last line with text. Copying a large selection no
  longer briefly holds a copy of every selected row in memory.
- **Terminal selections extend by words and lines, and with Shift+click.**
  Dragging after a double-click extends by whole words and keeps the clicked
  word (dragging back from it used to drop it); after a triple-click, by whole
  lines. Shift+click extends the current selection, the same way. While a
  program owns the mouse, Shift still starts a fresh selection past it.
- **Drop a file onto a remote terminal.** A file from your machine dropped onto
  a host terminal (a screenshot for an agent running there) is sent to the host
  and its path there is typed, not the local path the host cannot open. Uploads
  live privately on the host and are removed after a day.
- **Programs can set the mouse pointer.** A terminal program that names its
  pointer (OSC 22, as kitty, foot and Ghostty support) gets that exact shape over
  its pane, on local and remote terminals alike; Shift still selects text.
- **A project in the background says when its terminal needs you.** Its project
  tab carries a dot while one of its terminals printed or rang since you left.
- **Ports a container publishes are forwarded too.** With the default
  `remote.auto_forward_ports_source`, a port whose address the project's terminal
  printed (`http://localhost:3000`) is forwarded even when a container or a
  daemon, not the project's own process, holds it.

- **A host program's browser opens on your machine.** In a remote project's
  terminal, `$BROWSER` hands a URL to the editor, which opens it locally (a
  `localhost` URL through a port forward): `claude`'s login and `gh auth login
  --web` open the page where you are. Terminals also identify as
  `TERM_PROGRAM=microide` and advertise OSC 8 links (`FORCE_HYPERLINK=1`), so such
  tools print URLs that click whole however they wrap.

- **Folders on a remote host.** `Remote: Open Folder on Host…` (`remote-open
  [user@]host[:port]:/path`) opens a host directory as a project. The editor works
  on a local mirror at local speed — typing, opening, the tree and quick-open never
  wait on the network — while git, language servers, debuggers, formatters and
  terminals run on the host. A save lands locally at once and is pushed under
  compare-and-swap: it never overwrites what an agent wrote on the host meanwhile;
  both versions are kept and the file gets a row with **Compare**, **Keep Mine** and
  **Take Host's** (`remote-resolve`). Host changes stream into the mirror; a sync
  that would delete most of it (an unmounted host disk) is held. Saves, renames and
  deletes made offline are journaled and replayed on reconnect. A host file outside
  the project that a language server or debugger names (a system header behind go
  to definition) opens read-only from the host. The mirror lives under
  `~/.local/share/microide/remote/`, reopens from the recents list (listed as
  `host:/path`) as the remote project, and closing its tab releases the connection.
  `remote-show-log` shows the host server's log; a host that ends processes at
  logout or polls instead of watching says so.

- **Terminals on a remote host.** `Remote: Open Terminal on Host…` (`remote-terminal
  [user@]host[:port]`) opens a terminal whose shell runs on the host, reached with
  your own ssh configuration — no inbound port, no root. The first connect installs
  `microide-server` under `~/.local/share/microide/server` over the same connection
  (`remote.server_install`); a key that needs a passphrase is answered in a terminal
  tab. The host owns the pty and the terminal model, so a dropped link (a closed
  laptop) kills nothing: the client reconnects by itself and every terminal resumes
  where it was, with what it printed meanwhile. Typed characters are drawn at once,
  underlined, on a slow link (`remote.predict`, mosh-style) and confirmed within a
  round trip. A `Remote` status segment and a notification row per host (Reconnect,
  Copy ssh Command, Copy Install Command) show the connection; `remote-status`,
  `remote-disconnect`, `remote-reconnect` and `remote-stop-server` act on it.

- **Terminal split panes.** A terminal tab is now a group of up to six sessions
  side by side (VS Code's terminal group): `Ctrl+Shift+\` with the terminal
  focused, Terminal ▸ Split Terminal, or the tab's context menu puts a new pane
  to the right of the active one and gives it the keyboard; the split pane is
  halved rather than squeezing the whole row. `Alt+Left` / `Alt+Right` move
  between panes (with a single pane the chord still reaches the shell, so Alt+arrow
  programs keep working), a press in another pane activates it, the divider drags
  with double-click resetting it, and the wheel scrolls whichever pane is under
  the pointer so an agent's output can be read in one pane while typing in
  another. Close Terminal closes the active pane; the tab goes with its last pane.
  Every pane is gridded to its own slice of the body and shares the panel's row
  count; the selection, the find bar and the blinking caret belong to the active
  pane, the others paint plainly with an outline caret.
- **Immersive (maximized) panel.** `Ctrl+Shift+J`, the chevron button at the right
  of the panel header, View ▸ Maximize Panel or the terminal's context menu gives
  the panel the whole window below the menu bar and project strip: the editor
  column, the sidebar, the debug pane and the status bar collapse to nothing and
  the stored panel height is untouched, so restoring is exact. It restores itself
  the moment the editor, sidebar or debug pane takes focus (a file opened from a
  terminal link, Ctrl+P, Ctrl+Tab), so it never traps the user; a hidden panel
  keeps the flag and comes back maximized. Centred overlays (quick open, command
  palette, Settings) anchor to the panel while it is maximized, so `Ctrl+P` works
  in immersive mode.
- **Terminal panel verbs.** `` Ctrl+` `` toggles the terminal (show and focus it, or
  hide the panel when the terminal already has the keyboard), `` Ctrl+Shift+` ``
  opens a new terminal, `Ctrl+J` hides and shows the panel with the content it
  had, and `Ctrl+PageUp` / `Ctrl+PageDown` walk the terminal tabs while one is
  focused. All of them are commands (`term-toggle`, `term-split`, `term-pane-left`,
  `term-pane-right`, `term-next`, `term-prev`, `term-relaunch`, `panel-toggle`,
  `panel-maximize`) and menu items, with the header buttons carrying tooltips.
- **Activity dot on terminal tabs.** Output in a tab that is not on screen (another
  tab is active, or the panel is hidden) lights an accent dot on its strip tab,
  cleared the first frame the tab is shown — an agent finishing in a background
  terminal is visible without switching to it.
- **Relaunch an exited terminal in place.** `Enter` in a pane whose process has
  exited (a dropped ssh link, a killed shell), or Terminal ▸ Relaunch Terminal,
  restarts the session under the same cwd and command in the same tab and pane,
  keeping its position in the strip. A pane the host did not launch (a test
  placeholder) keeps sending the key to its session.

- **Agent control queries and navigation verbs.** The control channel gains
  `editor` (every group, the split tree, per-tab cursor/scroll/dirty and what the
  user is looking at), `commands` (the runnable registry), `terminals` (each
  terminal tab and its panes, with running state) and `terminal-output` (one
  pane's scrollback tail, by tab and pane), plus the `reveal <path> <line[:col]>`
  and `tab-to-group <group> [slot]` commands. Ported from a June control branch
  that never reached main, generalised to the N-pane editor grid and to terminal
  panes.

- **Changed on Host.** A remote project records what the host changed after you
  connected — an agent's edits, a branch switch — newest first. One counted row
  ("41 files changed on build-box") with **Show** opens the list
  (`remote-changes`); a modified file opens as a before/after compare, and
  `remote-clear-changes` empties it.
- **Forward a host port.** `remote-forward-port <port> [host]` makes the host's
  `localhost:<port>` reachable here through your ssh connection (no port opened on
  the host), with **Open in Browser** and **Copy Address**; it survives a
  reconnect. Clicking a `http://localhost:3000` link in a host terminal forwards it
  and opens it. The status segment counts forwarded ports;
  `remote-unforward-port` stops one; `open-url <url>` opens a URL.
- **Host picker.** Tab in the Open Terminal / Open Folder on Host prompts (and after
  `remote-terminal` / `remote-open`) completes a host from the ones in use and from
  `~/.ssh/config`, following its `Include`s.
- **Submodules on a remote host.** A checked-out submodule of a remote project is
  mirrored like the rest of the tree instead of arriving as an empty directory.
- The remote status segment shows a first sync's progress (`build-box · 1204/4258`)
  and saves waiting for the host (`· 3 unsent`).
- **A remote project's home shows its connection**: connected, the server
  running, the sync's progress (or what failed, the ssh command that reproduces
  it, and **Retry**).
- **Ports are forwarded automatically.** A program on a remote host that starts
  listening (a dev server, a notebook) is forwarded to the same port here when it
  is free, with a row saying where it is (**Open in Browser**, **Copy Address**).
  `remote.auto_forward_ports` turns it off.
- **Merge a remote save conflict.** A file both you and the host changed gets
  **Merge** on its row: the merge editor opens on the version both started from,
  the host's and yours, with the non-conflicting changes already applied. Mark
  Resolved sends the result to the host — unless the host changed it again
  meanwhile, which keeps the conflict. (`remote-resolve <path> compare` still opens
  the two versions side by side.)
- **Files not fetched yet are listed.** During a remote project's first sync the
  tree shows the host's files that have not arrived (dimmed, in folders that may not
  exist locally yet) and quick-open finds them; opening one fetches it first.
  `remote.backfill_max_file_mib` leaves files over a size out of the background
  fetch: they stay listed and arrive when opened.
- **Terminals come back with the project.** Reopening a project revives its
  terminal panel as it was, the way VS Code does: the same tabs and splits, each a
  fresh shell in the directory it was in, the active tab and pane, and the
  maximized panel. `terminal.restore_sessions` turns it off. A split now starts in
  the directory of the pane it splits rather than at the project root.
- **Accept Current / Accept Incoming.** A conflicted file can be resolved whole —
  from its row's context menu in Source Control, from its merge tab, or with
  `git-accept-current` / `git-accept-incoming [path]`: one side is kept and staged,
  and when that side deleted the file the deletion is what is kept. This is the
  resolution a binary conflict had no way to reach inside the editor.
- **`terminal.commands_to_skip_shell`.** Which keybindings still run while a
  terminal has focus is now a setting (keybinding ids; `-file-finder` gives Ctrl+P
  back to the shell), and a plugin keybinding can opt in with `skips_terminal`.
- **Remote hosts on ARM.** The package carries a static `microide-server` for
  x86_64 and for aarch64 (`/usr/lib/microide/server/`), and the editor installs the
  one matching the host's architecture. (The package had no server at all before,
  so self-install only worked from a build tree.)
- **A host's server is updated with the editor.** When a host still runs an older
  (compatible) `microide-server`, the editor's own release is installed beside it
  and a row offers **Restart Server** — the old one keeps serving, with its
  terminals, until you choose. Before, a host never got a newer server unless the
  old one was missing or incompatible.
- Links in every pane of a split terminal underline and show the hand cursor
  under the pointer, not only the active pane's; a right- or middle-click acts on
  the pane it lands on.

### Fixed

- **Editing one file in two split panes with word wrap on lays its lines out
  right.** An edit made in one pane, then one in the other, could leave a line
  wrapped (and measured) as it read before the first edit until the file was
  reopened; a debug build stopped.
- **Typing under sticky-scroll headers shows the typed text at once.** The
  keystroke repainted the row the headers' height above the edited line, and an
  input method's candidate window opened there too.
- **A click on the commit message's Body behind an open dialog no longer focuses
  it,** and a commit field no longer leaves a blinking caret behind while another
  input has the keyboard.
- **The maximized panel shows its focus outline when it takes the keyboard,** and
  a find-widget button under the pointer lights up when a menu over it closes.
- **Accepting a completion for a word already typed in full closes the list.**
  Enter or Tab over `return` with `return` offered did nothing and left the list
  up; a snippet item for the same word inserted its raw text (`WORD$0`).
- **Replace moves on past a match it would not change** (a case-insensitive
  `foo` replaced with `Foo` over a `Foo`) instead of staying on it.
- **Choosing Base resolves a merge conflict that shows its base.** In a git
  conflict file, Base could never resolve a conflict, which saving then reported
  as unresolved.
- **Format Document keeps tab indentation**, and a formatting or rename result
  that arrives after you typed is no longer applied to text it was not computed
  for (it corrupted the line).
- **Replace in Files into a file with unsaved edits tells the language server**,
  so its diagnostics follow the new text at once.
- **Breakpoints follow edits made to files that are not in front** (a rename
  touching other open files, a plugin's edit).
- **A code action's fix is refused if you edited the file after asking for
  it**, instead of landing on the wrong lines.
- **Recreating a directory a terminal sits in no longer drops it from Go to
  File.** `rm -rf build && mkdir build` with a shell inside `build/` left the new
  `build/` unindexed until a rescan; a directory moved out of the project also
  stopped deleting index entries of a new one at its old path.
- **A save interrupted by a crash leaves no stray file.** Its
  `.name.microide-staging.*` temporary used to stay in the project for good; it
  is removed by the next scan (after ten minutes, so a save from another machine
  on a shared filesystem is never touched).
- **Remote projects recover from a crash or power cut between two disk
  writes.** A new file or a rename that reached the mirror just before a crash
  could never reach the host and was reported as nothing unsent; a crash
  mid-save left its temporary in the mirror; and a reconnect could keep showing
  "not connected".

- **Terminal selections are easy to see and keep the text's colours.** A
  selection in the terminal painted the faint hover tint and replaced the output's
  colours with plain text colour, so red text turned grey and a coloured
  background vanished inside it. It is now the editor's selection colour laid over
  each cell's own colours, rows the selection runs past are highlighted to the
  pane's edge (their line break is part of the copy), a wide character is
  highlighted whole exactly when it is copied, and a terminal without the keyboard
  shows its selection dimmer. A full-screen program starting or exiting (vim,
  less) drops the selection instead of leaving it over unrelated text, where
  Ctrl+C copied it instead of interrupting the program.
- **The terminal cursor takes the shape programs ask for.** vim's insert mode,
  zsh, fish and readline vi modes and other programs that switch to a bar or an
  underline cursor now get one, steady or blinking as they ask; the terminal used
  to draw a blinking block regardless. The `terminal-output` control query
  reports the cursor's position and shape.
- **The caret is where you type.** Go to File and the project search box drew
  their caret above the input field. In a terminal running a full-screen program
  that redraws per keystroke (Claude Code), the screen — caret included — could
  stay one keystroke behind until the next output arrived.
- **Language servers keep up with snippet placeholders.** Typing into a snippet
  placeholder that appears in several places sent clangd (and any server that syncs
  edits incrementally) only one of the copies, so diagnostics, completion and
  go-to-definition ran against text that was not in the buffer until the next full
  sync. Every edit since the server's last copy now reaches it.
- **"Conflict markers remain" no longer misfires on resolved files.** A file whose
  text merely mentions `<<<<<<<` or has a `// =======` banner — a test fixture, a
  tool that handles merges — could never be marked resolved. Markers count only as
  git writes them: whole lines.
- **A tool in a remote project's relative `PATH` is found.** `PATH=bin:...` now
  looks in the project's `bin`, not the host server's directory. A file with a long
  name dropped onto a host terminal is sent (up to the host's 255-byte limit) and a
  longer one says why.
- **Language servers and tools start with a working stdin** even when microide
  itself was launched with its standard input closed.
- The `bookmark` gutter icon a plugin sets is drawn the right way up.

- **Remote projects lose nothing when a connection dies mid-sync.** Killing the
  editor, the host's server or the ssh link at any moment of a save, a pull or a
  conflict resolution now always comes back to both sides holding the same files.
  A server or editor killed mid-write no longer leaves a half-written temporary
  file in the project that then synced to every machine; a sync after the link
  died mid-pull no longer stays stuck reporting "not connected"; a terminal
  whose host server restarted says its shell ended instead of showing "detached"
  forever; and quitting just after opening a host terminal keeps it for the next
  start.
- **Save As never overwrites a file that appeared meanwhile.** Nor does the first
  save of a new file: a file someone created at that path is left alone and the
  save says so.
- **A touched file no longer blocks saving a crash-restored buffer.** A file whose
  timestamp changed but whose content did not (a checkout, a build tool) saves
  without the changed-on-disk banner.
- **Highlighting follows a change of language.** Typing before a script's `#!`
  line repaints the whole file in its new language instead of leaving the old
  colours on every other line.
- **Missing symbols draw.** A character no configured font has (gdb's ❌ error
  prefix) is drawn with a system font that has it instead of a box.
- **The debug pane fills its column** to the top, beside the editor tabs, as the
  sidebar does; a maximized terminal stays maximized across a session restore or a
  project switch; a stage finishing after a project switch updates its own
  project; automatic port forwarding uses the host's own ephemeral port range.

- **No more lost work after a crash, a power cut or a mirror removal.** A buffer
  restored after a crash no longer saves over a change someone made to the file
  while microide was down (it shows the changed-on-disk banner instead). The
  unsaved-text backup also runs during steady typing (at least every 10 s), not
  only after a pause. Saves fsync their folder, so a power cut cannot bring back
  the previous version of a file you saved. `Remote: Remove Mirror` refuses while
  the mirror holds anything the host does not, including edits the journal never
  recorded and files that exist only in the mirror, and it refuses a mirror whose
  state cannot be read.
- **Logout, `kill` and closing the launching terminal quit cleanly.** SIGTERM no
  longer waits behind an open unsaved-changes prompt, and SIGHUP no longer kills
  microide without saving: both quit as a window close does, with unsaved text
  kept for the next start.
- **Remote terminals come back on their own.** Host terminals left running with no
  tab (after a crash, or detached by another machine) reopen on connect instead of
  waiting behind an Attach toast; with `terminal.restore_sessions` off they are
  still offered.
- **Fewer port toasts.** Only ports opened by a program started from the project
  are forwarded automatically (`remote.auto_forward_ports_source`), never ports in
  the ephemeral range, and a restarting dev server is announced once.
  `remote.auto_forward_ports_notify` turns the announcements off.
- **Errors say why.** A failed save names the cause (permission denied, no space
  left, read-only file system…); replace-all names the file it could not write;
  opening a missing path as a project says so; a project whose folder is deleted
  or moved shows a warning (and re-indexes when the folder comes back); with git
  missing from PATH the git view and git actions say git could not be run
  instead of "failed" and "No changes".

- **A focused terminal gets the keyboard.** Every key reaches the program except
  Ctrl+Shift+<key>, Ctrl+`, Ctrl+PageUp/PageDown and Ctrl+Tab: Ctrl+J is Claude
  Code's newline again (it toggled the panel), and Ctrl+P, Ctrl+Q, Ctrl+F, Ctrl+-,
  Ctrl+0, Ctrl+=, Ctrl+,, F1, F5, F6, F10, F11 and Alt+Left/Right reach readline,
  vim, htop, mc and the shell instead of the workbench. Find in the terminal is
  Ctrl+Shift+F, and moving between split terminal panes is Ctrl+Shift+Left/Right;
  `terminal.commands_to_skip_shell` still hands any binding back to the workbench.
- Escape reaches a terminal program even while text is selected in the terminal:
  it only cleared the selection, so in vim a stray selection left insert mode
  untouched and the `:w` typed next went into the file instead of saving it.
  Shift+PageUp/PageDown reach a full-screen program, which has no scrollback to page.
- **Hand cursors.** Over a terminal program that owns the mouse (Claude Code's
  fullscreen mode) the pointer is an arrow, and a hand over a control the program
  lights under it ("Jump to bottom", a collapsed tool group); hold Shift to select
  its text, which was not possible at all. Across the app, dimmed menu rows and
  the dimmed Commit button show the arrow, the terminal find bar's buttons and
  the panel's tab overflow chips the hand.
- A file dropped onto a terminal is typed into it as its (quoted) path, as in
  gnome-terminal and VS Code -- drag a screenshot into Claude Code's prompt. It
  opened in an editor tab wherever it was dropped.
- Switching projects right after starting a branch switch, push, pull, commit or
  hunk stage no longer drops it: under load the operation could be cancelled
  before it ran, after which git stayed "busy" and refused every later action.
- A notification, bell or browser request from a terminal in a background project
  shows at once, naming the project, instead of when the project is next opened.
- A maximized terminal stays maximized across a restart and when switching
  projects and back; it was restored a frame later whenever the project had a
  file open.
- With two projects on one host, "files changed on host", conflict, forwarded-port
  and reattach rows say which project they are about, and their buttons act on
  that project. A forwarded port is attributed to the project whose program
  opened it.
- A git push, pull, branch switch or commit that finishes after a project switch
  reports and refreshes its own project instead of the one in front; a commit no
  longer clears the other project's commit message. The project catches up on its
  files when it is next activated.
- The sidebar fills the band beside the editor tab strip instead of leaving a gap
  above the tree.

- **Terminal programs draw as they would in xterm.** The terminal sets
  `TERM=xterm-256color` and now implements what that entry advertises: box
  borders drawn by ncurses (dialog, whiptail, mc, tig, htop) show as lines instead
  of `lqqqk`; a run of one character sent as a repeat count (REP) and insert mode
  are honoured; `reset` soft-resets the terminal; scrolling the whole screen with
  `CSI S`/`CSI T` works on the main screen; a saved cursor comes back to the same
  screen row after output scrolled (it used to land in scrollback), and a screen
  clear right after a long burst of output no longer writes into history; origin
  mode works on the main screen; deleting or erasing half of a wide (CJK) glyph
  removes all of it; and deleting characters under a background colour no longer
  leaves default-coloured gaps.

- **A link the terminal wrapped is one link.** A URL or `path:line` that wrapped
  at the terminal's width was a link only up to the wrap; the rest of it is now
  part of the same link, underlined across the wrap, and clicking either part
  opens it.

- **Language servers hear about every file a large checkout changes.** Past the
  first 1,024 changes in one burst they were told nothing, so go to definition
  and diagnostics could answer from stale files after a big `git checkout`.

- **One odd character no longer loses a language server's whole reply.** A hover
  or completion carrying a lone UTF-16 surrogate (Node-based servers send one for
  text with broken encoding) was dropped entirely; it now shows as `�`.

- **A remote conflict with a file the host deleted says so from the start.** It
  was first shown as changed on both sides, with a Merge button that could not
  work, until the next sync corrected it.

- **A folder named like `..cache` is inside its parent.** Copying a folder into its
  own `..cache` subfolder (Ctrl+drag, or Copy and Paste in the tree) copied it into
  its own copy until the path grew too long and then reported "Failed to copy"; it
  is refused at once now. Search's live hits, conflict resolution from the commit
  view and the drop preview had read such folders as outside the project too. A
  refused tree paste shows its reason once instead of twice.

- **A misbehaving remote host cannot hang or exhaust the editor.** A host terminal
  frame could make the client append an unbounded number of lines, and screen,
  scrollback, manifest and watch-delta counts reserved memory for what the host
  claimed before any of it arrived; a fetch now also fails a host that streams more
  of a file than was asked for. A remote root typed with a trailing `/` no longer
  maps host paths onto the wrong mirror file.

- **Workbench shortcuts work from the tree, a panel or the debug pane.** Find in
  files (`Ctrl+Shift+F`), close/next/previous/move tab, split, go to line and word
  wrap were bound to the editor only, so with the tree focused `Ctrl+Shift+F` did
  nothing and the query typed next went to the tree. The `Ctrl+K` chords that act
  on the workbench (`Ctrl+K Ctrl+O`, `Ctrl+K Ctrl+<arrow>`) work there too. A
  focused terminal still keeps `Ctrl+W` and the other keys its shell uses.

- **The editor no longer goes dark while the Edit menu is open.** A repaint under
  an open menu skipped the editor whenever it fell inside the box spanning the menu
  bar and the menu, and the menu bar is as wide as the window: with the Edit menu
  (tall enough to reach the bottom of the editor) open, a caret blink or a file
  reload painted the window background over the editor until the menu closed.

- **Search results no longer blink and jump while files change.** A project search
  on screen re-runs when files change under it; it cleared its list first, so with
  agents writing the tree it emptied twice a second and the selection and scroll
  went back to the top. The re-run now replaces the list when it finishes, keeping
  the selection on the same match. A search that is not on screen is no longer
  re-run at all until it is shown.

- **An open file changed by a large checkout now reloads.** Past 1,024 changes in
  one burst (a branch switch, a generator) only the first 1,024 were handled per
  file, and the open-buffer re-check that was meant to cover the rest only ran for
  a rescan naming no file at all. An open file whose change fell past the cap kept
  its old text.

- **Text drawn over itself on partial repaints.** A surface that set its own clip
  (the editor's "reloaded from disk" banner, the status bar, the bottom panel's
  strip, plugin surfaces) replaced the repaint's clip instead of narrowing it, so
  it drew outside the region being repainted; anti-aliased text blended over
  itself there and came out bolder.

- **Remote: switching branches on the host no longer leaves deleted files in the
  mirror.** A checkout that deleted more than a quarter of the files was held as a
  possible unmounted disk. The host now says when its HEAD moved, and the mirror
  follows; files removed without one are still held — and the held-delete row now
  has **Apply** and **Disconnect** (`remote-apply-deletes`), where before it had no
  way to answer it.

- **Remote: an idle project no longer runs git on the host several times a
  second.** Each pushed git status refreshed the sidebar, whose own `git diff`
  made the host push status again.

- **Closing a shared host terminal on one machine no longer ends it on the
  other.** With two clients attached to one host terminal, closing the tab on one
  killed the shell the other was using (or not, depending on whether the close
  reached the host before the connection did). Now it only detaches that client;
  the last one to close ends it.
- **Disconnecting from a host no longer stalls git for a minute.** A git command
  running when the link dropped waited out its whole 60 s timeout, and every other
  background job of the project queued behind it; it now ends at once.
- **Git: Refresh refreshes git from any view.** It used to ask git only while
  Source Control was showing, so with the explorer up the status bar kept git's
  last answer.
- A forwarded port stays open while any connection to its host does: closing a
  remote project no longer takes a port down under a host terminal still using it.
- **Remote projects stay fresh in three more places.** A tracked file under
  `build/` or `out/` that changes on the host now reaches the mirror; opening a file
  the host just changed pulls it first, and one the first sync has not reached
  opens when it arrives — a file over 64 MiB no longer waits for the whole
  backfill.
- **Format-on-save keeps the undo history.** Applying a formatter's output used to
  reload the buffer, so after a save that formatted anything Ctrl+Z reached neither
  the formatting nor anything typed before it. The output is now one edit: one undo
  takes the formatting back, and the history before it is intact.
- `microide-server` cleans up when it stops or idles out: its terminal shells and kept processes
  are ended instead of being left running on the host, and its connection threads are joined.
- A theme file added or removed within the filesystem's timestamp granularity of
  the previous listing no longer stays missing (or listed) from the theme picker.

- **Indent guides on pathological indentation.** A line opening with hundreds of
  thousands of spaces made the guide sweep walk one column per indent step every
  frame; guides now stop at visual column 512. The one fix of the July
  audit-backlog pass that had not reached main.
- **A maximized panel no longer shows editor tabs over its header.** A collapsed
  editor strip still laid out its tabs (and the "Welcome" placeholder) at their
  minimum height; it now paints and hit-tests nothing.

- **A surface left stale when something else repainted first.** An input
  handler's "repaint my surface" fallback was skipped whenever any damage was
  already queued — a tooltip, a focus change, a background tick — so the surface it
  changed could stay as it was. The fallback now answers only to what the handler
  itself requested.

### Performance

- **Scrolling text full of rare characters stays fast.** A glyph no installed font
  has was looked up again on every redraw of its line once a document held more
  than 4,096 distinct characters; each is now looked up once.

- **Pointer moves over a mouse-tracking terminal program are reported once per
  cell**, as xterm does, not once per pixel: fewer bytes into the program and
  fewer redraws in it, and far fewer messages over the wire for a remote terminal.
- **A long sync or build repaints a few times a second, not per file batch.**
  Changes that keep arriving (a first remote sync, a build, a checkout) are applied
  at most four times a second after the first few, instead of repainting the tree
  and status bar for every watcher batch; a single save still shows at once. On a
  slow link a first sync drew ~176 frames, now at most ~68.

- **An idle remote host server no longer polls git every second**: it waits on
  file-system events for the repository's HEAD, branch, index and packed refs. The
  editor keeps each mirrored path once instead of twice.

- **Typing in a host terminal during a big transfer.** The bulk lane's window
  aimed at ~100 ms of bandwidth whatever the round trip, so a backfill or a large
  fetch queued ~25 ms in front of every keystroke's echo (60 ms / 100 Mbit/s
  link). It now aims at the bandwidth-delay product plus 5 ms: the echo is back
  within a frame of one round trip, at the same throughput.

- **Every command run on a remote host returns up to 50 ms sooner** — git for the
  sidebar, formatters, tasks: the server noticed a process's exit on a 50 ms poll
  and now gets a wakeup from the kernel. Agent activity on the host also no longer
  repaints the whole window on every sync tick.

- **Opening a remote folder the first time** is ~4.5x faster (a 4,521-file
  repository over a 55 ms link: ~20 s → 4.3 s). Each pulled file was flushed to
  disk twice; the mirror is now flushed once per checkpoint, before the manifest
  that records it.

- Decoding semantic tokens is ~37 % faster than the previous build and ~20 % faster
  than 2.12.0: the integer read is inline on every JSON consumer's hot path again.

- **Files changing on disk no longer repaint the whole window.** Each batch of
  changes (an agent writing the tree, a build, a `git pull`) answered with a
  full-window frame. It now repaints what lists files (the sidebar, an open finder)
  and the pane of a file that reloaded; a change to a file nobody has open leaves
  the editor alone. With the sidebar closed, the git refresh each batch triggers
  no longer repaints the window either.

### Changed

- **Remote: the first connection after this upgrade restarts the host server**
  (protocol 6, and the oldest it accepts is 6), which ends the terminals and
  processes it was running. A transfer's acknowledgement now carries when the
  far side received the bytes, so the bulk lane measures the link on that
  clock: acknowledgements bunched on the way back no longer read as a faster
  link and push a window's worth of output ahead of your keystrokes, and a
  transfer that slowed down for a while climbs back to the link's speed
  instead of staying at a ninth of it.
- **A host terminal open on two machines is the size of the one you type in.**
  The terminal used to take the smaller of the two windows for as long as both
  were attached, so a laptop left connected (and suspended) kept every agent's
  screen squeezed on the machine in use until its link timed out. Now the
  terminal takes the pane of whichever machine typed last, and the smaller of
  the two only until one has; the other machine shows the part that fits. It
  needs a host server from this release on.

- **The sidebar widens as far as you drag it.** It stopped at 520 px whatever the
  window's size, so a deep tree or a long search hit could not be read whole; it
  now takes everything but the editor's minimum width.

- The bottom panel's terminal tab, pane and panel logic moved from `WorkspaceShell`
  onto `TerminalPanelService`, which owns the state edits; the shell supplies only
  session launch, redraw requests and the clipboard/selection glue. The per-session
  state is `TerminalPaneState`; `TerminalTabState` is the strip tab that owns its
  panes and their weights (`TerminalPaneLayout` holds the pure weight and rect
  arithmetic). Placeholder terminal sessions in tests now report `running()` like a
  live shell until a test ends them.

## [2.12.0] - 2026-09-20

This cycle is a multi-caret, soft-wrap and word-selection correctness pass —
the VS Code verb list walked end to end against this editor, with the gaps
closed and each rule pinned by a differential test — plus the render and edit
paths that pass made measurable.

### Added

- **Add Cursor Above / Below (`Ctrl+Alt+Up` / `Ctrl+Alt+Down`) and Add Cursors
  to Line Ends (`Shift+Alt+I`).** The two multi-cursor gestures a VS Code user
  reaches for after `Ctrl+D` did not exist at all. Both step *visual* rows, so
  under soft wrap one press moves one wrapped row and every caret keeps its own
  sticky column; the vertical pair adds below every caret and dedupes, so a held
  chord grows the column one caret at a time instead of doubling it, and at the
  buffer edge it adds nothing rather than piling carets on one position.
- **Join Lines, at every caret** (`join-lines`). A bare caret joins its line with
  the one below, so a repeated press pulls a block up a line at a time; a
  selection joins every line it touches, separated by one space with the
  appended lines' leading whitespace trimmed. Each caret joins its own region,
  and two carets on adjacent lines join once instead of fighting. A collapsed
  fold is deliberately not expanded — folding a hidden block onto one line is a
  destructive edit whose result cannot be seen.
- **A vertical step off the edge of the document lands on the edge.** `Up` from
  the first visual row goes to its start and `Down` from the last to its end
  (VS Code's `allowMoveOnFirstLine`/`LastLine`), including the overshoot case —
  `PageUp` from the middle of the first screen reaches the document start.
  The editor used to clamp to the edge row and keep the column, so the key was a
  silent no-op, and vertical motion alone could never reach column 0.
  `Shift+Up` extends to the row start the same way.

### Fixed

- **Soft wrap and the scrollbar.** The editor scrollbar was sized in document
  lines while the position it displays is a visual row: a twelve-line file
  wrapping to forty-one rows in a fourteen-row pane reported a maximum scroll of
  zero — no vertical scrollbar at all — and where the bar did appear, dragging
  it to the bottom left the end of the document unreachable. Autoscroll, hover
  hit-testing, the overview ruler's lane and three copies of the merge layout
  were in the same wrong row space.
- **Double-click and word selection.** A caret sitting at the *end* of a word
  named nothing, so double-clicking the right half of a word's last glyph
  selected nothing and `Ctrl+D` after typing an identifier was dead; a
  double-click on whitespace or an operator selected nothing where VS Code takes
  the run under the pointer. Both now go through one rule, checked against a
  port of VS Code's `WordOperations.word` at every caret of 400 random lines —
  and the single-line fields (command prompt, search box, file finder) share it
  instead of carrying a second, divergent implementation. Triple-click selects
  the line terminator too, and a word-granular drag keeps the rule its click used.
- **Multi-caret edits.** `Tab` now decides per cursor as VS Code does rather than
  once for the whole set (and shifts a whole-line selection); block-comment
  toggled one caret's line and ignored the rest, and swallowed the line below a
  whole-line selection; `Ctrl+L` expanded one caret's line and stranded the rest;
  a multi-caret line cut deleted lines it never copied; edit sites are ordered by
  range with the soft tab planned per site; a touching reversed selection at the
  primary caret was dropped; and undo restored a caret set it never normalised.
- **A caret that outlives its buffer.** A split pane's carets survived its
  sibling's edit out of bounds; a column-select gesture outlived edits it did not
  make, and a click left its box anchored where the caret used to be; a text drag
  released over a changed buffer moved the wrong text, and a tab switch mid-drag
  aimed the gesture at the new file; a snippet session left pointing at text that
  had moved now follows it.
- **Compare and merge.** Accepting a side told the result pane the accepted text
  was empty; every edit now re-tracks the conflicts, not the five sites that
  remembered to; the merge toolbar buttons are painted where the clicks land; a
  multi-caret set could edit text the compare pane never drew a caret at; and the
  final-newline phantom row points at its own hunk.
- **Source-control refusals are visible.** "Discard All" could do nothing at all,
  silently: the refusal went to a feedback field no surface painted, and the
  dirty-buffer guard covered the whole project root, so one unsaved buffer
  anywhere — including a file git does not list as changed — refused the whole
  operation. The guard now covers the affected paths and names the tab, and git
  refusals reach the mouse that raised them. `Discard`'s directory gate no longer
  fails open on a stat error.
- **Plugin filesystem containment: the dangling-symlink escape.** A leaf that was
  itself a symlink to a missing file outside the project resolved to nothing,
  was appended verbatim inside the root, and passed as contained — writing to it
  followed the link and created the file on the far side. Reachable by a plugin
  holding only project-scoped write capability. Such a leaf is now resolved
  explicitly, with a bounded hop budget, and every failure fails closed.
- Folding: `Right` and `Ctrl+Right` stepped *into* a collapsed fold.
- Find: `Replace` rewrote the line that inherited a stale match's coordinates,
  and the incremental refine was unsound for whole-word on its own.
- Soft wrap: a secondary caret was drawn twice, and another not drawn at all.
- LSP: a utf-8 position is snapped to a codepoint boundary before it builds an edit.
- The diagnostics severity setting was case-sensitive, and failed open.
- The menu-bar overflow popup could not be reached by keyboard.
- Terminal: a wide glyph is kept inside a screen narrower than it is.
- Control channel: the client framed request lines the server sheds.
- Jump-to-matching-bracket did nothing on an empty pair.
- A scrollbar thumb clamped with inverted bounds on a short track.
- Twelve system cursors were created and never destroyed.

### Performance

- **Non-ASCII text is blits, not rasterizations.** Every cluster of a CJK or
  emoji row was shaped and rasterized on every painted frame — 277,520 cluster
  rasterizations over 160 frames of a 20,000-line CJK file, against 1 for the
  same sweep over ASCII. A cluster atlas keyed by the cluster's UTF-8 bytes
  rasterizes each code point once per font. The sweeps that were meant to measure
  this had stopped scrolling after two iterations and measured nothing.
- **Multi-caret editing is no longer quadratic.** An undo group merged into the
  smaller side, making a shaping verb quadratic; the undo-restore clamp was
  quadratic in caret count; a multi-caret edit copied the whole caret set once
  per caret; and an already-sorted caret set was re-sorted on every keystroke.
  `Tab` is allocation-free and the mixed remap is indexed by line.
- **A width rescan reads 784 entries, not 400k**, via a per-block maximum; and
  the width memo is kept when an edit makes the widest line wider.
- **Per-event glue is built once, not per event.** The key-input coordinator, the
  seven per-event coordinators, the action context and `ActionAvailability` are
  cached on the shell instead of constructed per keystroke, per dispatch and per
  menu row; the menu draws one popup loop into a reused row buffer, memoizes its
  LSP-readiness probe per frame, and resolves a popup row by geometry.
- Prompt text is no longer rebuilt on every painted frame; the git Sync button's
  tooltip was built every frame and shown never; per-row git action availability
  that nothing reads is no longer computed; the compare surface's per-row
  secondary-caret scan is bounded.

## [2.11.1] - 2026-09-07

### Added

- **Accepting a completion applies its `additionalTextEdits`.** The auto-import
  or `#include` line clangd, pyright and tsserver attach to a symbol from another
  file is now inserted with the completion, in one undo step, as in VS Code;
  before, the name was inserted and the file left not compiling.
- **`microide notes.txt` opens the file.** A path that names a regular file
  opens its directory as the project and the file as the first tab, as
  `code notes.txt` does; it used to fail the whole launch as an invalid project
  root.
- **Save As, and buffers for paths that do not exist yet.** An untitled buffer
  had no way to become a file: `save` refused it and nothing else could name it.
  `save <path>` names (or renames) the active buffer and writes it, creating
  missing directories; `Ctrl+S` on an untitled buffer opens a Save As prompt;
  the command line is told to pass a path instead, so a headless driver is not
  left facing a prompt. `tab <path>` and `open <path>` on a path that is not
  there yet open an empty buffer bound to it, created on save, as `code
  new.txt` does. Save As never overwrites an existing file.
- **`rename-symbol <new-name>`** renames without the prompt, so a script or
  headless driver can rename through the language server.

### Fixed
- Find widget: typing into the find box on a large file rescanned and case-folded every line that had matched the shorter query, on every keystroke — for a query matching most lines that is a whole cold scan per character (measured 48 ms per pass on a 50k-line file, against 16 ms before). The rescan is only needed when the previous query can occur inside itself (`aa` recurs at its own offset 1, `perfocc` never does); with no such overlap the cold scan skipped nothing, so every occurrence of the prefix was already recorded and the refine checks those columns directly. The whole-line fold buffer is also reused across keystrokes rather than allocated per call. The 3,000-round refine-vs-cold-scan enumeration covers both branches, and a new case pins them at their boundary.
- Multi-caret: every caret-set mutation ran the overlap merge, and the merge allocated — a scratch vector per call, sized by the caret set, plus a rebuild vector. A held column-select gesture or a run of Ctrl+D therefore allocated once or twice per keystroke, growing with the selection (400 allocations over a 400-line box select, 190 over 96 Ctrl+D presses). The merge now reuses one buffer that grows geometrically and writes the merged set back in place.
- `reopen` reloaded only the active tab from disk and left other panes showing the same file on the old buffer; it now reloads the file for every view. Renaming a file open in several panes updated the buffer's path once but left the other panes' tab records on the old name.
- Compare tabs: an external change to a file, and a project replace-all that rewrites it, now reload the compare's editable side together with the editor tabs on that file, so the panes keep sharing one buffer.
- Compare tabs: the editable working-tree side (and an editable `compare-files` side) is now a view of the same buffer as an editor tab on that file, as in VS Code's diff editor. It used to load its own copy from disk, so it diffed against the file rather than the unsaved buffer, an edit in one was invisible in the other, and saving one raised the external-change banner on the other. The diff model follows edits made through the editor tab, an external reload updates both, and closing one view of a dirty shared buffer no longer asks to discard.
- Session restore: a dirty file that was open in two panes came back as two independent copies; the second pane now shares the first's restored buffer.
- `colorscheme <name>` with a name no theme has answered ok and changed nothing; it now rejects with "Unknown colorscheme".
- Find widget: replace-all copied every line of the document into a fresh string before looking for the needle, one allocation per line for a replace that touches a handful of them; it now reads lines in place and copies only the ones it changes. A new enumeration pins the three literal replace-all paths (project replace over a file, the widget's default replace, and its case/whole-word replace) to the same text and count.
- Find widget: typing a query whose text overlaps itself could show no match for text that was there (`aab` over `aaab`): the find-as-you-type refine only re-checked the previous query's de-overlapped hits, and the needed start had been skipped as an overlap. The refine now rescans each line that had a hit with the cold scan's own loop, so it equals a fresh scan by construction; found by a new enumeration test against the cold scan.
- Editor groups: closing a pane's tab while another pane still shows the same dirty buffer no longer asks to save or discard (the buffer lives on, as in VS Code), and `close-group` on a pane holding the only view of a dirty buffer now prompts instead of silently dropping the edits.
- Editor groups: undo/redo history now lives on the shared buffer instead of each pane. With a file split across two panes, undo in one pane after typing in the other replayed a stale splice and removed the other pane's bytes. A session restored with the same file in two panes also loads it once and shares it.
- Editor groups: opening a file that is already open in another pane (`open`/`tab` from the other group, `split-right <path>`, the file tree) read it from disk again as an independent buffer, so an edit in one pane was invisible in the other and the panes saved over each other; a second view now shares the live buffer, as the plain split always did. Replace-all and a rename that discards edits reopen a file once and hand every pane the same buffer instead of one per pane.
- Control channel: a rejected command whose message repeated the previous reply (`project-next` twice with one project open, `format-document` after another "No active file") came back as a bare "command failed"; the reply now clears the panel feedback before dispatch instead of diffing it against a snapshot.
- Status bar: before the first `git status` snapshot the branch label showed a namespaced branch by its leaf (`stable-sort` for `feature/stable-sort`) and then flipped to git's short name when the snapshot landed; the HEAD fallback now strips only `refs/heads/` and re-reads HEAD on every repository change, so a `git checkout` in the terminal is reflected even when the throttled snapshot refresh is skipped.

- **Wide characters sit on the grid.** A CJK glyph or an emoji takes two
  cells and a combining mark none, as in VS Code and the terminal; the caret,
  selection, whitespace markers and mouse clicks used to drift a fraction of a
  cell for every wide character before them on the line, because the layout
  counted one cell per code point while the glyphs were drawn at the font's
  own advances. Soft wrap counts the same widths.
- **Find References, call hierarchy and workspace symbols print a real
  character column.** With a utf-8 server (clangd, rust-analyzer) the column
  was a byte offset, and clicking the row landed the caret past the target on
  any non-ASCII line.
- **`.gitignore` verdicts match `git check-ignore`** on three shapes found by
  a generated comparison: `x**/b` ignores `x.o/foo/b` (git promotes a `**`
  right after the literal prefix), `!dir/**` no longer re-includes a directory
  that `dir/` ignored, and `a**/*` ignores the directory `a` itself.
- **`.editorconfig`**: properties under an empty `[]` header (or one past the
  section cap) no longer overwrite the previous section's.
- **Copying a line with nothing selected and pasting it mid-line inserts it
  above the caret's line** (VS Code's rule) instead of splitting the line the
  caret is in.
- **Ctrl+D / Ctrl+Shift+L from the find widget move focus to the editor**, so
  the next keystroke replaces the selected occurrences instead of typing into
  the search box.
- **Line verbs on a collapsed fold act on the whole block**: delete line, a
  copy or cut with nothing selected, move line and duplicate line took the
  header line alone and left the hidden body behind.
- **A multi-caret paste with one clipboard line per caret spreads one line to
  each** from the editor too; it only ever did so in the unit tests.
- **The editor split layout survives a divider drag round trip** through the
  session file without drifting.

- **Multi-caret editing follows VS Code's cursor rules, checked against a
  reference model.** Overlapping selections (and a collapsed caret touching one)
  merge instead of leaving a caret set on which every keystroke silently did
  nothing; typing the character that is already selected collapses the
  selection past it (so "ab" over a selected "a" no longer gives "b"); Alt+click
  keeps the existing selection and removes a caret it lands on; a multi-line
  paste with a trailing newline still spreads one line per caret;
  insert-line-below/above open a line next to every caret instead of splitting
  the secondaries' lines; and a word step over a prompt selection moves
  word-wise instead of collapsing. A randomized differential test against a
  model of VS Code's rule now covers typing, Enter, Backspace and Delete.
- **A caret that moves into a collapsed fold reveals it.** Goto-line, a
  definition or diagnostic jump, undo, or a Backspace onto a fold's last line
  left the caret hidden; only the buffer search revealed folds. Frame
  preparation now applies VS Code's rule: a caret that moved into a hidden body
  expands the folds hiding it, while a fold collapsing around a stationary caret
  stays collapsed.
- **Find searches from the cursor.** Ctrl+F in the middle of a file jumped to
  the first match in the document, and Replace jumped back to the first match
  instead of moving on; the current match is now the first at or after the
  caret, wrapping to the top. In the replace widget, Enter in the find field
  steps through matches (it replaced with the box's text before); Enter in the
  replace field replaces.
- **Terminal copy and keys.** A multi-row copy padded every line to the terminal
  width; the padding is dropped (blanks inside a soft-wrapped line are kept). A
  URL ending in a balanced `)` lost its last character. Ctrl+Shift+C with
  nothing selected sent ^C to the shell; it is copy-or-nothing now. The PTY
  pair is opened close-on-exec on the creating call, and the architecture lint
  covers `openpty`/`forkpty`/`posix_openpt`. Shift+PageUp/PageDown scroll the
  scrollback by a page. Ctrl+/ and Ctrl+2..8 reach the shell as the xterm
  control bytes (Emacs's C-/ undo, readline, tmux) instead of vanishing. Under
  the Kitty keyboard protocol a bare Escape is `CSI 27 u` (it was a raw ESC,
  the ambiguity the protocol exists to remove) and Shift+letter stays text.
- **Go to Definition works for plugin-provided languages.** A language whose
  definitions/references come from a plugin provider and no language server had
  the actions greyed out in the Go and context menus ("(LSP: Idle)") and reported
  unavailable, although the command itself worked. Ctrl+click on a symbol goes
  to its definition, as in VS Code.
- **Non-ASCII identifiers are one word.** Hovering `größe` or `変数` found no
  identifier at all, accepting a completion at `größe|` produced
  `größgröße_total`, rename/hover took a fragment of the symbol under the caret,
  and a double-click in a prompt selected only the ASCII tail; all four scans now
  walk codepoints.
- **VS Code parity for the keyboard.** Esc cancels the selection (with several
  carets the first Esc removes the secondaries, the second deselects); Ctrl+Up /
  Ctrl+Down scroll a line without moving the caret; Ctrl+L selects the line and
  grows by a line per press; F3 / Shift+F3 step the find term with the widget open
  or closed; Alt+F8 / Shift+Alt+F8 step through the file's problems (new
  `next-diagnostic` / `previous-diagnostic`); F9 toggles a breakpoint on the caret
  line (new `breakpoint-toggle`); Alt+Z toggles word wrap; Ctrl+] / Ctrl+[ indent /
  outdent; Ctrl+\ splits right; Ctrl+Shift+E / G / M open the project, source
  control and problems views. Rename Symbol and Format Document are in the editor
  context menu.
- **Terminal file links and tab names.** A `path:line:col` in terminal output
  (compiler errors, grep hits) is a link that opens the file at that position in
  the editor, and printed `file://` URLs open in the editor too. Two open tabs
  with the same file name show their parent folder ("index.txt — a").
- **Command palette and outline.** Palette queries match words in any order
  (`file new` finds "New File"); a typed command line with arguments still runs
  as a command. Outline symbols are in document order (servers may return them
  unsorted). A clicked `path:line:col` Output row took the column as a byte
  offset; it is a character column.
- **Git sidebar.** Discarding a single staged new file deleted it permanently
  (Discard All already trashed such files); it is unstaged and trashed. A commit
  subject over 72 characters is a warning to acknowledge, not a refusal. The
  plain "accept both" merge choice orders current first, then incoming, like
  the file's conflict markers and VS Code.
- **Hover, signature help and completion documentation** no longer paint the
  markdown code fences servers wrap code in.
- **File tree order** is folders first, then case-insensitive with numeric-aware
  digit runs (the explorer rule), not raw bytes; the comparator is shared with
  the JSON formatter.
- **Status bar "Col"** is the visible column (a tab counts as its width, a
  multibyte character as one), and `goto line:col` takes a character column.
- **A UTF-8 byte order mark is treated as file metadata, not the first
  character.** A file that opened with a BOM kept the three bytes at the start of
  line 0: the caret sat before an invisible character at Home, typing at the
  start of the file landed after the mark, `^`-anchored highlighting and shebang
  detection missed line 1, and a project-search hit on line 1 was reported three
  columns late. The mark is stripped on open, shown as "UTF-8 with BOM", and
  written back on save, as in VS Code; a BOM file compared against its own git
  blob no longer shows a phantom change on line 1.
- **A quote typed right after a word character is not auto-closed.** `don't`
  produced `don''t`; VS Code does not pair `'`, `"` or `` ` `` when the previous
  character is part of a word.
- **Backspace between an auto-closed pair deletes both characters,** and
  Backspace in leading whitespace with soft tabs deletes back to the previous
  indent stop rather than one space (VS Code's autoClosingDelete and useTabStops).
- **A workspace edit's two inserts at one position keep their order.** A language
  server or plugin `apply_edits` with two inserts at the same place applied them
  reversed; all three edit appliers (open buffers, closed files, plugins) now
  share one ordering that matches VS Code and reject overlapping edits.
- **Child processes no longer inherit the editor's ignored SIGPIPE.** `yes | head`
  in the integrated terminal printed a "Broken pipe" error and exited 1 where it
  should die quietly; the terminal shell, git, formatters and language servers
  now start with the default signal disposition.
- **Typing over a snippet placeholder replaces its default text.** A language
  server's `foo(${1:int x})` is typed over now, as in VS Code, instead of having
  the keystroke appended (`int xy`) and the whole field re-selected after every
  character. Backspace and Delete over a field selection remove it.
- **Snippet bodies follow VS Code's grammar.** Top-level `\$`, `\}` and `\\`
  escapes, nested placeholders (`${1:foo ${2:bar}}` — editing the inner grows the
  outer, typing over the outer drops the inner), `$TM_FILENAME`-style variables
  resolved from the file, line, clock and language contract (an unknown variable
  becomes a placeholder), and transforms stepped over instead of spilling their
  regex into the document.
- **A search scope, gitignore or EditorConfig `**` no longer ends inside a path
  segment.** `a/**/b` matched `a/ab`, `**/build` ignored `prebuild`, the scope
  entry `tests` caught `mytests/x`, and an EditorConfig `[x.py]` section applied
  to `ax.py`.
- **Renaming a directory keeps its files in the index and the directory
  watched.** On the inotify backend `mv a b` deleted `b` from the index right
  after indexing it and stopped watching it until the next full rescan.
- **Case-insensitive search folds all of Unicode's simple case pairs**, not the
  Latin-1/Latin-A/Greek/Cyrillic subset: Vietnamese, accented Greek, extended
  Cyrillic, Armenian, Georgian, Latin Extended-B and fullwidth text now match
  across case in find, project search and the file finder.
- **Terminal cell widths follow the Unicode data.** ⚡ ✅ ❌ and the other
  East Asian Wide emoji in U+2600-27BF take two columns, Tangut takes two, and
  the nonspacing marks of every Indic script take none, so prompts and TUIs
  showing them stop drifting a column per glyph.
- **A pasted line break reaches the terminal as Enter** (`\r`), as VTE and
  VS Code send it, instead of a Ctrl+J byte that raw-mode programs do not bind.
- **Smart indent no longer miscounts a leading space run that ends in `!`** (a
  word-at-a-time fast path treated `!` after spaces as another space).
- **Staging a hunk from the Combined view stages that hunk.** The patch was
  written against HEAD and applied to the index, so after the first hunk git's
  anchored offsets put the next one on the wrong lines; the patch is now
  regenerated against the index for the hunk's rows. Stage and unstage sequences
  through git itself are exercised over 80 random edit sets.
- **Three-way merge groups touching changes into one conflict**, as `git
  merge-file` does; adjacent edits from both sides used to come out as two
  independent hunks that could both be taken.
- **The terminal's pending-wrap column behaves as the last column** for cursor
  reports, backspace and cursor saves, matching xterm; a paste's line breaks
  arrive as Enter.
- **A plugin's key chord binds the key, not its QWERTY position.** `ctrl+z`
  from a plugin fired on the key labelled Y on a QWERTZ layout (the built-in
  bindings were already right); chord names resolve to keycodes now. Float
  settings serialize the same in every locale.
- **One malformed setting id no longer drops the whole config record.** A key
  with a space or control byte (which a later version's tighter rule can make
  of an earlier version's key) is skipped alone, and never written.
- **Indent detection reads a 2-space file with `+4` continuations as 2-space.**
  It counted only indentation increases, so clang-format's wrapped-call
  continuations outvoted the block steps in 141 of this repository's own C++
  files. It is VS Code's `guessIndentation` now: steps in both directions,
  alignment lines ignored, 2 beating 4 when half as common, and a tab-indented
  file leaves the tab size alone.
- **Column (box) selection is a rectangle of visual columns.** It was built
  from byte columns, so over a tab-indented or accented line the box slid by
  the byte count and could start mid-character. The per-line width table now
  also records a line's leading-tab shape, so the mapping is arithmetic on
  indented code.
- **Add-cursor-at-next-match (Ctrl+D) keeps walking.** The third press re-found
  the second press's occurrence and was deduped, so two carets was the most the
  chord could make; the first press now only selects the word, as in VS Code.
- **A caret set no longer goes dead after select-all or a trimming save.**
  With several carets live, Ctrl+A then typing did nothing, and typing after a
  multi-caret cut plus a save with trim-on-save did nothing, until a plain
  caret move: select-all now replaces the caret set with its one selection,
  and carets that a clamp lands on the same spot merge.
- **Toggle-block-comment on a selection is a toggle.** The wrap collapsed the
  selection, so the second `Shift+Alt+A` inserted an empty `/**/`; the wrapped
  text now stays selected, the markers are padded (`/* text */`) and the next
  toggle strips them.
- **Toggle-line-comment and sort-lines keep the selection.** Both went through
  a line replace that snapped the caret to the region start, so a second
  `Ctrl+/` uncommented one line and a second sort acted on one line; the
  selection (or the carets) now survive, the caret shifted by the marker.
- **Format-json keeps the caret on its line** instead of jumping to the top.
- **EditorConfig follows two more spec rules**, checked against the reference
  implementation over random config trees: `indent_style = tab` with no
  `indent_size` follows `tab_width`, and a later `max_line_length = off`
  overrides an earlier limit.

## [2.11.0] - 2026-09-03

### Added

- **An n-way split editor grid, up to eight panes.** The editor area was one
  divider between two panes — one orientation and one fraction on the project
  state — so a second split could only retarget that divider. It is a split TREE
  now (`EditorSplitTree`), the shape VS Code's editor grid has: panes lay out in
  rows and columns with per-pane weights, splitting a pane the way its row already
  splits extends the row rather than nesting a pair inside it, and closing a pane
  hands its room back to its neighbours. `split-right`/`split-down` add a pane
  every time instead of stopping at two, `focus-other-group` cycles the panes in
  layout order, each divider resizes only the two panes it separates (double-click
  evens that pair), and a session restores the whole layout, not just the group
  count.
- **Drag an editor tab onto a pane to split, and back out of one to un-split.**
  VS Code's drag-to-split: a tab dropped on the left/right fifth of a pane carves
  a new pane out on that side (side-by-side), the top/bottom fifth stacks them,
  and the new pane lands on the side the drop was on so the tab arrives under the
  pointer rather than jumping to the far side. The pane that gets split is the one
  under the pointer — including a pane that is already half of a split, which is
  how a third and fourth pane get made by dragging alone. A tab dropped in the
  MIDDLE of another pane moves into that group — the way back from a split without
  having to hit its tab strip. A translucent accent overlay shows the exact region
  the tab would take before the button comes up, and a drop that would change
  nothing (the middle of the pane the tab already lives in, an edge of that pane
  when the tab is its only one, or any edge once the grid is full) offers no
  target and paints nothing.

- **Directional pane focus and movement across the editor grid.** Focus or move
  the active tab to the pane left, right, above or below the current one, rather
  than only cycling. A count-preserving edge drop stays legal once the grid is
  full, so a drag that rearranges panes without adding one is not refused at the
  cap.

### Performance

Numbers below are each change's own A/B, measured on the gated perf scenarios.
No suite-wide aggregate against v2.10.0 is quoted: scenarios were added and
several were redefined this cycle, and differencing recorded baselines across two
tags reports differences that are bookkeeping rather than product.

- **A keystroke in a soft-wrapped line no longer re-wraps the whole line.**
  `UpdateWrappedRowsAfterEdit` was 369.6 ms of the ~510 ms
  `editor_soft_wrap_long_line_typing` spends — 72% of the scenario and 3.85 ms
  per keystroke, on the most latency-sensitive path in the product — and the
  allocation tracer named the rest: one 2,097,241-byte allocation per keystroke
  from materializing the whole line to hand it to `WrapSingleLine`. The row table
  was already incremental; the wrap was not, restarting at byte 0 every time.
  Wrapping can resume, because it is a left-to-right greedy pass whose carried
  state resets at a row boundary: a row starting at visual column S examines at
  most S + `wrap_columns` columns before it must break, so a row with
  S + `wrap_columns` < `edit_column` provably never looked at the edited byte.
  369.6 ms → 249.0 ms, 3.85 ms → 2.59 ms per keystroke, and
  `editor.line_materialized_bytes` 671,116,800 → 20,972,320 over 10 iterations.
- **Compositing a row string was 200 SDL blitter dispatches.** A cache miss
  allocates a composite surface and blits one glyph per character into it; split
  by scope, that was 78.8 ms of blits against 5.1 ms of allocation. The cost was
  call count, not pixels — a 200-column row is 200 `SDL_BlitSurface` dispatches
  back to back, each with its own setup and blitter selection, on rectangles far
  too small to amortize any of it. `AsciiGlyphAtlas::BlitInto` has a direct path
  now, safe because the arithmetic is an identity rather than an approximation:
  the atlas stores white coverage, so modulating by an opaque colour is
  255 × c / 255 == c in every channel. It returns false touching nothing for any
  shape it cannot serve exactly, so the SDL path stays a live fallback rather than
  a dead branch. Glyph blits 78.8 → 24.5 ms, `RasterizeString` 84.5 → 30.2 ms,
  `Render::Rows` 132.3 → 83.4 ms.
- **Every scrolled line number was a texture build, an upload and an eviction.**
  Gutter numbers went through the same string-texture cache as chrome labels and
  churned it. `Render::GutterNumber(s)` 353.4 → 19.5 ms, texture-cache misses
  62,566 → 15,179, and `Render::Rows` over 1,956 frames 835.9 → 518.4 ms.
- **The width cache filled with document text and evicted its labels.**
  `MeasureWidth` memoized every measurement — a heap copy of the string plus a
  slot in a 4,096-entry LRU, a fine trade for a label the backend must shape and a
  pure loss for a run of ASCII the monospaced backend answers with one multiply.
  The merge and compare surfaces measure every visible row, so scrolling a large
  diff poured thousands of distinct document lines into a cache sized for labels:
  1,647 string copies in a single `merge_next_conflict_large_file` phase came from
  this one call. The cache was not warming, it was churning. Backends now answer
  `MeasureWidthIfCheap`, returning the width when they can compute rather than
  shape it, and those are served directly and never memoized.
- **A keystroke in the file finder rebuilt two 10,000-element vectors from empty.**
  Ranking was already allocation-free, but a one-character query over 10,000 files
  matches nearly all of them, so both scratch vectors grew from empty by doubling
  and were freed again, on the shell thread, per keystroke — 1.9 MB of allocation
  and as much again in copying per burst. They are members now, cleared rather
  than reconstructed, and the match set is *swapped* with its previous buffer
  rather than moved into it, since a move hands the buffer away and leaves the
  scratch empty, which is the thing being fixed. `type_and_rank` 78 → 30
  allocations, `backspace_rescan` 104 → 12.
- **The filetype memo re-detected the language on every keystroke** — memo hits
  140/204 → 204/204, and both minified-line bursts 162 → 114 allocations (−30%).
- **The window layout and pane rects are served from input-keyed memos.** On
  `editor_split_grid_workout`, layout computations 475 → 0 in the measured window
  (509 memo hits) and pane-rect builds 491 → 246.
- **A divider drag repainted the whole window per motion event** — 6.53 → 4.49
  pane areas repainted per motion event on the scenario's grid.
- **The line/column readout allocated twice per caret move** — word-motion bursts
  24 → 0 allocations, end/home jumps 8 → 0.
- **Every config save recomputed the project state directory** —
  `apply_cheap_family_all_tabs` 3,772 → 3,364 allocations (−11%),
  `apply_contract_family_all_tabs` 3,960 → 3,552 (−10%).
- **Reopening a file handed the document over instead of deep-copying it.**
  `ReopenActive` read four scroll/caret values off the freshly opened viewport
  *after* assigning it into the tab by copy — a whole-document line copy on a
  large buffer, thrown away one statement later.

### Fixed

- **A file opened into a split pane landed on a tab you could not see.** The
  tab-scroll reveal sized the strip it was scrolling by the WINDOW width, not the
  pane's. With the editor area split that is two to eight times too wide, so the
  math concluded every tab already fit and never scrolled: the pane's buffer and
  breadcrumb showed the file you had just opened while its tab sat past the right
  edge of its own strip, with only the overflow chip to hint at it. Every pane's
  strip is also re-revealed when a pane is added, removed or resized — those
  change every strip's width at once, not just the focused one's.
- **Every pane in a split painted a fully-lit active tab.** Each pane draws its
  own active tab, and they were pixel-identical, so nothing on screen said which
  pane owned focus — and the next Ctrl+P opened into whichever pane you had last
  clicked, not the one you were reading. The unfocused pane's active tab is dimmed
  now (accent, fill and label), the way VS Code's `tab.unfocusedActive*` colours
  do it.
- **The breadcrumb named the focused pane's file over every column.** The band was
  painted once across the whole editor area from the focused pane's active tab, so
  with a split open the left column's breadcrumb named whatever the right column
  was showing — a label directly above a buffer, describing a different one. It is
  per pane now: each pane at the top of the editor area gets the band over its own
  column, and panes below one have no band of their own (their column's belongs to
  the pane above). Contributed status items stay window-wide.
- **Dragging a tab out of one half of a split blanked that half.** The group the
  tab left promotes a neighbour, and only a group's *active* tab is hydrated on
  session restore — so the promoted tab was still a deferred handle, and a group
  whose active tab has no editor state resolves to its welcome surface. The half
  you dragged out of showed the Welcome screen while its own tab strip highlighted
  the file that should have been in it. Closing the active tab already ran the
  promoted neighbour through the loader; the cross-group move never did.

- Merge: the divider-fraction clamps inverted their range at degenerate widths,
  so a clamp intended to keep the divider on screen could push it off.
- Split: two identical split trees compared unequal, because `==` read the
  storage rather than the structure.
- Layout: splitting the editor emptied the tab-strip band above the sidebar.
- Layout: the pane-size clamps ran only at paint time.
- Render: a tab going dirty in a pane below the top row repainted nothing.
- `InlineVector::insert` took its value by reference, over a shifting array — an
  insert of an element from the same vector could read a slot that had already
  moved.

### Internal

- `_GLIBCXX_ASSERTIONS` is a build lane (`run-checks.sh hardened`) rather than
  something to remember, and it runs in CI.
- The partial-redraw path is painted by two gated scenarios; previously no
  scenario painted it, so event damage that never reached the clip looked
  plausible.
- The deterministic half of the perf baselines was re-recorded, closing 18 loose
  gates.
- `tools/clone-scan.py` is committed, and its exit code means something now that
  it can go green.
- Layout and pane-rect rebuilds are counted, which nothing did before.
- The allocation trace resolved libstdc++ offsets against the microide binary.

## [2.10.0] - 2026-08-17

### Performance

Measured against v2.9.0 across the 98 gated scenarios present in both releases
and unchanged in what they measure: 70 improved, 1 moved up by 2 allocations, 27
are flat, **median −6.7% on the scenarios that moved**. No suite-wide aggregate
is quoted — four pure-algorithm micro-benchmarks account for two thirds of the
suite's allocation total and none of its latency, so summing across them says
nothing about the editor. Three scenarios are excluded by the harness rather
than counted, because they now declare a different `measurement_revision`.

- **A launch reaches a usable project about a third sooner.** Almost all of the
  time to the first frame is `SDL_CreateRenderer` — traced, it is a dlopen chain
  for the GL stack (35 shared objects, libLLVM among them) plus DRM ioctls and
  display-server round trips, and a minimal SDL program reproduces it exactly, so
  there is nothing in microide to make faster there. The shell thread is idle for
  all of it, so the workspace now initializes BEFORE the renderer and the file
  index walk, the git refreshes and plugin load run inside that wait instead of
  queueing behind it. The window is also created borderless instead of being
  created bordered and then having the decoration retracted, which on Wayland
  built and tore down compositor-side state and forced a blocking sync. Alongside
  those, the tree walk stopped building a relative path for every file it was
  about to reject (this repo visits ~52,000 entries and keeps 8,000), and six
  places that paired `file_size()` with `last_write_time()` — two syscalls for one
  inode, and three or four where a caller classified first — now take one stat.
  On this repo, interleaved launches, median: time to a queryable file index
  214 → 142 ms, `newfstatat` calls at launch 21,989 → 13,904, and the window-chrome
  setup 10.41 → 0.01 ms. Time to the first FRAME is deliberately not quoted: it is
  dominated by `SDL_CreateRenderer`, which varies 60–86 ms run to run and which
  none of this changes — the reorder's own A/B has the first frame flat (100.4 →
  101.9 ms) while index-ready moves by 52 ms, which is exactly what reordering the
  same serial work should do.
- **The whole-tree project rescan is 41% faster** — the sidebar Refresh button, an
  exclude-glob edit, the forced project-change check. It derived every entry's
  relative path by normalizing the entry AND the (constant) project root, then
  normalizing the result again, having already copied the entry's path and built a
  string to ask whether the name was hidden. 98–108 ms → 57–61 ms on this repo. It
  also had no profiling scope at all, so a slow refresh was unattributable.
- **Typing got cheaper by a quarter to a third on a large file.** Detecting a
  buffer's language materialised up to 64 owned head lines before every check —
  once per content revision, i.e. per keystroke, from two independent callers —
  and the signature scan that reads them only runs when a filename match is
  *ambiguous*, which for an ordinary `.cpp` or `.py` path is never. It reads a
  bounded head line on demand now, so the ambiguous case allocates nothing
  either. Alongside it, three separate per-keystroke paths stopped normalising a
  path that was already normal (`file://` URI construction for the language
  server, the breakpoint store's lookup key): `lexically_normal()` is about a
  dozen allocations and a no-op for the paths the editor actually holds.
  `first_line_edit_latency_large_file` 13,189 → 8,333 allocations (−36.8%),
  `mid_file_edit_latency_large_file` 11,024 → 7,681 (−30.3%),
  `editor_typing_minified_line` 3,164 → 2,196 (−30.6%), with every editor scroll
  and paint scenario 4.5–7% lighter from the shared fixes.
- **The file finder stopped rebuilding 512 rows to show twenty.** Ranking was
  already allocation-free, and then every keystroke freed 512 result strings and
  allocated 512 more. The rows are overwritten in place now, keeping the tail so
  a backspace grows the list back into buffers that are still there. Typing in
  the finder over a 10,000-file project: 4,672 → 538 allocations per keystroke
  burst (−88.5%), backspace 1,861 → 288, opening the finder 577 → 66.
- **A soft-wrapped frame rebuilt every visible row, and each build re-measured
  the whole logical line.** The wrap render path had no cache at all, where the
  unwrapped path has had one for months, and it handed the row builder no line
  facts — so painting one row of a wrapped megabyte line walked the megabyte
  first, once per row, per frame. Wrapped rows now go through the same
  visible-line cache (a wrapped row is exactly the windowed slice it keys on) and
  take their line's width from the wrapped-row table, which already knows it.
- **Diff rows stopped storing identical tokens twice.** An unchanged row whose
  two sides are byte-identical highlights to the same token run, and the compare
  tokenizer kept an owned copy for each pane. Jumping through the hunks of a
  large diff: 23,493 → 12,516 allocations per burst (−46.7%), and the scenario
  total −23.8%.

- **Dragging a tab repainted the whole window on every mouse-motion event.** The
  drag was handled at the very bottom of the motion path, so each event first ran
  the entire hover pipeline — two tooltip resolutions, two interactive-rect hit
  tests, the sidebar/status/floating-widget probes — computing hover state a drag
  cannot change, and then asked for a full-window redraw. It now sits with the
  other pointer-owning drags near the top and damages only the strip it moves.
  The strip's memoized tab list also stopped being deep-copied (three strings per
  visible tab) on every motion event, press and wheel tick, and the editor layout
  is no longer computed twice per event. Measured headless over a 12-tab strip:
  ~14 µs per motion event to a steady 4.7–5.2 µs, with the repaint saving on top
  of that.

### Added

- **Reordering an editor tab from the keyboard.** Ctrl+Shift+PageUp / PageDown,
  VS Code's Move Editor Left / Right, clamping at the ends rather than wrapping.
  The `tabmove` command has always accepted a relative offset; nothing reached it
  from the keyboard.
- **A tab drag auto-scrolls an overflowing strip** held at its edge, so the
  off-screen end of the strip is reachable by drag. Escape abandons a drag in
  flight, and so does the window losing focus.

### Fixed

- **A diff opened at the top of the file, and typing after navigating a hunk
  edited line 0.** Two halves of one missing mapping. A comparison opened with its
  selection on row 0, which for anything but a file whose first change is at the
  top is unchanged context — on a 12,000-line file it is the whole screen; it
  reveals the first change now, as VS Code's diff editor does, on every fresh open
  (working tree, branch head, commit picker, plain compare) while re-activating an
  already-open comparison still restores the reader's own selection. The second
  half was worse than cosmetic: the selection is a presentation row and the
  editable right pane edits model lines, and nothing mapped one onto the other, so
  jumping to a change 300 lines down moved the highlight and left the caret behind
  — type, and the edit landed off screen at line 0. The caret follows the
  selection now.

- **On a HiDPI display, every frame was a full-window redraw.** The retained scene
  texture is what lets a partial frame re-present the regions that did not change,
  and the check that decides whether to allocate it compared a size in logical
  units against one in device pixels. Those differ whenever the display scale or
  the UI scale is not 1.0 — so on a scaled desktop the texture was never created,
  every frame fell back to drawing straight to the window, and dirty-rect
  analysis, clip coalescing and the retained re-present were dead code. Measured
  on a scale-2.0 session: 16 of 16 frames were full redraws before, 13 of 15 are
  partial after, at 0.51 ms per clip against 4.2 ms for a full frame. Rendering
  output is unchanged (70 pixels of a 1600x1000 capture, a blinking terminal
  cursor). The headless test driver reports a display scale of exactly 1.0, which
  is why nothing caught this; there is now a test that drives the scaled case
  directly and two counters that report the ratio in any session.
- **Every launch re-applied the project settings the project open had just
  applied**, for anyone who had `project.files_exclude` or
  `project.follow_out_of_root_symlinks` set. The first painted frame compared the
  restored configuration against an empty "last applied" record, concluded the
  user had just edited it, and paid a whole-tree index rescan plus a complete
  re-arm of the file watcher — a second full tree walk and one kernel watch
  registration per directory. On this repo that was 214 ms of walking and a 49 ms
  scan per launch, all of it discarded.

- **A tab drag landed where the cursor was, not where the tab was drawn.** The
  drop slot was resolved from the raw pointer, so where inside a tab you grabbed
  it decided where it landed — grab a wide tab near its left edge, push right,
  and the tab visually covered its neighbour a long way before anything moved. It
  now probes with the dragged tab's own centre, the way Chrome and VS Code do. On
  a scrolled strip a drop past either visible edge used to teleport the tab to a
  slot nobody could see; both ends now pin to what is on screen. Dropping a tab
  mid-glide snapped its neighbours to their new slots instead of letting them
  finish easing, and a tooltip opened before the drag stayed up for the whole
  gesture, naming a tab that was no longer under it.
- **A tab drag survived the window losing focus** — the strip kept a lifted tab
  and a floating ghost pinned to a pointer that had stopped talking to us — and
  survived a project switch, leaving slide offsets indexed by the old project's
  tabs. The focus-lost handler already ended every other drag for exactly this
  reason.
- **Help/About documented two-directional actions in one direction.** The chord
  lookup kept only the first binding per action, so Switch Tab advertised
  Ctrl+PageDown and never Ctrl+PageUp.
- **Moving the caret up out of a soft-wrapped line did nothing.** Wrapped rows
  are contiguous in visual columns, so the wrap point is one text position that
  two rows can both claim, and it always resolved to the later one. A preferred
  column past the target row's width clamps to exactly that point — so Up onto a
  shorter wrapped row resolved straight back to the row it had just left, at any
  repeat count, and Down from a wide row skipped the short row beneath it.
  Neither is an edge case: rows break at whitespace, so consecutive rows
  routinely differ in width. The caret now carries an explicit wrap-boundary
  affinity (VS Code's `PositionAffinity`) and renders at the trailing edge of the
  row it was moved onto.
- **Vertical motion drifted sideways across a hanging indent.** The sticky column
  measured the offset into the wrapped row rather than the on-screen cell, so
  every crossing between a line's first row and its indented continuation rows
  moved the caret by the indent width.
- **Resizing a soft-wrapped pane jumped to an unrelated part of the document**,
  and widening it could leave the view scrolled past the last row, painting an
  empty editor. A wrap-width change renumbers every visual row; both it and the
  wrap toggle now re-anchor on the logical line that was at the top of the view.
- **A click past the last glyph of a wrapped row put the caret on the row below**,
  and a right-click on a continuation row retargeted the caret to near the start
  of the whole wrapped line (it placed by screen column, which reads as an
  absolute column in the logical line).
- **Whitespace markers sat one cell right of the grid after a multibyte glyph**,
  accumulating along the line: the whitespace builder the app paints from stepped
  one byte per cell. The renderer's fallback path already stepped by code point;
  the parity test between them could not see it because its fixture was ASCII.
- **A soft-wrapped line with a diagnostic repeated its gutter marker** on every
  continuation row; diagnostic and execution-line markers mark the logical line,
  so they draw on its head row only.
- **The retention gate could report a 476% regression on an unchanged binary.**
  `p50_net_heap_bytes` is a median over a series that settles as caches fill, so
  its value depends on how many iterations were taken — five of twelve editor
  scenarios were red at `--iterations=5` and green at the recorded 10. The gate
  now declines a comparison against a baseline recorded over more iterations and
  says so, the same rule the resident gate already had. One retention baseline
  turned out to be 3.7x too loose as a result and is tightened.

### Internal

- Perf baselines record a `measurement_revision`, and the harness refuses to gate
  a run against a baseline recorded at a different one — so a scenario that
  changes *what it measures* produces a "rerecord this" failure instead of a
  phantom regression. `tools/perf-release-diff.py` applies the same rule across
  two releases' baselines and reports the excluded scenarios by name, replacing
  the prose caveat the 2.9.0 notes had to carry.
- The seven git-workstation perf fixtures are generated by a Python script with
  the same `--ensure` contract as every other fixture family, wired into ctest,
  so a fresh checkout can run the git, diff and merge scenarios. Their manifest
  covers `git status --porcelain` as well as the worktree, so a scenario that
  leaves a file staged gets a clean tree on the next run instead of handing its
  leftovers to the next measurement.
- The perf drift reporter honours the harness's own per-metric enforcement. A
  baseline whose timing half was recorded away from the reference lane is
  advisory, and the reporter had been reading each metric's raw pass/fail while
  ignoring that — turning ten switched-off metrics into red GATE FAILURES on a
  run whose own verdict was PASS and whose allocation gates had drifted up
  nowhere. They now print under ADVISORY, which states that they cannot fail the
  run and that re-recording arms them; the reporter's envelope-pressure count
  agrees with the harness's headroom line instead of contradicting it. The
  bucketing has a `--selftest` in the default ctest lane, carrying the negative
  control as well as the positive one, and `perf-gate.sh` now reads the drift
  comparison's exit status on a first recorded run instead of discarding it.

## [2.9.0] - 2026-08-07

### Performance

All figures are from the project's reference runner. Measured against v2.8.1
across the 92 gated scenarios present in both releases and unchanged in what
they measure: **median p50 allocations −49.4%**, and 7.18M → 2.92M allocations
in aggregate (−59.3%). 75 scenarios improved, 16 are flat, and one moved up —
`git_sidebar_activate`, because the harness now runs every scenario in its own
cold child process with an isolated app-root instead of letting it inherit warm
allocator and config state.

Two scenarios are excluded from that comparison rather than counted as
regressions: `terminal_alt_screen_toggle` and `terminal_scroll_long_output` used
to scroll and toggle an *empty* buffer, because the harness never spawns a real
shell, so they measured a terminal holding one blank line. They now feed 4,000
lines through the emulator and measure what they are named for. No suite-wide
wall-clock figure is quoted: v2.8.1's baselines predate the per-iteration clock
calibration the harness now records, so the two sets are not comparable on
duration.

- **Four interactive models stopped rebuilding themselves from scratch.** Reading
  the allocation tracer across the perf suite's unread phases turned up the same
  shape four times: a row list cleared and re-pushed, so every string every row
  owns is freed and reallocated on the next pass — which for a search box is the
  next keystroke — plus hash maps built per pass over keys that are already dense
  array indices. Typing in the Settings search box allocated 417,644 times per
  rebuild and now allocates 6,153; the Breakpoints panel 110,604 and now 2,706;
  a keystroke inside a snippet with many mirrors 23,430 and now 3,634. The
  Breakpoints panel also stopped deep-copying every file's whole breakpoint vector
  (88 KB a pass) just to walk it once.
- **A multi-caret edit stopped copying the caret set once per caret per
  keystroke.** Every edit recorded inside an undo group captured the editor's view
  state three times, each capture deep-copying the whole secondary-caret vector,
  and the group discards all of them. With one edit per caret that is quadratic: a
  256-caret grouped indent allocated 12.9 MB and now allocates 381 KB.

- **Opening a file that is already open no longer re-reads it from disk.** The
  existing-tab branch of "open file" ran a full reload unconditionally: read the
  whole file, build a fresh buffer, swap it into the tab and drop every derived
  cache it held — line widths, syntax highlighting, folds, undo history — to
  arrive at byte-identical content. That is what jumping to a file you already
  have open did, and what regaining window focus did once per open buffer. The
  reload now stats the file first and skips when nothing changed underneath it,
  matching VSCode, which simply focuses the tab. On the 50k-line fixture:
  reopening it went from 5.51 ms to 0.26 ms (3,660 → 1,005 allocations), and a
  session-restore jump deep into a large file from 9.38 ms to 3.24 ms (3,880 →
  791). A file that *did* change on disk still reloads.
- **Copying an editor view keeps its line-width table.** The copy deep-copied the
  table and then immediately discarded it, so the next scroll clamp rebuilt the
  width of every line in the document. Combined with the reload above, a large
  file went from two whole-document width rebuilds per open to none.
- **The horizontal scroll clamp no longer measures the whole document to clamp an
  offset that is already zero** — which is every file when it opens and every
  restored background tab. Six further gated scenarios stopped walking the
  document entirely (the three staging scenarios, next-hunk, external-change
  refresh, compare scroll).
- **An edit that widens lines no longer rescans the document for its widest
  line.** The widest line is memoized, and the memo was dropped whenever an edit
  wrote a line at least as wide as the current maximum — so commenting out 1,000
  lines of a 50k-line file rescanned 50,000 entries sixteen times over for a
  maximum that was already in hand.
- **Held column selection** (`Ctrl+Shift+Alt+Arrow`) no longer reallocates its
  caret set on every keystroke. A 400-step gesture went from 1,200 allocations to
  30. The scratch buffers added in v2.8.1 were being refilled through
  `reserve()`, which allocates exactly what is asked for rather than growing
  geometrically, so a set that grows by one line per keystroke reallocated every
  time.
- **Scrolling a large file** reuses the evicted line-layout entry instead of
  destroying it and building a fresh one: −5.7% allocations and −8.6% wall on
  sticky-scroll, −8.2% on fold-viewport refresh, −7.5% on indent-guide paint.
- **Opening a merge tab** builds its model in roughly half the time (40.7 →
  22.5 ms on a many-hunk merge); the hunk-grouping phase alone is 5x faster. It
  was copying every changed line four times over.
- **The terminal** no longer allocates and frees one buffer per visible row on
  every frame of output or scrolling.
- **A line operation over a selection is one document edit, not one per line.**
  Toggle Comment over 1,000 lines performed 1,000 separate piece-tree splices —
  each with its own joined replacement string, revision bump and line-cache wipe —
  because a same-count replacement was written line by line, which was the cheap
  form back when the document was a vector of strings. 89,588 → 33,586
  allocations, and 2.7x faster.
- **A multi-caret edit now costs its carets, not the distance between them.** An
  undo entry could only describe one contiguous line range, so eight carets 1,200
  lines apart captured 8,401 lines for the before image and 8,401 for the after —
  and retained both — on every keystroke. `Ctrl+Shift+L` on a common token puts
  carets across a whole file, which made each keystroke after it copy the file
  twice. The entry now records the ranges the edit actually touched: 76,456 → 933
  allocations on the eight-caret scenario.
- **Opening a diff no longer materialises both files to read sixty-four lines of
  them.** Syntax-state detection inspects a bounded head, but the compare build
  handed it whole documents — the left side split into owned strings, the right
  asked for a full-document snapshot that was then retained. −33% and −42%
  allocations on the two large-diff scenarios.
- **Scrolling with a selection stopped building a column-mapping table per row.**
  On a line with no tab and no multi-byte character, byte offset already IS visual
  column, so the table is the identity function; it was two heap vectors per
  visible row, and 87% of a compare scroll frame's allocations. The editor scroll
  scenarios moved with it (−47% each), through the shared diagnostic-underline
  path.
- **Editor hover stopped dispatching a plugin query per frame when no plugin
  provides hover.** Hover resolution runs on every painted frame the pointer
  spends over text, and during a scroll the cell under a stationary pointer
  changes every frame, so it resolved a path and dispatched a worker query whose
  only possible answer was already known. −33% allocations on indent-guide paint.
- **The git sidebar's file tree is grouped on path text rather than path
  algebra.** The sort comparator re-derived each row's key from scratch on both
  sides of every comparison, and the refresh re-normalised paths that had been
  normalised on the way in. A 1,000-file status went from 112,519 to 24,710
  allocations opening its first changed file; the large-repo and many-untracked
  refreshes and the staged-commit panel all fell by 60-78%.
- **A git refresh stopped deep-copying the whole repository state twice** — once
  to publish it and once for a caller that wanted two numbers out of it.

### Changed

- **Code folding was rewritten to be incremental.** Fold ranges used to be
  re-derived for the whole document on every keystroke, which was ~26% of a
  keystroke on a 50k-line file and O(document) by construction. The document is
  now partitioned into ~256-line blocks, each holding a reduced summary of the
  brackets and indent levels it leaves open, and ranges are resolved for the
  viewport's line window rather than materialised for the entire file. Typing
  deep in a large file measured 20% faster overall.

  Two behaviours changed with it. A construct whose closer sits far below the
  viewport now gets its fold marker on the first frame instead of only once you
  scroll near the closer (constructs spanning more than 8192 lines still wait
  until the viewport is nearer). And a collapsed fold outside the resolved part
  of a very large file no longer silently re-expands after an edit.

### Fixed

- **A multi-caret shaping op now edits the caret lines, not everything between
  them.** With carets on lines 10 and 100 and no selection, `Ctrl+/` commented all
  91 lines, `Tab` indented all 91, and `Alt+Down` dragged all 91 past line 101.
  VSCode does two. The line range is resolved as a set of disjoint regions — one
  per caret, with overlapping or adjacent ones merged — and each op emits one edit
  per region inside a single undo step. Each region also decides for itself, again
  matching VSCode: a caret sitting in a commented block uncomments while a caret in
  an uncommented one comments, and each region comments at its own indent. A
  selection spanning lines is unaffected: it is one region and still applies to
  every line it covers.
- **The file finder understands a `/` in the query.** `editor/tv` means "something
  starting tv, in a directory matching editor", but the query was scored as one
  string against the whole path — which threw away every filename signal the
  ranker has, because a `/` cannot appear in a filename. Those queries barely
  ordered at all: `util/str` scored `StringUtil.h` and `StringUtil.cpp` at exactly
  the same number. The query is now split at the last separator, matching VSCode:
  the tail ranks against the filename and the head narrows the directory.
- **Sustained large multi-line editing no longer grows memory without bound.**
  The piece tree's insert buffer is append-only and nothing reclaimed it below a
  4 GiB backstop that in practice never fires, so a session doing repeated
  large-selection edits (toggle-comment, multi-caret line moves, formatting) grew
  its resident set forever with no way to get it back short of restarting.
  Measured at ~2.7 MB per sixteen 1,000-line toggles. Retained edit history is now
  bounded relative to the live document.

## [2.8.1] - 2026-08-04

A packaging fix that matters more than everything else here combined — every
release through v2.8.0 shipped a `.deb` that could not start on a machine other
than the maintainer's — plus editor-configuration fidelity, two memory-safety
fixes, a performance pass over the preference walk and the multi-caret rebuild,
and the validation lanes that were written but never actually ran. No public API
or persisted-format changes.

### Added

- **Drag and drop from the desktop.** Dropping a file on the window opens it as a
  tab; dropping a folder opens it as the project. Dropping a file while no
  project is open opens its parent folder first, so a drop onto the welcome
  screen does something. `SDL_EVENT_DROP_FILE` was simply never in the event
  switch before — the window silently ignored every drop. Non-regular files are
  rejected rather than handed to the editor, because opening a fifo blocks
  forever.
- **Keyboard column (box) selection**, `Ctrl+Shift+Alt+Arrow`, matching VSCode.
  The mouse form (`Shift+Alt+drag`) already worked; with no pointer there was no
  way to make a rectangular selection at all. The moving corner keeps a *virtual*
  column, so dragging a box down across a two-character line and onto a long one
  restores the full width instead of staying narrow. Registered in the keybinding
  registry, so it is listed in the keyboard-shortcuts overlay and can be rebound.

- **`.editorconfig` support.** A project's `.editorconfig` now decides
  `indent_style`, `indent_size`, `tab_width`, `end_of_line`,
  `trim_trailing_whitespace`, `insert_final_newline` and `max_line_length` for the
  files its sections match. It wins over the equivalent microide setting —
  matching VSCode, where EditorConfig overrides both the configured indent and
  detect-indentation — while properties it does not name fall through untouched.
  `root = true`, nearest-file precedence, `unset`, and brace/star globs all
  behave as the spec asks. Note that EditorConfig's `**` crosses `/`
  unconditionally, which is *not* how gitignore and VSCode read the same
  characters; the glob matcher takes the dialect as a parameter rather than
  quietly picking one. Resolution is memoized per path, so a project without an
  `.editorconfig` costs one hash lookup per tab. Toggle with
  `editor.editorconfig.enabled`.
- **Language servers hear about on-disk changes the editor did not make.** A
  server that registers for `workspace/didChangeWatchedFiles` through
  `client/registerCapability` now receives create/change/delete notifications for
  the paths it asked about — so a `git checkout`, an external formatter, or a
  file created outside the editor no longer leaves the server reasoning about a
  tree that has moved. `RelativePattern` bases and the `WatchKind` bitmask are
  honoured, so a server that subscribed only to deletions is not woken for edits,
  and `unregisterCapability` drops the subscription. Registrations are bounded
  (64 registrations, 128 patterns each): the list is server-controlled input and
  the match runs on the shell thread for every file in a change batch.

### Fixed

- **The published `.deb` could not start on any machine but the one that built
  it.** The packaged binary needed `libSDL3.so.0` and `libSDL3_ttf.so.0`, listed
  neither in `Depends:`, carried no `RUNPATH`, and bundled no library.
  `apt install ./microide.deb` satisfied every declared dependency and the binary
  then died in the loader. `CPACK_DEBIAN_PACKAGE_SHLIBDEPS` delegates to
  `dpkg-shlibdeps`, which can only emit a dependency for a library owned by an
  installed `.deb`; no Debian-family distro packages SDL3, so it is built from
  source into `/usr/local`, maps to no package, and shlibdeps silently emits
  nothing. Every release from the introduction of SDL3 onward was affected.
  Linked libraries that dpkg does not own are now bundled into
  `/usr/lib/<triplet>/microide` behind an `$ORIGIN`-relative `RUNPATH`, and
  `scripts/ci/verify-deb-runtime.sh` launches the packaged binary with the loader
  cache inhibited before `release.sh` will sign it. CI additionally installs the
  package into a stock `ubuntu:24.04` container and runs it.
- **A stale language, served silently.** The active viewport's language was
  cached by path alone, so a buffer whose language comes from its *content* — a
  shebang with no extension — kept reporting its first-detected language to every
  LSP and provider caller no matter how the content changed. Editing
  `#!/bin/sh` to `#!/usr/bin/env python3` now re-detects.
- **`.editorconfig` was resolved against a stale project root.** A project-catalog
  slot that had been reset carried its root but a fresh resolver, and an unset
  root resolves to "no opinion" — silently, so the file simply stopped applying.
- **A commit finishing after its project tab closed wrote into freed memory.** The
  git commit runs on a worker thread and posts a completion that resolves back to
  the state that started it — state that lives inside the project, and is
  destroyed when the tab closes. The existing guard only covered "a newer commit
  was dispatched". Looking at it turned up two quieter cases the original report
  did not: returning to the welcome screen, and closing *any earlier* project tab,
  both move a fresh state over the old storage, so the completion landed on live
  memory belonging to a **different project** and published the result into the
  wrong project's commit panel. The operation is now held by an RAII token whose
  destructor, move and copy all give it up, so every teardown path the project
  catalog has goes through it rather than through a hook someone has to remember.
  The commit itself still lands on disk; only the panel update is dropped.

### Performance

- **The preference walk no longer costs anything per open tab.**
  `ApplyEditorPreferencesToAllTabs` runs on every settings change, project
  activation and session restore, over every tab in every editor group. It was
  re-reading seven shell-global settings per viewport, re-detecting each buffer's
  filetype, and building each tab its own deep copy of the language contract —
  four vectors and three strings apiece. Settings now resolve once per walk;
  filetype detection is memoized on the viewport, keyed on the inputs detection
  actually reads; and same-language tabs share one contract view. On the
  reference runner the contract phase went 50,020 → 10,752 allocations and
  2.640 → 0.410 ms, the whole scenario 104,799 → 63,771 allocations. Running it
  at 10 tabs instead of 40 now leaves both phases within 2 allocations of their
  40-tab numbers: the per-tab cost is gone rather than reduced.
- Four independent filetype caches had accreted around the codebase, each added
  by a caller who noticed detection was not free. They are one memo now, and an
  architecture rule keeps a fifth from growing.
- **A held column-select gesture no longer allocates per keystroke.** Box
  selection rebuilds its whole caret set on every arrow key, and the scenario
  added this cycle showed two of the three allocations behind that were pure
  ceremony — a range vector and a candidate vector, both rebuilt from scratch each
  time. Reused buffers make a gesture allocate on its first keystroke and never
  again: 4,247 → 3,319 allocations over the measured burst. The caret set was also
  sorted unconditionally, although both callers already emit it in document order
  (the box walks lines downward, the Ctrl+D scan walks the buffer forwards), so
  that is now an O(k) check instead of a sort. On the reference runner:
  `multi_caret_remap_burst` 19.36 → 18.31 ms, `editor_add_cursor_next_match`
  4.49 → 4.20 ms, `editor_shaping_multi_caret` 11.21 → 10.86 ms.

### Internal

- **Line coverage is measured, with per-area floors.** Wall time, allocations,
  three sanitizers, twelve fuzz targets and a vacuity-probed architecture lint
  were all gated; nothing measured whether a line ever ran. It found
  `WorkspaceShellRenderMerge.cpp` — 568 lines, 0 of 11 functions executed by the
  whole suite, on the surface the product is built around. Sanitizers cannot find
  a defect in code that never runs, and the lint's rules for that file are
  structural. Now covered (0.00% → 74%), and `tools/run-checks.sh coverage`
  enforces a floor per area rather than one global number, which
  `workspace/registries` at 96% would otherwise satisfy on its own.
- **The perf harness measures CPU time and resident growth.** The priority order
  is speed, correctness, low CPU, low memory; all 93 baselines carried only wall
  time and allocation counts, so priorities 3 and 4 were stated but not gated. A
  change that held its latency by burning three extra cores read as neutral.
  `cpu_ms` sums every thread, `rss_growth_bytes` is per-iteration resident delta,
  and both are now recorded across the suite. The first full sweep came back
  clean — 92 of 93 scenarios at a CPU/wall ratio ≤ 1.06, 90 recording zero
  resident growth — and turned up one real defect the allocation oracle cannot
  see by construction (filed as TD-2026-08-04-130).
- **The tech-debt ledger is a queue again.** 555 of its 637 entries were resolved
  or won't-do, including a 215-entry section titled "Still open" in which every
  entry was closed. 5,979 lines → 1,180, with the closed record archived and the
  split verified item-by-item. `ROADMAP.md` is retired: last reviewed
  2026-06-17, absent from the source-of-truth list, and forbidding work that had
  shipped in v2.0.0.
- **Contributor onboarding.** `CONTRIBUTING.md` and issue templates, and the
  repository finally has a description, homepage and topics.
- **CI actually runs.** `.github/workflows/checks.yml` wires the validation lanes
  that already existed as scripts but had never executed on a push: tests, the
  perf-harness test build (which is what arms the counting `operator new`), ASan,
  UBSan, TSan, and a fuzz smoke run. Perf *baselines* are deliberately not gated
  there — they are only meaningful on the reference runner — but a baseline move
  is surfaced on pull requests.
- `src/workspace` is split into subsystem directories (`shell/`, `render/`,
  `coordinators/`, `services/`, `registries/`, `actions/`, `state/`, `lsp/`,
  `debug/`, `git/`, `persistence/`, `control/`). The architecture lint iterates
  recursively and selects by filename, so correctly-named files stay covered
  wherever they sit; twelve rules that had been iterating non-recursively were
  fixed in the same change, which is a silent way for a lint to go blind.
- `active-work.md` is direction again rather than an accumulated inventory; the
  UI rules it had collected moved to `dev-docs/project/ui-invariants.md`.
- **The terminal's session reset is one helper, and its test twin is no longer a
  hand-kept copy.** Starting a session and starting a test placeholder still spelled
  out the same label/geometry/bookkeeping block separately — including a duplicated
  comment explaining why geometry has to be seeded before the reset, which is the
  drift warning rather than the drift. The test-side reset restated ~35 fields
  inline and had already fallen behind: it never cleared the pending OSC-52
  clipboard payload, so a fixture could start with a stale one attached.

## [2.8.0] - 2026-08-03

The largest cycle so far, in three parts. New capability: the language server's
call hierarchy, code lenses and occurrence highlighting; find in the terminal;
branch, sync and stash from inside the Git surface; scoped project search; and
column selection with the mouse. A UI/UX consistency pass over how every surface
answers the mouse, the keyboard and the hovering pointer — with a second pass
driven by screenshots of each one, which is what turned up the text cut mid-word
and the quick-open modals not agreeing on where they sit. And a sustained
performance campaign against typing, scrolling, highlighting and file-open on
large files, measured end to end on the reference runner. No public API or
persisted-format changes.

### Added

- **Call hierarchy.** `call-hierarchy [incoming|outgoing]` answers "who calls
  this?" and "what does this call?" through `prepareCallHierarchy` chained into
  the calls request, rendered as navigable `file:line:col` rows in the same
  formatter Find References uses. Direction is not just a method name: incoming
  calls navigate to the call sites *inside* each caller, which is what someone
  tracing a symbol wants to read, while outgoing calls navigate to each callee's
  own name. A server without `callHierarchyProvider` says so rather than
  reporting "no callers" — that a server cannot answer is not evidence about the
  code.
- **Code lenses.** `textDocument/codeLens` renders line-level server actions
  ("2 references", "Run test") end-of-line, or as above-line strips under
  `plugins.code_lens_above`, and clicking one runs it. `codeLens/resolve` is part
  of the feature rather than a later addition, because rust-analyzer and
  typescript-language-server send lenses title-less; the original lens
  round-trips verbatim so servers can correlate through their private `data`.
- **Occurrence highlighting comes from the language server.** The editor used to
  highlight other uses of the symbol under the caret by scanning visible lines
  for the same spelling — which paints an unrelated local in another scope,
  misses a shadowed name, and cannot tell a write from a read.
  `textDocument/documentHighlight` answers instead where a server can, with write
  highlights taking the strong tint; everything a server cannot answer keeps the
  textual scan. A resting caret costs four integer compares per frame.
- **Find in the terminal.** Ctrl+F over a focused terminal opens a find bar in the
  same compact card the in-file find uses. Every hit highlights in the grid, the
  current one in the active-match tint, and the counter reads `n/m` (`n/m+` when
  the 5000-match cap truncates the scan). Enter and Shift+Enter step between hits
  and scroll them into view; the first search lands on the *newest* hit, because
  a build log is read from the bottom. `Aa`/`ab` (Alt+C / Alt+W) toggle case and
  whole-word. The bar is non-modal — clicking the terminal underneath keeps it
  open and returns focus — and Escape hands the keyboard back so readline's ^F
  stays one keystroke away. Also reachable as `terminal-find [query]`.
- **Branch, sync and stash, from inside the editor.** Nine actions —
  `git-switch-branch`, `git-create-branch`, `git-fetch`, `git-pull`, `git-push`,
  `git-publish-branch`, `git-sync`, `git-stash`, `git-stash-pop` — from the
  command palette, the Git menu and the control channel. The Source Control
  sidebar gains a second action row: the current branch (click to open a
  filterable branch picker over local and remote refs) and a Sync button carrying
  the ahead/behind counts, so the button says what syncing would actually do.
  Every operation funnels through one classifier, so git's prose becomes an
  actionable outcome (`AuthFailed`, `NoUpstream`, `NonFastForward`,
  `DirtyWorktree`, `Conflict`, `BadRef`, `RepoLocked`, `NetworkFailed`,
  `NothingToDo`) instead of a raw dump. A switch or stash pop rewrites files under
  open editors, so clean buffers re-read from disk while dirty ones are left
  alone. Only one git write runs at a time.
- **Scoped project search.** "files to include" / "files to exclude" boxes behind
  a `...` toggle in the search sidebar, taking VS Code-style comma-separated
  globs; `i` and `x` jump straight to them. The scope is tested before a file is
  opened, so an out-of-scope file costs one string match instead of a stat and a
  whole-file read: on this repository a full-scan query goes 15.8 ms unscoped →
  9.5 ms with `--include=*.cpp` → 7.4 ms with `--include=src/**`. Replace-all
  honours the scope too — its whole-catalog fallback previously ignored it, and
  would have rewritten exactly the files the search excluded.
- **Column/box selection with the mouse.** Shift+Alt+drag (and Shift+Alt
  off-column click) makes a rectangular selection: every line in the row span
  gets a per-line selection between the two box columns, the target line holding
  the primary selection and the rest becoming ranged secondary carets. Lines
  shorter than both columns collapse to a zero-width end-of-line caret, as in
  VSCode. This was the last documented multi-caret gap.
- **Workspace edits can create, rename and delete files.** A server-driven rename
  or extract refactor now applies `documentChanges` resource operations, not just
  text edits: every op is validated against a simulated existence overlay
  (project-root containment, collisions, missing sources, non-empty directories)
  before anything is mutated, then applied with rollback-safe staging, with open
  tabs, diagnostics and plugin decorations reconciled after. Edits are
  version-aware.
- **Find File and project search say when the index is incomplete**, and why —
  "project too large", "tree too deep", "some folders unreadable". The scanner
  used to return a prefix of the tree on hitting its entry budget or depth limit
  and present it as an authoritative complete file set; an unreadable folder was
  swallowed entirely rather than reported.
- **The bottom panel's plugin surface is interactive**: wheel scrolling, a
  grabbable scrollbar, and left-click dispatch on hit regions. It painted before
  but was mouse-dead in every respect, because the panel's visibility predicate
  said "terminal or output" while the layout said "content is not none".

- **Double-click a resize divider to restore its default size.** Works on all
  six — sidebar, right/debug pane, editor split, bottom panel, and the compare
  and merge pane dividers. Either merge divider resets both, so one gesture
  recovers the layout.
- **Word and line selection in the terminal.** Double-click selects the word
  under the pointer, triple-click the whole row, matching the editor surface.
  Path/URL punctuation counts as part of a word, so double-clicking
  `src/foo/bar.cpp:42` in a build log selects the whole reference.
- **File > Open File… actually opens a file.** It (and its Ctrl+O accelerator,
  and the welcome screen's Open File action) now opens a native file picker;
  previously all three reported "open requires a path" and did nothing. Ctrl+K
  Ctrl+O for Open Folder, likewise advertised but unimplemented, now works.
- **Page/Home/End in the file tree**, which every other sidebar list already had.
- **Right-click menus on the search, problems and tests lists.** The file tree
  and git sidebar had them; the other three swallowed the right button, so the
  path of a search hit could only be copied by opening the file first. All three
  share one row menu: Reveal in File Tree, Show in File Explorer, Copy Relative
  Path, Copy Absolute Path.
- **Right-click menus in the debug pane.** Breakpoints rows open the same menu
  as the editor gutter (Disable/Enable, Set Condition…, Set Hit Count…, Set Log
  Message…, Remove); Variables and Watch rows offer Copy Value and Add to Watch.
  The pane was the last interactive list in the shell with no menu at all.
- **Keyboard scrolling in Help/About**, which swallowed every key but Escape. It
  answers the same Up/Down, Page Up/Down and Home/End contract as every other
  list, so a Help panel taller than the window is no longer mouse-only.
- **Page Up/Down and Home/End in Settings**, in both the category rail and the
  value list. Both moved one row at a time through lists hundreds of rows long.
- **Ctrl+PageDown / Ctrl+PageUp switch editor tabs**, wrapping at both ends.
  There was no key chord for this at all: tabs could be opened (Ctrl+P) and
  closed (Ctrl+W) from the keyboard, but moving between two open files needed the
  mouse. The typed `tabswitch` also takes `+n`/`-n` now, the form its sibling
  `tabmove` has always accepted.
- **Home/End in the menu bar and the context menus**, the last two lists that
  answered Up/Down and nothing else.
- **`term-close` closes a terminal**, from the command palette, the Terminal menu
  and a terminal tab's context menu. Every other tab kind could be closed without
  the mouse; terminal tabs had the ✕ and a middle click and nothing else.
- **Match Case and Whole Word in the in-file find widget** (`Aa`, `ab`, Alt+C /
  Alt+W) — the same two toggles, in the same order, with the same glyphs and the
  same chords as the terminal find bar. The editor's own find was the weakest of
  the app's three search surfaces: the project search sidebar has pattern mode, a
  case cycle, hidden files and globs; the terminal bar has `Aa` and `ab`; the
  editor had only `.*`. Both new toggles apply in literal *and* regex mode, which
  also fixes a quieter problem: literal find was always case-insensitive while
  regex find was smart-case, so flipping `.*` — a toggle about regular
  expressions — silently changed whether `Alpha` matched `alpha`.
- **Tooltips on the find widget's buttons**, in both the editor and the terminal.
  Five unlabelled or two-glyph buttons that never said what they were, now naming
  themselves and their chords.
- **Tooltips on the status bar.** Six segments built a tooltip string every frame
  — "Go to line/column", "Change indent settings", "Language: cpp", "Open
  Problems", the LSP state — plumbed it through the view model, and nothing ever
  drew it. The one row of chrome that names the language, indent, encoding and
  cursor position explained none of it, while the breadcrumb bar above it did.
- **Call Hierarchy has a feature toggle** (`lsp.call_hierarchy.enabled`) in the
  Settings LSP → Features group, and an entry in the Go menu beside Find
  References. It was the one LSP feature with no switch and no menu entry.
- **The bottom panel answers the keyboard in all of its contents.** Only a
  terminal ever did; with an Output channel or a plugin surface showing, every
  navigation key fell through to the editor *behind* the panel and scrolled that
  instead, in a surface that is in the Ctrl+Tab ring and draws a focus ring. Both
  now answer Up/Down, Page Up/Down and Home/End on the shared step, through one
  scroll model the wheel also uses.
- **The debug pane is fully keyboard-navigable.** Call Stack and Breakpoints were
  clickable but had no keyboard at all, in a pane that already has a focus ring, a
  place in the Ctrl+Tab ring, a grabbable scrollbar and row context menus. Arrow
  keys walk the Call Stack's frames (navigating the editor, as clicking does);
  Breakpoints gains a selection, with Enter to jump to the line and Space to
  toggle. Variables and Watch gained Page Up/Down and Home/End alongside them.

### Changed

- **One quick-open surface for all five list modals.** The file finder, project
  search, command palette and the git commit/launch pickers are the same
  interaction, but painted as three different dialogs: on a 1440x900 window their
  cards measured 666x290, 757x357 and 814x355, at three different positions, so
  flipping between Ctrl+P and Ctrl+Shift+P moved and resized the surface under the
  pointer. They now share one card, one header, and one set of row offsets. The
  file finder and project search also gain the result count and the
  `↑↓ select · Enter choose · Esc cancel` hint the pickers already had — the two
  most-used quick-opens were the ones that never said Enter and Esc worked.
- **Help/About is searchable.** It lists every command with its key chord — about
  190 rows — and could only be scrolled, in a surface whose whole purpose is
  looking one up. It now opens with a filter field focused. (The filtering itself
  had been implemented all along; nothing ever drew a field to type into.)
- **The regex toggle reads `.*` everywhere.** The project-search sidebar spelled it
  `Rx`/`Lit` while both find bars — and VSCode — use `.*` for the identical
  concept.
- **Inline git blame annotates the caret line only**, the way VSCode/GitLens does.
  It painted the same "author, date" string on the rows above and below the caret
  too, which read as a rendering fault — and on blank neighbour lines the text
  floated at the left margin, far from any code. Also strictly less per-frame work:
  one blame-line copy, truncation and measurement instead of three.
- **The status bar names the branch before the first git refresh.** An ordinary
  checkout reported `no-scm [clean]` — a contradiction, since only source control
  can know a tree is clean — until something ran `git status`, which for many
  sessions is never. The branch now comes from `<gitdir>/HEAD` (one file read, no
  subprocess). A detached HEAD reads `detached`; a project outside any repository
  still reads `no-scm`.
- **An all-ASCII file reports UTF-8**, not a separate `ASCII` encoding that flipped
  to `UTF-8` the moment you typed an accented character, as though the editor had
  re-encoded the file.
- **Shift+wheel scrolls the editor sideways.** It already did in the compare and
  merge surfaces, so the same gesture moved sideways in a diff and downwards in
  the file being diffed.
- **The wheel no longer scrolls a tab strip past its last tab.** It clamped on
  the raw scroll index rather than on what was still hidden, so wheeling right
  ran on until one tab sat in an otherwise blank strip — a state the ⟨ ⟩ overflow
  buttons cannot produce. Affected the project, editor and panel strips.
- **The mouse wheel scrolls every list at the editor's speed.** Lists (file
  tree, git, search, debug pane, bottom panel, Settings, the overlay pickers)
  advanced one row per tick while the editor moved three, so the tree felt an
  order of magnitude heavier than the code beside it. All of them now share one
  step.
- **Scrolling no longer steals keyboard focus.** Wheeling over the sidebar, the
  panel or an unfocused editor pane used to hand focus to whatever was under the
  pointer, silently redirecting the next keystroke.
- **The wheel over a list overlay scrolls it instead of moving the selection**,
  so a scroll can no longer change what Enter is about to run. Only the project
  search overlay behaved this way before.
- **Home/End edit the query in every overlay that has one.** The command palette,
  commit picker and launch picker consumed them to jump the result list, leaving
  no way to reach the start of a typed command line. They still address the list
  in the two field-less popups (completion, code actions).
- **The debug pane is a first-class focus surface**: it draws the focus ring the
  other three surfaces draw, and Ctrl+Tab reaches it (the cycle previously
  skipped it, so it was clickable but not tabbable).
- **Every sidebar mode answers the same navigation keys.** Up/Down, Page Up/Down
  and Home/End resolved through six near-identical per-mode blocks that had
  already drifted: Home in the git sidebar could select a row hidden under a
  collapsed directory. They now share one resolver.
- **Escape peels one layer at a time in the sidebar.** It closes an auto-opened
  panel from every mode (the file tree and git sidebar previously ignored it),
  but no longer tears the whole search panel down while you are typing a query —
  that first Escape cancels the field edit, as it does everywhere else.

### Fixed

- **Text is no longer painted as solid blocks under the software renderer.**
  Glyph surfaces store *coverage*, and coverage lives entirely in the alpha
  channel — a blended glyph is the text colour at every pixel with the shape
  carried by per-pixel alpha. Since glyph composites started being built in the
  renderer's own preferred texture format (a real speedup), a renderer
  advertising `XRGB8888` first — which has no alpha — got the shape discarded and
  an opaque rectangle blitted in its place. The tell was that only strings
  containing a non-ASCII byte came out right, because those skip the glyph atlas
  for the whole-string path: the editor body was blocks while `UTF-8 · LF` in the
  status bar was readable. The format is now chosen by walking the renderer's own
  preference order and taking the first entry that can hold alpha.
- **Status-bar segments that promise an action perform it.** Four segments
  carried tooltips written as commands — "Go to Line", "Open Problems", "Open
  Source Control", "Change indent settings" — for controls that did nothing at
  all: the `clickable` flag driving the pointer cursor and hover highlight was
  never set by any segment, and no mouse-down path anywhere looked at the status
  bar. The affordance existed in three places and the action in none. `clickable`
  is now derived from the segment's command, so the two cannot drift apart again.
  Language, Encoding and LSP stay read-only; their tooltips describe rather than
  instruct.
- **Inline blame stops re-spawning git every frame.** Scrolling a compare view in
  a long-lived process could reach a state where blame re-ran its whole git probe
  chain per frame and never once wrote a cache entry — 45 spawns and 264 ms of
  subprocess wait per iteration, against 2 spawns and 5 ms for the same work in a
  fresh process. Three post-subprocess steps were gated on "is my window still the
  newest one", which under a moving viewport it never is, so the file-level
  verdict was never stamped, so the throttle had nothing to hit, so the next frame
  re-probed. None of those steps depend on the window: a span's attributions are a
  pure function of file, head, stamp and line range.
- **The curved toolbar glyphs are drawn as strokes.** SDL's line renderer is 1px
  and unantialiased, so a curve assembled from a handful of long chords shows its
  facets at icon size: Step Over was a ten-chord half-circle that read as a
  scribble, Restart a visibly lumpy sixteen-sided polygon, and the boolean
  checkmark two hairlines with mixed fractional and absolute geometry, so it sat
  thin and lopsided. Arcs are now sampled at two samples per pixel of arc length,
  snapped to the pixel grid, at the same 1px weight as the straight-line glyphs
  beside them.
- **The debug toolbar's tooltip appears when you hover, not when something else
  repaints.** It was the one tooltip in the shell not resolved through the shared
  hover surface: the motion handler invalidated the toolbar *card*, while the
  tooltip is anchored below it, so nothing ever invalidated the region the tooltip
  occupies and it reached the screen only when an unrelated repaint — usually the
  caret blink — happened to cover it. Hover for less than a blink period and no
  tooltip appeared at all.
- **An empty picker says "no matches" once.** Making the count line read "No
  matching files" put it directly above the list's own "No matching files". The
  count row is blank when there is nothing to count and the message lives in the
  list area alone, where the eye goes when a list is empty. That also uncovered a
  hardcoded `0 of 0` fallback that substituted a fake count whenever a picker had
  no summary at all.
- **A failed LSP request no longer reports an authoritative empty answer.**
  Go-to-definition, references, type definition, implementation, declaration,
  workspace symbol, rename and formatting said "No X found" when the request had
  actually timed out or errored — the two were indistinguishable in the callback.
  Every request now carries an explicit outcome, and a transport failure surfaces
  "Language server did not respond" instead.
- **Plugin-provided strings are bounded per field.** A single hostile or buggy
  plugin field could hand the host a multi-hundred-megabyte string to copy,
  retain, measure and render. Every scalar provider field now passes a 4 MiB
  central backstop on a UTF-8 boundary, with tighter 32 KiB caps on the plugin
  diagnostic message and the hover title/content.
- **Key hints spell themselves one way.** The git sidebar's action line and the
  compare review header joined their segments with `|` while every other hint in
  the app used `·` — including the overlay hint whose helper documents `·` as the
  shell's one spelling. Both had grown a private copy of the same six-line join
  helper. They share the real one now, so `Enter default · d diff · s stage · …`
  matches `↑↓ select · Enter choose · Esc cancel`.
- **The bottom panel explains itself when it is empty.** It was the last row list
  in the shell that painted a blank body over a header: an Output tab opened
  before its tool writes a line (a debug console between "session started" and the
  adapter's first byte, for instance), and a Terminal panel with no live session.
  Both now carry the same kind of hint the debug pane and sidebar modes already
  had.
- **Result counts say what they are counting, and stop double-counting.** The
  command palette, launch-config picker and commit picker each showed a bare
  `187 of 187` — a denominator that only ever equals the numerator when no filter
  is active, which reads like one is. All three (and the two new overlay footers)
  now share one helper: `12 of 187 commands` while filtering, `187 commands` when
  not, `No matching commands` when nothing survived.
- **The Problems, Tests and Outline sidebars are reachable again.** All three are
  registered sidebar views that render fine, but both the sidebar's view-tab row
  and its overflow menu filtered them out by name — a leftover from when they were
  retired surfaces, never undone when they came back. They could only be opened by
  typing `sidebar-show problems` in the command palette, and once open the rail
  showed three unhighlighted tabs, no overflow button, and no way back. They now
  appear in the overflow menu, and the overflow button lights up whenever the
  active view is one of the tabless ones.
- **Breakpoints work again on gdb 15.x.** On the Ubuntu 24.04 system gdb, a debug
  session launched, streamed the program's entire output, and terminated without
  ever stopping — every breakpoint silently ignored. The DAP handshake sent
  `launch` before `setBreakpoints`, which is correct for gdb 17.x (it defers
  running the program to `configurationDone` and rejects a `configurationDone`
  with no launch pending) but wrong for gdb 15.x, which starts the program on
  `launch` itself. Breakpoints now go out before `launch`, and `launch` still
  precedes `configurationDone` — the one order that satisfies both.
- **Settings and Help/About say how many rows a filter left, and which keys
  work.** Both gained the footer the quick-open modals already had: a count on
  the left (`2 of 171 shortcuts`, `4 of 79 settings`) and the key hint on the
  right. Typing a needle that matched nothing used to leave a large blank card
  with no explanation; it now says so in the list area and reads "No matches" in
  the footer. Help/About advertises `↑↓ scroll · Esc close` rather than the
  picker's "Enter choose", because its rows are read-only.
- **The Source Control view stops padding itself with empty groups.** A clean
  checkout — the common case — filled the rail with `Conflicts (0)`, `Staged (0)`,
  `Unstaged (0)`, `Untracked (0)` and `Outgoing (0)`, each with its own "No merge
  conflicts" / "No staged changes" placeholder beneath it: ten rows saying
  nothing. Empty groups are hidden now, as in VSCode, and a clean tree says "No
  changes" once. Outgoing is the deliberate exception: its header carries the
  base-branch button, so hiding it when empty would leave no way to choose a base
  to compare against.
- **A modal no longer eats the editor behind it.** Opening the compare/commit
  picker over a file faded the code being compared — breadcrumb band included —
  to a flat rectangle within about a second, and it came back only when the
  overlay closed. Underneath was something wider: SDL's draw blend mode is
  ambient renderer state and nothing armed it, so *every* translucent fill in the
  app (the modal backdrop, the selection fill, search matches, bracket match, the
  execution line, diagnostic underlines) overwrote its region with the raw colour
  and its alpha instead of compositing over it — and the retained scene texture,
  which SDL defaults to blending, then re-composited that region against its own
  previous output on every present until it collapsed to the fill colour. Blend
  mode is now derived from the colour's alpha in one shared primitive, and the
  scene presents opaque (which is also one less per-pixel blend per frame).
  Translucency across the app is what the theme asks for rather than an accident
  of the presentation blend.
- **The status bar updates.** Moving the caret left it reading `Ln 1, Col 1`, for
  the rest of the session unless something unrelated forced a full redraw; opening
  a `.cpp` from a `.md` left `markdown` and `Tabs: 4` sitting next to C++ source.
  Every value on the bar is derived from state owned by another surface, so the
  event that changed one asked for *that* surface to be repainted and the strip
  kept its pixels — there was no request-the-status-bar path anywhere in the
  codebase to call. It asks for itself now, and only when a painted value actually
  moved. (This also unstalled redraws requested from the render path in general —
  the event loop used to block with one outstanding, which had the same latent
  effect on the compare view's progressive syntax highlighting.)
- **The debugger toggle can turn the debugger off.** Over the control channel
  `debug-toggle-enabled` was a no-op that always reported "Debugger disabled",
  in both directions: the channel auto-enables the debugger before any
  `breakpoint-*`/`debug-*` command so headless drivers need no prelude, and the
  prefix rule also caught the one command whose purpose is to flip that setting.
  Each toggle was preceded by an enable, so it read "enabled", wrote "false", and
  the next `debug-` command turned it back on. The master switch is excluded now.
- **Settings and Help/About dim the editor behind them.** They take the keyboard
  entirely, but they were the only two modal surfaces in the shell that painted no
  backdrop — the editor stayed at full brightness behind them while every
  quick-open surface and both prompts dimmed, so neither read as modal. They also
  used to fall through to a whole-window repaint on every keystroke, scroll and
  arrow key (~17 call sites), because the shared overlay redraw path only knew
  about the *other* overlay surface; they repaint their own region now.
- **The status bar describes the file the caret is in.** On a compare or merge
  tab it read the group's active *editor* viewport instead, so a three-way merge
  of a `.cpp` sat under `markdown  Tabs: 4` left over from the previously open
  file — visible in the shipped merge screenshot. It reads the merge result
  buffer / the compare tab's editable side now.
- **The terminal is no longer blank when a startup rc runs `clear`.** The primary
  buffer's viewport is the last N lines of the scrollback and the cursor is an
  absolute index into it, so a `clear` issued before the panel's real geometry was
  known left one pre-layout screen of lines with the cursor on the first — and the
  resize that followed parked the viewport on the blank tail, with the prompt above
  it and every subsequent line the shell printed landing off-screen. Permanently:
  nothing scrolled it back. A shrink now drops the unused blank tail of the old
  screen, the way xterm and VTE do. (The project's own showcase screenshots were
  shipping a blank terminal panel because of this.)
- **Toast messages are no longer sheared mid-word.** A notification capped its text
  at a flat 320px and let the clip rect cut the rest, so `review-branch main:
  opened 1, reused 0, skipped 2` rendered as `review-branch main: opened 1, reused
  0,` — with no ellipsis, on a 1440px window with room to spare, losing exactly the
  part the message was about. The width now scales with the window and anything
  still too long ends in `…`.
- **Empty states in narrow rails wrap instead of being cut.** The Problems panel
  said `No problems detected in this pro…`, and the debug pane's hints ("No
  breakpoints — click the editor gutter to add one.") had no truncation at all and
  simply ran off the panel edge. They word-wrap now. The debug pane's Variables
  mode, which had no empty state whatsoever and painted as a blank box, has one.
- **The search sidebar's status line fits the sidebar.** It packed a five-segment
  key cheat-sheet onto one line inside a 288px rail — about twice the available
  width — so it always rendered as `26 matches | / query | = rep…`, cutting away
  the keys it existed to teach. It is status only now; the keys moved to Help/About
  next to the git sidebar's, where the column has room for them.
- **Tooltips no longer come and go at random.** Each one was its own pair of shell
  methods with a private copy of the placement maths, and every caller had to
  remember to list all six; they had drifted. The project-search option tooltips
  were missing from both menu-blocked invalidation lists, so a stale card stayed
  painted under an opening menu. The git sidebar's was missing from motion
  change-detection, so hovering Refresh only produced a tooltip if the sidebar
  repainted for some other reason. The sidebar mode row's — the only tooltip on an
  icon-only control, and so the one that matters most — was in neither. There is
  now one resolver for the whole window, and one placement rule: centered on the
  control the tooltip describes, below it when it fits and flipped above when it
  does not (so the status bar's appear above the bar), clamped to the window.
  Anchoring to the control rather than to the pointer also keeps the card still
  while the pointer moves inside one button.
- **The find widget's five buttons lift under the pointer**, like every other
  button in the shell. They stayed flat while the cursor over them was already a
  hand.
- **A partial redraw no longer leaves the last pixel row of its range stale.** The
  three row-range dirty-rect builders — editor, compare, merge — each nudged the
  rect's top up by a pixel and left the height alone, so the bottom row of a
  partially repainted range was never invalidated and kept whatever had been drawn
  there. Visible where a blame overlay line sat: typing to dirty a buffer
  suppresses blame, but one row of the old blame text survived.
- **Format-on-save no longer throws away the scroll when text is selected.**
  "Reload this buffer and put the view back" existed twice; the save-path copy
  restored the selection *after* the scroll, and moving the caret drags the scroll
  with it. Select all, then save through a formatter or save participant, and the
  view jumped to the end of the file. Horizontal scroll went the same way.
- **The compare surface's collapsed-context buttons agree with their cursor.** The
  click, the hover highlight, the cursor shape and the test accessor each derived
  the action-button rects independently, against a rule the header states in prose
  ("every hit-test path must derive them from this same rect"). The accessor was
  the one that got it wrong, so the test asserting these buttons offer a hand
  cursor had been probing coordinates several pixels off the painted buttons — it
  passed only because it probed the centre of a 140px-wide button.
- **Every painted scrollbar can now be grabbed.** Three could not. The debug
  pane's had been painted since the pane shipped but never hit-tested, so it was
  decoration — and because the row hit test covered the whole content rect, a
  press on the bar activated the row behind it (in Breakpoints mode, navigating
  the editor to a random file). Help/About's was in the same state, with its
  scroll bound resolved inside the paint pass, so wheel scrolling did nothing
  until a frame had been drawn and used a stale bound after a resize. The
  font-picker dropdown's was the third; worse, because the dropdown floats over
  the settings scrollbar, clicking its bar jumped the rows behind it. An
  architecture lint now fails the build on a scrollbar that can never render as
  being dragged.
- **Settings rows lift under the pointer.** Every other list in the shell does —
  sidebar, overlay pickers, debug pane, tab strips — but the largest list in the
  app, whose rows already turn the cursor into a hand, painted only its keyboard
  selection. Both the value rows and the category rail were affected.
- **Call Hierarchy is greyed out when it cannot run.** It had no availability rule
  at all, so it fell through to the default and offered itself as enabled with no
  editor open, then failed on invocation. It was also the only enumerator the
  build's -Wswitch warning was pointing at.
- **Notification toasts are dismissable, and stop swallowing nothing.** They were
  painted and never hit-tested, so a click on one fell through to whatever it
  covered — over the editor, that moved the caret — and a message you had read
  still sat there for its full four seconds. A click now dismisses the toast it
  lands on, and the pointer says so.
- **Scrolling a diff no longer steals keyboard focus.** Compare and merge set
  focus to the editor on every wheel tick while the other five scrollable
  surfaces explicitly did not, so a wheel nudge over a diff redirected the next
  keystroke away from whatever you were typing into. An architecture lint now
  enforces the rule the other five only stated in a comment.
- **A focused plugin surface draws its focus ring.** The panel's plugin-surface
  branch returned before painting it, leaving the only surface in the shell that
  could hold the keyboard without showing it.
- **The debug pane scrolls to its keyboard selection.** Variables and Watch moved
  the selection without touching the scroll, so arrowing past the last visible row
  walked the highlight off screen and kept going.
- **The resize cursor holds for the whole drag.** Only the sidebar and bottom
  panel kept their resize shape once the pointer left the divider; the right
  pane, editor split, compare and merge dividers flickered back to an arrow
  mid-drag. The merge dividers also had no widened grab margin, so they had to be
  hit within a glyph's width — compare's 12px margin now applies to all three.
- **Saving a file no longer leaks a phantom entry into the file finder.** Every
  save stages its bytes in a temp file beside the target and renames it into
  place; nothing filtered that temp, so a file-watcher batch landing inside the
  save window put it in the index, where it showed up in Ctrl+P and in project
  search results pointing at a file that no longer exists.
- **The control channel's client socket leaked into every spawned process.** It
  was created without close-on-exec, so terminal shells, LSP servers, DAP
  adapters, git, and plugin-launched tools all inherited a live connected handle
  to the interface that drives the editor headlessly.
- **Text handling no longer depends on the process locale.** Word boundaries,
  token classification, command parsing, and terminal escape parsing used
  `<cctype>`, which is locale-sensitive for bytes >= 0x80 — and SDL changes the
  process locale behind our back. JSON numbers were affected the same way: on a
  comma-decimal locale, doubles were written as `1,5` (malformed JSON to every
  LSP/DAP peer) and `1.5` failed to parse, silently resetting float settings and
  persisted pane splits to defaults.
- **Syntax highlighting no longer disappears on lines with invalid UTF-8.** A
  Latin-1 source file, or a single mis-encoded byte in an otherwise-UTF-8 file,
  silently rendered that entire line unhighlighted.
- **Case-insensitive regex search now folds Unicode case**, matching what literal
  search already did. Searching `Δ` finds `δ`, `É` finds `é`. ASCII queries keep
  the faster byte-oriented path.
- **Boolean settings honour `FALSE` and `no`.** A setting written as `FALSE` (any
  casing) or `no` read as *enabled* — the opposite of what was written.
- **Glyph rendering.** A character rendered wider than its measured advance could
  overwrite its neighbour in the glyph atlas, corrupting that character.
- **Reference snippets from large files** (Assist) returned extra unrelated lines
  and read the whole file instead of stopping at the requested range.

### Performance

Seven measurement passes on the reference runner, each one gated by a scenario
before it was optimized. Every number below is measured on that runner; the
per-pass write-ups, including the changes that were measured and **rejected**,
are in `dev-docs/performance/performance-findings.md`.

- **Typing in a large file is roughly 2.4x faster.** Mid-file edit latency on a
  50k-line file went 245 → 102 ms across the campaign, and editing line 0 — the
  worst case, because the bracket resume has nothing to resume from — went 277.9
  → 169.1 ms with shell-thread allocations dropping 57,123 → 19,147. The fixes
  were mostly things being redone that did not need redoing: editing line 0
  rebuilt every line's visual width and cleared two 50k-entry vectors that were
  about to be refilled; the indent fold scan re-derived "is this line blank" for
  every line, on a check that could never fire; the width update heap-allocated a
  vector per keystroke; the indent measure counted leading whitespace one byte at
  a time (2.30 → 0.63 ms); and the "incremental" bracket resume walked the whole
  document anyway.
- **Syntax highlighting is ~1.9x faster** — 24.5 → 12.9 ms per 4000 C++ lines,
  11.5 → 5.8 ms on Python. `PCRE2_UCP` costs about half the match time and
  `PCRE2_UTF` another sixth, but both only change behaviour at code points ≥
  0x80, so each rule is compiled twice and an all-ASCII line takes the byte-mode
  copy — verified across all 1906 built-in rule literals, both compilations,
  20k fixture lines, zero divergences. The match-data cache was a hash probe per
  rule per line and is now an array index, and matching dispatches straight to
  the PCRE2 JIT where that is safe. It had no scenario of its own before this
  cycle, which is why a 2x change in it had been invisible.
- **The fold recompute is ~1.5x faster per keystroke** (4.8 → 3.1 ms on 50k
  lines): the bracket scan skips eight bytes at a time, the per-line syntax-token
  probe is deferred until a line is known to hold a bracket, and the merge buckets
  by opener line instead of comparison-sorting tens of thousands of ranges per
  keystroke (0.75 → 0.06 ms).
- **The editor view model was built twice per frame** whenever sticky scroll was
  on, which is the default: the band's height decides the visible row count, and
  the band's line list came out of the view-model build, so the pane built the
  whole model against a zero-height band just to read a count.
- **Scrolling a large file no longer leaves a second copy of it resident.** The
  render row loop read line text through the copying accessor — six heap copies
  per row, into an unbounded cache cleared only on mutation. Allocations across
  the full-document scroll workout fell 29%.
- **Opening a file is faster**: newlines are indexed with `memchr` instead of byte
  by byte (8.2M iterations down to one scan for the 50k-line fixture, 2.64 → 0.34
  ms), line endings and encoding are classified in fewer passes over the bytes,
  and a fold model attaching no longer wipes every layout cache it is about to
  rebuild.
- **Every subprocess spawn stopped sleeping up to 5 ms** after its output had
  already been read; the child is now waited on as an event. This is paid by git,
  LSP, DAP and every plugin-launched tool.
- **Indent guides are computed without sorting** — 46 → 4.2 µs per frame.
- **The file watcher stopped doing its slow work on the shell thread.**
  `close()` on an inotify descriptor blocks for milliseconds at random, and
  watches were being removed one syscall at a time before the close.
- **Workspace state writes moved off the shell thread**, and a state file that
  already holds the bytes about to be written is not rewritten at all. Opening a
  file no longer pays a durable disk write for the recents list.
- **Git status refresh stops re-deriving normalized paths**, the sidebar resolves
  tree badges by prefix strip rather than path algebra, and blame stops
  re-spawning git per frame for files it has already determined it cannot answer.
- **JSON objects are a sorted flat vector rather than a hash map**, which is
  faster to build and to walk for the small objects LSP and DAP traffic in.
- **Hover cards stop re-wrapping their text every frame.** Wrapping normalizes,
  tokenizes and measures the whole string, and ran several times per frame for as
  long as a card was on screen. It is now memoized on (text, width, line cap,
  font metrics).
- **The project-search sidebar stops rebuilding its empty-state line every
  frame** — two heap allocations per repaint on a surface that repaints on every
  search-progress tick.
- **Five paint paths stop allocating a string per label per frame.** Truncating a
  label to fit returned an owning string in the Settings overlay (three per
  visible row, plus six for the chrome), the debug pane (twelve sites), the
  sidebar, the hover card and the breadcrumb/prompt chrome, while the other
  render paths used the allocation-free variant. A lint keeps them aligned.
- **Much faster terminal output.** Runs of plain printable text are now written
  to the grid in bulk instead of one byte at a time through the full escape
  parser: 3-4x on build logs and compiler diagnostics, ~1.7x on mixed
  CJK/Unicode output.
- **Faster file finder.** Candidates are rejected on a character bitmask before
  the subsequence scan, cutting per-keystroke work 2.4-4x on a large project.
- **Faster diffs, again.** Lines are interned to integer ids before the LCS, so
  the table compares an integer per cell instead of re-running a full string
  compare: ~2x normally and ~9x with "ignore whitespace" enabled.
- **Faster editor scrolling and whole-file reads.** The document model memoizes
  the last line offset it resolved, roughly halving the tree lookups an
  in-order walk needs (~2x on viewport rendering and full-buffer scans).
- **Faster diffs.** Hunk alignment — the dominant phase of building a comparison
  — is ~39% faster on a diff with several thousand modified lines, via reused
  per-thread working buffers, a rolling-row token LCS, and skipping line-pair
  similarity work that cannot affect the result.
- **Faster whole-document operations.** Save, in-file find, replace-all, JSON
  formatting, compare review, and LSP sync now take the document straight from
  the piece tree in one walk, instead of first materializing one heap-allocated
  string per line.
- **Project indexing** does less work per filesystem entry (allocation-free path
  containment).

## [2.7.2] - 2026-07-19

A **search, compare, and editor** cycle on top of 2.7.1. Find & replace
gains full regex support in both the project-wide and in-file surfaces,
comparisons no longer require git, and a JSON formatter lands in the editor. A
focus click-through fix makes the first click on an inactive window land on its
target. No public API or persisted-format changes — a recommended upgrade for
all users.

### Added

- **Regex find & replace.** Both the project-wide and in-file find & replace
  surfaces accept PCRE2 regular expressions, with capture-group substitution in
  the replacement. A single shared engine backs both surfaces.
- **Non-git comparisons.** Compare arbitrary files, editor buffers, and the
  clipboard against each other — no git repository required. The review mode is
  sticky per session.
- **Format JSON command.** A new editor command reformats the active buffer as
  key-sorted, indented JSON in memory.

### Fixed

- **In-file regex across line breaks.** Multi-line regex matches (spanning `\n`)
  now resolve correctly in the in-file search surface, and matched newlines are
  visualized with an end-of-line marker.
- **Focus click-through.** Clicking an inactive microide window now both
  activates the window and delivers the click to the target underneath, instead
  of swallowing the activating click.

## [2.7.1] - 2026-07-19

A **performance, robustness, and hardening** cycle on top of 2.7.0 — the large
tech-debt burndown (`TD-2026-07-16/17` and the `TD-2026-07-17A` addendum) landed
end to end. Hot paths across editor, render, LSP/DAP, terminal, search, and
persistence are measurably faster on the reference runner; a broad "bound the
resource" sweep caps previously unbounded queues, buffers, and result sets; and
several real correctness and plugin-sandbox defects are fixed. The full suite
plus ASAN/UBSAN/TSAN stay green. No public API or persisted-format changes — a
recommended upgrade for all users.

### Performance

- **Off the shell thread.** Project-wide replace-all, forced file-index rescans,
  file-manager reveal, server-pushed `WorkspaceEdit` writes to closed files,
  syntax reload, and buffered PTY writes now run off the UI thread, so large
  operations no longer stall the frame. Shutting-down LSP clients retire to a
  host-owned pool instead of blocking.
- **Render view models.** Breadcrumb labels, git-sidebar entry labels and spans,
  settings edit-control values, output-reference paths, project-search line maps,
  bottom-panel tab models, and commit bodies are precomputed/memoized so paint
  stays allocation-free on the hot path.
- **Algorithmic rewrites.** Roughly a dozen quadratic paths became indexed or
  amortized (multi-caret result remap, snippet mirror shifts, deleted-directory
  stat sweep, soft-wrap edit caches now O(edit) in place, `PostLatest` dedup now
  O(1), Add-Cursor-at-All-Matches folds once and is capped). Replace-All and
  surround reuse existing matches instead of rescanning; merge/undo track applied
  edit spans rather than diffing the whole buffer.

### Fixed

- **Bounded resources.** A wide sweep caps in-flight and retained work that could
  previously grow without limit: LSP/DAP outbound queues (by retained bytes),
  the event drain, session-restore tab rebuilds, raster decode bytes, provider
  and code-action result sets, control-query responses, output channels, debug
  value trees, clipboard export, text-measurement, and more. Silent truncation
  now surfaces status where it matters.
- **Plugin sandbox.** Removed the Lua `loadfile`/`dofile` file loaders; embedded
  NULs and invalid env keys are rejected; the process sandbox is untied from
  filesystem capabilities; and provider results survive a single failing or
  slow provider instead of being dropped wholesale.
- **Filesystem & persistence safety.** Persisted-record writes rotate through the
  symlink target so a symlinked state file is followed, not clobbered; the
  control socket hardens its runtime dir before bind; the tool downloader does a
  strict `file://` decode.
- **Editor & workspace.** Dirty `CloseTab` prompts survive a tab close/reorder;
  background compare & merge tabs retarget or close on path mutation; ranged
  secondary caret anchors are preserved across shaping.

### Internal

- The test suite is sharded for parallel `ctest`, cutting sanitizer wall time
  substantially; new perf coverage gates the rewritten hot paths, with decoupled
  wall-clock vs. allocation baseline tolerances.

## [2.7.0] - 2026-07-15

A **correctness-hardening and tech-debt closeout** cycle on top of 2.6.8. Roughly
two dozen real defects were fixed across the editor, persistence, terminal,
git/diff/merge, LSP, DAP, and plugin subsystems — each with regression coverage —
while the full suite plus ASAN/UBSAN/TSAN stay green. The multi-batch deferred
tech-debt backlog is now fully triaged and closed, and several hot paths (syntax
highlight, git picker, compare, diagnostics) are measurably faster on the
reference runner. No public API or persisted-format changes — a recommended
upgrade for all users.

### Added

- **Terminal clipboard status.** When an oversized OSC 52 clipboard write is
  dropped, the terminal now surfaces a status instead of silently discarding it.

### Fixed

- **Workspace edits.** Both LSP appliers and `editor.apply_edits` now reject
  overlapping, beyond-EOF, and over-cap edits (including in closed files) rather
  than truncating or applying them partially; multi-caret apply paths refuse
  overlapping selections.
- **Editor & input.** Multi-line paste into single-line fields collapses to
  spaces; the mouse wheel scrolls the pane under the cursor; block-comment toggle
  is language-aware; a snippet linked-edit session drops on a multi-line insert
  and discards stale secondary carets.
- **Syntax highlighting.** `^`-anchored rules honor the true line start
  (`PCRE2_NOTBOL` on mid-line segments) so anchored patterns no longer match
  inside a line.
- **Persistence.** A corrupt primary state file is recovered-and-protected with a
  header-first bounded read instead of being trusted or clobbered.
- **Filesystem safety.** No-overwrite `RenamePath` closes the exists()-then-move
  race; symlinked save targets no longer risk data loss.
- **Git / diff / merge.** Merge delete-resolve is transactional; per-file search
  reads are capped; the status bar reflects in-session `git init` / `.git`
  removal; compare picker/ref git queries run off the UI thread.
- **DAP.** Function-breakpoint verification is bounded to the requested count;
  the stopped view is restored when the adapter rejects a resume; late
  thread-list / pause callbacks are state-guarded.
- **Status bar.** Plugin status items are stably ordered (`stable_sort`).
- **Rendering.** The renderer rejects non-finite or negative display-list content
  dimensions; the highlight prefetch worker is drained in the destructor.

### Performance

- Cross-subsystem speed sweep across syntax, LSP, editor, finder, and git.
- Syntax highlighting fast-paths empty skip masking.
- A dedicated git picker lane plus off-UI-thread compare/ref picker queries.
- O(1) debug sibling ordinal and a reused per-line visual-column map for
  diagnostic underline rects.

### Tech debt

- The multi-batch deferred tech-debt backlog (sweep batches A–W plus the residual
  triage tranches) is fully closed. Rationale for the won't-do items is recorded
  in `dev-docs/project/known-tech-debt.md`.

## [2.6.8] - 2026-07-10

A **correctness-hardening and polish** cycle on top of 2.6.7. Five further
cross-subsystem bug-hunt passes fixed real defects across the editor,
persistence, terminal, git/diff/merge, LSP, DAP, and plugin subsystems — each
with regression coverage — while the full suite plus ASAN/UBSAN/TSAN stay green.
This cycle also adds a user-facing **Reveal in File Tree** action, polishes the
Settings surface, closes the flagship plugin-metamethod tech-debt item, and
measurably speeds up the LSP wire-decode paths. No public API or format changes —
a recommended upgrade for all users.

### Added

- **Reveal in File Tree** — a new editor-tab context-menu item and
  `reveal-in-tree` command-palette command. It opens the sidebar on the Tree
  view, force-expands the file's collapsed ancestors, selects it, and scrolls it
  into view (VSCode "Reveal in Explorer" behavior).

### Changed

- **Settings surface polish.** The category rail now scrolls (wheel, keyboard
  reveal-on-navigate, draggable scrollbar) so the last category is no longer
  clipped on shorter windows. Every section renders a fixed header band, and the
  ~25-item ungrouped "General" catch-all is regrouped into named Editor /
  Appearance / Terminal / Diagnostics sections.
- **Faster LSP wire decode.** `semanticTokens/full` decode, `documentSymbol`
  outline parse, and `Content-Length` message framing are measurably faster on
  the reference runner this cycle (no baseline regressions elsewhere).

### Fixed

- **Path/URI security.** Strict `file://` parsing (local-authority-only, strict
  percent-decode, NUL reject); malformed LSP code-action/rename URIs no longer
  edit the active buffer; server `applyEdit` and plugin containment are confined
  to the project root and fail closed on canonicalization errors; watcher,
  batch-apply, and traversal filters reject `..`-escaping paths; exclusive
  (`O_EXCL`) file creation.
- **Split-view correctness.** Replace-all dirty-guard/reopen, compare/merge
  external-change invalidation, and control-channel tab listing now scan every
  editor group; file rename/delete propagates group-aware across all groups.
- **Editor & snippets.** Snippet backspace/delete honor UTF-8 and reject
  multi-line mirror inserts; click/drag horizontal-scroll double-count fixed;
  a failed file open no longer moves the caret in the previously-active buffer.
- **Terminal.** Correct scrollback-trim accounting for modern clear (ED2+ED3),
  `DECXCPR`/`CSI 6n` screen-relative row reporting, `CUU`/`CPL` scrollback climb,
  `DECSC`/`DECRC` and `DECOM` origin/scrollback handling, and soft-wrap flag
  preservation on hard LF.
- **Git / diff / merge.** Partial-stage warning under porcelain v2, compare
  changed-span double-dim, merge preview bottom clip, and copied compare patches
  are now real `git apply`-able diffs with git-quoted paths.
- **LSP / DAP.** Diagnostics use half-open ranges and honor the echoed version;
  `stopped`/`continued` honor optional `threadId`/`allThreadsContinued`;
  breakpoint verification keeps both requested and resolved lines; CRLF
  incremental `didChange` is re-encoded correctly.
- **Plugin host.** Metamethod-capable Lua field harvests are now performed
  under protection so a plugin-installed raising `__index` can no longer
  `longjmp` over live C++ destructors (closes the flagship deferred tech-debt
  item); a plugin-sidebar refresh use-after-free is fixed; harvest counts are
  clamped; editor position fields read at full double precision; raster
  dimensions are range-clamped before narrowing.
- **Robustness caps & validation.** RFC-8259 JSON grammar with control-char
  reject; snippet/env/decoration/MRU/debug-state decode caps; launch-config JSON
  and tool-SHA validation; atomic control-descriptor writes (temp+rename,
  0600/0700); protocol integer-range guards; non-throwing filesystem probes on
  UI paths; `O_CLOEXEC` on the durable-save staging fd and the control socket.

Deferred items (renameat2 no-replace, two-generation persisted backup,
cross-device move rollback, symlink-save root confinement, multi-file rename
atomicity, closed-file diagnostic re-encoding, plugin async-executor cluster,
and the merge/render perf batch) are recorded with rationale in
`dev-docs/project/known-tech-debt.md`.

## [2.6.7] - 2026-07-09

A **correctness-hardening and consolidation** cycle on top of 2.6.6. Eight
successive cross-subsystem bug-hunt passes fixed real defects across the editor,
persistence, terminal, git/diff/merge, LSP, and debugger subsystems; four
verbatim code duplications were consolidated into shared modules (net code
reduction); and the LSP/DAP performance surface gained deterministic,
baseline-gated regression coverage. No public API or format changes — a
recommended upgrade for all users.

### Added

- **Gated LSP performance scenarios** — deterministic micro-benchmarks over the
  language-server wire path: `semanticTokens/full` decode, `publishDiagnostics`
  parse, `documentSymbol` outline parse, and `Content-Length` message framing
  (`tests/perf/LspPerfScenarios.cpp`), each with a committed reference-runner
  baseline.
- **Promoted debugger/DAP performance scenarios** — the six pure-unit DAP
  micro-benchmarks (value-tree expand/rebuild/paging, protocol encode/decode,
  breakpoints-model rebuild, pane hit-test geometry) are now baseline-gated with
  committed baselines rather than advisory-only.

### Changed

- **Shared edit primitives consolidated.** Four byte-for-byte duplications folded
  into focused shared modules — filesystem ops (`platform/FsOps`), lexical path
  prefix replacement (`util/PathMatch`, dropping a per-path syscall on rename
  remap), terminal child-shutdown escalation and shell resolution
  (`platform/ShellProcess`), and the self-pipe wake + outbound-queue machinery
  shared between the LSP and DAP stdio clients (`util/WakePipe`,
  `workspace/StdioClientQueue`).
- **LSP/DAP transport parity.** The DAP client adopted the LSP client's
  bounded-acquisition shutdown so teardown can no longer stall behind an I/O
  thread blocked writing to a wedged-but-alive adapter; requests registered
  during a failed initialize handshake are now explicitly failed on both stdio
  transports instead of being silently dropped.

### Fixed

- **Multi-caret line-move allocation regression.** Grouping `move-line-up/down`
  for correct multi-caret redo had made the undo machinery deep-copy each grouped
  edit's line slices three times; a wide multi-caret line move now records the
  aggregate once, restoring allocation counts to parity (fixes a ~50% allocation
  and ~20% latency regression in the `editor_shaping_multi_caret` scenario).
- **Editor** — multi-caret redo keeps secondary carets and column; a caret
  round-trip breaks the typing-coalesce run; multi-caret copy/cut/paste aggregate
  every selection VSCode-style; snippet placeholder shifts stay in sync across
  delete/choice and lone-CR bodies; assorted caret, selection, and buffer-integrity
  fixes across the bug-hunt passes.
- **Persistence & patches** — patch/diff desync and corruption, and
  session/persistence data-loss edge cases.
- **Terminal** — scrollback, alt-screen, and VT-parsing correctness fixes; safe
  child fork/shutdown.
- **LSP/debugger** — LSP state drift, DAP hang/shutdown races, and line
  breakpoints that now shift correctly on edit.
- **Settings** — integer writes clamp to each spec's declared range at store time.

### Internal

- **Perf harness hardening.** Fixed a selection bug where a bare full
  `microide_perf` run aborted on an opt-in (`run_by_default = false`) scenario
  instead of skipping it; added per-scenario warmup iterations; and made the
  `search_first_result` scenario deterministic (it previously snapshotted a racing
  mid-search state, swinging ~80× run to run). Project search grew an optional
  worker-count cap (`MICROIDE_SEARCH_WORKER_LIMIT`, unset in production) and a
  non-consuming `WorkerFinished` completion signal so the harness can measure a
  settled, single-worker search reproducibly.

## [2.6.6] - 2026-07-08

An **LSP feature + performance** cycle on top of 2.6.5. It rounds out the built-in
language-server integration with a batch of new capabilities, moves the provider
model to a concurrent LSP-primary merge, and takes the per-keystroke serialization
work off the UI thread — all on top of a broad internal consolidation of the LSP
client.

### Added

- **Inlay hints** — mid-line virtual text (parameter names, inferred types) rendered
  in the editor grid, pulled on open/save/clean-undo (never per keystroke) and gated
  on `editor.inlay_hints.enabled` plus the server's `inlayHintProvider`.
- **Signature help** (`textDocument/signatureHelp`) surfaced into the caret-anchored
  popup as an LSP-primary source.
- **Project-wide symbol search** (`workspace/symbol`) via a `workspace-symbol <query>`
  command that renders navigable results into an output channel.
- **Go to type definition / implementation / declaration** for the symbol under the
  cursor.
- **Prepare-rename refinement** (the server's placeholder seeds the rename prompt) and
  **range formatting** (format the current selection, else the whole document).
- **Rename across unopened files** applies silently on disk (VSCode-style), and
  server-initiated `workspace/applyEdit` is now wired end to end.

### Changed

- **Concurrent LSP-primary providers.** Completion, code actions, go-to-definition, and
  find-references now fire the plugin worker and the language server at the same time
  and merge LSP-first, replacing the previous serial plugin-first path. Signature help
  and navigation are LSP-primary too.
- **Serialization is off the UI thread.** JSON-RPC message serialization — and the
  whole-document copy of a full-sync `didChange` — now runs on the per-server I/O
  thread instead of the calling thread, removing roughly 0.25–1 ms of per-keystroke
  UI-thread work on large files served over the utf-16 position encoding.
- **Fewer main-thread copies** parsing completion and code-action results (strings are
  moved out of the decoded response rather than copied).

### Internal

- Broad consolidation of the LSP client: the transport header was split into focused
  translation units, the `Content-Length` wire codec was extracted into a unit-tested
  `LspMessageFramer`, trace/tuning constants were hoisted, and repeated sync/guard and
  test-stub-dispatch boilerplate was deduplicated. Adds an opt-in real-clangd
  end-to-end harness and a deterministic `didChange`-serialization microbench. Clean
  under ASan/UBSan/TSan.

## [2.6.5] - 2026-07-05

### Added
- Shared overview-ruler lane painted left of the vertical scrollbar, used by the
  editor, compare, and merge surfaces to show diff/merge changes, search matches,
  diagnostics, and the caret at a glance. Enabled by
  `editor.view.overview_ruler.enabled` (default on).

### Fixed
- Reserve the overview-lane gutter in editor metrics so a long line's trailing
  glyphs never lay out under the lane.
- Rebuild baked-in overview-ruler marker colors on a live colorscheme switch
  (folded a theme token into the marker cache keys) instead of leaving them stale.
- Deterministic tie-break when equal-priority markers contend for a pixel
  (first writer wins by input order, not palette-insertion order).

## [2.6.4] - 2026-07-05

A **correctness and hardening** cycle on top of 2.6.3. It pairs a broad round of
user-visible bug fixes across editor, compare/merge, git, LSP/DAP, and plugin
surfaces with a continued defensive-caps sweep.

### Changed

- **Default keybindings aligned with VSCode.** The file finder now opens with
  `Ctrl+P` (was F6), the sidebar toggles with `Ctrl+B` (was F8), "add cursor at
  all matches" is `Ctrl+Shift+L` (was `Ctrl+Alt+L`, now matching the palette
  hint), and "go to line" gains `Ctrl+G`. The two freed function keys move to the
  debugger — `F6` = Pause (VSCode's default) and `F8` = Start Debugging — filling
  the gap where F5 only *continued* an already-paused session. `Ctrl+G` /
  "Go to Line…" now opens a dedicated single-line modal (it previously did
  nothing); typing `goto <line>` in the command palette still works too.

### Fixed

- **Compare/merge:** compare panes render on the cell grid so caret, selection, and
  text stay aligned; visible row layouts are cached outside the render loop. Merge
  "Mark Resolved" self-rejection and CRLF conflict-marker parsing fixed.
- **Editor:** fold gutter spacing corrected for wide line numbers; stale fold model
  after undo/redo and `tabmove +N` fixed; multi-caret paste remap desync on lone-CR /
  reversed line endings fixed; syntax highlighting carries the open-region stack across
  blank and over-long lines.
- **Git:** data loss when discarding or unstaging a staged rename fixed; sidebar discard
  validated against the confirmed path rather than a stale index.
- **LSP/DAP:** LSP shutdown deadlock, document leak, and stranded requests fixed; DAP
  scope overflow fixed.
- **Plugins:** plugin worker hang and control-channel reply race fixed.
- **Settings:** steppers use the real ranges for scrollback, blink, autosave, and scale.

### Security / resilience hardening

- Additional allocation and length caps: terminal paste payloads, output-channel
  retained bytes, control-socket connections, DAP protocol arrays, and terminal
  tabulation repeats.
- Hardened JSON/number parsing, persisted-record writes, and CR line-ending file loads.
- Tenth-round resilience sweep: git-v2 crash, DAP list flooding, terminal reply-write stall.

### Performance

- Faster JSON string parse/serialize on the LSP/DAP hot path; render hot-path allocations
  removed; plugin buffer open/save/close dispatch gated on subscriber interest.

## [2.6.3] - 2026-07-04

A **resilience-hardening** release on top of 2.6.2. It lands a multi-round
white-box pentest sweep: adversarial and pathological inputs across the
terminal, editor, compare/merge, git, filesystem-watch, LSP/DAP, and plugin
surfaces are now bounded by allocation caps, recursion-depth guards, and
list-length limits so malformed or hostile data degrades gracefully instead
of exhausting memory or stalling a thread. Changes are purely defensive —
no persisted-format or plugin-API breaks, and no user-visible workflow
changes beyond one new opt-in terminal-clipboard setting.

### Security / resilience hardening
- Terminal: cap allocation-driving CSI operations (`L`/`X`/`@`, cursor moves)
  and cursor-down to screen/width bounds; guard the CSI parser against
  oversized parameters; strip embedded `ESC[201~` end-markers from bracketed
  paste to close a paste-injection vector.
- OSC 52 terminal clipboard writes are now gated behind a new opt-in setting
  (**off by default**), so a remote program can no longer silently overwrite
  the system clipboard.
- Editor: bound per-gesture caret spans and enforce a byte budget on the undo
  history so pathological edits can't grow it without limit.
- Compare/merge: skip intra-line span refinement past a 64 KiB line budget and
  cap the anchored-fallback diff recursion at depth 256 with a correct coarse
  fallback.
- Git: cap git-status entry counts and other parser outputs; add a symlink-loop
  guard for tree traversal; bound patch generation against oversized inputs.
- Filesystem watch: bound the FileIndexWatcher inotify watch count (with clean
  partial-tree degradation) and cap filesystem-event floods.
- LSP/DAP/plugin/console: cap protocol and UI list lengths so a flooding peer
  or plugin can't overwhelm the host; bound plugin registration counts.
- Render: truncate over-long text to a bounded length before surface sizing to
  cap a render-thread allocation, and validate display-list Text-op offsets
  unconditionally.

### Performance
- git-diff backend deep pass: reduce parse allocations (NUL-delimited split
  helper replacing `std::stringstream`), tighten the recompute gate, and fix
  patch-generation paths.

### Fixes
- Balance the background-task counter on a synchronous git sidebar refresh so
  the in-flight task count no longer leaks.
- Walk back over-aggressive caps from the hardening rounds where an earlier
  ceiling clipped legitimate input (code-review follow-up).

### Testing
- Extensive new regression coverage for the caps and guards above, plus new
  fuzz harnesses and seed corpora for JSON parsing, search-regex
  (catastrophic-backtracking seeds), and the terminal CSI parser.

## [2.6.2] - 2026-07-03

A small **workspace-chrome** release on top of 2.6.1. The project tab strip
now hides itself while a single project (or none) is open, so the common
single-project workspace gains a row of vertical space; the strip reappears
the moment a second project opens. No persisted-format or plugin-API breaks.

### Workspace chrome
- New `chrome.project_tabs.hide_when_single` user setting (**on by default**):
  with one project or none open, the project tab strip collapses to a
  zero-height rect that suppresses both its render and its hit-testing.
- `ComputeLayout` gains a `project_tab_strip_visible` input so the render and
  hit-test paths agree on the collapsed geometry, and the render-chrome path
  skips all tab measuring, overflow controls, and drag-ghost work when the
  strip is hidden.

### Performance
- Cache the `ProjectTabStripVisible()` predicate: it runs inside the uncached
  `ComputeLayout` on the per-mouse-move window-drag hit-test path, so the
  settings lookup is now memoized and re-resolved only on a settings-store
  revision bump. On `perf-runner-v1` the predicate drops ~21 ns → ~0.8 ns per
  call and the full uncached layout recompute ~51 ns → ~31 ns per hit-test,
  allocation-neutral. Adds an advisory `project_tab_strip_layout_hittest`
  micro-benchmark as a regression guard.

## [2.6.1] - 2026-07-03

A **font-picker polish** release on top of 2.6.0. The installed-font
dropdown becomes properly scrollable, collapses weight/style variants into
single family names, and enables fontconfig by default so enumeration and
resolution use real system font families. No persisted-format or plugin-API
breaks.

### Settings / Font picker
- The font-family dropdown (editor + terminal) is now scrollable: explicit
  scroll offset with clamping, a real scrollbar when the list overflows, and
  mouse-wheel routing when the pointer is over the dropdown.
- Font enumeration deduplicates weight/style variants into one family name.
- fontconfig is enabled by default in the canonical build environments, so
  installed fonts are listed with real, weight-deduped family names.

### Fixes
- Harden the no-fontconfig fallback to strip trailing style tails (including
  abbreviations/concatenations like `BdIta`, `BoldOblique`) so variants
  collapse to their family.
- Fix `ResolveFamilyToFile`: `FcFontMatch` always returns a default font, so a
  garbage family silently switched to it; only accept a match whose font
  advertises the requested family, keeping unresolved families a no-op.

## [2.6.0] - 2026-07-03

A **settings & tabs** release on top of 2.5.2. The settings surface is
overhauled end to end, gains an installed-font picker, and tabs now reorder
with a Chrome-like sliding animation. No persisted-format or plugin-API breaks.

### Settings
- Full settings overhaul: previously inert settings are wired to live
  behavior, string values are editable inline, and settings can be saved as
  the default.
- Installed-font picker backed by a native file dialog, with portable font
  resolution.
- Two high-value deferred settings wired: autosave delay and terminal font.
- Setting descriptions wrap instead of being clipped with an ellipsis.

### Editor / Tabs
- Chrome-like sliding tab reordering.

### Fixes
- Fix a use-after-free where the font-family value painted freed heap memory.
- Stop the row description overlapping the scope label in the settings list.
- Live-apply font, theme, terminal, autosave, and gutter settings; resolve the
  settings-review and high-effort code-review findings on the overhaul.

## [2.5.2] - 2026-07-02

A **performance & internals** release on top of 2.5.1. The compare/merge
surfaces and sidebar shed per-frame work, the release binary now ships with
LTO, and a broad refactor collapses the workspace provider registries behind a
single generic. No persisted-format or plugin-API breaks.

### Performance
- Compare/merge rendering no longer allocates per visible row: both surfaces
  render through reused scratch `DecoratedTextRow` members and truncate hot
  labels allocation-free, and their render TUs are now under the render lint set
  that enforces it.
- Sidebar project-search status line is cached in the view model instead of
  being rebuilt every frame.

### Build
- The release `.deb` now ships with LTO (`-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON`),
  matching the LTO codegen the perf gate already measures.

### Internal
- Collapse seven per-kind workspace provider registries into a single generic
  `ProviderRegistry<Spec>`.
- Default `operator==` for the compare/merge hover state.

### Performance baselines
- Refresh committed perf baselines to reflect the compare/merge render and
  sidebar status wins; the maintainer workstation is now the designated
  `perf-runner-v1` host for authoritative rebaselines.

## [2.5.1] - 2026-07-01

A **performance & internals** patch on top of 2.5.0. Startup and teardown get
lighter, editor hot paths shed allocations, and a broad dedup pass consolidates
buffer-renderer helpers. No persisted-format or plugin-API breaks; perf baselines
were refreshed to match.

### Performance
- Faster startup: syntax highlighting compiles its per-definition rules lazily on
  first use instead of eagerly at load.
- Lighter teardown: redundant work on buffer, project, and application close is
  trimmed.
- Fewer hot-path allocations across the editor and render paths, plus path-handling
  dedup, from the continued deep-review passes.

### Fixes
- Action availability: gate the `debug-run` (Start Debugging by program) command
  on `debug.enabled` like the other debug-launch actions, so it no longer appears
  enabled while the debugger is off.

### Internal
- Unify buffer-renderer batching, caret, whitespace, and gutter helpers behind
  shared code paths.
- Multi-caret and soft-wrap speed and correctness pass.
- Fix a latent out-of-bounds access surfaced during deep review.
- Silence the two remaining build warnings (unhandled `DebugRun` switch case;
  a `std::filesystem::path` copy in a test loop).

### Performance baselines
- Refresh committed perf baselines under `tests/perf/baselines/` to reflect the
  startup/teardown/render optimizations shipped since 2.5.0.

## [2.5.0] - 2026-06-30

A **UI, session & packaging** release on top of 2.4.1: seamless session
restore, friendlier tab context menus, a runtime window icon, sharper resize
affordances, and a Nix flake for reproducible builds. The session format gains
additive fields only — old session files still load — and there are no
plugin-API breaks.

### Session
- Seamless restore: per-buffer scroll position is now honored on reopen instead
  of snapping back to the caret, via an authoritative
  `TextViewport::ApplyRestoredViewState` (cursor/selection first, scroll last).
- File-tree state is now persisted and restored: expanded/collapsed folders,
  the selected node, sidebar scroll row, and the active sidebar view. New
  session-record fields are additive (tags 15–19); older session files decode
  with empty tree state.

### UI
- Tab context menus now lead with copy-path and trail with close, putting the
  common action first.
- The application window icon is set at runtime via `SDL_SetWindowIcon`.
- Precise resize handles with consistent mouse hover affordances across the
  shell.

### Packaging
- Add a Nix flake for reproducible build, run, dev shell, and test.

## [2.4.1] - 2026-06-29

A small **fixes & presentation** patch on top of 2.4.0. The git sidebar's
per-row actions move to a right-click context menu, cursor-shape changes now
show on idle Wayland compositors, and the repository gains a generated showcase
gallery (screenshots + hero demo video) surfaced from the README. No
persisted-format or plugin-API breaks.

### Fixes
- Git: replace the inline per-row buttons in the sidebar with a right-click
  context menu, decluttering the change list.
- Cursor: surface cursor-shape changes on idle Wayland compositors that
  previously coalesced the update away.

### Docs & media
- Ship a generated showcase gallery and hero demo video under `docs/media/`,
  produced by `tools/capture-media.sh` and regenerated every release.
- Embed the hero shot in the README and point the former "no screenshots" notes
  at the [project site](https://pablojimenezmateo.github.io/microide/).

## [2.4.0] - 2026-06-29

A **performance & correctness** cycle. The bulk of this release is a sustained
deep-review pass that drives allocation out of the editor, render, and terminal
hot paths, swaps the document model to a piece tree for fast mid-file edits, and
gates the glyph atlas on the GPU renderer. The debugger is surfaced as a
first-class feature and several correctness defects (LSP encoding, whitespace
diffing, stale completions) are fixed. No persisted-format or plugin-API breaks.

### Editor & debugger
- Debugger is now a first-class feature surfaced in the shell (`PluginHost`
  decomposed along the way).
- Project-scoped editor font size, persisted per project.
- Document storage routed behind an `editor::TextBuffer` seam, now backed by a
  **piece tree** that beats the previous vector model on mid-file edits; large
  files load directly past the old split/rejoin round-trip.

### CLI
- New `--version` / `-V` flag prints the version (`microide <x.y.z>`) and exits.

### Fixes
- LSP: negotiate UTF-8 position encoding (correct multi-byte column mapping).
- Compare: honor `ignore_whitespace` inside changed hunks.
- Assist: drop stale LSP completion / code-action responses.
- Plugins: bound provider-query harvest loops to the raw array spine.
- App: map the startup window once to kill the black-flash double-popup.

### Performance
- Allocation-free editor, render, and terminal hot paths (search-match cache,
  multi-caret undo capture, per-row layout, SGR parsing on the reader thread).
- Incremental buffer-local find and bounded-head highlight reads — no whole-doc
  snapshots; off-thread checkpoint backfill removes the first-paint syntax freeze.
- GPU-gated, row/gutter-batched glyph atlas; glyph texture cache bounded by a VRAM
  budget; render gates on the reported SDL renderer backend.
- Skip building the git sidebar view model when hidden; O(1) file-finder recents
  and narrowed candidate set on forward typing; caret-window-only blame snapshots.
- Coalesce search wakes; bound `RunSubprocess` with an optional timeout and cap
  format-on-save; copy trace labels only when tracing is enabled.

### Build & tooling
- Shared `microide_core` object library plus a shared PCH (~15% faster test
  build); ccache / ld.lld / split-dwarf auto-used when present.
- Untrack regenerable perf fixtures and harden `.gitignore`; advisory GPU renderer
  lane and sustained-scroll scenario added to the perf harness.

## [2.3.0] - 2026-06-27

Substantially widens the **plugin rendering surface**. Plugins now move onto a dedicated worker
thread (off the UI thread) and contribute rich editor and presentation content under a strict
host-renders-data model: plugins emit size-capped, validated *data* and the host owns all drawing,
input, and lifecycle. Every new surface is zero-cost when unused.

### Plugins
- **Editor decorations** (`ctx.decorations`): per-file text styles (recolor, background, underline,
  strikethrough, bold/italic, whole-line), gutter marks (built-in icon shapes with color/priority),
  end-of-line inline text (Error Lens / blame style), and clickable code lenses (end-of-line or an
  above-line inset strip via `plugins.code_lens_above`).
- **Content surfaces** (`ctx.surface`): standalone charts/previews drawn from a structured display
  list (`rect` / `line` / `polyline` / `text` / clip ops) or a raster image (PNG/JPEG/RGBA8, decoded
  off-thread and texture-cached), shown in a bottom/side panel tab or anchored inline (experimental,
  gated by `plugins.inline_surfaces`), with clickable hit regions that dispatch host commands.
- **Ghost-text inline suggestions** (`ctx.editor.set_ghost_text` / `clear_ghost_text`): Copilot-style
  caret-anchored dimmed proposals with host-owned lifecycle (Tab accepts, Esc dismisses); gated by
  `plugins.ghost_text`.
- **Host-owned buffer edits** (`ctx.editor.apply_edits`) plus **reactive editor events**
  (`on_buffer_change`, `on_cursor_move`, `on_selection_change`, `on_buffer_close`) for live linting
  and paired-edit workflows.
- **Language providers**: plugin-native go-to-definition, find-references, signature help, and
  document symbols (`ctx.definition` / `ctx.references` / `ctx.signature_help` /
  `ctx.document_symbols`) alongside LSP.
- **Presentation contributions**: color themes (`ctx.themes`), file-icon themes (`ctx.file_icons`),
  and rich status items with icon, tone, click command, and live progress (`ctx.status`).
- **Tree sidebars**: sidebar snapshots may return collapsible nodes (`depth` / `collapsible` /
  `collapsed`) with plugin-owned expand/collapse state via `on_toggle`.
- Execution model: all `lua_State` access runs on a dedicated plugin worker thread behind a
  UI-owned snapshot/mailbox boundary, with a per-call watchdog and non-blocking reload.
- New repo-owned dogfood plugins: `eol-annotations`, `surface-preview`, `presentation-demo`,
  `language-tools` (plus `todo-highlight`), each exercising the same narrow host APIs as user plugins.

## [2.2.0] - 2026-06-23

Focused follow-up to the 2.1.0 navigation work. The **welcome surface** becomes
state-aware, the **command palette** absorbs the standalone command prompt to
become the single command surface, and a theme-switch repaint bug is fixed.

### Shell & navigation
- The welcome surface is now state-aware: a cold-start variant (Open Folder +
  recent projects) when no project is open, and a project-home variant (project
  name, recent files, New File / Open File / Find in Project) when a project is
  open with no editor tab. The duplicated command-palette hint is removed.
- The command palette (Ctrl+Shift+P) is now the single command surface: its
  query doubles as a command line, so queries with arguments or no fuzzy match
  run through the shared command-line executor (e.g. `colorscheme dark`), and
  Tab completes command/path tokens. The separate Ctrl+E command prompt and its
  bottom-panel command-mode UI are retired; the native-picker fallback opens the
  palette pre-filled instead.
- Editor tabs gain a "Copy Absolute Path" action.

### Theming
- Switching color theme via the command palette or keybinding (`toggle-theme` /
  `colorscheme <name>`) now repaints the whole window immediately, instead of
  leaving stale colors until the next unrelated event.

### Internal & tests
- Retire the lingering "command prompt" naming across the executor coordinator,
  state, and test accessors now that the surface is gone.
- Make the real-gdb function-breakpoint E2E test deterministic under CPU load,
  and fix a flaky `ProjectBackgroundExecutor` shutdown test.

## [2.1.0] - 2026-06-22

Feature release focused on **multi-view editing** and **navigation**. Editor tabs can now be
split into independent editor groups (right/down) with per-group tab strips, group-aware input,
and session persistence. A new searchable **command palette** (Ctrl+Shift+P) and **recent
projects/files** tracking make navigation faster, and the **welcome screen** is rebuilt into a
data-driven home surface. Rounding it out: a built-in **light theme**, a themed app icon, and
reverse-debugging support in the DAP integration.

### Editor groups & splitting
- Collapse legacy in-tab splits to a single viewport and introduce a first-class `EditorGroup`
  model, with per-group layout, render, and tab strips.
- Split/focus/close commands operate on editor groups, with group-aware keyboard input routed to
  the focused group.
- Split right / split down available from both the tab context menu and the file-tree context
  menu.
- Editor groups are persisted in session state and restored on reopen.

### Welcome / home surface
- Overhaul the welcome screen into a data-driven home surface with a bold single-card layout and
  fixed empty-state overlap.
- Recents on the home surface are clickable and correct, with a hand cursor and no color halo.

### Navigation & discovery
- Add a searchable command palette overlay (Ctrl+Shift+P).
- Track recent projects/files (MRU) and surface them in the file finder, backed by a new
  persistence record.

### Theming & branding
- Add a built-in light theme and a stronger selection focus bar.
- Add a themed two-tone "m" application icon with a hicolor multi-size icon set.

### Debugger
- Handle a late DAP capabilities event so reverse debugging is recognized when the adapter
  reports it after launch.

### Fixes
- Resolve the per-pane group viewport in split hit-test paths so clicks land in the correct
  group.

### Performance
- Dedup editor-group hot paths and harden group accessors.
- Cache the normalized focused path for per-pane path matching in the debug pane.

### Docs & tests
- Add a GitHub Pages showcase site for microide.
- De-flake fixed-wait timing races in search/subprocess tests and the control-socket self-heal
  test.

## [2.0.1] - 2026-06-20

Patch release adding agent-driven **review verbs** to the control channel. Three new commands
bulk-open the diff/merge tabs needed to review changes, switching to the Source Control view,
deduping against already-open tabs, and cleaning stale (clean) review tabs while preserving any
dirty/edited ones.

### Control channel
- `review-conflicts` — open one merge tab per conflicted working-tree file (non-mutating; pair it
  with your own `git merge`).
- `review-branch [ref]` — open one compare tab (working tree vs `ref`) per differing file; `ref` is
  any commit-ish and defaults to the repo base branch.
- `review-commit [commit]` — open one compare tab (`commit~1` vs `commit`) per file the commit
  changed; defaults to `HEAD`, accepts any commit hash.
- Verbs, recipes, and the generated man page document the new workflows; tab reconciliation is a
  pure, tested `ComputeReviewTabPlan` driven by a host-owned `ReviewSessionCoordinator`.

### Fixes
- Fix a stack-use-after-scope in the merge-tab conflict classifier (`string_view`s were bound to
  `SerializeLines` temporaries), caught by the new AddressSanitizer coverage.
- `tools/run-checks.sh` now folds sanitizer runtime reports into the main log so failures are
  captured in one place.

## [2.0.0] - 2026-06-20

Major release introducing an integrated **debugger**. microide now speaks the Debug Adapter
Protocol (DAP) end to end — breakpoints, stepping, call stacks, variable inspection, watches,
and multi-session debugging are first-class host surfaces, with gdb 17.2 wired up via a bundled
plugin. This release also adds an external **control channel** for headless and agent-driven
operation, plus a round of hot-path performance work. The 1.3.1 rendering fix below is included.

### Debugger (DAP)
- Host-owned DAP protocol client and `DebugSession` / `DapManager` / `DebugService` core, with a
  `ctx.debug.add` plugin seam and a bundled `gdb-dap` plugin for gdb 17.2.
- `debug.enabled` toggle, Start/Stop Debugging, and an always-visible Debug menu.
- Breakpoints with persistence: MATLAB-style gutter (yellow conditional, hollow disabled),
  conditional / hit-count / logpoint breakpoints, function breakpoints, and exception filters
  with conditions.
- Execution control: continue / step over / step into / step out, plus capability-gated reverse
  execution (`reverseContinue` / `stepBack`).
- Stopped-event handling with call stack, multi-thread support, and a session switcher for
  multiple concurrent sessions; restart and Stop All Sessions.
- Variables / Scopes panel with `setVariable`, a richer value tree, Locals open by default, and
  hover-to-inspect via `evaluate`.
- Debug surfaces moved to a dedicated right-side pane: debug toolbar, watch panel, structured
  console REPL, launch-config picker, and precise pane hitboxes with in-buffer cursors.
- Robustness: launch-ordering fixes for gdb 17.2, async stale-apply guards, breakpoint
  verification feedback, dead-adapter teardown, and a `terminated` broadcast on every session end.

### Control channel
- External control channel over a live AF_UNIX socket plus a cold-start `--control-spec` path.
- Headless, deterministic, observable agent-driving entry point, with a one-shot control-send
  client and an agent-drivable debug runbook.
- Notification toasts wired to real shell events.

### Performance
- O(1) settings store and a debug-off fast path.
- Dropped per-key allocations, redundant probes, and duplicate work across the DAP/LSP JSON paths.
- Killed hot-path allocations in editor/project and git paths; deduped transparent hashing.

### Fixes
- Stop a large-tree project file monitor from freezing the UI.
- Render caret and selection in the launch-config picker query field.
- Snap glyph-texture origins onto the physical pixel grid so text stays crisp under fractional
  display scaling (also released as 1.3.1 below).

## [1.3.1] - 2026-06-17

Patch release fixing blurry text on centered overlays under fractional display scaling.

### Rendering
- Snap glyph-texture origins onto the physical pixel grid so NEAREST-sampled text stays 1:1 with
  the device under fractional display scales (e.g. 125%). Fixes soft/blurry glyphs on the
  Help/About and Settings overlays; the editor (already grid-aligned) and integer scales are
  unchanged.

## [1.3.0] - 2026-06-17

Closes out the remaining open editor/folding/project topics, then does a deep documentation pass:
the closed tech-debt history is moved out of the known-debt journal into a dated archive, and the
public-facing and dev docs are refreshed.

### Editor
- Multi-caret brace-split on newline: pressing Enter now fans the single-caret brace-split geometry
  across every caret.
- Stop bogus fold markers on Markdown prose.

### LSP & Project
- Keep the language server warm across project-tab switches.
- Unblock project switch/open stalls.

### Internal
- Architecture size caps now count source lines (SLOC), with the duplicated line counters deduped;
  fix a headless-test flake.
- Docs: archive the closed tech-debt history under `guidelines/tech-debt/archive/` and trim the
  known-debt journal to open items only; refresh README, ROADMAP, active-work, and the release
  checklist; repoint references that named now-archived debt sections.

## [1.2.1] - 2026-06-16

Incremental release building on 1.2.0 with a file-tree convenience action and the standard release
procedure committed to the repo.

### Editor
- Add a "Show in File Explorer" file-tree context-menu action.

### Internal
- Docs: add the mandatory standard release procedure to the release checklist.

## [1.2.0] - 2026-06-16

Builds on 1.1.1 with a per-plugin capability sandbox, kernel-confined language servers, a
color-independent glyph-cell render path, and a round of cross-subsystem correctness and footprint
work.

### Plugins
- Enforce a per-plugin capability sandbox so contributed code runs against an explicit grant set.
- Kernel-confine contributed language-server processes.

### Rendering
- Add a color-independent ASCII glyph-cell atlas on the composite-on-miss path.

### Terminal
- Close deferred terminal debt: T3 split, T5a move-swap, and an output fuzzer.

### Internal
- Deep pass: dedup, correctness, and footprint improvements across render, app, util, and terminal.
- Add a headless Initialize/Render/Shutdown app lifecycle test.
- Docs: drop experimental status, retire the Git Workstation "Preview" naming, archive the
  `expand-git-diff-merge-perf-gates` change, and close R5a glyph-cell atlas tech debt.

## [1.1.1] - 2026-06-15

Incremental release building on 1.1.0: a centralized LSP backbone with more bundled language
servers, host-owned notifications, plugin enable/disable persistence, and shell polish.

### LSP
- Centralize the JSON-RPC codec, extract a dedicated `LspService`, and route all server traffic
  through a single I/O thread.
- Add clangd and .NET server enablers plus bundled `cpp-lsp` and `dotnet-lsp` plugins; refresh the
  `typescript-lsp` plugin.

### Notifications
- Add a host-owned `NotificationService` for transient, auto-dismissing toast messages that
  built-in code and plugins can post; the shell schedules a single wake at the next expiry rather
  than polling.

### Plugins
- Decompose provider registration into focused registration parsers and query interop (remove
  `PluginLuaProviderRegistrationInterop`).
- Persist per-plugin enable/disable state (`disabled_plugin_ids`) across sessions, surfaced in the
  Settings overlay.

### UI & Shell
- Settings: opaque selection highlight so the editor no longer ghosts through the overlay.

## [1.1.0] - 2026-06-14

First tagged release. Builds on the 1.0.0 baseline with editor, diff/merge, git, search, save,
and shell improvements.

### Editor
- Multi-caret position remap with region-stack highlighting and smarter copy-with-context.
- Coalesce typed runs into word-level undo steps.
- Suppress occurrence highlight while actively typing; centralize caret moves.
- Correct soft-wrap caret row resolution and fold/scroll spans; add hanging indent.
- Resolve folds for visible long methods and unify the fold marker as a single `+`/`-` button.

### Diff & Merge
- Unify decorated-row assembly across editor, compare, and merge surfaces.
- Centralize intra-line underline assembly and git conflict-marker / collapsed-run helpers.
- Speed pass: intern diff lines as `string_view` in compare model build; drop dead tokenization
  in exact line-ops; large-file fallback round-trip coverage.
- Unblock horizontal scroll and stop the change marker overlapping line numbers.

### Git
- Restructure the source-control panel and add a branch/commit ref picker.
- Make the commit message editable; improve the source tree and commit flow.

### Search
- Parallelize project search with count-all and match highlighting.

### Save
- Durable writes, save-time conflict guard, and a non-blocking external-change banner.

### UI & Shell
- Deferred-commit tab drag with ghost and consistent behavior across all three tab types.
- Two-pane Settings overlay redesign; collapse the Help menu.
- Simplify the top menu bar and dedup it against Settings; replace a dropdown with dedicated buttons.
- Centralize chrome primitives and share single-line input behaviors.
- Wrap Help/About text and add a Settings/Help overlay scrollbar.
- Keep tree focus when opening a file from the sidebar; detach project-search results scroll from
  the active result.

## [1.0.0]

Baseline native single-window IDE shell (bumped from 0.1.0, not separately tagged): built-in
editor with multi-project/file tabs and shared-buffer splits, compare and three-way merge tabs,
git sidebar with staging and commit, async project search and file finder, PTY-backed terminal
tabs, and a Lua 5.4 plugin runtime with host-owned registries.
