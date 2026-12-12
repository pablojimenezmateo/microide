# Terminal Emulation

This documents the terminal emulator's supported escape sequences, keyboard
protocols, and the performance posture of the grid model. The emulator lives in
`src/terminal/` (the host-owned renderer is in
`src/workspace/render/WorkspaceShellRenderBottomPanel.cpp`).

The driving goal is to run modern interactive TUI applications (Claude CLI,
Codex CLI, vim, less, tmux) correctly while staying fast and low-footprint.

## Panel, tabs and panes

The emulator is one `TerminalSession`; what the user sees is the bottom panel's
terminal strip, and its structure lives in `src/workspace/`:

- `TerminalPaneState` (`state/WorkspaceTabState.h`) is one session plus its
  host-side view state: scroll row and follow-tail, the visible-line snapshot,
  the selection, the pending-input capture for "copy last command", and the
  launch record (`launch_working_directory`, `launch_command`) that Relaunch
  reuses.
- `TerminalTabState` is one strip tab: one to `kMaxTerminalPanes` (6) panes side
  by side, their normalised horizontal shares (`weights`), the active pane and
  the unseen-output flag behind the strip's activity dot. `InsertPane` /
  `RemovePane` / `ResizeDivider` edit panes and weights together, so a pane is
  never left without a share; `PaneRects(body)` carves the panel body for the
  render, hit-test and grid-fit paths.
- `TerminalPaneLayout.{h,cpp}` holds the pure arithmetic: the weight edits (a
  split halves the split pane, a removal hands the share to the left neighbour,
  a divider drag moves only its pair with a 10 % floor) and the exact tiling of a
  body rect into panes and 6 px dividers, with the last pane absorbing the
  rounding. `tests/TerminalPaneLayoutTests.cpp` pins it, including a random
  weight-mix tiling property.
- `TerminalPanelService` (`services/`) owns the verbs: open / close / cycle tabs,
  split / close / focus / activate panes, relaunch, divider edits, and the
  panel's visibility (`TogglePanel`, `ToggleTerminal`) and maximized state. The
  shell supplies session launch (project launcher, `terminal.shell`, scrollback
  cap, wake channel) and redraw requests through its `Operations`.

Only the ACTIVE pane of the active tab has the keyboard, the selection, the find
bar and the blinking caret; the other panes paint their own snapshot with a steady
outline caret and answer the wheel. Each pane is gridded (`Resize(rows, cols)`)
to its own slice of the body — the row count is the panel's, the column count is
the slice's — and the fit is keyed on (panel rect, active tab, pane layout
revision), so a tab switch, a split or a divider move re-fits without reading
every pane's grid under its mutex each frame.

The maximized panel is a layout input (`bottom_panel_maximized`): `ComputeLayout`
gives the panel the editor column -- the editor tab strip, breadcrumb and editor
collapse to zero height and the panel takes their x and width from the project
strip down to the status bar -- drops the panel's resize handle and re-anchors the
centred overlays to the panel (`WorkspaceLayout::overlay_anchor`). The sidebar, the
debug pane and the status bar keep their place; the two side panes grow to the
status bar. Hiding the sidebar next to a maximized panel is the immersive
arrangement, and both are per-project session state. Frame prep restores the panel
the moment the editor takes focus or an editor overlay opens
(`SyncPanelMaximizedWithFocus`); the sidebar and the debug pane taking focus do
not, and closing either hands the keyboard to the panel rather than to the editor
it covers (`FocusAfterSidePaneCloses`). Frame prep also clears the active tab's
attention dot (`NoteActiveTabShown`). Contract:
`openspec/specs/bottom-panel-maximize/spec.md`.

**Across sessions** the panel is revived, as VS Code revives terminals: the
project session records each tab's panes (their shell's current directory and
launch command), the shares, the active tab and pane, and whether the panel was
maximized (`TerminalLayoutRecord`, `state/TerminalLayoutRecord.h`;
`ProjectSessionTag::TerminalTab`/`PanelMaximized`). At project init
`TerminalPanelService::OpenTerminalsForProjectInit` starts a fresh shell per
pane in that layout; the processes and their scrollback are not kept. A pane's
current directory is OSC 7 when the shell reports it, else `/proc/<pid>/cwd` for
a shell this machine runs (`platform::ProcessWorkingDirectory`), mapped back to
the mirror for a remote project; a directory that is gone starts at the root. A
terminal opened on another host is that host's to keep and is not recorded.
`terminal.restore_sessions` (default on) turns the revive off. The same
directory seeds a split: the new pane starts where the pane it splits is now
(VS Code's `splitCwd: inherited`).

## Cell model

`TerminalCell` (`src/terminal/TerminalCell.h`) is a trivially copyable POD so
snapshots and scrollback trims are bulk `memcpy`s:

- 4-byte inline UTF-8 glyph + length byte (combining marks fold into the base
  cell up to the 4-byte limit).
- `TerminalStyle`: optional fg/bg `SDL_Color` plus a `uint16_t attrs` bitfield
  (`cell_attr::*`) carrying bold, dim, italic, underline, double-underline,
  blink, inverse, hidden, strikethrough, and the wide-trailing marker.

`sizeof(TerminalCell) == 18` bytes. Replacing the two old `bool` flags with the
bitfield costs one byte of alignment padding but adds the full SGR attribute set
and double-width support for free.

### Wide characters

`util::CodepointDisplayWidth` (a `wcwidth`-style table matching the layout
assumptions of `unicode-width` / `string-width`) classifies each glyph as width
0/1/2. A double-width glyph occupies a lead cell plus a `kWideTrailing` spacer
cell that carries the lead's style; the renderer skips the spacer so the glyph
paints across both columns and grid alignment with the application holds.

## Supported sequences

### SGR (`CSI … m`)

Reset (0), bold (1), dim (2), italic (3), underline (4, and the colon shapes
`4:0` none, `4:1` straight, `4:2` double, `4:3` curly, `4:4` dotted, `4:5`
dashed), blink (5/6), inverse (7), hidden (8), strikethrough (9), double
underline (21), and their resets (22–29). 16-color (30–37/40–47/90–97/100–107),
256-color (`38;5`/`48;5`), and truecolor in both legacy (`38;2;r;g;b`) and ITU
colon (`38:2:r:g:b`, `38:2::r:g:b`) forms. Underline colour (58, in the same
forms; 59 resets it) is drawn; without one an underline takes the text's colour.
Overline (53/55) is accepted and ignored. Bold (1) and italic (3) draw in the
font family's own bold / italic faces (synthesized when the family has none);
bold also brightens a basic-palette foreground, as xterm's `boldColors`.

The underline shape fits the style's two free attribute bits. The colour does
not fit the 18-byte cell: it shares the cell's 16-bit `extra` id with the OSC 8
link, an interned `(URI, underline colour)` pair in the session's
`TerminalCellExtraTable` (xterm.js's extended attributes). DECSC/DECRC save and
restore the colour with the rest of the rendition; SGR 0 and DECSTR reset it. A
line snapshot carries the colours its underlined cells name
(`TerminalLineRangeSnapshot::underline_colors`), so paint never reads the table.

### Cursor / editing / scrolling

Cursor motion `A B C D E F G H f d`, ED/EL `J K`, insert/delete line `L M`,
delete/erase/insert char `P X @`, scroll `S T`, scroll region `r` (DECSTBM),
save/restore cursor (`s u`, `ESC 7/8`), origin/autowrap modes, alternate screen
(47/1047/1048/1049).

LF, VT, FF and IND (`ESC D`) move down one row (scrolling at the region bottom)
and keep the column; only CR, NEL (`ESC E`) and autowrap return to column 0.
LNM is not supported, so a bare LF never implies CR. A program's own newlines
arrive as CRLF because the pty keeps `ONLCR`; a bare LF is a deliberate
cursor-down (terminfo `cud1`), which GNU screen and curses use for cheap
motion. Treating it as CRLF put screen's incremental updates in the wrong
column until its next full redraw.
`TerminalSession/GnuScreenIncrementalUpdatesMatchItsRedraw` replays a recording
of screen redrawing a Claude Code-like program and requires the grid after the
incremental stream to equal the grid after screen's own `redisplay`;
`tools/gen-screen-replay-fixture.py` regenerates it.

### Tab stops

Real per-column tab stops: HTS (`ESC H`), TBC (`CSI g`), CHT (`CSI I`), CBT
(`CSI Z`); `\t` honors them. Rebuilt to the default 8-column grid on resize.

### Modes & reports

- DA / DA2 (`CSI c`, `CSI > c`), DSR cursor position & status (`CSI 5n/6n`).
- DECRQM (`CSI ? … $ p`) → `CSI ? mode ; state $ y` for every tracked private
  mode, so applications detect feature support without timing out.
- Synchronized output (DEC 2026): tracked, and the host coalesces redraws across
  the open frame (see Performance).
- Cursor shape DECSCUSR (`CSI … SP q`) and blink (mode 12) tracked and exposed.
- Mouse tracking 1000/1002/1003 + SGR 1006, focus events 1004, bracketed paste
  2004. While a program owns the mouse the pane shows the arrow (its clicks are
  the program's), and Shift hands the pointer back to selection (I-beam, and a
  Shift+drag selects past the program, as in every Linux terminal). Under 1003 the
  pane shows the **hand** over a control the program lights under the resting
  pointer (`TerminalHoverAffordance`): no TUI names a pointer shape (Claude Code
  sends no OSC 22), but one with clickable controls restyles them on hover --
  Claude Code's "Jump to bottom" and its collapsed tool groups -- so the run of
  cells under the pointer whose text stayed and whose style changed after the
  move was reported is the control. Probed on the input path, checked on the
  cursor path; the output path pays nothing. Host terminals share it (the
  mirror is the same screen).

### Tab titles

A terminal tab reads, in order: the name given with `terminal-rename [name]`
(per tab, not persisted; with no name it clears), the program's OSC 0/2
title, the command the terminal was started with, and the working folder's
basename (OSC 7 if reported, else the start folder). The host looks up no
foreground process. `TerminalSession::Title()` holds the last three and
`TerminalTabState::Title()` puts the rename first; the strip reads it once a
prepared frame, so several title changes between frames paint once, and each
panel tab is its own damage unit. A tab carries two marks at most: the accent
dot (unseen output, a bell, or a program that needs you) and, while the last
command failed, the error-tone prompt glyph with its exit code.

### OSC

- 0/1/2 window title: the program's title, empty to drop it.
- 7 working directory (`file://host/path`, percent-decoded), exposed via
  `reported_working_directory()`.
- 133 shell integration: `A` (a new prompt) drops transient program status, and
  `D;<code>` records a failed last command; `D;0` or `D` with no code clears it
  (`failed_exit_code()`). A host terminal's server sends the code in the frame.
- 52 clipboard (read/write).
- 10/11/12 and 4 color queries are answered with `rgb:` replies (so background
  light/dark detection works); 8/9/104/110–112 are accepted and ignored.

### Keyboard

Input is encoded by `FormatTerminalKeyPress`
(`src/terminal/TerminalSessionInputEncoding.cpp`):

- Legacy xterm: modified arrows/nav/`F1`–`F12` via `CSI 1;mod letter` and
  `CSI n;mod ~`, application-cursor SS3 forms, `CSI Z` for Shift+Tab, C0 control
  bytes for Ctrl combos, ESC-prefixed Alt combos.
- Kitty keyboard protocol: query (`CSI ? u`), push (`CSI > flags u`), pop
  (`CSI < n u`), set (`CSI = flags ; mode u`). While active, keys the legacy
  encoding cannot disambiguate (modified Enter/Tab/Backspace/Escape, Ctrl
  letters) are emitted in CSI-u form — this is what lets Claude/Codex bind
  Shift+Enter and similar.

**Who gets the key.** A focused terminal owns the keyboard: every key reaches the
program except the **reserved chords** (`IsTerminalReservedChord`): Ctrl+Shift+<key>
— the namespace gnome-terminal, Konsole and kitty keep for their own UI, and one a
legacy encoding mostly cannot tell from Ctrl+<key> — plus Ctrl+` (toggle the
terminal), Ctrl+PgUp/PgDn (switch terminal tab) and Ctrl+Tab (switch editor), the
ways out. So Ctrl+O/S/N/B/W/Z/P/J/Q/F, Ctrl+digits and punctuation (Ctrl+- is
readline's undo), every F-key and Alt+←/→ reach the PTY — nano's Write Out, Claude
Code's Ctrl+J newline, readline's ^P, htop's and mc's F-keys, a shell's word motion.
They used to be taken by Go to File, the panel toggle, quit, zoom, Settings, the
debug keys and pane focus. A built-in may be active in a focused terminal only on a
reserved chord: a Terminal-context binding (Ctrl+Shift+F find, Ctrl+Shift+←/→ pane
focus, Ctrl+PgUp/PgDn, Ctrl+Shift+\ split) or a Global one whose spec sets
`skips_terminal` (Ctrl+Shift+P, Ctrl+Shift+E/G/M, Ctrl+`) — pinned by
`KeybindingRegistry/BuiltinsActiveInATerminalAreReservedChords`. Shift+PgUp/PgDn
page the scrollback on the primary screen only; on the alternate screen they are
the program's. Escape is the program's even with a selection up (the selection
clears), as is every other key. The user edits the set with
`terminal.commands_to_skip_shell` — keybinding ids, comma-separated; `id` adds one
(`file-finder` makes Ctrl+P open Go to File from a terminal again), `-id` hands a
default back to the shell. A plugin
Global binding skips the terminal when its `ctx.keybindings.add` table sets
`skips_terminal = true` (the setting overrides that too); otherwise a plugin that
wants a chord there contributes it with `context = "terminal"`. The edits apply
before conflicts resolve, so a chord handed back to the shell is free for a
plugin's terminal binding.

Plain printable text continues to flow through `SDL_EVENT_TEXT_INPUT`, which is
correct for the common Kitty flag set (disambiguate / report-event-types) where
unmodified text is not escaped.

The PTY child sees `TERM=xterm-256color` and `COLORTERM=truecolor`.

## Performance

Goals (per repo priority): speed first, then correctness, then low CPU/memory.

- **Hot path stays branch-cheap.** Printable ASCII bypasses UTF-8 decoding and
  the width tables (`PutGlyphLocked` / `CodepointDisplayWidth` fast paths), so
  the per-byte output loop cost is unchanged for plain output.
- **Synchronized-output coalescing.** Under DEC 2026 the redraw wake is
  suppressed until the frame closes (with an 8-batch safety cap), so a
  multi-write frame repaints once instead of per write — fewer paints, less CPU,
  no tearing.
- **Trivially copyable cells.** Snapshots and scrollback trims remain bulk
  `memcpy`/`erase` over POD; no per-cell heap traffic was introduced.
- **Allocation discipline.** SGR colon-parsing allocates only on actual SGR
  sequences (rare relative to glyph output); the streaming-glyph path allocates
  nothing beyond line growth.

### Sanitizers

The terminal and string-utility suites pass clean under AddressSanitizer with
leak detection (`microide-asan` preset): 92 + 12 tests, no errors. The new
fixed-buffer writes (combining-mark fold, wide-glyph spacer) are bounds-checked
by construction.

### Perf-harness result (`terminal_scroll_long_output`)

Scenario streams `yes perf-output-line` and scrolls. The committed baseline is
measured on `perf-runner-v1`; local-advisory runs on other hardware are not
comparable to it (the fixed wall-window reads a machine-dependent amount of the
`yes` flood, so absolute counts scale with throughput). The valid signal is a
**same-machine new-vs-old** comparison, run here on the software renderer with
`SDL_VIDEODRIVER=dummy`, 8 iterations:

| metric            | pre-change | this change |
| ----------------- | ---------- | ----------- |
| p50 wall (ms)     | 96.4–98.0  | 94.0–95.4   |
| p50 allocations   | 12378      | 12378       |
| max allocations   | 25057      | 25058       |

Allocations are unchanged and wall time is within noise (marginally lower) — no
regression. The streaming-glyph hot path is allocation-neutral: the ASCII fast
paths keep per-character cost identical, and the new attribute/width/keyboard
work adds cost only on escape sequences and key presses, not on plain output.

Treat absolute numbers as microide-vs-itself regression signals only (see
`dev-docs/performance/perf-harness.md`); do not compare across machines.
