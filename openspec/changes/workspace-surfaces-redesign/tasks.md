# Tasks

**How to run each phase:**
- Every phase ends green on `tools/run-checks.sh tests`, run from a private `MICROIDE_LOG_DIR`.
- After paint, damage, hover, focus or redraw work, also run `tools/run-checks.sh qa`.
- From phase 1 on, a task that adds or changes a surface also runs `tools/run-checks.sh qa-scale`.
- After view-model or render hot paths, also run `tools/run-checks.sh perf-tests`.
- Land one commit per task.
- The canvas https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22 is the visual reference (section "Every other surface": boards Pickers, Popups, Menus, Feedback, Tabs, Views).
- A command added here needs a README bullet and a regenerated man page (rebuild the binary first).
- The design system is `workspace-chrome-redesign`'s (its D12, phase 4A). Every task here follows it: sizes from `UiMetrics.h`, drawn marks, two text action styles, "N of M". A task that introduces a component adds its catalog entry to `guidelines/ui-shell.md` and its fixtures to the test gallery; a task that adds a glyph puts it on the contact sheet and gets the user's approval before a surface shows it without a label.

## 0. Prerequisites

- [x] 0.1 `workspace-chrome-redesign` is implemented and archived. Confirm that `openspec validate workspace-surfaces-redesign --strict` still passes against the updated `openspec/specs/`, and rebase any MODIFIED block whose source text moved.

## 1. Primitives

- [x] 1.1 Glyphs in `WorkspaceShellRenderPrimitives.h`, in the change-1 style:
  - bolt, error, dirty dot, host;
  - chevrons left/right;
  - in selection;
  - replace, replace all, keyboard.

  Case, whole word and regex stay the letters `Aa`, `ab` and `.*`.

  Warn and reset reuse the problems and discard glyphs. Verify with a paint test per glyph that it stays inside its rect, and with `CheckDrawPrimitivesConsultTheDrawRecorder`.
- [x] 1.2 Glyph primitives take the UI scale: strokes are `max(1, round(scale))` device px and dots are twice that, snapped with `SnapToDevicePixels`; borders and separators stay 1 device px. Verify with paint tests at 1.0, 1.5 and 2.0 that count stroke widths in a `SoftwareCanvas`, and with a `qa-scale` capture of the change-1 rail and dock.
- [x] 1.3 `EmptyStateRow` (sentence plus optional `ActionId` action, drawn as a plain text action) as a shared row type with its paint, in the default tone. Add the rule that empty rows in sidebar and panel views go only through it, with fixtures both ways and `RequireRuleTarget`. Verify with a unit test and a paint test that it never uses the error tone.

- [ ] 1.4 Add to `UiMetrics.h` the tokens this change's surfaces need (the popup's maximum columns, the picker's width bounds, the toast width), each in the task that first uses it. Verify that the size ratchet's cap does not rise.

## 2. Status bar, notifications, banners

- [x] 2.1 `StatusBarModelService` composes the segments as follows (design D9):
  - The host segment shows for remote projects only.
  - The branch segment shows a dirty dot, and is absent unless `GitAvailability::Repository`.
  - Problem counts use glyphs and are absent at zero.
  - Indent, encoding and line ending show only when not the default.
  - The LSP segment shows only when the server is not ready.

  Verify with `StatusBarModelService` tests for a clean repo, a dirty repo, a non-repo folder (no `scm-unknown` and no `no-scm`), a CRLF file, a language without a server, and a starting server. Also check that the `ui` query omits hidden segments and keeps the names of shown ones.
- [x] 2.2 Add a host-owned transient message slot on `StatusBarModelService`: text, tone, and 2 s expiry, scheduling only the expiry frame. Verify with a test that posting, replacing and expiring derive damage only for the slot's unit, and that a settled frame derives none.
- [x] 2.3 Rewrite the compact-mode drop order (spec: workspace-status-bar). Verify with layout tests at the compact breakpoint and at half of it.
- [x] 2.4 Notifications are said once:
  - `GitOperationService` stops calling `show_output_panel` on failure and adds `Details` (`ActionId::ShowOutput` with the channel id).
  - Sweep every other caller of `show_output_panel` and apply the same change.
  - Info rows without actions expire after 4 s.

  Verify with a test that a failed push leaves the panel closed and the toast carries Details, and with a grep-style architecture rule that only user actions call `show_output_panel`.
- [x] 2.5 Banners:
  - Add `EditorBannerState::Kind::HostDisconnected`, drawn across the editor column above the groups.
  - Add `EditorBannerAction::{Reconnect, CopySshCommand, KeepMyEdits}`.
  - The external-change banner's Keep reads "Keep my edits", and its Overwrite action is removed; `kMaxEditorBannerButtons` goes from 4 to 3.
  - Connection failures post no sticky toast, open no panel tab and print nothing on the welcome page.
  - Add the rule that a banner-like strip is painted only through the banner strip, with fixtures both ways and `RequireRuleTarget`.

  Verify with tests driven by the remote connection state machine (fake transport): refused → one banner plus the segment and no notification; recovery → banner gone. Add a test that Keep my edits followed by a save writes the buffer over the changed file, and that no banner holds more than three actions. Also run a `qa` redraw check of the banner appearing and clearing.

## 3. Editor popups

- [x] 3.1 Add a markdown-to-runs renderer for server text: code spans, fences highlighted with the editor tokenizer, emphasis, links as text, and unescaping. It runs once per response. Verify with unit tests including `\_\_THROW` → `__THROW`, nested fences and a 64 KiB document, all under the allocation counter.
- [x] 3.2 Shared popup frame: no title row, 60-column maximum, below the target or flipped above. Verify with layout tests for the flip at the bottom edge and the right edge.
- [x] 3.3 Hover layout: signature line, prose, dim footer (source · next key). Verify with a shell test against a stub LSP hover response, and a paint test.
- [x] 3.4 Completion:
  - kind letter column (from `CompletionItemKind`);
  - label without parameters, with match highlight;
  - right-aligned detail;
  - footer line for the selected item;
  - anchored at the word start.

  Verify with a test that the popup x stays fixed while typing within the word, and with a perf scenario showing no per-frame allocation while open.
- [x] 3.5 Signature help: anchored to the opening parenthesis, above the caret line, never covering it; active parameter bold and underlined; "i of N"; doc clamped to two lines. Verify with a layout test that the popup rect never intersects the caret line, using the stub LSP.
- [x] 3.6 Gutter bolt on lines with a fix-it or cached code action, derived from held diagnostics. Verify with a test that a diagnostic with a fix shows the glyph and that the stub LSP saw no extra request, plus a row-key damage test.
- [x] 3.7 Inline rename input over the symbol, plus the reach line from prepareRename. Verify with a shell test (F2 → input rect equals the symbol rect, Enter applies, Esc cancels) and a control-channel flow.
- [x] 3.8 Empty answers (`kEmpty`) from completion, code actions and references post the transient message, open nothing, and create no references tab. Verify with tests for each, and update the QA flows that expected the popups or the tab.

## 4. Picker

- [x] 4.1 Add a pure `PickerLayout`: header row with the input and the count, and no mode chip (the placeholder names the mode); up to 12 rows; window anchoring with `clamp(560, 0.5w, 760)` width. Verify with layout tests with the panel at 0 % and 50 %: same rect.
- [x] 4.2 Prefix modes (`>`, none, `@`, `#`, `:`) as a query rewrite over `CommandPalette`, `FileFinder` and `QuickPick` (DocumentSymbol, WorkspaceSymbol) and go-to-line; Backspace on an empty prefixed query returns to files. Verify with shell tests for every transition and the control-channel `overlay` query.
- [x] 4.3 Row anatomy and highlight spans for visible rows only, in a reused buffer, with recents first on an empty query. Verify with a perf-tests scenario: open picker, type 5 characters; allocations bounded and zero while settled.

## 5. Settings, shortcuts, About

- [x] 5.1 Settings as an editor tab kind: rename `SettingsOverlayService` to `SettingsViewService` and delete `ComputeSettingsOverlaySurfaceRect`; `settings` opens or focuses the tab. Verify with shell tests (open, focus existing, Ctrl+W closes) and the `ui` query reporting the tab. Update `CheckOverlayDismissalIsCentralized` targets if the overlay path goes away (`RequireRuleTarget`).
- [x] 5.2 Settings rows:
  - User | Project pick-one control, the chosen segment marked with the accent bar;
  - name, description and control;
  - neutral dot and reset glyph on modified rows;
  - category counts;
  - Modified only.

  Verify with tests for scope writes, reset, filter counts, and the allocation-bounded requirement (idle frames allocate nothing).
- [ ] 5.3 Keyboard Shortcuts tab: binding rows (command, chord, when) and a filter that matches the label, the chord text and the when-context. Verify with tests that view single-key bindings become rows, and that typing `ctrl+k` lists the bindings that start with Ctrl+K.
- [ ] 5.4 About on the existing prompt surface, with version facts and a Copy version info text action; no dialog component is added. The Help menu gets separate Keyboard Shortcuts and About items. Verify with a test of the clipboard text and the menu items.

## 6. Menus and context menus

- [x] 6.1 Add a context predicate beside the enabled predicate for every menu-bar and context-menu item. Hide on a false context; grey on false enabled, with `DisabledReason` as the tooltip only; collapse separators. Verify with `WorkspaceMenuRegistry` tests for a local project, a connected remote project, no session versus a paused session, and a repo versus a non-repo. The `tools/qa` `menu-clicks` scenario must still click every visible row.
- [x] 6.2 Debug menu: while `debug.enabled` is false it shows exactly one item, Enable Debugger, and no other command turns the switch on. Verify with a menu test from `debug.enabled=false` (one item) and a shell test that Start Debugging from the palette refuses with its reason and leaves the setting false.
- [x] 6.3 The palette lists every command and shows the reason as detail for commands that cannot run. Verify with a test choosing a refused command.
- [x] 6.4 Context menu order and content for the editor, tree folder and tab. New commands: Find in Folder, Open Terminal Here, Reveal in File Manager (through `ProjectBackgroundExecutor` and the platform opener, never a synchronous subprocess; hidden in a remote project). Verify with menu-content tests and the `context-menus` QA sweep, plus README and man page entries.
- [x] 6.5 Update `dev-docs/design/remote-projects.md` §7.4: the dimmed-reason rule is reversed, and the segment uses the host glyph.

## 7. Tabs and find

- [ ] 7.1 Editor tabs: × on active or hover, dirty dot otherwise, no "*" prefix, accent top edge, dim active tab in unfocused groups. Verify with tab-strip paint and damage tests (dirtying a background document damages only that tab unit).
- [ ] 7.2 Tab overflow: one trailing "N ⌄" list button replaces the counters. Verify with layout tests at 3, 10 and 30 tabs and a QA flow choosing a hidden tab.
- [ ] 7.3 Terminal tab titles (explicit name, then OSC title, then folder; no foreground-process lookup), coalesced per frame; marks limited to the accent dot for unseen output and the error-tone prompt glyph for a failed last command. Verify with terminal tests feeding OSC 0/2 and an exit code; and with a damage test that one title change damages one unit.
- [ ] 7.4 Output channels after a divider with the list glyph, opened only on request. Verify with a test that writing to a channel does not change the active panel tab.
- [ ] 7.5 Project tabs: dirty dot, host dim after the name. Verify with a paint test.
- [ ] 7.6 `FindWidgetLayout` on `ToolbarLayout`:
  - replace disclosure;
  - in-field on/off toggles: the letters `Aa`, `ab`, `.*` and the in-selection glyph, each with a neutral fill when on;
  - "i of N" and "No results" in the error tone;
  - Previous, Next and Close.

  Terminal find uses it with replace and in-selection hidden. Move the `kFindWidget*` constants into it. Verify with layout tests, the find-state QA flows, and a test that collapsing replace keeps both fields.

## 8. Views, welcome, compact

- [ ] 8.1 Empty states through `EmptyStateRow` in Changes, Search, Problems, Outline, Tests and plugin views. Hide toolbar items that cannot work in that state. Fix the duplicate "No matches". Verify with view tests counting exactly one empty row each, and the non-repo Changes test (no Stage All, Discard All or Sync).
- [ ] 8.2 Problems grouped by file: severity glyph, message up to two lines, `line:col`. Verify with view-model tests and a perf scenario with 2,000 diagnostics.
- [ ] 8.3 Outline tree with kind letters and caret following (recomputed on caret line change only). Verify with a test that caret moves within a line do not recompute.
- [ ] 8.4 Welcome page: folder, path · branch (· host), START links with chords, RECENT only when non-empty, and no connection error. Verify with a paint test and the welcome QA flow.
- [ ] 8.5 Compact mode: the menu collapses to a ⋯ glyph button, the title is centred without a dirty marker, and the status bar keeps branch, problems and Ln/Col. Verify with `LayoutModeService` tests and the `qa` lane in compact mode.

## 9. Scale, docs and media

- [ ] 9.1 Add a 2.0 pass to the `qa-scale` lane, beside its 1.25 and 1.75 runs, that captures only the surfaces of both changes (rail, dock, debug pane, merge header, picker, settings tab, popups, menus, banners, tabs, find, Problems, welcome) with the redraw verifier on. Verify that the lane is green, then read its captures for stroke widths.
- [ ] 9.2 Docs:
  - `dev-docs/project/implementation-guide.md` (picker, settings tab, banners, status bar rules);
  - `dev-docs/project/architecture-invariants.md` (the `show_output_panel` rule);
  - README and man page for every new command.

  Verify with the doc-sync tests.
- [ ] 9.3 Regenerate `docs/media` with `tools/capture-media.sh`, then check each screenshot against the canvas boards.
