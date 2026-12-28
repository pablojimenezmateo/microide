# tools/qa — drive the real window, check it, keep the evidence

The unit suite paints frames and sends keys from one focus at a time; a bug that
needs the real event loop, real input from every focus, or the retained scene's
partial frames is invisible to it. `tools/qa` drives the shipped binary the way a
person does — on a private Xvfb display, with real pointer and keyboard input —
and checks it with oracles that need no expected screenshot.

## Setup

```bash
sudo apt install xvfb xdotool x11-apps x11-utils x11-xserver-utils python3-pil   # Xvfb, xdotool, xwd, xdpyinfo, xmodmap, Pillow
sudo apt install clangd gdb nodejs                              # the lsp-* and dbg-* flows
(mkdir -p ~/.cache/microide-qa/ts && cd ~/.cache/microide-qa/ts && npm install typescript@5 typescript-language-server)
dotnet tool install --global csharp-ls                          # lsp-typescript, lsp-csharp
cmake --build build --target microide -j8
```

The `lsp-*` / `outline` flows drive the real clangd through `plugins/cpp-lsp` and
`dbg-session` drives gdb through `plugins/gdb-dap` (seeded into the instance's
config, `SCENARIO_PLUGINS`). A missing tool is a finding, not a skip, unless
`MQA_ALLOW_MISSING_TOOLS=1`.

Any build works, including the sanitizer builds (`--binary build/microide-asan/microide/microide`);
set `MQA_SLOW_FACTOR=3` for an instrumented build (coverage, the sanitizers) so every
control timeout and polling expectation stretches with it. The `qa`, `qa-asan`
and `qa-wayland` lanes first run the driver regression tests (`qa-driver`),
including simulated slow responses and bounded timeout failures.

X input goes through the XTEST extension from the driver's own process
(`xtest.py`, ctypes over libXtst): the events xdotool sends, without a process per
move, click and key -- `timeout 5 xdotool` cost ~130 ms a call, over half of a
monkey step. Queries go over the same persistent control connection as commands.
`MQA_XTEST=0` falls back to xdotool, for comparing a flow that behaves differently.
Two keys sent back to back are 4 ms apart (`xtest.KEY_GAP`): SDL reads a release
and a press of the same key within 2 ms as auto-repeat.

## Running

```bash
tools/qa/run.py suite -j 8                  # every local scenario, 8 at a time (~5 min)
tools/qa/run.py suite menus chrome          # some of them
tools/qa/run.py suite 'edit-*' 'lsp-*'      # by glob
tools/qa/run.py suite --list                # the catalog, one line each
tools/qa/run.py suite 'menu-clicks-*'       # click every menu row in each layout (dry run)
tools/qa/run.py monkey --seed 1 --steps 300 # the seeded monkey (see "The monkey" below)
tools/qa/run.py monkey --profile layout --seeds 1-4 --size 1280x720 --set ui.scale=1.75
tools/qa/run.py monkey --coverage build/soak/coverage.json --corpus build/soak/corpus --steps 2000
tools/qa/run.py monkey --profile commands --seeds 1-8 --binary build/microide-asan/microide/microide
                                            # the control-command fuzzer (formerly tools/fuzz-control-commands.py)
tools/qa/run.py replay /tmp/mqa-out-.../seed-1/finding-01-.../replay.json
tools/qa/run.py invariants [--only VERB] [--soft-wrap]
                                            # algebraic invariants of every editing command
                                            # (undo/redo/inverse/idempotent/read-only), on disk
MQA_REMOTE_HOST=worky MQA_REMOTE_ROOT=/home/me/repo tools/qa/run.py remote
eval "$(tools/qa/local-sshd.sh start)" && tools/qa/remote.py   # the same against a loopback sshd
tools/run-checks.sh qa-remote               # that, as a lane (builds the app and the static server)
tools/run-checks.sh qa-asan                 # the scenario suite on the ASan build
tools/run-checks.sh qa-driver               # driver regression tests without launching a window
tools/run-checks.sh qa                      # the lane: build, suite, 300-step monkey (seed 1)
MQA_BACKEND=wayland tools/qa/run.py suite -j 4   # the same scenarios on a headless weston
MQA_BACKEND=wayland MQA_WAYLAND_SCALE=2 tools/qa/run.py suite   # ... on a HiDPI output
tools/run-checks.sh qa-wayland              # the suite on weston at scale 2, as a lane
tools/run-checks.sh qa-scale                # scale-sensitive scenarios + a layout monkey at ui.scale 1.25/1.75
tools/run-checks.sh wake-race               # SDL's lost wake, contended (tools/qa/stress/wake_race.py)
tools/soak/soak.py run                      # the monkey forever, on this PC (tools/soak/AGENT.md)
```

Startup, fixture and driver exceptions fail their scenario without aborting the
remaining suite or qualifying for an expectation retry. The traceback is kept in
`<scenario>/driver-error.txt`; failed launches also keep their app/compositor logs
under `<scenario>/startup/` before the private work tree is removed.

Exit status is non-zero on any finding; the summary names each finding's
directory. A scenario whose only findings are failed expectations (a step that
timed out, a key that did not land on a loaded box) is run again once, alone,
after the parallel pass (`--retries`, `$MQA_RETRIES`, default 1): a pass then is
reported as `flaky`, with the first run's findings kept above it. A crash, stale
paint or a sanitizer report is never retried. `--out DIR` chooses where findings land (default `/tmp/mqa-out-<time>`).

Every run gets its own Xvfb (`-displayfd`, so two drivers can run at once), its own
XDG config/state/data/runtime directories, and a fresh copy of the fixture
(`tools/capture-media/make-fixture.sh`'s `taskflow`), so a seed means the same
actions on the same state and nothing touches your real configuration.

### The Wayland backend

`MQA_BACKEND=wayland` runs each instance under its own headless weston (kiosk
shell, `--scale` from `MQA_WAYLAND_SCALE`, a socket under the run's runtime
directory) with `SDL_VIDEODRIVER=wayland`. A Wayland compositor takes input from no
other client, so the driver's mouse and keyboard go through the control channel
instead of xdotool: `pointer [mods+]<move|down|up|click|wheel> x y ...` and `key
<chord>` (which types a printable key's character, as a keyboard does). The input
enters at SDL's event level, not the seat: what that path cannot show -- the
compositor's keyboard focus, whether another client sees a copy (the compositor
refuses a selection without a seat serial, so the clipboard flows check the copy
the app keeps for its own paste) -- stays X11's to cover.
Screenshots are blank there (no screen reader without weston's debug protocols);
the redraw verifier, which renders in process, is what checks the paint.
`tools/qa/weston.sh` unpacks weston from the distribution's package into
`~/.cache/microide-qa/weston` when it is not installed; nothing is installed and no
session is touched.

## The scenarios

| group | scenarios | what they check |
|-------|-----------|-----------------|
| chrome | `menus`, `menu-clicks-<layout>-<view>`, `overlays`, `overlay-backdrop`, `sidebar-views`, `chrome`, `dividers`, `split-and-close`, `terminal`, `scrolling` | every chrome surface opened, hovered, clicked from every focus; no stale paint |
| editing | `edit-type-save`, `edit-selection-clipboard`, `edit-multi-cursor`, `edit-multi-caret-lines`, `edit-line-ops`, `edit-auto-close`, `edit-folding`, `edit-find-replace`, `edit-goto-line`, `edit-unsaved-prompt`, `edit-external-change`, `edit-wrap-scroll` | each edit's text, carets, selections and folds (`buffer`), the file on disk, undo/redo; line operations over several carets: Insert Line Above at two carets with their own indents, Delete Line over a selection spanning lines, Tab with a whole-line selection and a point caret, Toggle Block Comment over two selections and back |
| format transactions | `file-format-transactions` | LF/CRLF × UTF-8 with/without BOM: exact bytes across save, undo/redo, restart, and adding a new line after restart; Unicode text and absent final newline preserved |
| replacement matrix | `edit-replace-matrix` | nine literal/regex cases: punctuation and literal dollar signs, adjacent and overlapping candidates, deletion, captures, whole-word/case filters, absent matches and empty buffers; exact match counts, one-step undo/redo, dirty state, focus recovery and saved bytes |
| split lifecycle | `tab-shared-history`, `tab-view-identity`, `tab-inactive-close`, `tab-shared-close`, `tab-save-then-close` | shared dirty markers and save/undo state across views; independent caret/selection state; Cancel/Save on an inactive close target; no unsaved prompt until the final shared view, then Cancel/Discard with disk receipts; a close right after a save waits for it and asks nothing |
| search/tree transactions | `tree-cancel-transactions`, `search-replace-scope-transaction`, `search-query-recovery` | cancel rename/create/delete without losing dirty edits or history; cancel then confirm project replacement with include/exclude intersection and clean-editor reload; broad, absent, empty and narrow queries replace stale results, and the final hit opens the correct file/line |
| transactions | `edit-selection-transactions`, `edit-tab-save-transactions`, `file-path-identity-restart` | word, newline, cross-line and whole-buffer replacement/deletion with selection restoration on undo; independent tab histories across save, undo, redo, close and reopen; duplicate basenames and spaces/Unicode/punctuation in paths surviving hot exit with distinct unsaved content and exact disk receipts |
| workbench | `wb-quick-open`, `wb-command-palette`, `wb-tree`, `wb-tabs`, `wb-editor-groups`, `wb-project-search`, `wb-git`, `wb-settings`, `wb-status-bar`, `wb-terminal`, `wb-layouts`, `wb-zoom-chrome`, `wb-help`, `wb-maximized-terminal-survives` | whole tasks, checked against `ui`/`editor`/`terminals`, the disk and the git repository |
| tools | `lsp-hover`, `lsp-workspace-edits`, `lsp-snippet-mirrors`, `lsp-navigation`, `lsp-declaration-implementation`, `lsp-completion`, `lsp-diagnostics`, `lsp-rename`, `lsp-format`, `outline`, `goto-symbol`, `dbg-session` | clangd and gdb end to end (clangd's copy keeping up with a snippet's mirrors as they are typed into; Go to Declaration, and a navigation that finds nothing saying so; Go to Symbol in Editor by Ctrl+Shift+O and by `@` in Quick Open, previewing and restored by Escape); a scripted server (the `qa-lsp` plugin) for the workspace edits clangd cannot make without an index: F2 renaming in the open file and on disk in one that is not open (after the Rename Across Files prompt), a code action creating one file and renaming another, a code lens (clicked by its `button:lens/` name) whose server command answers with workspace/applyEdit |
| sweeps | `keys`, `context-menus` | every keybinding through the real keyboard in every context; every row of every right-click menu -- each checked by the action receipt |
| session | `session-restore`, `untitled-save-as`, `unicode-editing`, `drag-drop-text`, `terminal-find`, `projects`, `compare-merge` | quit and relaunch, first save, non-ASCII text, several projects, a real conflicting merge |
| advanced | `lsp-signature-help`, `lsp-code-actions`, `snippets`, `snippets-deep`, `sticky-scroll`, `themes`, `tab-overflow`, `dbg-conditions` | parameter hints, quick fixes, snippet placeholders (and the engine by keyboard: Tab on a prefix, mirrors, choices, nesting, variables, one undo, a snippet completion item), pinned scopes, every colour scheme, a crowded tab strip, conditional breakpoints |
| coverage | `edit-transforms`, `save-transforms`, `settings-scopes`, `dbg-stepping`, `git-branches`, `lsp-more`, `compare-clipboard`, `tab-reopen` | sort/join/block comment/bracket jump/JSON format/column select, trim and final newline on save, user vs project settings across projects and a restart, a debugger driven from its toolbar and pane (call stack, variables, watch, restart), branches and the stash, type definition/workspace symbols/next problem/call hierarchy, compare with clipboard, Reopen Closed Editor |
| depth | `terminal-programs`, `terminal-escapes`, `unsaved-continuations`, `branch-review`, `selected-ranges`, `merge-mouse`, `compare-mouse`, `save-pipeline` | paths a coverage build of the suite never ran (TD-2026-10-18-364): SGR colours (16, 256, truecolour), an OSC title naming the pane, `less` paging on the alternate screen and quitting back, `vim` writing a file, a click reaching a program under mouse reporting as `ESC [ M`; escape sequences one by one, read back from the screen (cursor motion and overwrite, erase in line and display, DECSC/DECRC, insert line, a scroll region, tab stops, the cursor hidden and shown, an OSC 8 hyperlink, bracketed paste reaching `cat -v` as its markers); the unsaved prompt before a rename (Cancel returns to the name typed), Close All Tabs (Save all writes both), Close Project (Discard leaves the disk alone), and a quit as a hot exit (no prompt, the edit back unsaved after a relaunch); an Outgoing file marked reviewed showing its marker on the git row, keeping it across a restart, and clearing (the marks refused outside such a diff); Ctrl+K Ctrl+Alt+S staging only the change at the caret of a working-tree diff, and Ctrl+K Ctrl+R asking before reverting the other; the maximized terminal (Ctrl+Shift+J: the shell sees its size, `less` fills it, the restore gives the rows back); two merge conflicts resolved by the merge editor's own buttons and saved; a diff by mouse (the divider dragged and double-clicked back, a collapsed block's Show next / previous / all, click, double-, triple-click and drag on the working side); a plugin's save participant and formatter (`qa-save`) on Ctrl+S, with and without format on save |
| resilience | `crash-recovery`, `big-repo`, `huge-file`, `state-dump` | a SIGKILL mid-edit and the hot-exit restore after it; a 10k-file tree (quick open, project search, the tree) and a buffer past the 1 MiB text cap staying responsive; `microide dump-state` decoding every persisted file a session wrote (and refusing a file that is not one) |
| matrix | `sweeps-matrix-<layout>-<sweep>` | `keys` and `context-menus` again under each layout the default run never sees: the project strip, compact mode, ui.scale 1.5 with no status bar and file icons, the light theme with a 20pt editor font |
| integration | `file-drop`, `control-spec` | a project file, an outside file, a folder and a missing path dropped on the window (`pointer drop`); a cold start from `--control --control-spec` (transient settings, files, a function breakpoint, commands, one `applied` line each) |
| plugins | `plugin-api`, `plugin-editor-api`, `plugin-process-api` | one of each plugin provider and event (`qa-api`), each reached as a person would: commands from the palette, a menu, a keybinding and the control channel; hover, completion, code actions, definition, references, signature help, document symbols, a tree sidebar, tests, the buffer events -- the plugin counts each callback; `ctx.editor` from a command (two edits and a caret move as one undo step, an unopened path refused, set_cursor / set_selection, ghost text accepted by Tab, dismissed by Escape and by clear) and `ctx.notify`; `ctx.process.run` (stdout, exit code, stdin, a failing program, a cwd outside the project refused) and `run_async`'s callback |
| settings | `settings-sweep-1` to `-3`, `settings-filter-1` to `-3`, `color-theme-pick`, `settings-controls`, `settings-persist` | every registered setting (from the `settings` query, so a new one is swept the day it lands) set to every value it can take -- both booleans, every enum value, the ends of a numeric range, a harmless string -- each read back, shown by its Settings row, and with a receipt where one is cheap (the status bar leaving the layout, the line height, the window scale, the buffer's tab size); a wrong value refused and a value past the range clamped; each kind of row control by pointer (checkbox, a stepper held at both bounds, a segmented enum walked and wrapped, a text value edited and an edit abandoned, the font picker filtered and picked from, Reset, the filter by description and by nothing, the wheel); user- and project-scope values read back after a restart, each from its own config file; the colour-theme pick (Ctrl+K Ctrl+T, View > Color Theme…) previewing on Down, put back by Escape, kept by Enter |
| inputs | `native-dialogs`, `menu-keyboard`, `prompts-keyboard`, `tab-drag`, `tree-file-ops`, `terminal-selection`, `editorconfig`, `editorconfig-sections` | File > Open Folder… / Open File… and the font row's Choose file… through the desktop dialog (SDL's zenity driver with `fakebin/zenity` first on PATH: the flow writes the answer, so the app's own result handling runs for a selection, a cancel and a failure; with no dialog program the row falls back to the palette seeded with its verb); an open menu by keys (Left/Right/Tab between menus, Down/Up/Home/End over the rows skipping disabled ones, Enter running the row, Escape), the compact layout's chevron popup by keys, the tree's context menu by keys; the unsaved prompt by S/D/C, arrows and Enter, Escape, a confirm prompt by Escape and Enter, and a text prompt's field with the single-line keys (Home/End, Ctrl+arrows, Shift selection, Ctrl+A/C/X/V, Ctrl+Backspace/Delete) and the mouse (a click placing the caret, a double-click selecting the word, a triple-click selecting all, a drag); a tab dragged along its strip, dropped on the editor's edge to split, onto the other strip, and the last tab leaving a group; a rename or delete under an open editor (the tab follows a renamed file and a renamed folder, closes with a deleted file) and the same done outside the app; the terminal's word (double-click), line (triple-click) and two-line (drag) selections copied and pasted back; a `.editorconfig` with sections for spaces, tabs, CRLF, `unset` and a nested root, and the master switch; every kind of glob an `.editorconfig` section can have |
| surfaces | `commands-args`, `search-view-keys`, `panel-mouse`, `overview-ruler`, `diff-wrap` | every argument-taking command with an argument and its effect read back (goto/jump with columns and signs, tab size and soft tabs, wrap, a colour scheme and an unknown one refused, open/tab/tabswitch/tabmove/split/focus-group/tab-to-group, sidebar show/toggle/width, the finder and search seeded, `term`, `show-output`, ui-scale, compare-files, merge, review-commit, save-as by path, format-json, git-stash and a branch switch, a breakpoint set and cleared); the search view by keys (Down/Up/Home/End, typing to navigate to the next result whose line starts with the letter, Enter opening the result at its line and seeding the find widget, Ctrl+Shift+F / Ctrl+Shift+H putting the keyboard in the query / replace field, Search: Toggle Search Details showing the scope fields, Tab cycling the four, Search: Toggle Exact Match Count and Search: Refresh rerunning); the panel's tabs clicked, closed by button and by middle-click, the panel divider dragged and double-clicked back, a split's pane divider dragged and double-clicked back, maximize on and off; the overview ruler's marks through scrolling and the setting off and on; a diff with long lines wrapped, scrolled and unwrapped |
| panes | `save-wait`, `git-view-keys`, `git-view-click-keys`, `plugin-sidebar-keys`, `debug-pane-mouse`, `dirty-close-group` | a close that has to save first while the save's formatter still runs (the qa-save formatter's slow mode): Close All Tabs closes the tabs once both writes land, Close Project waits behind a progress row with Cancel; the git view by keys (Down/Up/Home/End over the entries, typing selecting by file name and staging nothing, Shift+F10 opening the row's menu and the arrows choosing Stage / Unstage / Open Changes / Open File with `git status` as the receipt, Git: Commit… opening the message editor, Enter opening the diff, Git: Refresh; a click keeping the keyboard on the list, so Shift+F10's Stage / Unstage act on the clicked entry and no key reaches the file); a plugin's tree view by keys (Right/Left/Space on a collapsible row, Enter confirming, R); the debug pane by mouse at a gdb stop (a variable row's context menu: Copy Value, Add to Watch; the Breakpoints rows: a click jumping to the line, the context menu disabling and removing; a variable's value edited in place by double-click, Enter and Escape; the wheel); closing a group whose tab is dirty asks first (Cancel keeps, Discard closes, the disk untouched) and Reload from Disk on a dirty buffer says why it will not |
| effects | `editor-toggles`, `language-overrides`, `doc-comment-enter` | what a switch DOES, not only that it reads back: each editor behaviour toggle (auto-close, surround, smart indent, the comment and line-operation actions, sorting, Add Cursor at Match, case-sensitive seeds, snippets) run from the palette, its behaviour checked in the buffer before and after; the language contract's user overrides (an extra pair, a disabled pair, the comment marker, an extra indent pattern, a disabled snippet prefix) each set live and shown by typing; Enter continuing a C-family doc comment with ` * ` (after `/**`, after a ` * ` line, at three carets) and leaving a plain `/*` comment, a pointer line and smart indent off alone |
| lifecycle | `plugins-reload`, `plugin-errors` | Reload Plugins twice with a plugin's every contribution counted (keybinding, menu row, status item, sidebar view, commands, completion items: each there once, none lost), the language still detected and the providers answering; then the plugin's source edited on disk and reloaded, and the edit in effect; a plugin that gets its registrations wrong (the `qa-broken` plugin): each malformed completion, menu, keybinding, setting, status item, formatter and code action refused with a message naming what is missing, and a setup that raises shown as a warning with a Show Errors button to the Plugin Errors channel |
| diff | `diff-commands`, `diff-review-files`, `merge-commands`, `merge-toolbar`, `git-outgoing-base`, `diff-hunk-keys`, `merge-panes`, `git-stash-switch` | the diff's own commands with receipts: Ignore Whitespace hiding a whitespace-only change (the `changes` count), Show Whitespace, Copy Path, Copy Change / Copy File as Patch read back by pasting and proven exact by `git apply --check -R`; a three-file commit under review stepped by Next/Previous File (it opens on its first file); the merge editor's Copy Incoming/Current Side (pasted back) and Git: Accept Remote resolving the whole file, staged; the merge toolbar and keys: Next / Previous, Toggle Base (the band under the toolbar), Unresolved, Alt+R resetting a resolved conflict, Mark Resolved refusing while a conflict is open and staging once both are resolved and saved; the Outgoing section's base dropdown: Auto, Previous commit narrowing to the last commit's files, and the ref picker walked by Up/Down with main taken by Enter; a diff's hunk keys on its read-only side: ] to a change, `a` staging it alone, `c` unstaging, j / k, `d` asking before discarding just that hunk; the merge editor's panes on a long file: a divider dragged and put back by a double-click, the wheel bringing a conflict below the fold into view and back, the current side's accept button and the result's Base; Stash Changes and Pop Stash (the file and its open buffer follow), Switch Branch from the picker and back |
| debugger | `dbg-breakpoint-kinds`, `dbg-pause`, `dbg-sessions`, `dbg-function-breakpoints`, `dbg-exception-breakpoints`, `dbg-commands` | a hit count (stops on that pass, read off `task.cost`), a log message (no stop, one console line per pass, kept after the program ends), a breakpoint disabled and enabled, all from the gutter menu; F6 pausing a spinning program (`debug-state.session` to wait for it to run), F5, Shift+F5; two programs at once: Switch Debug Session cycling the active one (F6 then pauses that one only, read off `debug-state.sessions`), Stop All Debug Sessions; a function breakpoint from the palette's prompt (stops in the function, passed once toggled off, a condition stopping once of four calls); the adapter's exception filters from the Breakpoints view ("when thrown" stops inside the throw, "when caught" at the catch, neither passes), still listed between sessions, a condition per filter set where it takes one and refused where it does not; Enable Debugger, breakpoint conditions / hit counts / log messages through the control API, Select Launch Configuration, Show Call Stack, Show Debug Output, the pane toggled, Step Back and Reverse Continue refused on gdb, debug-launch and debug-start |
| layout | `groups-move`, `resize-overlays` | Move Editor Group Left/Right/Up/Down, at the edges and across a column, Focus Next Editor Group round three groups, Close Editor Group keeping the others in order and each a pane; the window shrunk to 640x480 and grown back with each overlay, modal, prompt and menu open (the palette, quick open, the find widget, Settings, the shortcuts, a menu, a context menu, the rename prompt): everything inside the window, nothing overlapping, and the surface still taking its keys |
| views | `problems-tests-views` | The Problems view with three problems in two files (published by the `qa-api` plugin, no language server): rows name file and position, Down/Up move the selection, Enter opens each at its line and gives the editor the keyboard, clearing empties the view and the status count; the Tests view lists the discovered test, Enter opens it at its line, `r` runs it and the row shows `passed` |
| notes history | `notes-reminder-repeats`, `notes-history` | a repeating reminder's times read and refused (each refusal saying why), following its note through rename, move and a folder's rename, ringing at its time and due again on its next day, gone with a deleted note and back with Undo (the reminders' clock is moved by `note-clock`); the versions kept of a note listed, opened beside it, restored as a copy and put back in the note |
| plugin language | `plugin-language`, `plugin-paint`, `plugin-process-env` | what only a plugin gives (`qa-language`): a language's brackets, comment markers and indentation by typing, its virtual document; underline, strikethrough, gutter icons and an image read back as pixels of the colours it gave; `env` of `ctx.process.run` and `run_async`, added, unset and refused |
| watch | `watch-polling`, `watch-limit`, `watch-repository-born` | changes other programs make while inotify is refused (the watcher polls) and once its watches are used up (a refresh finds the rest); the refusals are the fault points `watch.opening` and `watch.adding`, armed at launch; a folder that becomes a git repository piece by piece, and stops being one |
| merge and diff | `merge-result-mouse`, `merge-crash`, `merge-deleted-file`, `merge-kinds`, `diff-large-files` | the merge result's scrollbars, clicks, word and line selection and middle-click paste by mouse; a SIGKILL with a typed, half-resolved merge restored as it was; a deleted-against-changed file resolved by deletion; large files with no line of their own in common, the rows putting both files back together; one merge with every kind of file conflict git reports, each settled with a whole side |
| one of each | `multi-caret-shared-lines`, `save-formatter-fails`, `terminal-hyperlinks`, `lsp-replace-files` | Tab and Delete Line with several carets on a line; a formatter that fails, on Save and Save As; an OSC 8 link on the row it wraps onto; a language server's edit that replaces files, whole or, when one of its operations fails, not at all |
| scrollbars | `scrollbars` | every scrollbar by its `scrollbar:<surface>` element (track plus thumb): the editor's track clicked below the thumb, both editor thumbs, the tree's, the terminal scrollback's, the command palette's and Settings', each dragged to its end and back; scrolling never moves the caret |
| chrome | `chrome-segments` | the status bar's LF/CRLF segment (CRLF chosen: dirty, undone clean, redone and saved as CRLF bytes), its Spaces/Tabs segment opening the indentation pick, Ctrl+Shift+. and a breadcrumb segment click browsing a folder (a file opens, a subfolder browses on) |
| pickers | `argument-pickers` | commands that need an argument run bare from the palette: Show Output Channel… a pick of the channels (Enter shows one), Move Tab to Group a pick of the other pane (Enter moves the tab), Compare Files… over an open file the finder titled for it (its pick compared) |
| startup | `startup-focus` | a fresh launch: the project's terminal open in the panel, the keyboard in the editor, the first typed letter landing in the file |
| tree | `tree-collisions`, `rename-open-tabs`, `tree-clipboard`, `tree-drag` | the tree's operations where they collide: a rename onto a name that exists, a new file or folder over one that exists (each refused by a toast that says why, the disk untouched), a reserved or escaping name (the prompt keeps it for correction and makes nothing), a file made inside directories that do not exist yet, a folder deleted with a file open from it (its tab closes); and a rename under every kind of open tab: a file's diff follows it, a dirty file open in two groups asks first and Save writes the edit under the new name with both tabs following, Discard renames the file as it is on disk and reopens the tab there; the tree's clipboard by Ctrl+C/X/V and by the row menu (a copy beside its source named `a copy.txt` then `a copy 2.txt`, into a folder under its own name, a cut dirty file moving with its tab and unsaved text, a folder refused moving into itself); a tree row dragged onto a pane's right edge (a new pane with the file), a pane's tab strip (opened there), a folder with Ctrl (copied) and without (moved, its tab following), and the terminal (its quoted path typed at the prompt) |
| commands | `commands-run-source`, `-diff`, `-no-project` | every command of the `commands` query run once for real, bare, from a source file, from a diff and with no project (the menu and key sweeps are dry runs); set `MQA_COMMANDS_LOG=1` to print each refusal |
| languages | `lsp-typescript`, `lsp-csharp` | typescript-language-server (from `MQA_TS_NODE_MODULES`, default `~/.cache/microide-qa/ts/node_modules`) and csharp-ls (`~/.dotnet/tools`) through the bundled plugins: hover, F12 across files, a compile error reaching the problems count |
| files | `file-formats`, `file-vanish`, `undo-save-point`, `untitled-numbering`, `save-all`, `revert-file` | files as they are on disk, checked against the bytes: indentation detected per file and kept after a tab switch and a settings change, detection off by its toggle; a CRLF file staying CRLF with its new line; a BOM kept; a binary file's other bytes written back exactly; a dirty buffer of a deleted file saved back with no banner, a clean one keeping its tab, a changed one refused and overwritten from the banner; dirty and clean across undo and redo past a save; Untitled-1/-2, the prompt naming its buffer, the freed number reused, Save As; File > Save All and Ctrl+K S over two groups and an untitled buffer (both files written, the untitled one left and named in the notice, no S typed, the row greyed out once nothing is unsaved, a file changed on disk refused by name while the other is written); File > Revert File taking the disk's text as one undoable edit (both panes of a split, Ctrl+Z bringing the changes back dirty, Ctrl+Y clean again, the row greyed out and the command refused on a clean file, a changed-on-disk banner answered by it) |
| tabs | `tab-context-menu`, `tab-open-twice`, `tab-recent-editors`, `tab-hidden-list` | the tab menu run for real: Close to the Right / Left relative to the tab right-clicked, Close Others asking for a dirty tab, both Copy Path rows pasted back, Reveal in File Tree into a collapsed tree, Select for Compare then Compare with Selected, Close All; an open file activated rather than reopened, Quick Open into the focused group, one buffer in two groups; Ctrl+Tab in use order (tap, tap back, Ctrl held over one and two Tabs, Escape under Ctrl) and F6 / Shift+F6 between parts; tabs that do not fit leave one trailing hidden-tabs button reading their count, whose list activates the row chosen |
| editor views | `view-toggles`, `column-select`, `previous-navigation`, `split-wrap-edits` | the paint-only switches (whitespace, indent guides, bracket match, occurrences) each change the editor's pixels and toggle back to the same frame; sticky scroll pinning a header; Toggle Fold at Cursor and folding off; column selection by Ctrl+Shift+Alt+arrows and Ctrl+Alt+Up; Shift+F3 wrapping, Shift+Alt+F8 and Shift+F8 backwards; one file soft-wrapped in two split panes edited from each in turn, each pane's rows equal to a fresh wrap (a stale per-view width table aborted a debug build: seeds 69, 601) |
| review | `review-marks`, `review-follows-edits` `review-controls`, `git-unstage-and-push` | a hunk marked reviewed drawn on the diff and counted (`reviewedHunks`), a note counted, the file mark on the git row, Review Branch; the diff's own review buttons by mouse (Mark Reviewed / Unmark, Next Change, Comment typed into its prompt and shown as a row, Delete, Mark File Reviewed) and the status bar's worktree count opening Switch Worktree; Ctrl+K Ctrl+N unstaging only the change at the caret; Git: Push to a local bare origin |
| actions | `notification-banner-commands`, `focus-commands`, `desktop-opener`, `terminal-alert-unfocused`, `terminal-paste-image`, `git-worktree-switch` | a toast's button and the editor banner's choices pressed by name; Show Tree, focus between stacked groups, Previous Project, Relaunch Terminal; what reaches the desktop opener (`desktopbin/xdg-open`): Open URL as given, file: and javascript: refused, Show in File Explorer's folder; a terminal's OSC 9 notification with the window unfocused is posted to the desktop (`desktopbin/notify-send`) and with it focused is not; an image-only clipboard (`x_clipboard.py --image`) pasted into a terminal is stored privately and its path typed, bytes that are not a PNG are not; Git: Switch Worktree… lists a second working tree and opens it as the project |
| interactions | `blame-inline`, `blame-card-follows-its-line`, `selection-mouse`, `terminal-activity`, `find-goto-edges` | the blame card's author and commit, Copy SHA, no blame on an edited line or with the setting off; the card going, pointer still, when focus moves to the other pane of a split and when the caret leaves its line; a held drag autoscrolling the selection to the end, Escape collapsing it, Shift+click; a hidden terminal's output and bell marks; find with no match, wrapping, the match left selected, a seeded query; Go to Line clamping and refusing |
| journeys | `journey-feature-branch`, `journey-rename-refactor`, `journey-layout` | whole sessions across subsystems: branch, new file, build in the terminal, stage, commit past an untracked-file warning, review, switch branches; a rename across files through an unsaved buffer, built, then Discard All; a layout of three groups and a split terminal built up and taken down |
| selection | `line-number-selection`, `word-and-line-drags`, `context-menu-clipboard`, `expand-line-selection`, `find-select-all`, `multi-caret-pairs` | selection where the gesture's granularity is the point: a click on a line number selects the line and a drag over the numbers every line it crosses (up or down), the fold marker still folding; a double-click drag extending by words and a triple-click drag by lines (`App.drag(..., clicks=N)`); a right-click inside a selection keeping it, so the menu's Cut removes the word rather than the line, Paste and Copy by the menu, a right-click outside moving the caret, a whole-line paste keeping the caret's column; Ctrl+L from a caret, a word and an upward two-line selection; the find widget's Alt+Enter selecting every match it counts (match case, a regex), typing over them, one undo; the language's pair rules at three carets (( closing and Backspace deleting each pair, Enter indenting after each brace, Home twice, Ctrl+Backspace, Tab, a quote after a word not pairing) and a pair key surrounding every selection, on a line after a lone quote and inside a string literal (it once replaced the selection) |
| find state | `find-across-tabs`, `find-next-without-widget`, `find-in-split-groups` | the find widget as the editor under it changes: a tab switch by command, Ctrl+PageUp and a tab click each recounting for the buffer now in front and F3 selecting its match (it once kept the previous file's matches and jumped to their coordinates); F3 / Shift+F3 with the widget closed, here and in another file; Replace All typed in one group of a file open in two, the other pane's text, its own widget's count and one undo there; a reload from disk under the open widget recounting |
| caret state | `caret-survives-view-changes` | a caret stays on its character when only the view changes: tab sizes of 8, 2 and 6 by command and by setting (a caret after a tab once moved inside it), a soft-wrap toggle, a bigger editor font, a split; two carets and a selection at once; Down then Up back to the character; the status bar's Col after a tab |
| ux | `nav-history`, `caret-motion`, `indentation`, `find-options`, `git-discard`, `git-discard-all`, `git-commit-body`, `terminal-clipboard`, `notifications`, `tree-keys`, `quick-open`, `undo-semantics`, `mouse-and-wrap`, `search-options`, `groups-keyboard`, `settings-keyboard`, `completion-keys`, `debug-keys`, `terminal-keys`, `recents-and-autosave`, `plugins-ui`, `git-remote`, `compare-keys` | Go Back / Go Forward through files and far jumps (menu state, a closed file reopened, the terminal keeping Alt+Left), Home/End/word/page/document motion, Ctrl+Down scrolling, Ctrl+L and Expand/Shrink Selection, Tab/Shift+Tab over lines, Enter after a brace, Backspace in an indent, whole word/regex by chord and click, Ctrl+H from the find field, a `$1` replace, the query seeded from the word under the caret; untracked files, Stage/Unstage, Discard with Cancel and confirm (disk and open editor), Stage All; Discard All refused (by name) while an affected tab is unsaved, Cancel, then the tracked file restored in its open tab and the untracked and added files trashed with the folder they emptied; a commit body typed over lines with Enter, Backspace and the arrows, committed as subject, blank line and body; editor to shell by Ctrl+Shift+V and the context menu, a terminal row dragged and Ctrl+Shift+C'd into an editor; toasts named, clicked away, stacked, and reached by Focus Notifications; the tree following the active file, type-to-select, F2 rename, Delete with confirm, New Folder, Collapse All; Ctrl+P `file:line`, `>` and `:` prefixes, click to open; undo restoring the replaced selection, one step per multi-caret edit, paste and line move, the caret brought back, redo dropped by a new edit; Shift+wheel sideways, Alt+Z wrap with Down and a double End, a double-click on the tab strip's empty space; Find in Files seeded from the selection, its case/regex toggles, include/exclude globs, Enter on a result; editor groups by keyboard: Ctrl+\\, Ctrl+1/2, the Ctrl+K Ctrl+arrow focus and Ctrl+K Ctrl+Shift+arrow move chords, Ctrl+K Ctrl+0/J, a group closing with its last editor; Settings by keyboard: Space toggles the selected row, Reset, a category jump, Escape, reopening unfiltered; completion by keyboard: Down/Up, Tab to accept, a second Ctrl+Space, the list closing when the caret leaves the word; the debugger by keyboard: F9 on the caret's line, F5 from a plugin's launch configuration and to continue, Ctrl+Shift+F5, Delete in the Breakpoints pane, Shift+F5; the terminal by keyboard: Ctrl+Shift+`, Ctrl+PageUp/PageDown, Shift+PageUp scrollback and the snap back, Alt+Left/Right between split panes, Enter relaunching an exited shell; recent files leading an empty Quick Open, both auto-save modes; the demo plugins' status item (clicked until it updates), decorations, panel surface and colour scheme; Publish Branch, Sync pushing (its label counting what is ahead), Fetch and Pull from another clone through a local bare `origin`, the open editor reloading; a diff by keyboard: opening on its first change, Alt+] / Alt+[, an edit on the working side saved by Ctrl+S, Alt+O to the working file |
| notes | `notes-lifecycle`, `notes-quick-terminal`, `notes-drop-image`, `notes-delete`, `notes-attachments`, `notes-reminder` | a note made from the Notes place's header and its name prompt, typed into, closed without a prompt and reopened from its row, then written by a pause alone; Ctrl+Shift+B from a focused terminal opening the quick note with the caret at its end, twice; an image dropped on a note copied into `attachments/` and linked at the caret, the dropped file left in place; Delete from a row's menu moving the note to the desktop trash with its last text and closing its tab; `notes-remind 3s` drawing a clock and time on the row, then firing one desktop notification (recorded by `desktopbin/notify-send`), a sticky toast with Snooze and Open Note, the row's attention dot and the rail's badge (the `ui` query's row and rail `detail`), all cleared by Open Note, and a reminder due while the app was closed firing once at launch worded as overdue -- each against the exact bytes in `XDG_DATA_HOME/microide/notes` (the buffer's `note` and `writeFailed` let the tab/buffer oracle know a note is not unsaved work); files with awkward names dropped on a note that is then moved among others of those names and back, every link still leading to its bytes |
| markdown-view | `markdown-view-toggle-type`, `markdown-view-follows`, `markdown-view-image`, `markdown-view-links` | Ctrl+K V opening the reading view beside its source with the keyboard left there, unsaved typing shown in it, and Ctrl+K V closing it; the view following the source to the document's end, a wheel over the view leaving the source's caret; a local PNG drawn rather than its placeholder and a web image left a link; a hovered link's destination in the status bar, a web link to the desktop opener, a heading link scrolling the view, a PDF to the desktop's program, a link out of the project refused with a message, a file link opening its tab at the line -- each read back from the `ui` query's `row:markdown/` and `link:markdown/` elements |
| cli | `cli-modes`, `cli-perf-summary` | the binary's command-line modes that print and exit, each run as from a shell beside the scenario's app and judged by exit code, stream and the shape of the text: `control-help` (the reference, then every runnable command), `control-commands` (the same list, names the app has), `control-man` (a manual page roff reads), `control-list` (this instance), `dump-state` of a record the app wrote, of a damaged one and of none, `--version`, `--help`, and every refused command line (exit 2, why on stderr, no window). `monkey --profile cli` plays this group alone; it is the soak's `cli` job; the timings asked for by `MICROIDE_PERF_*` and `MICROIDE_STARTUP_*`, whose summary has to add up |
| server | `server-refuses-bad-requests` `server-drops-broken-peers` `server-phone` `server-processes` `server-terminal-editor` `server-notes-link` `server-command-line` `server-hangs` | the host server and those who talk to it besides this app, over the wire itself (`server_wire.py`): what each malformed request is refused with, a peer whose bytes are no frames, the phone's profile, programs run and kept through a lost link, `$EDITOR` in a host terminal, a link that may only sync notes, `microide-server`'s command line with nothing running, running, hung or its folder unusable. No ssh: the server runs in a home inside the work tree |
| server-tree | `server-tree-plain-folder` `server-tree-limits` `server-tree-submodules` `server-tree-writes` | the list of a project's files the server sends and the changes to it, applied as an editor applies them: links in every direction, unreadable files, a dead server's half-written files, ignore rules that change, the file limit, submodules checked out while it is open, a broken index; writes, renames and deletes that happen only to what the editor last saw, and each refusal |
| host | `host-open-refused` `host-sign-in` `host-server-install` `host-ssh-hangs` `host-wrong-hello` `host-wrong-files` `host-away-changes` `host-away-new-files` `host-damaged-mirror` `host-terminal` | a remote project over a stand-in for ssh (`stand_in_host.py`, `altered_server.py`): a host that wants a password, has no server and no way to get one, an ssh that hangs, and a server whose hello, file list or file contents are wrong; each reported in words that name the cause, nothing written outside the mirror, and the same project opens once the host is well; what changed on both sides while the host was away (conflicts settled each way, a mass delete held until agreed to), files that another program made here meanwhile, and a mirror whose record is damaged; a shell on the host: `$EDITOR`, a dropped file, and a server killed under it |
| notes sync | `notes-hub-deletes` `notes-hub-problems` `notes-hub-changes` | notes shared through a hub on a host (a real server over the stand-in for ssh): most of them removed there at once and kept or trashed as the user says; a note the hub cannot read, a trash that takes nothing and a history that cannot be written, each named and gone once put right; another hub, a damaged sync state and a second window |
| damaged state | `state-damaged-dump` `state-damaged-start` | the persisted records in every damaged form (`state_records.py` reads and rewrites them): `dump-state` ends and says what it could not read, and the app starts, says so and keeps the damaged file |
| commit | `commit-refused` `commit-warnings` `commit-amend-no-hooks` | a commit a hook, a missing author, a locked index or staged conflict markers refuse, each in words, with the message kept and committed once the cause is gone; the one prompt that names every warning, cancelled and confirmed; an amend of the message alone and a commit past a refusing hook, each cancelled first |
| terminal | `terminal-answers` `terminal-screens` | what programs rely on (`terminal_probe.py` runs in the terminal and reads its answers): where the cursor is after each sequence that moves it, each mode, colour and name asked for, and the screen each erase, insert, delete and scroll leaves, as ECMA-48 and xterm have them |

The flows live in `flows_*.py`, one module per group; `scenarios.py` holds the
chrome scenarios and the registry. Each module exports `FLOWS` (`{name: f(app)}`)
and may export `PLUGINS` (bundled ones, `plugins/<name>`, or QA-only ones under
`plugins/` here, for test content no bundled plugin ships: `qa-snippets`;
`qa-launch`, a launch configuration for the fixture's binary; `qa-api`, one of
each provider and event; `qa-tests`, a test provider for C++ and Python the
monkey's `tooling` profile drives; `qa-chaos-lsp`, a language server for
`.qachaos` files answering late, twice, malformed or under the wrong id, and
`qa-chaos-dap`, a debug adapter of type `qachaos` that does the same to a
pretend program, both of which the same profile drives) and `ENV`. `scenarios.FLOW_MODULES` lists the modules in
suite order; a `flows_*.py` missing from it, or a scenario name two modules
define, fails the import rather than dropping a flow. The import also rejects
duplicate literal dictionary keys before Python can silently overwrite them,
and plugin/environment metadata naming a scenario its module never defines. Readers several modules
need (`git`, `titles`, `tree_rows`, `search_rows`, `search_hit_names`,
`terminal_tabs`, `messages`, ...) live in
`flows_common.py`: add one there, not a sixth private copy.

## What a flow reads

- **`buffer`** -- the active buffer's text, every caret with its anchor (primary
  first, 1-based), the selected text, collapsed and foldable ranges, its flags.
- **`ui`** -- named elements with rects (menus and their rows, tabs, tree / search /
  git rows, overlay rows, text fields with their text, prompt and Settings
  controls, the find widget's buttons), plus `overlay` (query, count, selection),
  `prompt`, `popups` (hover text and kind, signature help), `editors` (per pane:
  which buffer line each visible row shows, text x, char width, line height, the
  gutter and fold-marker x -- so `App.click_text(line, column)` lands exactly) and
  the action receipt `actions`. The debug toolbar's buttons
  (`button:debug-toolbar/step-into`), the debug pane's section headers (`debug-section:watch`)
  and its visible rows (`debug-row:callstack/1`, labelled as painted) are named too.
- **`output`** (`App.output(channel)`) -- an output channel's lines: references,
  call hierarchy, workspace symbols, the debug console, the logs.
- **`editor`, `terminals`, `terminal-output`, `keybindings`, `debug-state`,
  `breakpoints`, `notifications`** -- see `dev-docs/control/control-channel.md`.

`App.expect(condition, message)` returns the condition, so a flow gates its next
steps on it; a helper that returned `None` once made a whole flow return early
and pass without checking anything.

## Receipts and dry runs

A press can be taken by the wrong surface with every frame still correct, so the
sweeps check what RAN: `menu.lastRun`/`rowsRun` for menu-bar rows, and
`actions: {dispatched, last, source, rejected}` for any action a key, menu row,
context-menu row or command dispatched (`last` is the command name; menu rows and
keybindings carry theirs as `command`). `MICROIDE_QA_MENU_DRY_RUN=1` makes menu-bar
rows record and not run; `MICROIDE_QA_ACTION_DRY_RUN=1` makes every key-, menu-
and pointer-driven action record and not run (control commands still run, so a
sweep drives with them). `keys` and `context-menus` run with the latter.

## The command-coverage ledger

At the end of every scenario the suite reads the `action-counts` query (each
command that ran since startup, by name, with its count, whatever drove it: a
key, a menu row, a click, the palette or a control command) beside the
`commands` catalogue, and writes their union to `<out>/command-coverage.txt`:
first the registered commands NO scenario dispatched, then those only the smoke
pass ran (`commands-run-*` runs each once and checks no effect: the ledger counts
them as a gap too), then each command with the scenarios that drove it. The
summary line gives the three counts.
A dry-run sweep (`keys`, `context-menus`, `menu-clicks-*`) records a receipt and
runs nothing, so it does not count: the ledger measures what was executed. Read
the gap list before writing a new flow, and after it to see the gap close; a
partial run (`suite edit-*`) counts only the scenarios it ran. The commands only
the smoke pass reaches are the remote ones; `tools/run-checks.sh qa-remote` drives
them against a host (its scenario P), outside this ledger.

## What the harness cannot reach

Limits of the environment, not of the flows -- each would need a different one:

- **Text past Latin-1 cannot be typed.** Xvfb has no input method, and without one
  X delivers no text for such a keysym; `App.type` inserts it through the control
  channel's `type` (the paste path). IME composition (`SDL_TEXTEDITING`) and CJK
  keyboard input are untested in the real window.
- **No window manager.** The sweeps run without one, so a window manager's
  maximize, minimize and resize-by-drag are not driven (`resize_window` resizes
  through `xdotool windowsize`, which the X server applies directly).
- **Cursor shapes.** The redraw verifier compares pixels the app renders; the
  pointer's shape is the server's, so a missing cursor change is invisible to it.
- **Wayland seat input.** Under `MQA_BACKEND=wayland` input enters at SDL's event
  level (no virtual-input protocol is packaged), so a clipboard selection, which a
  compositor accepts only with a recent input serial, cannot be set there
  (TD-2026-10-19-366; those scenarios are skipped by name).

## Driver notes (things the window taught the harness)

- Two presses within SDL's double-click time and radius are one double click;
  `click`/`drag` wait the window out before an unrelated press.
- A few pixels at the window's edges are the borderless window's resize grips,
  which SDL takes before the app: click "outside" a modal well inside the window.
- xdotool types '\n' as the Linefeed keysym, which SDL drops: `type` presses
  Return and Tab for '\n' and '\t'. Latin-1 goes as its own keysym press; past it
  Xvfb has no input method, so `type` inserts it through the control channel.
- A hover card is a surface: a press on it is the card's. Move off a hover
  before clicking text it may cover.
- The F-keys: xkeyboard-config gives F1-F12 a Ctrl+Alt level that switches
  virtual terminals, and xdotool then sent every F-key wrapped in Alt. Each Xvfb
  starts with `-xkbdir` on a cached copy of the XKB tree whose F-keys are plain
  (`microide_qa.plain_fkey_xkb_dir`); a key the keys sweep says "reached no
  action" in every context is that class again.
- `App.restart()` quits the way a person does and starts again on the same
  display, XDG tree and project (`session-restore`).

## The oracles

Checked after every action:

- **The redraw verifier.** The app runs with `MICROIDE_QA_VERIFY_REDRAW=1`: after
  every partial frame it renders the same prepared frame in full into a second
  target, diffs the two, and logs `QA-STALE frame=N reason=R pixels=P bbox=x,y,w,h
  first=x,y clips=... scale=S` when they differ (bbox and first are device pixels,
  as in the frame PNGs; clips are logical units, like the `ui` answer's rects; S is
  device pixels per unit). That is stale paint — a missed damage rect,
  a wrong surface skip, a frame whose renders read different state — with no
  reference image.
  It also keeps the scene of the last partial frame: a rect damaged for sixty
  verified frames in a row with no pixel changing in it logs `QA-OVERDAMAGE
  frame=N reason=R frames=60 rect=x,y,w,h scale=S` (rect in logical units), once
  per run of such frames. Sixty, not a handful: a scenario that does one thing
  twenty times over files that look alike (opening twenty identical files)
  repaints the pane for nothing each time and is not a defect; a key that
  changes by itself repaints without end. A rect over a draw the frame changed
  (a pane's recorded draws, `ChangedDrawsOfTheFrame`) is not counted: a row
  that reads differently under the find widget is owed its repaint though the
  widget leaves every pixel as it was (120 files opened one a frame, the
  scaling probe), and nothing is counted while the whole window is one
  colour (the monkey's all-grey theme): no change of a text shows there. That is a paint key that changes when what it paints
  does not — a revision counter, a frame id or a clock folded into a unit's
  fingerprint — which no stale-paint check sees, because the frame is fresh. The
  finding is keyed on the surface and element under the rect and on the reason.
- **Stranded focus.** Keyboard focus on a surface that is not shown -- the overlay
  with no overlay, modal or menu up, a hidden sidebar or panel -- is a finding:
  every key would go nowhere (what Escape from the palette did to the file tree).
- **Inside the window.** An element whose rect leaves the window is a finding
  (toasts laid out above it while the status bar was hidden; the Settings card
  centred on a narrow editor area).
- **Inside its surface, not overlapping.** A sidebar, debug-pane or panel control
  outside its surface, or two buttons / view tabs / panel tabs that partly cover
  each other with no overlay or modal up, is a finding (a 46-px sidebar drew its
  view tabs past its edge and under the ⋯ button, so a hover lit one control while
  the damage named another).
- **Sanitizer and allocator reports** (`ERROR: AddressSanitizer`, `runtime error:`,
  `WARNING: ThreadSanitizer`, glibc's `malloc():` / `double free`), assertions, and
  the process exiting.
- **What the chrome says, against the buffer it describes.** The redraw verifier
  compares a partial frame with a full render of the SAME state, so a label
  derived from stale state passes it (the find widget kept the previous tab's
  count across a tab switch, every frame correct). After every action the status
  bar's `Ln, Col` must name the focused editor's primary caret (Col visible: a tab
  counts as its width), the find widget's count of a plain query must be its
  occurrences in the buffer, the focused group's active tab must carry the dirty
  mark exactly when its buffer is unsaved and be named after its file, every
  group's visible tabs must be that group's tabs (title and dirty mark, from the
  `editor` query) with its active one highlighted, each terminal must have a panel
  tab naming it (its shell or the title its program set) with the active one
  highlighted, the indent and language segments must name the buffer's own, and the
  window title (`● file — project — microide`) must start with the focused group's
  active tab, dirty-marked exactly when it is -- on X11 `xdotool getwindowname` must
  read the same string, so the taskbar's name is checked too. A disagreement is read again over
  the next frames before it is reported (the labels are derived at frame prep).
- **Scenario expectations**, stated against the `ui` query (`--query ui`: every
  on-screen element by name with its rect, plus focus, modal, sidebar, overlay, menu
  and panel state; see `dev-docs/control/control-channel.md`) — never against pixels.

### Clicks reach what they aim at

The redraw verifier checks what is painted; it cannot see a press that went to the
wrong surface. A menu row drawn over the sidebar's view buttons used to switch the
sidebar view instead of running (the view buttons were hit-tested before the open
menu), and every frame stayed correct. Two checks cover that class:

- `menus` asserts that hovering a row highlights that row (`active` on its element):
  the hit test and the painted rows agree.
- `menu-clicks-*` click every enabled row of every menu, and the sidebar's views
  menu, in each sidebar view and in four layouts (default; the project strip shown,
  which moves the sidebar's controls under different rows; the compact layout;
  ui.scale 1.5 with no status bar and file icons -- `MENU_CLICK_LAYOUTS`, every
  layout setting every key it uses), and asserts the
  `ui` receipt (`menu.lastRun`, `menu.rowsRun`) names the row clicked and the menu
  closed. It runs the app with `MICROIDE_QA_MENU_DRY_RUN=1` (`SCENARIO_ENV` in
  `scenarios.py`), so rows record their run without quitting or opening pickers.

A new popup surface (a context menu, a picker) gets the same treatment: a receipt
in `ui` for what a click ran, and a scenario that clicks every row in more than one
layout. Hovering alone does not find a press routed elsewhere.

## What each oracle cannot see

A green run says only what its oracles can see. Each one, with its blind spots
as of 2026-11-20 -- keep this list current when an oracle changes, and read it
before trusting a clean cell. "Closed" names the change that removed a gap.

- **Data, clean buffers** (`DataOracle.check_clean`, every 20 steps and at the
  end). Sees every file buffer the `documents` query lists: an editor tab's, a
  diff's editable side (closed: 7474f6ef0 -- a diff-only file was invisible, and
  soak 3fe0951ba184 hid behind it), a merge result only while it holds typed
  text. Cannot see: the projects not in front (their buffers are stale by
  design until reactivated); a buffer with mixed line endings or read-only; a
  tab whose content has not loaded; an untitled buffer (no file); a mismatch
  that heals within 20 steps; a merge result's clean text (it need not be its
  file's).
- **Data, kill -9** (`kill9_and_check`). Sees every dirty buffer of every
  project, as `documents` lists them -- now including a diff's editable side
  and a typed merge result (closed: 7474f6ef0, 5dba7dd08; their staging,
  52e960935, 88b15f93f) -- and the clean files that changed across the kill.
  Cannot see: what else the session should bring back (the tab set, splits,
  carets, folds, scroll, terminals, a clean tab lost); a buffer over the 64 MiB
  snapshot budget (dropped by design); a kill with no wait for the crash-safety
  flush checks integrity only.
- **Undo algebra** (`UndoAlgebra`, every 40 steps). k undos then k redos are the
  identity on the focused buffer, k <= 4: an editor buffer, a diff's editable
  side or a merge result (closed: the diff and merge kinds, 00dafa161). Cannot
  see: a buffer not in front; a history deeper than four steps; a redo stack an
  unrelated action dropped; undo of a non-text change (folds, carets alone).
- **Workspace invariants** (`InvariantOracle`, every 5 steps, deep every 20).
  Exactly the rules ControlInvariantsQuery checks; anything else -- terminal
  state, overlays, the git sidebar's model -- is outside it.
- **Structural diff** (`StructuralDiffOracle`, every 5 steps while a diff is in
  front). The front compare tab's refinement only; not a background diff, not a
  merge's panes, not rows the query cut.
- **Language-server and debug-adapter requests end** (`RequestsSettle`, after a
  quarter of the `tooling` profile's `qa-chaos-lsp` and `qa-chaos-dap` actions).
  The `status` query's `lspRequestsInFlight` or `dapRequestsInFlight` back at
  zero within the chaos server's latest reply plus 8 s. Cannot see: a request
  lost while clangd's or gdb's own are slow (they share the counts); an answer
  applied to the wrong request.
- **Redraw verifier** (in the app). A partial frame against a full render of the
  SAME prepared state: a full render that is itself wrong, or a label derived
  from stale state, passes it (the chrome checks above cover the labels); a state
  change that requests no frame at all compares nothing. Scale and GPU paths
  differ: a cell's scale is what it checked.
- **Latency** (`Liveness`). Every control answer within 2.5 s. Typed and clicked
  input is not timed itself, but the next query waits behind it on the main
  thread, so a slow keystroke shows as that query's answer. Cannot see: work
  posted off the main thread (a slow background read stalls nothing it times); a
  starved main thread (counted, not filed); anything under rr.
- **Idle** (`IdleOracle`, every 150 steps). The MAIN thread's wakes over a quiet
  second. Cannot see: a helper thread spinning (open gap: per-thread CPU over the
  same second would see it); anything under rr.
- **Resources** (`ResourceOracle`, every 50 steps). Growth past generous budgets
  of fds, threads, children and RSS: a slow leak inside a run's budget passes.
- **Scaling** (`scaling.py`, the `scaling` profile). Only its probes, on the
  default build: an operation it does not list can still be quadratic.

## The monkey

`monkey.py` (safety-plan W1). Each step draws an action from a weighted **source**
-- `element` (every click kind on a named element), `text` (clicks and drags in the
editor's text: column select, word/line select, text drag and drop), `chord` (the
app's keybindings and navigation keys), `command` (the live catalogue with hostile
arguments), `type` (words, Unicode, tabs; long text through the paste path),
`burst` (key repeat, or several actions with no settle: input faster than frames),
`drag`, `wheel` (with Ctrl and Shift), `point`, `setting` (`set-setting` over the
live catalogue: ui.scale, theme, wrap...), `window` (resize within the window's size
hints, focus loss), `terminal` (floods, alternate screen, titles, a pager, Ctrl+C;
bells and OSC 9/777 notifications, some printed after the focus left for another
application; an image-only clipboard pasted in),
`file` (open or drop the odd files seeded under `qa-weird/`: CRLF, mixed endings,
Latin-1, a BOM, binary, a 300 KB line, Unicode names, symlink loops), `external`
(rewrites, renames, deletes, chmods, symlinks, git commit/switch/stash/a
conflicting merge, working trees added, locked and deleted beside the project,
a 50 MB file, empty folders, a submodule added, moved, dirtied, deinitialized and
brought back, a 3000-commit history, a committed tree of 20,000 files under `qa-wide/`
(a hundred fixtures wide; wider would run the shared `/tmp` tmpfs out of inodes) --
recorded, so a replay redoes them; one change in twelve is made between
`review-checkpoint-mark` and `review-checkpoint`), `project` (a second project,
a clone beside the run's own -- in a `remote` run a local clone of the host's
repository: opened, switched to and from with
`project-next`/`project-prev`, and closed while another stays open -- never the
run's own) and `kill9`. A **profile**
sets the weights: `default`, `editing`, `layout`, `world`, `terminal`, `settings`,
`diff` (diffs typed into on the editable side, and killed there), `scaling` (the scaling oracle alone), `tooling` (clangd, gdb, the `qa-tests` test provider and the `qa-chaos-lsp`
server and `qa-chaos-dap` adapter through their plugins), `remote`, `crash` (a dozen kills a run), `plugins` (the bundled
data-only plugins: their commands, surfaces and reloads), and the former command
fuzzer's `commands` and `editor`. The chord source presses two-stroke bindings
(`Ctrl+K Ctrl+O`) as two strokes.

**Two fixtures the sources draw from.** The terminal source types the lines of
`TERMINAL_SCREEN` at the shell: what a full-screen program does and no prompt
does (scroll margins, insert and delete, tab stops, the caret's shape, the
pointer's shape, both palettes), and the kitty keyboard protocol as such a
program uses it -- flags pushed, asked for with the answer read, set, added to
and taken from, popped once more than were pushed, and twenty pushes against
the stack's depth -- so the keys the run types next are encoded under those
flags. The reading view's file (`MARKDOWN_BLOCKS`, seeded with the pictures of
`seed_markdown_images`) names five pictures that `png_bytes` writes: two that
draw (one wider than any pane, in a subfolder), one cut short in its pixels,
one that is a header and nothing else, and one whose header claims 70000 x
70000. The decoder must draw the first two and show the others as broken
without a texture of the claimed size; the standing oracles judge it (memory,
stall, crash, stale paint).

**Five sources that work a surface the random draws only brush.** Each exists
because a coverage build showed the surface's code entered but its branches
never taken: the right keys in the right state are a sequence, and independent
draws do not make it. `merge` (profile `diff`) writes the four files of a
three-way merge (`merge_set`: two to five conflicts, one a delete against a
change, rows to scroll and a line wider than a pane), opens them with `merge`,
and then plays one row of `MERGE_STEPS` a step while the merge is in front --
the conflict keys (Alt+[ ] i c b m 1 2 r o), the merge commands, typing in the
result, Mark Resolved with conflicts open and with none. `find` (profile
`editing`) opens the find widget on a source file with a needle the file holds
(`FIND_NEEDLES`, among them patterns that match the empty string), then
toggles, walks the matches, selects them all (Alt+Enter) and presses the
widget's own buttons, Replace All among them. `complete` types a line into the
command palette up to a point (`PALETTE_PREFIXES`: every argument kind the
palette completes, with a prefix, with none, with one nothing starts with) and
presses Tab one to three times. `drag` takes a scrollbar's thumb (any element
of kind `scrollbar` with a thumb) and lets it go along its track or past
either end. And the scripted language server of `qa-lsp` answers call
hierarchy, which the `plugin` and `tooling` sources now ask for
(`call-hierarchy incoming|outgoing`). None has an oracle of its own: the
standing ones judge what they reach.

**Kills at a named boundary.** Half of the `kill9` source's kills are the app's
own: after the crash-safety flush has staged everything, the oracle picks a
durable-write boundary the app has passed (the `crash-points` query: by site and
by file -- a record, its `.bak`, its staging temporary), arms `kill:<site>@<file>#1`,
and does what makes the app pass it (an edit, a save, a file opened, a project
switched). The app dies there; what it restores must be each buffer as staged or
as the edit left it. The row records the rule (`{"kill9": true, "point": ...}`),
so a replay dies at the same boundary -- which a signal from outside never did.

**The `remote` profile** edits a remote project: the run gets a loopback ssh host
of its own (`remote_host.py`: an sshd on a free port, state under a short
`/tmp/mqa-ssh-*`, sharing only the unpacked openssh-server with `local-sshd.sh`,
so a qa-remote lane's restart never cuts it), the fixture copied there and
opened with `remote-open`; the editor works on the mirror while the `external`
source changes the host's directory, and the `remote` source cuts the link,
kills the host's server (both recorded, so a replay does too), runs the
remote commands (File History among them: the host's rewrites are its
versions), leaves the window for another application (which uploads the open
files) or plays a second machine: `LoopbackHost.leave_session` puts another
client's open files -- valid, missing, unportable, too many, garbage,
oversized -- in the server's store and the editor connects again to be
offered them. The convergence oracle (`RemoteConvergence`) waits for the
project to settle (the wait restarts while the files owed keep falling: a wide
tree's first fetch is minutes on a slow build) and compares the mirror with the host's content set as the
sync defines it (tracked plus untracked-not-ignored, read through symlinks),
every 60 steps and at the end; a replay header's `"remote": true` sets the host
up again. The app installs the `microide-server` beside its binary
(`$MICROIDE_SERVER_BINARY` overrides). A host whose driver died is stopped by
the next one to start.

Two of its faults have a verdict of their own, beside what the convergence
oracle says after them. **The host stops answering** (`HostStall`, the fault
`stall`): the host's end of the session is stopped where it stands (SIGSTOP),
so nothing is closed and only the app's heartbeat can tell; the project must
stop saying it is connected, or have a new session up, within the heartbeat's
limit and some room. **The host refuses a save** (`PushRefused`,
`refuse:<file>`): the file is made read-only in a directory that takes no new
file, a line is typed and saved in the editor; the user must be told which file
the host did not take (the notice and the project's `blocked` count), the typed
text must be in the mirror, the host's file must be what it was, and once the
host takes writes again the save must arrive (by itself, or at the latest by
the row's Retry) and no longer count as blocked. **A pull is cut inside a
file's transfer** (`PullCut`, `pullcut`): the host rewrites `qa-pull-cut.bin`
(24 MiB, every 64 KiB block naming the fault's number and its own), and once
the project owes the download the host's server is stopped where it stands
and killed; the mirror's file must be the old content or the new, whole, at
the cut and at every look after it -- never a part or a mix, which the
verdict locates by byte -- and the new content must arrive once the link is
back. **A conflict is settled by its rows** (`ConflictRows`,
`conflict:<local|remote|merge>:<file>`): while the two are apart the file is
rewritten on the host and typed into and saved in the editor; once they meet
the app must raise the conflict (a side taken silently is a data finding),
and the oracle then does what a person does in the Host Conflicts section -- ticks
the file's row and presses Keep Local, Take Remote or Merge. Both sides must
end with the chosen text and the conflict gone; Merge must open the merge and
take neither side before anything is resolved. **A host terminal's history
is paged back** (`HostHistory`, `history`): a program in a new host terminal
prints 1500 numbered lines, the app is killed once its session is written and
started again on its saved workspace (a connection
that only broke resumes where it was and has nothing to page; a terminal
attached afresh is given the last 500 rows), and the terminal is wheeled up
until its first line is there or nothing more
comes; it must then hold every line once, in order. **A mirror is removed**
(`MirrorRemoval`, `mirror:<plain|unsent>`): a second folder of the host is
opened and closed again and its mirror removed (`remote-remove-mirror`). The
mirror must go and the host's folder stay as it was; with a save the host never
got, the app must first refuse, say so and keep the text (its loss is a data
finding), and remove it only when asked again with `discard`. The conflict and
the history work by the pointer and the refused save types, so they are left
while a question, an overlay or a menu is in front, which would take the click
or the text. All are made on the
real host, not at fault points in the app, and all are recorded
(`{"external": "remote-fault", "target": "stall" | "refuse:<file>" | "pullcut" | "conflict:<way>:<file>" | "history" | "mirror:<how>" | "notesclient"}`).

**The outside world refuses** (`refusal`, in the `world` profile; recorded as
`{"external": "refusal", "target": "control-socket" | "commit-hook"}`). The
control socket's file is deleted under the running app (`ControlSocketGone`):
it must listen at the same path again within seconds. A commit made in the
Changes view meets a pre-commit hook that refuses it (`RefusedCommit`): a
notice must say so, no commit may exist, and what was staged stays staged. A
repository with a hook of its own is left alone.

**The notes hub** (`NotesConvergence`). The `remote` profile also links the
app's notes to its host (`notes.sync_host`), so the host is the notes hub. A
second client is scripted: `apply_to_notes_hub` creates, rewrites, appends to,
deletes, renames and files notes in the hub's folder as another machine's sync
would leave them (`{"external": "notes-hub", "target": <op>, "counter": n}`),
while the run makes and edits notes in the app and asks for a sync. Whenever
the project's trees are compared the notes are too. The check runs
`notes-sync` first: a note another program wrote into this machine's folder
travels when the Notes place's watch reports it or a sync is asked for
(openspec/specs/notes-sync), and the place need not be showing. Once the sync says
`synced` with nothing waiting, the hub's notes and this machine's must be the
same files -- an edit on both sides ends as a merge or a conflict copy on
both, never a change on one side only. A sync that stopped with a reason or
holds a problem row has asked the user and is not compared; one that never
settles is a finding. That client writes files and holds no session. **A
second machine** (`SecondNotesClient`, the remote fault `notesclient`) is a
second app with homes of its own, linked to the same hub: both get the same
three notes, both lose the hub, each appends to one, each rewrites another, one
deletes what the other edits, and both come back. The hub and both machines
must end with the same files, and every text written on either must be in one
of them (merged, or in a conflict copy; an edit beats a delete) -- a text in
none is a data finding.

**What the app says of itself** (`SelfAccount`, at the end of every run). The
`surface` query is the inventory coverage is measured against, and the `memory`
query what the leak oracle subtracts before it calls the rest a leak; neither
was asked by an ordinary run. The focus, sidebar view, panel content, overlay
mode and tab kinds the app shows must be in the inventory, and every command
one of its menu rows names; the memory account's totals must be the sum
of its rows, a buffer's text and history counted once however many views show
it.

**A cold start from a control spec** (`ColdStartSpec`, the `coldstart` source of
the `crash` profile). With nothing unsaved the app is quit and started with
`--control --control-spec <file>` on a spec drawn for the step: settings (one
the app does not have), files to open, breakpoints with a condition, a hit
condition, a log message or disabled, function breakpoints, commands (one
unknown). The start must answer every entry on its output, `ok` or not with a
reason; a setting it has holds the value asked and one it has not is refused;
every breakpoint is set as asked; every file is a tab; and the next plain
start has the settings from before. The row holds the spec
(`{"external": "cold-start", "target": "<the spec>"}`).

**A reminder's time, come without waiting** (`ReminderClock`). A `notes-remind`
the run sets is followed by the `note-clock` query moving the reminders' clock
to the earliest pending one: every reminder due by then must have rung (unseen,
its next time none or later, a notice naming the note) and none due later may
have. Recorded as `{"external": "note-clock"}`.

**What the run never chooses.** Quit, the native dialogs, the window's own
buttons -- and a row of the worktree pick that is another
working tree (`WORKTREE_PREFIX`): choosing it opens that tree as the project
and the run leaves its scratch copy, as `project-open` would. The pointer is
kept off those rows (`FORBIDDEN_LABELS`) and a key that would choose one closes
the pick first (`_activation_chooses_forbidden`); scenario `git-worktree-switch`
opens one.

**Steering.** A coarse state signature per step (focus, overlay, sidebar, panel,
menu, modal, split count, tab kind, wrap, selection: `monkey_model.py`) feeds a
coverage model. Within a source, an action already tried in the current state is
drawn less often; a source whose actions keep reaching unseen states or transitions
is drawn more; with a menu open, its rows are pressed. `--coverage FILE` loads and
merges the model across runs (locked: several jobs finish at once); `--corpus DIR`
keeps the action prefix that first reached each state, and a run may start by
replaying one (rarest states first, `--corpus-probability`).

**Oracles** on top of the App's: `monkey_oracles.py` -- every clean document's file
holds exactly the bytes a save would write (the `documents` query's SHA-256),
every 20 steps and at the end -- a document being an editor tab's buffer or a
diff's editable side; around a kill -9, every dirty buffer comes back
with its content (after the crash-safety flush's quiet period) and no clean file
changed; sampled undo^k redo^k is the identity; fd, thread, child and RSS growth
within budgets; every control answer within 2.5 s (x the slow factor) -- unless
the app's main thread spent the time waiting for a CPU (/proc's schedstat around
the request: a starved machine is counted, not filed; what is filed says whether
the thread was computing or blocked and carries the stall watchdog's stack); no
save temporary of the live process left behind; and the app's own structural
rules every five steps (the `invariants` query: groups against the split tree,
a payload for each tab's kind, one Untitled number per buffer, carets inside
their buffers, and every twentieth step the focused editor's layout tables
against a fresh build).

**A state record damaged at the next start** (`StateLoadFault`, the `statefault`
source of the `crash` profile). With nothing unsaved, the app is quit as a
person quits it and, while it is down, one of the records its next start reads
(the recents, the launched project's session or its settings) is left with its
first bytes overwritten, cut in half, or unreadable. The start owes the user
what `PersistenceService` promises: it starts and names the record; damage it
could tell is set aside and the file the notice names holds the damaged bytes;
a record it could not read is byte for byte what it was after the session's
quit, and once it can be read again the next start has nothing to say. The
fault is real (the file, not a compiled-in fault point) and recorded
(`{"external": "state-fault", "target": "<kind>:<record>"}`), so a replay
damages the same record the same way; the summary's `state_faults` counts
each kind, and `no record` when the run had not written one to damage.
The start over an unreadable session may come up with unsaved text all the
same: the reader falls back to the record's previous version (`.bak`), which
can hold a buffer that was saved since, and a session that is not written
cannot keep it, so that quit asks. The oracle answers Discard (`asked before
the quit` in the summary). Its restarts are not recorded beside its row: a
replay redoes them by itself.

**Scaling** (`scaling.py`, the `scaling` profile: `run.py monkey --profile scaling
--steps 8`): each step times one operation -- typing and Backspace at a caret per
line, an edit in a long file, a sort, a search with a match per line, an open
beside many tabs, a diff of two long files -- at a size N and at 2N, from the
command to the app's next idle point, the fastest of two each. It files a
`scaling` finding when t(2N) is at least 3x t(N) and at least 0.3 s (x the slow
factor), confirmed on a second pair: a cost that grows faster than its input,
found before the input is large enough to hit the latency budget (a Backspace at
16,000 carets took 15 s before f1c8498ed, and only the 2.5 s budget saw it). Every
probe's two timings are printed (`scaling: <probe> N: t, 2N: t`), so a run's log
holds the curves. A probe whose setup is refused is skipped: this oracle measures
time, the others own correctness.

**Flows** (the `flows` profile: `run.py monkey --profile flows --seed N --steps
20`): each step is one whole scenario of the suite on a fresh app, drawn by the
seed without repeats, with the scenario's own expectations as its oracle beside
the ones every launch has (the redraw verifier, the log, a crash). It is the
soak's `flows` job, and one of the profiles its coverage job draws: the
scenarios compose sequences no random walk does (a cold start from a
`--control-spec`, a debug session stepped through, a note's reminder), and the
soak plays them under its sanitizer, recorded and coverage builds. A seed
leaves the summary a monkey seed leaves, a finding's `replay.json` names its
`scenario`, and a replay of such a record plays the scenario again
(`run.replay_scenario`); the minimiser keeps it whole. `--profile remote-flows`
does the same with the groups of the remote suite (`remote.FLOW_GROUPS`: all but
the ones that hold CPU and memory budgets), each on a loopback host with a clone
of the repository.

**Findings** are recorded and the run goes on (`--stop-at-first` for the old
behaviour); a crash relaunches on the same profile, which exercises session
restore. They are deduplicated per run by signature (`findings.py`: the kind, the
message with numbers, rects, paths and digests masked, the surface under a stale
box, a crash's top frames) and listed in `seed-N/findings.json` with the run's
coverage numbers. `--max-findings`, `--time-budget`, `--size`, `--set ID=VALUE`
and `--no-weird` shape a run; `MQA_UI_SCALE` sets ui.scale for every app.

The soak runner (`tools/soak/soak.py`) runs this continuously on the dev PC over a
matrix of builds, profiles, sizes and scales, keeps a ledger of findings by
signature, measures each new one's reproduction rate, minimizes the deterministic
ones (`tools/soak/minimize.py`, parallel ddmin over the replay) and writes a
`FINDING.md` per finding for the fixing agent (`tools/soak/AGENT.md`).
`tools/soak/surface.py` reports which of the app's own inventory (the `surface`
query) nothing has reached.

**A replay follows the run, or says where it stopped.** The run stamps the state
after each step on its last action (`"s"`), and `run.py replay` compares its own
at the same points: `path: followed the run through all 412 recorded states`, or
the first action after which the replay was somewhere else. A record carries the
project root its command lines name files under (`"root"`), and a replay sends
them naming its own fixture's.

## Reading a finding directory

```
finding-03-sidebar--click-status-indent/
  findings.txt                 what fired (the QA-STALE line, the report, the expectation)
  trace.txt                    the app's log since the previous action: one
                               `microide redraw frame: frame=N reason=... clips=...` line
                               per frame (MICROIDE_TRACE_REDRAW_VERBOSE), per-clip menu
                               lines, and the QA-STALE lines
  frame-N-retained.png         the verifier's images of stale frame N: what the window
  frame-N-reference.png        showed, and what a full render of the same frame paints
  after-action-NNNN.png        the window after each of the last three actions
  now.png                      the window when the finding was recorded
  log-tail.txt                 the app log's last 64 KB (a crash's sanitizer report)
  stall-threads.txt            every thread's state, when the app stopped answering, with
                               whose time it was and the app's own stall reports
  crash-stack.txt              a crash: the crashing thread's stack, as the app printed it
                               (platform/CrashDiagnostics.h), resolved with addr2line
  state.json                   the app's answers to its state queries at the finding
  latency.txt, invariants.json what a latency or invariant finding rests on
  replay.json                  the actions up to here; `run.py replay` re-runs them on a
                               fresh fixture, file churn included (`churn` rows)
```

Read `findings.txt`, find the frame in `trace.txt` (its reason and clips say which
damage produced it), then diff the two `frame-N-*.png` images — the difference is
the bug. A finding that does not replay still has its frames.

## Turning a finding into a fix

The harness finds; the unit suite pins. Reproduce the finding in-process first —
`tests/support/RetainedRedraw.h` has `DispatchEvents` (events folded as the app loop
folds them) and `PaintAndDiffWithFullRepaint` (retained paint vs a full repaint on
the same canvas) — make it fail, fix, and land the test with the fix. A finding you
do not fix goes into `dev-docs/project/known-tech-debt.md` with its replay file or
scenario name.

## Adding a scenario

A scenario is a function `f(app)` in a module's `FLOWS` dict (a new module goes
into `scenarios.FLOW_MODULES`). Drive by name (`app.click_named("menu:Edit")`,
`app.hover_named(...)`, `app.click_text(line, col)`, `app.key("ctrl+shift+f")`,
`app.send("open", "src/main.cpp")`; `flows_common.open_file` opens and waits),
run the oracles after each action (`flows_common.step` or `app.check(label)`), and
state expectations with `app.expect(...)`, `app.wait_until(...)` and
`flows_common.expect_text(...)` against what the app reports -- never `sleep` for a
state the app reports, and say in the expectation what VS Code does when the two
could differ. Before writing a fix for a finding, check the expectation: about a
third of first-run findings in the 2026-10-16 pass were the flow's own
assumptions (a column off by one, a key a focused terminal owns).

## Files

| file | what |
|------|------|
| `microide_qa.py` | `App`: lifecycle, input, control channel, `ui` locators, oracles, evidence, replay |
| `xtest.py` | in-process XTEST input (pointer, keys, focus) on the run's Xvfb |
| `scenarios.py` | the chrome scenarios and the registry (`FLOW_MODULES` merged into `SCENARIOS`, `SCENARIO_ENV`, `SCENARIO_PLUGINS`) |
| `flows_common.py` | open/write/read helpers, `expect_text`, `step`, `dismiss`, `indent_unit`, the shared readers (`git`, `titles`, `tree_rows`, `terminal_tabs`, `active_root`, `messages`) |
| `flows_*.py` | the flows, one module per group (`scenarios.FLOW_MODULES`) |
| `plugins/` | QA-only plugins a scenario seeds (`qa-snippets`) |
| `fakebin/` | stand-in programs a scenario puts first on the app's PATH (`zenity`, for the native dialogs) |
| `desktopbin/` | stand-ins first on EVERY app's PATH, for the programs that would reach the desktop of whoever runs the suite: `notify-send` and `xdg-open`, each recording its arguments under the app's runtime directory |
| `monkey.py` | the monkey: sources, profiles, steering, the outside world, the run loop |
| `monkey_model.py` | state signatures, the coverage model and the prefix corpus |
| `monkey_oracles.py` | the data-loss, undo, leak, liveness, structural-diff, idle and remote-convergence oracles |
| `remote_host.py` | a loopback ssh host of a monkey run's own (the `remote` profile), its faults, the content-set comparison and another machine's open files left on it |
| `findings.py` | finding signatures (shared with tools/soak) |
| `stress/` | the SDL lost-wake probe and its lane driver (`wake_race.py`) |
| `invariants.py` | the editor-invariants sweep (formerly `tools/sweep-editor-invariants.py`) |
| `run.py` | the CLI |
| `remote.py`, `agents.py` | the remote-project scenarios against a real ssh host (on demand) |
| `remote-parts.sh` | the lane: `remote.py` in parts side by side, each on a loopback host of its own |
| `local-sshd.sh`, `slow-link.py` | a loopback sshd as the current user for `remote.py`, and its `qa-slow` alias: the same host behind a 60 ms each-way link (`MQA_SLOW_LINK_DELAY_MS`) |
| `weston.sh` | unpacks weston for the Wayland backend |
| `theme-gallery.py`, `plugins/qa-gallery/` | every colour theme over a fixed set of scenes, as contact sheets (on demand; `dev-docs/design/themes.md` § The gallery) |
