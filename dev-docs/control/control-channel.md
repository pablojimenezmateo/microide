# Control channel

The control channel lets an external tool (typically an LLM) drive a running
microide instance, and lets a fresh launch open straight into a ready-to-debug
state. It is the headless counterpart to the command palette: everything routes
through the same command chokepoint, so the channel adds transport + a small
vocabulary, not a parallel control path.

## Entry points

- **Headless `--control`** — `microide --control` force-starts the channel
  (bypassing the `control.enabled` gate) *and* mirrors every response, event, and
  cold-start `applied` line to **stdout as JSONL** (`WorkspaceShell::
  ForceStartControlChannel` → `ControlChannelService::SetStdoutMirror`). This is
  the entry point for an LLM/agent: it can drive the instance and observe results
  from one stdout stream, with or without ever opening the socket. The real window
  stays running and fully interactive. Because `--control` owns the channel
  lifecycle for the whole run, a live settings change (e.g. a spec's `set-setting
  debug.enabled true`) never tears the socket down — `MaybeStartControlChannel`
  early-returns when the channel is forced, so the advertised socket persists.
- **Forced, socket only: `--control=socket`** — force-starts the channel the same
  way without the stdout mirror, for a driver that talks to the socket alone and
  reads the app's log from stdout. The QA driver launches the app this way: its
  channel is then not `control.enabled`'s to stop, whatever a run does in the
  Settings view (soak e02c374fd3ee, where a run switched the setting off and cut
  its own line).
- **Live channel** — a per-instance AF_UNIX socket. Gated on the
  `control.enabled` setting (off by default); toggling it on starts the listener
  immediately (no restart), because the SDL wake event is always registered and
  only the listener is gated (`WorkspaceShell::MaybeStartControlChannel`). It can
  also be started transiently with `microide --set control.enabled true` (the
  override is never persisted — see below).
- **Cold-start spec** — `microide --control-spec <file.json>` opens a project
  with breakpoints already set (and optionally settings applied, files revealed, a
  session started) before the window is interactive. The spec's `project` field
  selects the project (and wins over a restored session); the spec is translated
  to command lines and applied via `WorkspaceShell::ApplyControlSpec`, which emits
  one `{"applied":...}` JSONL line per entry.

## Deterministic settings (`set-setting`, `--set`, spec `settings`)

- `set-setting <id> <value>` is a normal command (palette / socket / spec): it
  routes through the `SetSettingValue` chokepoint and **persists** like the
  Settings tab. Unknown id / invalid value rejects with `ok:false`.
  **Use `--set` instead for measurement work.** A persisted setting outlives the
  run that set it and quietly changes every launch after it — an A/B that left
  `project.files_exclude` set cost the next plain launch profile a whole extra
  tree walk, which is how TD-2026-08-17-255 was found, but only after the numbers
  had been confusing for a while.
- `--set <id> <value>` (repeatable) and the spec `settings` key apply the same
  values **transiently**: live this session but never written to the saved config.
  They live in the session layer of `SettingsStore`, above the user's and the
  project's stored values, which stay as they are and are what
  `SaveUserConfig`/`SaveConfigState` write; a durable change of the same setting
  ends its session value. So a headless drive can flip `control.enabled`/`debug.enabled` without clobbering
  the user's config. The debugger also auto-enables (transiently) when a spec
  carries breakpoints or a launch, removing the old ordering trap.

## Headless agent runbook

```bash
# Drive an instance and stream results as JSONL on stdout:
microide --control --control-spec /tmp/debug.spec.json
```

Spec (`/tmp/debug.spec.json`):

```json
{
  "project": "/path/to/project",
  "breakpoints": [{"file": "src/main.cpp", "line": 42}],
  "open": ["src/main.cpp"],
  "launch": "My Launch Config"
}
```

A breakpoint in the spec replaces a saved one on the same line or function, its
condition and its enabled state included.

The stdout JSONL stream, in order:

1. `{"event":"ready","pid":..,"socket":"..","project_root":".."}` — handshake.
2. one `{"applied":"<command>","ok":true|false,"error":".."}` per spec entry
   (settings, auto-enable, breakpoints, opens, launch, raw commands).
3. `{"event":"output",...}` / `{"event":"stopped",...}` /
   `{"event":"terminated",...}` as the session runs. Each stop emits the `stopped`
   event **twice** (see below).

### Driving a live instance headlessly

To exercise a long-lived `--control` instance (rather than a one-shot spec):

```bash
xvfb-run -a env SDL_AUDIODRIVER=dummy XDG_RUNTIME_DIR=/run/user/1000 \
  ./build/microide/microide <project> --control &
XDG_RUNTIME_DIR=/run/user/1000 ./build/microide/microide control-send <verb> [args]
```

Three gotchas, each of which cost real time:

- **It must run under `xvfb`.** With `SDL_VIDEODRIVER=dummy` alone (no X display)
  the app exits right after the sandbox-init log line. xvfb keeps the window alive.
  (This is the opposite of the perf harness, which wants the dummy driver — see
  `dev-docs/performance/perf-harness.md`.)
- **`XDG_RUNTIME_DIR` must be a SHORT path.** The control socket is
  `$XDG_RUNTIME_DIR/microide/<pid>.sock`, and AF_UNIX caps the path at 108 bytes.
  A long scratch path silently fails to bind — no socket, no error. Use the real
  `/run/user/<uid>`.
- **Kill by PID, never `pkill -f 'build/microide/microide'`** — that pattern
  matches the invoking shell's own command line. Use
  `ps -eo pid,args | awk '$2 ~ /\/microide\/microide$/ {print $1}'`.

Read an edit back with the `buffer` query (the text, carets, selection and folds of
the buffer the caret is in) or by driving `save` and reading the file from disk.
Watch for cross-command state: `add-cursor-all-matches`
leaves multiple carets that pollute later single-caret edits, and a buffer right
after `open` may not have settled — settle before asserting.

Discover names without reading plugin source with the one-shot client:
`microide control-send --query launch-configs` or `microide control-send --query
adapters` (see below).

## Architecture

```
client ──JSONL──▶ ControlSocketServer (platform, 1 I/O thread)
                     │ inbound queue + SDL wake          ▲ outbound / broadcast
                     ▼                                   │
                  ControlChannelService (main thread) ───┘
                     ├─ command → execute_command_line → CommandPromptCoordinator
                     ├─ query   → read WorkspaceContext → JSON
                     └─ debug hooks → broadcast stopped/terminated/output events
```

- `src/platform/ControlSocketServer.{h,cpp}` — single-threaded poll loop over the
  listen fd, a wake pipe, and every client fd. Inbound lines are queued for the
  main thread; replies/broadcasts are queued from the main thread and flushed by
  the I/O thread. Mirrors the DAP client's marshaling discipline: the background
  thread never touches host state.
- `src/workspace/control/ControlChannelService.{h,cpp}` — owns the server, drains inbound
  requests on the control SDL wake event (`ConsumeControlCallbacks`), dispatches
  commands through the `Operations.execute_command_line` seam, answers queries by
  reading `WorkspaceContext`, and broadcasts debug events (wired from the
  `DebugService` operations in `WorkspaceShellPlugins.cpp`). A command's reply
  comes after the file writes it started have landed (`ExecuteControlCommand`
  settles `FileWriteService`): a `save` or `save-all` answers once the file holds the
  buffer, and fails with the write's message if it did not land. Input commands
  (`key`, `type`) report that the input was delivered, whatever a save it started did. The app's own saves
  (keys, menus, autosave) write off the main thread and do not wait.
- `src/workspace/control/ControlProtocol.{h,cpp}` — request/response/event (de)serialize
  plus `ControlChannelHelpText()`, the single source of truth for the protocol
  text rendered by `microide control-help` and the man page.
- `src/workspace/control/ControlSpec.{h,cpp}` — parse the cold-start spec (incl. the
  `settings` key) and translate it to command lines (`QuoteCommandArg` keeps
  arguments `ParseCommandLine`-safe).
- `src/workspace/shell/WorkspaceShellLsp.cpp` — thin shell forwarders, plus
  `ApplyControlSpec` (applies transient settings + auto-enable + emits `applied`
  lines), `ForceStartControlChannel`, and `ApplyStartupSettingOverrides`. The
  stdout sink (`emit_jsonl`) and `adapter_types` are wired in
  `WorkspaceShellPlugins.cpp`.

## Protocol

Newline-delimited JSON, one object per line.

| Direction | Shape |
|-----------|-------|
| request (command) | `{"id":1,"command":"breakpoint-set src/main.cpp 42"}` |
| request (query)   | `{"id":2,"query":"debug-state"}` |
| response (command)| `{"id":1,"ok":true,"feedback":"..."}` / `{"id":1,"ok":false,"error":"..."}` |
| response (query)  | `{"id":2,"ok":true,"result":{...}}` |
| event (stop began)| `{"event":"stopped","reason":"breakpoint","threadId":1,"framesPending":true}` |
| event (stop resolved)| `{"event":"stopped","file":"x.py","line":42,"reason":"breakpoint","threadId":1,"frames":[...],"framesPending":false}` |
| event (terminated)| `{"event":"terminated","sessionId":1}` (clean) / `{"event":"terminated","sessionId":1,"reason":"debug adapter exited unexpectedly"}` (crash/kill/launch-reject) |
| event (dropped)   | `{"event":"eventsDropped","count":12}` -- events are best effort: a client whose unread output passes half its 8 MB buffer misses events (counted, then reported before the next one) instead of being disconnected; replies keep the whole buffer, and a client that does not read those is dropped |
| ready (stdout)    | `{"event":"ready","pid":..,"socket":"..","project_root":".."}` |
| applied (stdout)  | `{"applied":"breakpoint-set ..","ok":true}` |

A command line is read whole or refused with `ok:false`: at most 64 KiB and 4096
words, where a quoted text is one word.

Query verbs: `debug-state`, `breakpoints`, `function-breakpoints`,
`exception-filters`, `tabs`, `projects`, `status`, `launch-configs`, `adapters`,
`editor`, `commands`, `terminals`, `terminal-output`, `notifications`,
`keybindings`, `settings`, `ui`, `buffer`, `documents`, `output`, `action-counts`, `hit-test`,
`surface`, `persistence`, `compare`, `idle`, `crash-points`, `invariants`, `code-coverage`, `memory`, `note-clock`. `ControlQueryVerbs()` is the one list: the dispatcher refuses a verb
missing from it, and a test asks every listed verb.

**What the structure must hold (`invariants`).** `{ok, violations: [{rule, detail}],
checked: {groups, tabs, editors, deep}}`: the workspace's own rules, checked from
the inside (`ControlInvariantsQuery.h`) -- one split-tree leaf per editor group and
a focused group that exists (`groups`), an active tab that exists and a payload
for each tab's kind (`tabs`), one Untitled number per unsaved buffer (`untitled`),
one buffer per file however many tabs and editable compare sides show it (`buffers`),
every caret and anchor inside its buffer (`carets`), and with `{"deep": true}` the
focused editor's derived layout tables against a fresh build (`caches`), and every
terminal pane's cached OSC 7501 records well formed -- valid, in id order, under the
per-terminal cap (`agents`). Every
other oracle reads a symptom, often hundreds of actions after the state went
wrong; the QA monkey asks this every few steps, so a broken rule is found next to
the action that broke it. Read-only.

**Where a crash would split a write (`crash-points`).** `{installed, armed,
armedMatches, sites: [{site, passes, files: {<name>: n}}]}`: the durable-write
boundaries (`util::CrashPoint`) this process has passed, by site and by the file
each acted on -- a record, its `.bak` and its staging temporary counted apart.
`{"arm": "kill:<site>[@<file>][#<nth>]"}` makes the process SIGKILL itself at
the nth matching pass, and a site ending in `*` is every site that begins so (it logs `microide crash-point: killed at ...` first);
`delay=<ms>:` stalls there instead, a slow disk or a race's window held open
(`read.opening`, the start of an off-thread file read, is a site for that rule
alone: held there, a large file's tab stays the empty read-only stand-in);
`{"disarm": true}` clears the rule. Installed only when `MICROIDE_QA_CRASH_POINTS`
is set (`count`, or a rule to arm at startup), so production keeps the bare
crash point's one atomic load. The QA monkey's kill oracle picks from the
inventory and kills at the least-tried boundary: the same boundary again in a
replay, which a signal sent from outside never managed
(`util/CrashPointControl.h`).

**A coverage build's counters (`code-coverage`).** `{instrumented}`, and with
`{"flush": true}` also `{flushed}`: a clang source-coverage build writes its
counters from an exit handler the app never runs (it leaves through
`std::quick_exit`, and a QA kill is a SIGKILL), so the shutdown path, a kill at a
crash point and this query write them instead (`util/CoverageProfile.h`). The QA
driver asks before each kill -9 it sends; `tools/soak/codecov.py` merges the
profiles into what the soak executes of `src/`.

**What the process says when it dies or stalls** (`platform/CrashDiagnostics.h`,
on stderr with the rest of the log). A fatal signal (SIGSEGV, SIGABRT, SIGBUS,
SIGFPE, SIGILL) prints `microide crash: signal N (NAME) on thread ...; backtrace:`
and the crashing thread's return addresses, then dies of the signal as it would
have (a sanitizer build leaves this to the sanitizer). `addr2line -e microide`
resolves the `microide(+0x...)` frames; the QA driver does, and keys the crash
finding on the stack. With `MICROIDE_TRACE_STALL_MS=<n>` a watchdog thread
prints `microide stall: the main loop has not turned for N ms ...` with the main
thread's stack when one loop turn runs that long, and `microide stall: ended
after N ms` when it ends -- where the loop was while an answer was slow. Off
unless asked: the sampling signal interrupts a blocking system call.

**When the app is done (`idle`).** `{"query":"idle","args":{"wait":true}}` is
answered `{idle: true}` at the app's next idle point -- the main loop about to
block with no event queued and no redraw owed (`WorkspaceShell::CurrentIdleWaitState`
releases the waiters) -- rather than when it is read. A driver that sent input
waits on it instead of guessing from a quiet log; the QA driver's `settle_quiet`
does (a blinking caret still counts as idle). Without `wait` it answers at once,
`{idle: false}`: an app serving a query is busy serving it, and the connection's
earlier waits are withdrawn. While a wait is held over background work the app
looks for its idle point every 4 ms, so a driver that stops waiting withdraws it
(the QA driver's settle does): left open it kept an app with a long search awake,
and the idle check counted those looks (soak a64655101a5a). Its own background
work holds the answer back until its results are applied: git gathers, file reads
and writes, compare builds, save formatters, searches and project background tasks,
and what waits out a debounce: a search as you type, a plugin's editor event.
A language server, a debug adapter's program and a timer that has not run out (a
hover delay, a fading toast) do not.
With `"verify": true` beside `wait`, the app first asks itself for a prepared
frame: nothing is repainted unless the frame derives damage, but with the redraw
verifier on (`MICROIDE_QA_VERIFY_REDRAW=1`) a frame that derives none still has
its retained scene compared with a full render. The QA driver sends it on every
settle, so a step that changed what is on screen without asking for a frame is
reported as `QA-STALE ... clips=none` rather than waiting for the next repaint
to cover it.

**Where a press lands (`hit-test`).** Args `{x, y}` in layout units; answers
`{region}`: `normal` (the app gets the press), `draggable` or `resize` (the title
bar's drag area and the window's resize edges: SDL hands the press to the window
manager and the app never sees it), or `outside` the window as it is now sized.
`tools/qa` asks before every press it sends through X, so it waits for the press's
button events only when the app will get them.

**Debug state.** `debug-state` reports the active session's lifecycle as
`session` (`none`, `initializing`, `configuring`, `running`, `stopped`,
`terminated`, `failed`) beside the stop it shows (`stopped`, `reason`,
`threadId`, `frames`, and `file`/`line` of the focused frame): a driver waits for
`running` before it pauses, which `stopped: false` alone cannot tell from no
session at all. `sessions` lists every live session as `{id, label, state,
active}`, in creation order.

**Settings.** `settings` lists every registered setting, built-in and
plugin-contributed, with its current value: `{id, label, description, type
(bool|int|float|string|enum), scope (user|project), plugin?, group, default,
value, enumValues?, enumLabels?, min?, max?, step?, suggestsFonts?}`. `value` is
the resolved value as `set-setting` would write it; a driver sweeping the
catalogue takes what to set from `type` (both booleans, every `enumValues` entry,
the ends of a numeric range). `enumLabels`, when present, is what the Settings row
and the picker show for each `enumValues` entry, in the same order (the theme
setting's display names, read from the theme files).

**Keybindings.** `keybindings` lists the resolved bindings in dispatch order:
`{id, chord, context, skipsTerminal, plugin, command}` (`command`: the command the
binding runs, as the `ui` action receipt names it), `chord` spelled as the menus show it
(`Ctrl+Shift+F`), `context` one of `global`, `editor`, `sidebar`, `terminal`. A
`global` binding is active everywhere but a focused terminal, and there too when
`skipsTerminal`.

**What is on screen (`ui`).** The locator surface for automation (`tools/qa`):
`{window:{width,height,scale,focused}, focus, textInput, composing, modal, sidebar:{visible,view,temporary,floating}, agents,
overlay:{visible,mode}, menu:{open,menu,activeItem,contextMenu,overflow,rowsRun,lastRun},
panel:{visible,content,maximized}, surfaces:{menuBar,projectTabStrip,tabStrip,
breadcrumb,editorSurface,sidebarRail,sidebar,rightPane,bottomPanel,statusBar}, elements:[...]}`.
`modal` names the surface that owns the keyboard and pointer (`prompt`,
`unsaved-prompt`) or is null; `about` is a `prompt` whose buttons are
`button:prompt/Copy version info` and `button:prompt/Close`. Settings is an editor tab, not a modal: it is
`tab:<group>/Settings`, the `editor` and `tabs` queries give it kind `settings`, and
its controls are listed only while it is the active tab of its group. Keyboard Shortcuts
is one too (`keyboard-shortcuts` opens or focuses it, kind `shortcuts`): its filter is
`field:shortcuts/filter`, each binding shown is `row:shortcut/<label>/<chord>` with its
when-context as `label`, and its list's scrollbar is `scrollbar:shortcuts`; while it has
focus `textInput` is `shortcuts-query`. `textInput` names where typed text goes, and
`composing` says whether an input method's composition is in flight there. `agents` lists
every terminal pane, in every project tab, that holds OSC 7501 program status records:
`{serial, project, terminal, pane, remote, needsYou, records:[{id, state, seen, needsYou}]}`
(`serial` is what `agents-focus <serial>` takes; `project` indexes the `projects` query).
Each element is `{name, kind, rect:[x,y,w,h], label?, enabled?, active?,
selected?}` in layout units -- the coordinates the app's mouse paths test, which are window coordinates only at `ui.scale` 1 on a 1x display. `window.scale` is `[x, y]` window coordinates per layout unit (ui.scale and the display's pixel density): a driver multiplies a rect, or any geometry field below, by it before pointing (tools/qa's App does it in one place). `sidebar.emptyText` is what a plugin's, the outline's or a host view says instead of rows: why it has none, or the error its provider ended in. `sidebar.floating` is true while the Compact panel lies open over the editor column. `sidebar.floatingRect` is then the panel it lies in, the sidebar with the agents dock below it: the rect a covered control is left out by. An element is listed only where a click on it reaches it: in Compact mode, a tab, panel, editor or debug toolbar control under the open floating sidebar panel is left out until the panel closes. Names, by kind:

| name | element |
|------|---------|
| `menu:<label>` | a menu-bar item (`menu:Edit`) |
| `menu-item:<menu>/<label>` | a row of the open menu (`menu-item:Edit/Undo`), tree context menu (`menu-item:context/...`) or overflow popup (`menu-item:more/...`); separators are not elements |
| `project-tab:<title>` | a project tab |
| `tab:<group>/<title>` | an editor tab of split group `<group>` (0-based); `dirty` (true, absent otherwise) while its document is unsaved -- the title never carries a mark |
| `sidebar-view:<view id>` | a place or plugin view on the sidebar rail (`tree`, `search`, `git`, `outline`, `problems`, `tests`, `notes`, then plugin views), its label (`Files`, `Changes`, a plugin view's title) as `label`; a view that does not fit is in `button:sidebar/more`. `sidebar-view:notes` has `detail` `badge <n>` while `n` note reminders rang unseen |
| `button:dock/line` | the live dock's line (its folded text as `label`, `active` while expanded); a click toggles it. `row:dock/<label>` is an expanded dock's roster row |
| `row:<view id>/<label>` | a visible sidebar row (`row:tree/src`; `#<index>` when a row has no label). In the Notes place (`sidebar-show notes`) a row is named by its path relative to the notes folder, so one name in two folders stays two elements: `row:notes/Work` and `row:notes/Work/Clients` are folders, `row:notes/Work/Clients/acme` a note, `row:notes/plan` a note at the root. An empty folder's line is named under its folder, `row:notes/Empty/No notes yet.` (`row:notes/No notes yet.` when the whole folder is empty); a click on it starts a New Note there. A note's `label` is its name and, after two spaces, its row's detail (a reminder's due time); its `detail` is `mark reminder` (the clock of a pending reminder) or `mark attention` (the dot of one that rang unseen) |
| `panel-tab:<title>` | a bottom-panel tab; its `detail` says what it shows: `terminal`, `output` (an output channel, a debug session's console among them) or `plugin` (a plugin's surface, LSP References) |
| `status:<segment>` | a status-bar segment that shows (`remote`, `branch`, `worktrees`, `startup-mode`, `language`, `indent`, `encoding`, `line-ending`, `message`, `line-column`, `problems`, `lsp`; a hidden segment is absent, and indent, encoding and line ending show only when not the default), `enabled` when a click does something, and `menu` naming the menu a click opens in place of a command (`remote` opens `Remote`, anchored at the segment); `status:plugin/<plugin>/<item>` is a plugin status item (drawn in the breadcrumb row), its text as `label`, `enabled` when a click runs a command; `status:activity/lsp-activity` is the host's in-flight LSP request item in the same row |
| `button:<surface>/<label>` | `window/{minimize,maximize,close}`, `close-tab/<group>/<title>`, `sidebar/{more,settings}`, `toolbar/<command>` (a panel header's glyph button, named by the command it runs: `toolbar/tree-collapse-all` on Files, `toolbar/git-sync` on Changes, or by its label when its action has no command), `toolbar/more` (its ⋯, which opens the header's other commands as a menu; in the Notes place it is the +, with New Note and New Folder; its `label` is its tooltip) and `toolbar/sidebar-back` (the ‹ that leads a panel detail such as the Host list), `panel/{new-terminal,maximize}`, `tabs/<group>/more`, `project-tabs/more` and `panel-tabs/more` (a strip's one hidden-tabs button, listed while tabs are out of view, the hidden count as `label`; a click opens their list, `menu-item:Hidden Tabs/<title>` or `menu-item:Hidden Projects/<title>`, and a row activates that tab), `banner/<label>`, `banner/dismiss`, `notification/<label>`; in a merge tab `merge/{prev,next,open,save,Unresolved,Toggle Base,Mark Resolved}` and, per visible conflict `i`, `merge/<i>/accept-incoming`, `merge/<i>/accept-current`, `merge/<i>/result-{base,incoming,current,both}` (hover one to show it, as a person does) |
| `link:welcome/<label>` | a START link of the welcome page (its key chord as `label`) or a RECENT row (by its name, its folder as `label`); a click runs it. A link takes the pointer cursor and has no hover paint, so it is not a hover target. `welcome` carries the page's painted `title` and `detail` (path · branch · host) and whether its `start` and `recent` headings show |
| `row:markdown/<group>/<index>`, `link:markdown/<group>/<text>` | a visible row of the reading view shown in split group `<group>`, `<index>` into the view's laid-out rows, its text as `label` (a list or task marker first, a table row's cells run together, an image row's alternative text). An image row has `detail` `image` and is `active` once its picture is drawn rather than its placeholder. Each link on screen is `link:markdown/<group>/<its text>`, its destination as `label`, `active` while hovered; a click on it opens it as a person's does |
| `divider:<which>` | `sidebar`, `panel`, `right-pane` resize handles; `editor/<n>` split dividers |
| `scrollbar:<surface>` | a scrollbar on screen, its track as `rect` plus its `thumb` rect and `vertical`/`horizontal` as `label`: `editor/<group>` (and `editor/<group>/h`), `sidebar`, `terminal/<pane>`, `panel` (Output, a plugin surface), `overlay`, `settings`, `settings/categories`, `shortcuts`, `compare` / `merge` (and `/h`), `debug` |
| `overlay-row:<label>` | a visible row of the open list overlay (file finder, command palette, project search, pickers, completion, code actions), by its painted primary text; `selected` marks the one Enter runs |
| `field:<surface>/<name>` | a text field, its text as `label`: `find/search`, `find/replace` (the in-file find widget), `prompt` (a prompt's input), `settings/filter`, `shortcuts/filter`, `search/{query,replace,include,exclude}` (the search view), `git/subject` (the Changes header's message field; `active` while the commit draft edits it), `git/body` (the open commit draft), `notes/filter` (the Notes place's filter); `active` marks the one being edited |
| `button:find/...` | the find widget's `previous`, `next`, `close`, `replace`, `replace-all`, `match-case`, `whole-word`, `regex` (`active` = toggle on) |
| `button:prompt/<label>` | a prompt's buttons (`Save`, `Don't Save`, `Cancel`; a confirm's two) |
| `button:search/...`, `button:git/...` | the search view's `mode`, `case`, `hidden`, `scope` toggles; the git view's `branch` (its chip, labelled with the branch and its behind/ahead counts), `commit` (the one Commit button: it opens the draft, then commits it) and the Changes section header's `stage-all` and `discard-all` glyphs (listed while the header is on screen; drawn only when it is hovered or a change in it is selected); `enabled` for Stage All, Discard All and Commit |
| `setting:<id>` | a Settings row (value in the view's scope as `label`, `on`/`off` for a checkbox), with `button:setting/<id>/{checkbox,decrement,increment,value,reset}` for its controls; `reset` only on a modified row. The header has `button:settings/scope/{User,Project}` (`active` on the chosen one) and `button:settings/modified-only` (`active` when on) |
| `settings-category:<label>` | a Settings category in the left rail, `label` is its name and its row count |
| `button:debug-toolbar/<id>` | the debug step toolbar (in the debug pane's header while the pane is open, floating over the focused editor pane while it is closed; not listed while it floats and the focused tab is not an editor -- a compare, a merge, Settings or Keyboard Shortcuts -- nor where the open floating sidebar panel covers it): `continue`, `step-over`, `step-into`, `step-out`, `reverse-continue`, `step-back`, `restart`, `stop` (tooltip as `label`; `enabled` false for a step while the program runs) |
| `notification:<index>` | a toast, by its index in the `notifications` query, its message as `label` (`active` = the keyboard is on it); a click dismisses it |
| `debug-section:<mode>` | the debug pane's stacked section headers, top to bottom: `callstack`, `variables`, `watch`, `breakpoints` (`active` = expanded; a click toggles it). The label is the section's name, and for `variables` the selected frame after ` · ` |
| `debug-row:<mode>/<index>` | a visible debug pane row, `<index>` into that mode's rows, with its painted text as `label` (`name = value : type` for variables and watches, `function  file:line` for frames); `selected` marks the focused frame or selected row |

`menu.lastRun` is the receipt for a menu row: the `<menu>/<label>` locator (the
`menu-item:` element's name without its kind) of the row a click or Enter last
ran, and `menu.rowsRun` counts the rows run since startup. A driver that clicks
`menu-item:File/Save` checks that `rowsRun` went up by one and `lastRun` is
`File/Save`: a press taken by a surface beneath the menu shows as no run, or as
another row's. With `MICROIDE_QA_MENU_DRY_RUN=1` at startup a row records its run
and closes the menu without running its action, so a sweep can click every row
(Quit and Close Project included); `tools/qa`'s `menu-clicks` scenario does.

Beyond the elements, `ui` carries state no element does. `windowTitle` is the
title the last prepared frame gave the window (`● file — project — microide`). While `notes.sync_host` is
set, `notesSync` is `{state: synced|syncing|offline|stopped, text, waiting, reason, problems: [{row, text}]}`: the Notes place's status line as
shown and the saves and tree changes not yet on the hub (`offline` with `waiting` 0 is a link that never got
through; `stopped` is a refusal or an error, and `text` says which). `reason` is the link's own reason, which
the `offline` line does not show: the session's last error, or the user's Stop Server. While the Settings tab
shows, `settings` is `{selected: <setting id> | null}`: the row a key steps, toggles or resets, named
even when it is scrolled out of view and so has no `setting:` element. With an overlay open,
`overlay` adds `query` (its text field, with the picker's mode prefix: `>sort`, `:12`), `count` (rows in the
list), `kind` for a quick pick (`launch-config`, `color-theme`, `document-symbol`, `workspace-symbol`,
`go-to-line`, `language-mode`, `recent-editor`, `command-choices`) and `selected`
(the row Enter runs); the code actions list adds `error`, why the last one could not be applied. With a prompt up, `prompt` is `{kind: unsaved|input|confirm,
title, message, detail?, input?, refusal?}`; `refusal` is the reason shown under
the field while the prompt holds the text it refused. `popups` is `{hover: {kind: blame|diagnostic|symbol|
debug-value, text, rect, action?: {label, rect}} | null, signatureHelp: <label> | null, signatureHelpDetail: <active parameter, then docs> | null}`
(a blame card's `text` is its author, date and summary lines; `action` is the
card's button, Copy SHA or Quick Fix). `tooltip`, while the pointer rests on something
that has one (a tab, a status segment, a toolbar button), is its text as shown, one
line per `\n`. `editors` lists every
editor pane's text geometry -- `{group, focused, rect, textX, firstLineY, lineHeight,
charWidth, gutterX, gutterWidth, foldHitX, stickyRows, scrollColumn, rows:[{line, y, hints?:[{column, cells}]}]}`,
`rows` naming the buffer line each visible row shows (a collapsed fold skips lines) and
the `y` it is drawn at, below any inset gap above it (a code lens drawn above its line,
an inline surface, a multi-line suggestion) and below the sticky-scroll band --
so a driver clicks a line and column at `textX + (column - 1 - scrollColumn + 0.2) *
charWidth` and a row's `y + lineHeight / 2` (plus the `cells` of each of the row's inline
hints whose `column` is at or before that column, times `charWidth`), and a fold marker between `foldHitX` and
`gutterX + gutterWidth`, without knowing the font. `terminal`, while a terminal pane shows, is the active
pane's `{rect, textX, firstLineY, lineHeight, charWidth, firstRow, visibleRows}`:
transcript row `r` (the `terminal-output` line) and column `c` sit at `textX + (c + 0.3) *
charWidth`, `firstLineY + (r - firstRow + 0.5) * lineHeight`.

**What the caret is in (`buffer`).** The focused group's active buffer (an editor, a
compare tab's editable side, a merge result): `{available, kind, path, language,
dirty, note, writeFailed, savePending, readOnly, softWrap, tabSize, softTabs, revision, undoDepth,
redoDepth, lineCount, scrollLine,
visibleCount, text, cursors, selectedText, ghostText, folded, foldable}`. `dirty` says the buffer
differs from its file; `note` that the file is a note, which saves itself and so is
unsaved work (its tab's `dirty`) only once `writeFailed` says its last write failed. `savePending`
says a save of the buffer has begun and not landed -- its formatter is still running or its
write is in flight -- so the save's own edits (the formatting, the whitespace, newline and
line-ending fixes) may still reach the text. `undoDepth` and `redoDepth` count the history's
entries on each side (the undo side keeps the newest 128). `text` joins the lines
with `\n` (omitted with `textTruncated` past 1 MiB). `cursors` is every caret, the
primary first, each `{line, column, anchorLine, anchorColumn, empty}` (1-based byte
columns). `ghostText` is the lines of the suggestion a plugin shows at the caret, empty
without one. `folded` lists the collapsed folds and `foldable` the fold ranges resolved
in the current window, each `[openerLine, closerLine]`. With no buffer it answers
`{available:false}`. `tools/qa` checks every edit against this rather than against
the saved file.

**What an output channel holds (`output`).** `{channels, shown, channel, text}`:
every output channel as `{id, label, lines}`, the one the panel's Output tab shows,
and the lines (the newest 10000) of `channel` -- the args' `{"channel": id}`, else the
shown one. References, call hierarchy (`lsp.callHierarchy`), workspace symbols
(`lsp.workspaceSymbols`), the debug console and the logs all print here, so a
driver reads their results from it.

**What ran (`ui.actions`).** `{dispatched, last, source, rejected}`: the count of
actions dispatched through the action coordinator since startup, the last one's
command name, its source (`shortcut`, `menu`, `context-menu`, `command`) and
whether it was rejected. A `menu-item:` row also carries the `command` it runs.
With `MICROIDE_QA_ACTION_DRY_RUN=1` at startup every key-, menu- and
pointer-driven action records its receipt and runs nothing (control commands still
run), which is how `tools/qa`'s `keys` and `context-menus` sweeps press everything.

**What the open views hold (`memory`).** `{views: [...], totals: {...}}`: one row
per loaded view of every project (an editor tab's buffer, a diff's right side, a
merge's result) with `{project, group, tab, kind, path, document, lines,
textBytes, undoHistory, layoutCache, highlightTokens, highlightStates,
caretCaches, diff}` in bytes (`diff`: a diff tab's left text, its row and
presentation tables and its wrap layout). Views of one buffer share a `document` number, and the
text and the undo history are counted on the first of them only. It is what the
editor itself accounts for; the soak's leak finding saves it
(`memory-views.json`) beside the process's own figures, so the difference is
what something else holds.

**What is open, and what a save would write (`documents`).** One row per open
file buffer in the current project, however many tabs show it: `{path, title,
surface (editor|compare|merge), dirty, readOnly, encoding (ascii|utf8|bytes),
mixedLineEndings, bytes, sha256}`, where `sha256` is the digest of the bytes a
save writes now (the BOM, the lines joined with the document's ending; LF for a
binary buffer). A diff's editable side is the file's buffer as an editor tab's
viewport is (`surface: compare` when no editor tab holds the file; the row then
names the compare tab). A merge's result is listed (`surface: merge`) only while
it holds unsaved text: its clean text need not be its file's. A view whose
content has not loaded yet is not listed. The QA monkey's data-loss oracle reads it: a
clean document's file has that digest, and a dirty one comes back with it after
a kill -9 and a relaunch (`dev-docs/project/safety-plan.md` W4).

**Whether unsaved work is staged (`persistence`).** `{crashFlushArmed,
writesSettled, writeFailing, staged, fileWritesInFlight, fileReadsInFlight}`: the crash-safety flush is armed while an
unsaved change waits out its debounce (`CrashSafetyFlushSchedule`), writes are
settled once every record write handed to the persistence worker has finished,
and a write is failing while a record the worker could not write waits for its
retry (`PersistedRecordWriteQueue::RetryFailedWritesIfDue`). `staged` is none
armed, all settled and none failing: a kill -9 now loses nothing that was unsaved.
A write that settled by failing is not staged. The QA monkey's kill oracle
waits for it instead of sleeping a fixed time, so a flush that never lands is a
finding of its own rather than a lost buffer that might have been slow.
`fileWritesInFlight` counts the editor's own file saves the write thread has not
finished (`FileWriteService::PendingCount`); it is not part of `staged`. A save's
staging temporary exists for as long as its write is in flight, so the monkey's
leftover-temporary rule waits for zero before it calls one a leak.
`fileReadsInFlight` counts file reads (`FileReadService::PendingCount`) whose
completion the main thread has not run yet -- opens and the reloads of external
rewrites. The monkey's clean-buffer rule waits for zero before it calls a clean
buffer that differs from its file stale: a reload queued behind a big file's
read lands seconds after the rewrite.

**The clock note reminders read (`note-clock`).** `{now, aheadSeconds, reminders:
[{note, due, unseen}]}`: the time the reminder service reads (unix seconds), how
far it has been moved ahead of the wall clock, and every reminder with its next
time (`0`: none) and whether it has rung unseen. With `{"advance": <seconds>}`
(0 to ten years; the clock never moves back) it is moved ahead first and what is
due by then is asked to ring, exactly as when the alarm fires: a test or the QA
monkey sees a reminder's time come without waiting for it. A ring is claimed in
the note's file off the shell thread (several windows on one notes folder ring
once), so the answer to the move still lists the reminder as pending; a later
`note-clock` shows it rung. The alarm itself stays on the
wall clock (`NoteClock::WallTimeOf`), so a reminder due 30 s after the moved
time still rings 30 s later. Nothing else reads this clock, and a restart
starts it at the wall clock again.

**Everything reachable (`surface`).** The inventory the QA monkey's coverage is
measured against (`dev-docs/project/safety-plan.md` W1.7), read from the app's own
registries so it cannot drift: `{commands, keybindings: [{id, chord, context}],
settings, menus: {<menu>: [{label, command?}]}, contextMenus: {<target>:
[...]}, sidebarViews, overlayModes, panelContents, tabKinds, focusTargets,
queries}`. `tools/soak/surface.py` diffs it per commit and reports what no monkey
run or checking flow has reached.

**What ran, counted (`action-counts`).** `{dispatched, commands: {<command>: n},
plugins: {<plugin command>: n}}`: every command that ran since startup with how
many times, named as `actions.last` names it (the command name, else the palette
label), and the plugin commands by theirs. `tools/qa`'s suite reads it at the end
of every scenario and unions the names into a command-coverage ledger
(`<out>/command-coverage.txt`): a registered command no scenario drove is listed
there, so the catalogue's gaps are measured, not remembered.

A name shared by two elements gets `#2`, `#3`, ... on the later ones in visual
order, so a name resolves to one element. Every rect comes from the geometry the
matching mouse path hit-tests, so clicking an element's center lands on it.
Answering reads state only: it requests no redraw and needs no painted frame.

**Diffs.** `compare` reports the focused compare tab's model: `leftPath`,
`rightPath`, `hunks`, and per row `kind` (unchanged/added/deleted/modified), `hunk`
(-1 outside one), 1-based `leftLine`/`rightLine` (0 = absent), both texts, and each
side's structural-diff novel spans as `[start, end)` byte pairs (`leftSpans`,
`rightSpans`); a side that is not valid UTF-8 also carries `leftHex`/`rightHex`,
its exact bytes, since the spans are offsets into those and every line the channel writes has
U+FFFD for each bad run. Capped at 20,000 rows (`rowsTruncated`) and 4 KiB of text per row
(`textTruncated`). `{available:false}` when the active tab is not a diff.

**Notification buttons.** `notifications` lists every toast oldest first:
`{index, key, tone, message, sticky, progress?, actions}`, each action
`{index, label, command, args}`. State rows that wait for a place on the screen follow
the shown ones, with `waiting: true`. With `{"recent": true}` it lists instead the last
32 rows POSTED (a new row, or a keyed row's update), oldest first, whether or not
they are still up, each with its posting's `seq` (1, 2, 3…; filter on it, not
on the list's length, which stops growing once the ring is full): a state row that is posted and dismissed between two looks
("Reconnecting…" over a link back in 50 ms) is seen only there. `notification-action <row> <action>` presses one
exactly as a click does: the row by its `key` (else its index), the button by its
label (exact, then case-insensitive; else its index). It runs through the same
action executor, dismisses a transient row afterwards unless the action keeps it
open, and leaves a sticky row to its owner. `focus-notifications` is the keyboard
route (arrows, Enter, Delete, Escape) a person uses for the same buttons.

**Language-server readiness.** `status` carries `lspReadiness`: the readiness of the
active editor's server from a passive query that starts nothing -- `Idle` (no editor,
no configured server, or LSP off), `Starting…`, `Indexing…`, `Ready` or `Failed`.
The footer's `status:lsp` segment is shown only while a server is starting, indexing
or failed, so a driver waiting for a ready server reads this field, not the footer.

**Outstanding language-server requests.** `status` carries `lspRequestsInFlight`:
the tracked requests (format, rename, navigation, completion, hover) whose answer
the app has neither applied nor dropped yet. A format-document answers
asynchronously and lands as an edit of its own, so a driver that reads a buffer to
compare it later (tools/qa's undo rule) waits for zero first. `dapRequestsInFlight`
counts the same for every debug session: requests sent to an adapter whose response
has not been handled yet (answered, failed or timed out), across all sessions.
`lspPendingByServer` and `dapPendingByAdapter` split what the transports still hold
by server -- `{"c": 2, "qachaos": 0}`, keyed by a language server's first language
id (`retiring` for servers being shut down) and by a debug adapter's type -- counting
a request until its answer, failure or timeout has been delivered on the main thread.
tools/qa's settle rule judges only the chaos servers' entries: a real server such as
clangd can hold a request for a file it is stuck on far past any wait.
`dapOldestPendingMs` is the age of each adapter's oldest unanswered request, absent
when it has none: it tells one request that is stuck from a chain of them, where each
answer leads to the next (threads, frames, scopes, variables). All five are
the current project's; a project in the background keeps its servers' answers queued
until it is in front again, when they ask for their wake once more (the one they
pushed was taken by the front project's drain).

**Remote projects.** For a remote active project `status` carries
`remote: {host, hostRoot, state, message, error?, files, filesPending, unsentPushes,
unsentUntilHostReads, conflicts, blocked, heldDeletes, reviewRead}` (`unsentUntilHostReads`: those of
`unsentPushes` that are edits to a file the host lists as unreadable -- they wait, untried, until a
listing says the host can read it, so a project with only these owes nothing it can send; `message`: the session's own line for its state, such as
`offline: retrying in 4 s`, which it reports as each wait between tries begins; `error`: why the last connection attempt failed,
e.g. a Reconnect whose ssh or server start failed, or on a live link why the last sync did, in the words of its row;
present only while it is set; `blocked`: saves the host refused for the path itself --
not a regular file there, permission -- which no reconnect sends; each has a row
with Retry and Replace on Host, `remote-blocked <path|root> <retry|replace>`;
`reviewRead`: the branch review the host keeps has been read and merged since the
link last came up -- until then a review change may still go out with that merge);
`state` is the connection's (`disconnected`, `connecting`,
`needs-auth`, `starting`, `installing`, `reconnecting`, `offline`) or, on a live
link, `syncing` until the first sync lands and `ready` after, or `sync-failed` when the last sync
ended in an `error` (a mirror record that cannot be read, a listing the host refused). `projects` marks a
remote entry with `host` and `hostRoot`. Every `projects` entry carries
`terminalPanes`, the terminal panes that project holds open: a project in the
background keeps its shells running, and `terminals` lists the active one's only. A driver waits on `state == "ready"`
instead of reading the sync row's text.

**Editor banner buttons.** A `save` refused because the file changed on disk
answers with the banner's choices; `banner-action <Compare|Reload|Keep my edits>`
presses one on the active tab's banner exactly as a click does (label
case-insensitive; `Retry` on a failed open, `Overwrite` / `Save As…` on a read-only
file, `Reconnect` / `Copy ssh command` / `Copy install command` on the host banner
across the editor column). It rejects when no banner shows or the banner has no
such button. Keep my edits takes the disk's version as the new base, so the next
`save` writes the buffer. In a remote project this is the conflict flow of
`dev-docs/design/remote-projects.md` § 7.7: the host's version is what the mirror
pulled, Compare shows it beside the unsaved buffer, Keep my edits then `save`
pushes the buffer to the host, Reload takes the host's.

The last four are the agent-facing ones (ported 2026-10-07 from the never-merged
`feat/editor-groups` control work, and made pane-aware):

- `editor` returns every editor group (`index`, `focused`, `tabs`) and the split
  tree in its persisted pre-order form (`split`: `{orientation, weights}` per node;
  a `leaf` is one group, in group order). Each tab carries `kind`, `path`,
  `title`, `note` (an editor or reading view of a note, whose strip label is the
  note's name without `.md`), `active`, `dirty`, 1-based `cursorLine`/`cursorColumn`/`scrollLine` and
  `foldedLines` (the 1-based opener of each collapsed fold); a file still loading
  off-thread reports `loading: true` and the view it will open with. The focused group's active tab also reports `visibleTop`/`visibleCount`
  — what the user is looking at. A diff tab reports `changes` (its hunk count),
  `ignoreWhitespace`, `showWhitespace`, `leftLabel`/`rightLabel`,
  `movedLeftLines`/`movedRightLines` (lines drawn as moved between hunks), in a branch
  review `reviewedHunks`/`notedHunks` (the hunks drawn marked reviewed or with a
  note), for a tab a review opened `reviewKind` (`branch`, `commit` or `checkpoint`)
  and `header` (the review's name and refs, as the header draws it), and, inside a
  review of several files, `reviewFiles` and the 1-based `reviewFileIndex`.
  `tabs` stays as the flat list the media scripts use.
- `commands` lists the runnable command registry as `{command, usage, label}`, then the plugin-contributed commands (`plugin: true`).
- `terminals` lists the terminal strip: per tab `{tab, active, unseenOutput,
  unseenBell, title, panes}` (`title`: what the tab's panel tab reads after any prefix, the `terminal-rename` name before the active pane's title), per pane `{pane, active, label, labelPrefix, running, pending, hostHandle, lineCount, screenGeneration}` (`labelPrefix`: what the tab strip shows before the label, e.g. `ssh · ` for the authentication tab; `pending`: a remote project's terminal waiting for its connection; `hostHandle`: the host terminal a remote project's pane is, 0 for none; `screenGeneration`: moves on every change the program makes to the screen, so two reads that differ mean it wrote between them).
  `unseenBell`: a program rang the bell (BEL) while the tab was not on screen.
- `terminal-output` snapshots one pane's scrollback: args `{tab, pane, lines}`
  default to the active tab's active pane and the last 1000 lines (capped at
  20000). It returns `{tab, pane, running, lineCount, text, cursor}` with trailing blank
  rows trimmed; `cursor` is `{row, column, visible, shape, blinking}`, `row` in the
  scrollback's absolute row space and `shape` the program's DECSCUSR choice
  (`block`, `bar`, `underline`). PTY output is asynchronous, so this reads what is already
  buffered: run a command with `term`, then poll until `running` is false (no exit
  code is exposed).
- Driving an interactive program in a terminal: `type <text>` PASTES (bracketed
  paste when the program enabled it), and `key <chord> [count]` presses keys —
  `key enter`, `key down 3`, `key shift+enter`, `key ctrl+c` — through the
  window's real keyboard path, so the terminal encodes them exactly as a
  keystroke (kitty keyboard protocol included) and focus/shortcut routing
  applies. A printable key types its character as a keyboard does (`key y`
  answers a `[y/N]` prompt; `key shift+n` types `N`); a chord with Ctrl, Alt or
  Super types nothing.
- The mouse: `pointer [mods+]<verb> <x> <y> [button|notches] [clicks]`, at a
  point in layout units -- the coordinates the `ui` query's rects are in, so a
  driver clicks an element at its rect's center with no window-system input
  (a Wayland session, an agent). `pointer click 640 12` presses and releases the
  left button, `pointer click X Y right`, `pointer click X Y left 2` is a double
  click, `pointer ctrl+click X Y` holds Ctrl for it, `pointer down`/`move X Y
  left`/`up` is a drag, `pointer wheel X Y 3` scrolls three notches down
  (negative: up), and `pointer drop X Y <path>` releases a file dragged in from
  another application. Every verb moves the pointer there first, so hover state
  follows it. `term <command>` runs the command through `$SHELL -lc`; an argument
  quoted when typed stays one word (`term bash -c "make; echo done"`). Worked
  example, used to check Claude Code runs in the terminal: `panel-maximize`,
  `term claude`, `key down`, `key enter`, `type hello`, `key shift+enter`,
  `terminal-output`.
- An input method: `compose edit <start> <length> <text>` shows `text` as the
  in-flight composition with `length` code points from `start` selected (SDL's
  text-editing event, through the window's real input path), `compose commit
  <text>` types the converted text and ends the composition, and `compose
  cancel` drops it. The text may hold spaces; nothing reaches the buffer until
  the commit. `compose edit` is refused ("nothing here takes a composition")
  where no text input is active -- the keyboard on the tree, a code-actions
  list up -- as no input method composes there; a key sent then is an ordinary
  key.

Agent navigation commands: `reveal <path> <line[:col]>` opens the file, puts the
caret on the 1-based line and centres it (a large file still loading lands there
when the load completes); `tab-to-group <group> [slot]` moves the focused pane's
active tab into editor group `group` (counting from 1 in layout order, as `focus-group` and Ctrl+1/2 do), at `slot` or the end.
Events: `stopped`, `terminated`, `output`. With `--control` (stdout mirror on),
events surface even with zero socket clients; responses and `applied` lines are
mirrored too. `ready`/`applied` lines are stdout-only.

**Two-phase `stopped`.** Every stop emits the `stopped` event twice, disambiguated
by `framesPending`. The first lands the instant the adapter halts, carrying the
real `reason`/`threadId` with `framesPending:true` (no `file`/`line`/`frames`) — so
an agent learns it stopped within ms even while a slow adapter (e.g. gdb indexing
DWARF for minutes) resolves the call stack. The second lands once the stack
resolves, carrying `file`/`line`/`frames` with `framesPending:false`. Only the
active session broadcasts; a background-session stop does not emit either phase.

**`terminated` fires for every end.** A session broadcasts `terminated` on *any*
terminal transition — a clean DAP `terminated`/`exited`, a launch/attach rejection,
or the adapter process dying with no DAP event (crash / external kill). A non-clean end carries a `reason`; a clean exit omits it. This is driven off
the `DebugSession::on_terminated` callback (fired once via the absorbing terminal
guard), so an observer is never stranded waiting on a `terminated` that a crashing
adapter never sent. The `sessionId` is the real session id.

Line numbers are 1-based on every developer-facing surface (commands, spec,
events, queries); the single 1-based→0-based conversion lives in the
breakpoint-command executor (`WorkspaceGlobalActionExecutor.cpp`).

## Breakpoint commands

`breakpoint-set`, `breakpoint-remove`, `breakpoint-enable`, `breakpoint-disable`,
`breakpoint-condition`, `breakpoint-hit-condition`, `breakpoint-logmessage`,
`breakpoint-clear`, plus session launch via `debug-launch [name]` (named config)
or `debug-run [--type <adapter>] <program> [args...]` (ad-hoc launch by program
path — no pre-defined config needed). All breakpoint commands take an explicit
`<file> <line>` (unlike the context-menu breakpoint modifiers, which read the
gutter line). Breakpoint/debug commands require `debug.enabled`, but over the
control channel any `breakpoint-`/`debug-` command **auto-enables it transiently**
(no `set-setting debug.enabled true` prelude); they re-send to a live session via
`DebugService::ResendBreakpointsForFile`. Breakpoints placed this way persist
through the normal `PersistedDebugState` path.

**Function breakpoints** break on a symbol with no file/line — the right tool when
an agent is told only a function name: `breakpoint-function-add <name>`,
`breakpoint-function-remove <name>`, `breakpoint-function-toggle <name>`,
`breakpoint-function-condition <name> [expr]`. Exception-filter conditions use
`breakpoint-exception-condition <filterId> [expr]`, refused (with the filters
known) for an id no adapter advertised and for a condition on a filter whose
`supportsCondition` is false. Query current state with the
`function-breakpoints` and `exception-filters` verbs.

## Review / diff commands

Three verbs let an agent (or a human via the control channel) bulk-open the
diff/merge tabs needed to review changes. Each one switches to the **Source
Control** view, dedupes against already-open tabs, and closes stale *clean* review
tabs from a prior run (dirty/edited review and merge tabs are always kept). The
reply `feedback` is the toast's sentence: how many files are open for review (the
one file by name when there is one), then what the run closed or kept, e.g.
`Reviewing 4 conflicted files; closed 1 from the last review`. The `ui` query's
tabs list the files themselves.

- `review-conflicts` — one **merge** tab per conflicted file in the working tree.
  **Non-mutating**: it never runs `git merge`. Run the merge yourself first, then
  open the conflicts:
  ```bash
  microide control-send term "git merge origin/main"
  microide control-send review-conflicts
  ```
- `review-branch [ref]` — one **compare** tab (working tree vs `ref`) per differing
  file, i.e. "what is different between local state and `ref`". `ref` is any
  commit-ish (branch, tag, hash, `HEAD~3`). Omit it (or pass `origin`) to use the
  repo base branch via `ResolveGitBaseReference` (origin/HEAD, else main/master,
  else `@{upstream}`).
- `review-commit [commit]` — one **compare** tab (`commit~1` vs `commit`) per file
  that commit changed; `commit` is any commit-ish and defaults to `HEAD` (review the
  last commit). Pass a hash to review any historical commit.

The orchestration lives in `ReviewSessionCoordinator` (host-owned tab lifecycle +
Source Control switch injected as callbacks); the pure open/reuse/close
reconciliation is `ComputeReviewTabPlan` (`src/workspace/git/ReviewTabPlan.h`). File
enumeration reuses `project::CollectGitWorkingTreeEntries` (conflicts),
`CollectGitWorkingTreeDiffFiles` (branch), and `CollectGitCommitChangedFiles`
(commit); tab opening reuses `CompareMergeService` (which dedupes internally).

## One-shot client (`microide control-send`)

`microide control-send` is the reliable way to drive a running instance from a
script or an agent — no socket plumbing, no JSON hand-crafting. It connects to the
target instance (auto-selecting the sole running one, else `--pid`/`--socket`),
sends one request, keeps the connection open until the reply (and, with `--wait`,
the awaited event) arrives, prints every JSONL line to stdout, and exits:

```bash
microide control-send breakpoint-function-add main      # {"command":"..."}
microide control-send --query launch-configs            # {"query":"..."}
microide control-send --json '{"command":"debug-start"}' # sent verbatim
microide control-send debug-run ./build/app --wait stopped  # block until it stops
```

A bare `--` ends the options: everything after it is the command, so `control-send --wait stopped -- debug-run ./app
--timeout 5` gives `--timeout` to the program.

Options: `--pid <n>` / `--socket <path>` (target), `--timeout <secs>` (default 5),
`--wait <event>` (block until that event; `stopped` waits for the resolved frame),
`--id <n>`. Exit codes: `0` reply ok, `1` reply not ok, `2` usage/discovery/
connect, `3` `--wait` timed out. The reliability rests on the server's graceful
half-close: a client that closes its write side still receives replies for the
requests it already sent, however long the app takes to answer them (once they are
answered, a client that reads nothing for two seconds is let go; one that closes
both sides is let go at once), so the
old half-closed-client "no reply" footgun is gone — though `control-send` is still
the recommended primitive.

## Recipes

**Set up a session and hand the live window to the human** (the "give me control"
request). `--set control.enabled true` *without* `--control` opens a normal
interactive window with the socket live — the human keeps driving after the agent
finishes. Any `breakpoint-`/`debug-` command auto-enables the debugger, so no
`debug.enabled` prelude is needed:

```bash
microide /path/to/project --set control.enabled true &   # normal window + socket
microide control-send breakpoint-function-add A          # debugger auto-enables
microide control-send debug-run ./build/app              # or: debug-launch <config>
# leave the window open — the human now drives it interactively.
```

`debug-run [--type <adapter>] <program> [args...]` synthesizes a transient launch
config from a binary path, so no pre-defined launch config is required (the
bundled `gdb-dap` plugin supplies a `gdb` adapter for native code). Define a
project launch config of type `gdb` for a reusable target.

**Investigate a crash, break just before the suspect line** (headless): use
`--control --control-spec` with a `{file,line}` (or `functionBreakpoints`) entry,
read launch names via the `launch-configs` query first, then watch for `stopped`.

## Discovery & security

Socket: `$XDG_RUNTIME_DIR/microide/<pid>.sock` (0600). Descriptor:
`$XDG_RUNTIME_DIR/microide/instances/<pid>.json` with `{pid, socket,
project_root, project_hash}`. `microide control-list` enumerates them. The
channel grants command-palette-level power, so it is opt-in per instance and the
socket is user-private.
