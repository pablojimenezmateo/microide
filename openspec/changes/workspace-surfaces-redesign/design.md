## Context

This is the second half of the 2026-12-10 design pass. `workspace-chrome-redesign` (change 1) owns the layout, the rail and dock, the debug pane, `ToolbarLayout`, the merge header and the separators. This change covers every remaining surface the headless screenshot pass reached:

- quick open, settings, shortcuts and About;
- the editor popups;
- menus and context menus;
- notifications, banners, the status bar and empty states;
- tabs and find;
- Problems, Outline, welcome, compact mode, display scale and the remote link.

The screenshots were taken on a private Xvfb display with `tools/capture-media/lib.sh`, using the 2026-12-08 binary. For the language server popups, clangd ran through the `cpp-lsp` plugin. Recheck any detail before building it, because the tree has moved since.

The constraints are the same as in change 1:

- speed first, then correctness, then CPU and memory;
- rendering stays host-owned, and repaint damage is derived;
- render TUs materialize no strings;
- new state goes on services, never on the shell (`WorkspaceShellMembers.inc` ratchets down);
- glyphs are 1 px primitives, never images;
- no comments in source.

## Goals / Non-Goals

**Goals**
- Each kind of thing has one shape: one picker, one popup frame, one banner, one toast per failure, one empty line, one find widget, one rule for menu availability.
- Say a fact once, and only when it is not the default.
- Fix the defects found on the way: raw markdown escapes, the duplicate "No matches", the `scm-unknown` token, the misplaced signature help, and the auto-opened output tab.
- Cost: no new per-frame work while settled. Lists keep their row models and are rebuilt only on input.

**Non-Goals**
- No new language features. Each popup shows what the server already returns.
- No theming change. The colours are the existing scheme's tokens.
- The plugin API does not change. Plugin views get the empty-state rule through the host row, not a new call.
- No redesign of the ssh sign-in terminal tab. It was not captured, and it already works. This change only routes to it.

## Decisions

### D0 The design system is change 1's
The design system was first split across the two changes. A review with the user on 2026-12-11 moved all of it into change 1 (its D12 and spec `ui-design-system`), so it lands before any more surfaces are built. By the time this change starts, the tokens, the snap of every height and spacing, the tone helper, the four ratcheting rules and the test gallery exist.

What that means for every decision below:
- **Sizes** come from `UiMetrics.h`. This change adds only the tokens its own surfaces need: the popup's maximum width (60 columns), the picker's width bounds and the toast width.
- **Marks** are glyph primitives, never typed characters. Letters stand in for a glyph in three ways only: a dim unboxed kind letter, a boxed tile for a named thing, and `Aa`, `ab`, `.*` in find.
- **The accent bar** means selected. **A neutral dot** means unsaved or modified. **An accent dot** means "wants attention".
- **Text actions** come in two styles: one filled primary per surface, and plain text actions. Nothing is a bordered box. On/off toggles show a neutral fill; a pick-one control shows the accent bar on its chosen segment.
- **Positions** read "N of M".
- **Catalog and gallery.** Each component this change introduces (empty-state row, toast, popup frame, picker, field, tab, menu, status segment) gets a catalog entry in `guidelines/ui-shell.md` and fixtures in the test gallery, in the task that introduces it. New glyphs go on the contact sheet and are approved by the user before a surface shows them without a label.
- **Two rules are added here**, each with fixtures both ways and a `RequireRuleTarget` guard: banners only through the strip, and empty rows only through `EmptyStateRow` in sidebar and panel views.

The canvas boards for this change predate that review. Where a board shows a bordered text button, a typed mark, a mode chip, a `ui-gallery` tab, "Keep mine" or a process-named terminal tab, these decisions hold instead.

### D1 One picker over the existing overlay modes
`OverlayMode::{CommandPalette, FileFinder, QuickPick}` keep their data sources, matchers and workers. What they share is a `PickerLayout` (pure: a header row of input and count, row rects, scroll) and one paint.

- There is no mode chip. The prefix character in the input shows the mode, and the empty input's placeholder names it ("Go to file", "Run a command") from the overlay mode and the `QuickPickKind`.
- The prefix switch is a query rewrite on the existing input: `>` moves to CommandPalette, `@` to QuickPick DocumentSymbol, `#` to WorkspaceSymbol, `:` to go-to-line. Backspace on an empty query returns to files.
- The box is anchored to the window content rect, below the menu bar, not to the editor area. Width is `clamp(560, 0.5 * window, 760)`, and the height fits up to 12 rows.
- Match highlight spans are computed for the **visible** rows only, when the picker's view model is built, into a reused buffer. They are not memoised across frames: for 16 visible rows and 11 spans the whole computation measured 4.8 µs per build (2026-12-12), which a per-row memo keyed on the label and the query would nearly spend on its own hashing.
- Rejected: one generic "everything" list mixing files and commands. It costs ranking time on every keystroke, and the prefix model is already familiar from other editors.

### D2 Settings is an editor tab kind
Settings becomes a tab kind in the focused editor group, the same way compare and merge are tab kinds, so it gets the column height, Ctrl+W and tab persistence for free.

- `SettingsOverlayService` is renamed `SettingsViewService`. It keeps the catalog, the filter and the edit logic, and it owns the view's scroll state.
- `ComputeSettingsOverlaySurfaceRect` is deleted.
- A User | Project pick-one control sets the write scope for the whole view; the chosen segment carries the accent bar. Each row shows the effective value. A row whose value differs from the default gets a neutral dot and a reset glyph. It does not get the accent bar, which means selected.
- The filter matches id, label and description, as today. Categories show the count of matching rows. "Modified only" is a filter flag.
- The row view model is built on open and on input, never per frame. The existing allocation-bounded requirement carries over unchanged.
- Rejected: a larger overlay. A modal cannot stay open while you try a value in the editor behind it.

### D3 Shortcuts table and About dialog
`LayoutHelpAboutOverlay` splits in two:

- The **Keyboard Shortcuts** tab has one row per binding (command label, chord, when-context), built from the key registry and the command registry. A view's single-key bindings (Changes, Search) become rows with the view named in When.
- The filter matches the command label, the chord text ("ctrl+k") and the when-context. A record-keys capture was cut on 2026-12-11: it was justified by a keybinding editor that does not exist.
- **About** shows on the existing prompt surface, the one confirmations use: version, build date, SDL version, video driver, scale, and a Copy version info text action. No dialog component is added; the catalog lists the surface as "prompt".

### D4 Editor popup frame
All popups share one frame (`workspace/PopupFrame`): a 1 px border, no title row, a maximum width of 60 columns, anchored on their preferred side of the target and flipped to the other side when there is no room. Completion and code actions prefer below the caret. Hover prefers above the hovered line and signature help above the caret line: a card below the pointer covers the lines a person clicks next, and a press on the card belongs to the card (d47cdfd6d, pinned by `WorkspaceShell/HoverCardOpensAboveTheLine`). With no room on either side the roomier side wins, and the card stays inside the editor.

- **Markdown:** a small renderer turns server markdown into styled runs: code spans, fenced code (highlighted with the editor tokenizer for the fence language), emphasis, and unescaping. It runs once per response, not per frame. Today's raw `\_\_THROW` is a test case.
- **Hover:** the first fenced block, or the signature, is the header line. The prose follows in the UI font, and a dim footer shows the source and the next key (`F12 definition`). The source is what the server says provides the symbol (clangd's `provided by` line, its quotes or angle brackets dropped); a hover without one shows the key alone. A markdown heading is a title row and is dropped. `ParseHoverContents` passes the server's markdown on untouched (plaintext escaped, a MarkedString object fenced in its language), so the renderer is the only place markdown becomes text.
- **Completion:** a kind letter from `CompletionItemKind`: m method, f function, v variable or field, t type, k keyword, s snippet, and the default `·`. The label is shown without its parameter list. The detail goes right-aligned, and the selected item's signature and first doc sentence go in a footer line. The popup anchors at the start of the word being completed.
- **Signature help:** anchored to the opening parenthesis, above the caret line. The active parameter range from the server is bold and underlined, and "i of N" shows when there are several signatures. The doc is clamped to two lines.
- **Code-action glyph:** a bolt in the gutter on a line that holds a diagnostic carrying a fix, which is the code actions the server attached to the diagnostic when it published it (`codeActionsInline`; clangd does). It comes from the diagnostics already held for the file and issues no new request, so a server that attaches none shows no bolt.
- **Inline rename:** a `SingleLineEditor` rect over the symbol, prefilled and selected. The reach line ("7 references · 2 files") shows when prepareRename returns ranges.

### D5 Empty answers are status messages
`CompletionAssist`, `CodeActionAssist` and `NavigationAssist` stop setting popup errors for empty results. They post a **transient message**: a new single slot on `StatusBarModelService` (text, tone and expiry). It draws as the left-most right-aligned segment for 2 s, and its only scheduled frame is the one at expiry. No such host slot exists today; `WorkspaceStatusRegistry` holds plugin status items only, and this slot is host-owned and separate from it.

- A results surface (the references panel tab, the code-action list) opens only when results are non-empty.
- A genuine failure (timeout, server crash) is still a warning toast, keyed per server, so it shows once.
- The `LspResult<T>` outcome taxonomy already separates kEmpty from kTimeout, kUnavailable and kProtocolError, so this is a routing change.

### D6 Menu availability: hide vs grey
Each menu and context-menu item declares a **context predicate** (does it ever apply here) separate from its **enabled predicate** (can it run now). The context inputs are:

- project kind (local or remote);
- host link state;
- whether a debug session exists;
- git availability (the three-state `GitAvailability`);
- the selection kind under the pointer.

A false context hides the item. A false enabled greys it, and `ActionAvailability::DisabledReason` becomes its tooltip, not label text. Separators collapse when a group empties.

**The debugger switch.** While `debug.enabled` is off, every debug item's context is false, so the Debug menu shows exactly one item: Enable Debugger. Nothing else turns the switch on. Start Debugging does not, because a stray F5 would then add the breakpoint gutter, the debug commands and hover-to-inspect for good by writing a user setting behind the user's back.

**Reveal in File Manager** has a false context in a remote project, so it is hidden there.

The menu is built when it opens, so nothing runs per frame. This reverses remote-projects §7.4, which measured greyed reasons into the popup width so the width would not move. With hiding, the width follows the visible items, and the menu is rebuilt only on open, so the jump that rule prevented does not happen while a menu is open.

The palette lists every command regardless of context. A command that cannot run shows its reason as dim detail and refuses with that reason.

### D7 Notifications: once, with Details
- `GitOperationService` stops calling `show_output_panel` on failure. The toast carries a `Details` action (the existing `ActionId::ShowOutput` with the channel id as its argument).
- The same rule applies to every service that auto-revealed an output channel. A sweep finds them through the `show_output_panel` callback name.
- The panel switches to an output channel in one place, `WorkspaceShell::ShowOutputChannel`. Only user-action paths call it: the Show Output command, a panel tab, the debug console, and the listing of a Find References the user asked for (it opens on a non-empty answer; an empty one posts "No references to <symbol>" instead). `CheckOnlyUserActionsRevealOutput` lists the callers.
- Info toasts expire after 4 s. Warnings and errors are sticky until dismissed or cleared by key, as today.
- A toast's actions are plain text actions; a toast holds no filled button.
- There is no notification history. It was cut on 2026-12-11: errors already stay until dismissed, and Details opens the raw output.

### D8 Banners
`EditorBannerState::Kind` gains two kinds:

- `HostDisconnected`: project-scoped, drawn across the editor column above the editor groups. Actions are Reconnect and Copy ssh command.
- `MergeStale`: tab-scoped, used by change 1's D9 banner, which should paint through this strip rather than its own.

`EditorBannerAction` gains `Reconnect`, `CopySshCommand` and `KeepMyEdits`; the external-change banner's `Keep` label becomes "Keep my edits", the same words as the merge banner.

The strip is a bar (`kHeaderHeight`) holding a sentence and at most three plain text actions (`kMaxEditorBannerButtons` goes from 4 to 3). It never holds a filled or boxed button. The external-change banner drops `Overwrite` and offers Compare, Reload and Keep my edits: Keep my edits re-baselines so the next save overwrites, which is what Overwrite did in one step. The read-only banner keeps Save As… and its own overwrite, which nothing else covers. The paint is a derived unit fingerprinted by kind, path and reason.

A connection failure no longer posts a sticky toast or opens a panel tab, and the welcome page no longer prints the error.

### D9 Status bar defaults
`StatusBarModelService` composes segments as follows:

- **host:** remote projects only. Host glyph, host name and state text from the connection states.
- **branch:** branch glyph, branch name and a dirty dot. Absent when `GitAvailability` is not `Repository`, so `scm-unknown` and `no-scm` disappear.
- **problems:** error and warn glyph counts. Absent at zero.
- **line-column.**
- **language.**
- **indent, encoding, line ending:** each only when it differs from the effective default (the configured indent, UTF-8, LF).
- **lsp:** only while a server is starting or indexing, or has failed (`LspReadinessSnapshot` Starting, Indexing, Failed). Absent when it is ready or idle: a passive query cannot tell an unconfigured server from one not yet started, so idle claims nothing.

Every segment keeps its control name (`status:branch`, `status:lsp` and so on), so a hidden segment is simply absent from the `ui` query. The default comparisons read the cached settings, one compare each, inside the existing segment caches.

### D10 Empty states
One host row type, `EmptyStateRow`, holds a sentence plus an optional action (`ActionId` and label). It is drawn in the normal text tone. The sidebar views, the search panel, Problems, Outline and Tests, and plugin views whose provider returns zero rows all use it.

Each view's toolbar items get a state predicate, so Stage All, Discard All and Sync hide outside a repository. The duplicate "No matches" is located (the second row comes from a separate count or summary line) and covered by a test that counts empty rows.

### D11 Tabs
- **Editor tabs:** the close glyph shows on the active and hovered tab. Otherwise a dirty dot (a new `DrawDirtyDotGlyph`) shows on dirty tabs. The label never carries "*". The window title uses "•", as it does now.
- **Overflow:** one trailing "N ⌄" button opens a list of the hidden tabs, which replaces the leading and trailing counters.
- **Terminal titles:**
  - Priority: an explicit rename (`terminal-rename [name]`), then the OSC 0/2 title when the program set one, then the command the terminal was started with (when it was started with one), then the folder basename. The launch command is known at start, so it needs no lookup; a task terminal named after its folder would read worse. Naming a tab after its foreground process was cut on 2026-12-11: local terminals have no such lookup, and adding one means polling `/proc`.
  - Title changes are coalesced to one per frame, and the tab label damages only its own unit.
  - The marks are the accent dot (unseen output on a background tab) and an error-tone prompt glyph with the exit code (failed last command, when shell integration reports it). Today's unexplained "■" is removed.
- **Output channels** sit after a divider in the panel strip, with the list glyph. They open only on request.
- **Project tabs** keep their tiles and use the dirty dot. The host is shown dim after the name.

### D12 Find widget
One `FindWidgetLayout`, built on `ToolbarLayout` from change 1:

- a disclosure chevron for replace;
- a field with four on/off toggles inside its right edge: `Aa` (case), `ab` (whole word) and `.*` (regex) as letters, which show what they match, and in selection as a glyph;
- the count ("3 of 11", or "No results" in the error tone with the field border in the error tone);
- Previous, Next and Close.

The replace row adds a field plus Replace and Replace all glyph buttons. Terminal find uses the same layout with replace and in-selection hidden. The existing find constants (`kFindWidget*`) move into this layout.

### D13 Problems, Outline, Welcome
- **Problems:** a file group row (name, dim dir, count) followed by message rows: a severity glyph, a message wrapped to at most two lines, and line:col right-aligned. Wrapping uses the cached line-break widths.
- **Outline:** the `documentSymbol` hierarchy as a tree, with the kind letter from D4. The selection follows the caret's containing symbol and is recomputed on caret line change only.
- **Welcome:**
  - Folder name, then `path · branch` (plus `· host` for a remote project).
  - START: action links with their chords.
  - RECENT: shown only if non-empty.
  - The filled action buttons and the separate shortcut list are removed.

### D14 Compact mode and display scale
- **Compact:**
  - The menu bar collapses to a ⋯ glyph button at the left that opens the menu list.
  - The title is centred and has no dirty marker.
  - Status bar drop order, applied only while the row does not fit: language, indent, encoding, line ending, then a transient message, the worktree count and startup mode, then the host state text (the glyph stays), then a shown LSP state. Branch, problems and Ln/Col always stay. Placement (`ForEachStatusBarSegmentRect`) measures each segment once and drops in this order, so paint, hit-testing and the `ui` query agree; the LSP stage exists because at half the breakpoint the kept segments plus an LSP state measure 384 px against a 344 px row.
- **Scale:** glyph primitives take the scale and draw strokes of `max(1, round(scale))` device pixels, snapped by `SnapToDevicePixels`. Dots scale with them. Separators and borders stay one device pixel.
- **Verification:** the `qa-scale` lane keeps its suite and monkey at 1.25 and 1.75, where rounding bugs show, and gains one pass at 2.0 that captures only the surfaces of both changes, with the redraw verifier on. The test gallery (change 1) covers every component and glyph at 1.0, 1.5 and 2.0.

### D15 Glyphs
New primitives in `WorkspaceShellRenderPrimitives.h`, in the change-1 style: bolt (code action), error (filled square), warn (triangle, shared with problems), dirty dot, host, chevrons left/right, in selection, replace, replace all, keyboard, reset (shared with discard). Case, whole word and regex are not glyphs; they stay the letters `Aa`, `ab` and `.*`. Each new glyph goes on the gallery's contact sheet for the user's approval.

## Risks / Trade-offs

- **Hiding menu items reduces discoverability for newcomers** → the palette lists everything with reasons, and the welcome links teach the main chords.
- **Settings as a tab collides with "one settings surface" tests and control-channel queries** (`settings` command, the `overlay` query) → the `settings` command opens or focuses the tab. The `ui` query reports it as `tab:<group>/Settings`, and QA flows that asserted the overlay are rewritten.
- **Status-bar segments disappearing breaks QA flows that click them** → the segment names stay. A flow that needs a hidden segment sets the non-default state first, or uses the palette.
- **Terminal titles from OSC can be noisy** (a shell that sets the title on every prompt) → coalesced per frame, and the label is truncated by `TruncateLabelView`.
- **Markdown renderer scope creep** → only code spans, fences, emphasis, links as plain text, and escapes. Anything else renders as text.
- **Overlap with change 1** → banners (D8) and the find widget (D12) depend on change 1's `ToolbarLayout` and merge banner. Land change 1 first.

## Migration Plan

1. Archive `workspace-chrome-redesign` after it lands (it in turn archives its prerequisites).
2. Primitives: glyphs and their sign-off, the scale rule, `EmptyStateRow` and its rule (pure, no user-visible change).
3. Status bar defaults, then notifications once, then banners: the cheap, high-visibility fixes.
4. Editor popups and empty answers.
5. Picker.
6. Settings tab, then the shortcuts tab and About.
7. Menus and context menus.
8. Tabs, then the find widget.
9. Problems, Outline, welcome, compact mode.
10. Scale verification across both changes, docs and media.

Each step is independently shippable and ends green on `tests`, `qa`, `qa-scale` (from step 2), and `perf-tests` after a paint or view-model hot path changes.

## Open Questions

- Should the file finder search hidden and ignored files on a second prefix (for example `!`)? The current proposal keeps today's index scope.
