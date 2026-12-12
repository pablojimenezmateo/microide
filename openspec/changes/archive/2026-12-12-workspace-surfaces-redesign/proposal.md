## Why

`workspace-chrome-redesign` fixed the sidebar, the debug pane, toolbars, the merge header and separators. A second headless screenshot pass on 2026-12-10 covered every other surface. It found the same habits there, and a few real defects:

- Quick open needs three header rows. The palette and Go to File are anchored to the editor area, so an open terminal squeezes them.
- Settings is sized as a fraction of the editor area (`ComputeSettingsOverlaySurfaceRect`: 0.72 × 0.66). With the terminal open it shows 3 of 101 settings. Keyboard Shortcuts and About open the same overlay, where one row holds nine key bindings in a sentence.
- Editor popups:
  - Hover and signature help print markdown escapes raw (`\_\_THROW`).
  - Signature help is drawn at the bottom-left of the pane, away from the caret.
  - Completion has no kind column.
  - An empty answer is either a red popup ("No completions available"), a titled popup ("Code Actions / No code actions available"), or a whole panel tab ("LSP References / No references found").
- Menus grey out what can never apply. In a local project, 12 of 13 Remote items are greyed, and 22 of 23 Debug items until "Enable Debugger" is set. The reason is appended to every greyed label.
- One failure is reported several times:
  - A failed push opens a "Git" panel tab with raw stderr and also shows a toast (`GitOperationService.cpp:100`).
  - A failed host connection shows the error on the welcome page, in a panel tab and in a toast.
- The status bar repeats defaults ("[clean]", "UTF-8", "LF"). It prints the internal token `scm-unknown` (`StatusBarModelService.cpp:73`), and it shows "LSP: Idle" for languages that have no server.
- Empty views use the error tone and repeat themselves:
  - A folder that is not a git repository shows "Git refresh failed: not a git re…" and then "Not a git repository", above Stage All / Discard All / Sync buttons that cannot work.
  - An empty search prints "No matches" twice.
- Tabs:
  - Every editor tab shows ×.
  - The dirty marker is "*" in a tab but "•" in the window title.
  - Three terminal tabs all read "bash".
  - Output channels open in the terminal strip by themselves.
- The find widget uses letter toggles (Aa ab .* ≡) and boxed "Replace"/"All" words, and it has no visible no-match state.
- Problems rows cut both the message and the path, and show no severity or position. Outline is a flat list that spells out each symbol's kind.
- The welcome page uses a third button style (filled magenta blocks), next to a separate shortcut list.
- Compact mode keeps only "main [clean]" in the status bar.
- `qa-scale` runs at `ui.scale` 1.25 and 1.75 and never at 2.0, the scale of the user's desktop.

The designs are on the same canvas, https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22, under "Every other surface" (boards Pickers, Popups, Menus, Feedback, Tabs, Views).

## What Changes

- **Built on the design system.** `workspace-chrome-redesign` owns it (its D12 and spec `ui-design-system`, moved there on 2026-12-11): the size tokens and their ratchet, the tone helper, drawn marks, the bar and dot meanings, the two text action styles, "N of M", the catalog and the test gallery. This change follows those rules on every surface, adds the components it introduces to the catalog and the gallery (empty-state row, toast, popup frame, picker, field, tab, menu, status segment), and adds two rules of its own: banners only through the strip, and empty rows only through `EmptyStateRow`.
- **BREAKING** One **quick-open picker** replaces the separate Palette, Go to File, Go to Symbol and Go to Line layouts.
  - The first character picks the mode: `>` commands, none for files, `@` symbols in the file, `#` workspace symbols, `:` line.
  - The header is one row: the input and the count. There is no mode chip; the prefix character and the empty input's placeholder name the mode.
  - The picker anchors to the window and fits its rows.
- **BREAKING** **Settings opens as an editor tab** instead of a modal overlay.
  - One User | Project pick-one control replaces the per-row scope button.
  - A row shows the name, a one-line description and the control. Modified rows carry a neutral dot and offer reset.
  - Categories show counts, and a Modified-only filter is added.
- **BREAKING** **Keyboard Shortcuts** becomes a table tab (Command · Keys · When) with a text filter that also matches chord text. **About** shows on the existing prompt surface. The Help menu gets distinct items for each.
- **Editor popups:**
  - Hover shows a highlighted signature line, prose, and a dim source footer.
  - Completion gets a one-letter kind column and a detail line, and it anchors at the word start.
  - Signature help sits above the caret line with the active parameter underlined.
  - A bolt glyph appears in the gutter on lines that have a fix.
  - Rename is an input over the word.
  - Markdown is rendered, never printed raw.
- **BREAKING** **Empty answers are status messages.** No completions, no code actions and no references give a 2 s status-bar message. A results tab opens only when there are results.
- **BREAKING** **Menu availability:** an item that can never apply in the current context is hidden, and an item that does not apply right now is greyed with its reason in the tooltip. This reverses the "reason after the label" rule in `dev-docs/design/remote-projects.md` §7.4. While the debugger is switched off, the Debug menu shows exactly one item, "Enable Debugger"; no other command turns the switch on.
- **Context menus** lead with what the thing under the pointer can do:
  - The language actions come first in the editor when a server is ready.
  - The tree folder menu gains Find in Folder, Open Terminal Here and Reveal in File Manager (local projects only).
  - Close comes first on a tab.
- **BREAKING** **Notifications:**
  - A failure is said once, as one toast with up to two actions, one of which is Details (it opens the output channel).
  - An output channel no longer opens by itself.
- **Banners:** every persistent state uses the existing editor banner strip.
  - New kinds: `HostDisconnected` (across the editor column) and `MergeStale` (the merge tab, from `workspace-chrome-redesign` D9).
  - A banner holds a sentence and at most three plain text actions, never a filled or boxed button.
  - "Keep" becomes "Keep my edits" on the external-change banner, and its Overwrite action goes: Keep my edits followed by a save does the same.
  - Connection failures move from sticky toasts to the banner and the status-bar segment.
- **BREAKING** **Status bar** shows only what differs from the default.
  - Left side: host (remote projects only), then branch with a dirty dot.
  - Right side: problem counts with glyphs, Ln/Col, language. Encoding, line ending and indentation appear only when they are not the defaults.
  - The language server segment appears only when the server is not ready.
  - `scm-unknown` and `no-scm` are never shown.
- **Empty states** are one line in the normal tone plus at most one action, never red, and they name what is empty. A view hides toolbar actions that cannot work in its state. The duplicate "No matches" line is fixed.
- **Tabs:**
  - Editor tabs show × on the active and hovered tab, and a dirty dot otherwise. The "*" prefix and the boxed overflow counters go; one "N ⌄" overflow list replaces the counters.
  - Terminal tabs are titled by an explicit name, else the title the program set, else the folder, and carry only two marks: unseen output and failed last command.
  - Output channels sit after a divider.
  - Project tabs use the dirty dot.
- **Find widget:** the option toggles move inside the field (`Aa`, `ab` and `.*` stay letters; in selection becomes a glyph), the count reads "3 of 11", and a no-match state appears. Replace is a disclosure. The terminal uses the same widget.
- **Problems** groups by file and shows two-line messages with severity and line:col. **Outline** is a tree that follows the caret.
- **Welcome** shows actions as links with their keys, the folder with path · branch (· host), and recent files only when there are any.
- **Compact mode** keeps branch, problems and Ln/Col in the status bar, and the menu collapses into a ⋯ glyph.
- **Display scale rule:** glyph strokes are `max(1, round(scale))` device pixels, hairlines stay one device pixel, and the `qa-scale` lane keeps its 1.25 and 1.75 runs and gains a 2.0 pass over every surface in this change and in `workspace-chrome-redesign`.
- **Remote link:** one status-bar segment shows host and state with a host glyph. Only the down state adds a banner, and only the sign-in state asks for input (it focuses the existing ssh sign-in terminal).

## Capabilities

### New Capabilities
- `quick-open-picker`: one picker, prefix modes, one-row header, window anchoring, row anatomy, recents.
- `keyboard-shortcuts-view`: the shortcuts table tab and About on the prompt surface.
- `editor-popups`: hover, completion, signature help, code-action gutter glyph, inline rename, markdown rendering, empty answers as status messages.
- `menu-availability`: hide vs grey, reason tooltips, context menu content and order.
- `surface-banners`: one banner strip for every persistent state and its kinds.
- `tab-strips`: editor, panel and project tab marks, terminal titles, output channel placement, overflow.
- `find-widget`: one find/replace widget for editor and terminal.
- `place-views-content`: Problems, Outline and empty-state rows, and the welcome page.
- `display-scale-rendering`: the glyph and hairline scale rule and its verification.

### Modified Capabilities
- `settings-overlay-surface`: Settings becomes an editor tab with one scope toggle, modified markers and counts.
- `workspace-status-bar`: the segment list shows only non-default facts, there is a host segment, LSP shows only when not ready, and the compact drop order changes.
- `notification-actions`: one toast per failure with Details, and no output channel opened by itself.
- `remote-connection-lifecycle`: failures surface as the banner plus the status segment instead of sticky rows.
- `ui-command-labeling-and-discoverability`: the source-control segment shows clean/dirty with a dot. Empty states are not errors.

## Impact

- **Prerequisite:** `workspace-chrome-redesign` lands first, and is archived first. This change builds on its rail, `ToolbarLayout`, glyph primitives, banner use for merge stale, and separators.
- **Design system:** owned by `workspace-chrome-redesign`. Here: the tokens this change's surfaces need (`UiMetrics.h`), new catalog entries in `guidelines/ui-shell.md`, new gallery fixtures in `microide_tests`, and two rules in `tests/architecture/`.
- **Pickers:** `OverlayMode::{CommandPalette,FileFinder,QuickPick}` keep their data paths and share one layout and paint (`ComputeOverlaySurfaceRectImpl` callers, the palette and finder render TUs).
- **Settings and help:** `SettingsOverlayService` becomes `SettingsViewService`, opened as an editor tab kind. `LayoutHelpAboutOverlay` (`RenderViewModelBuilder.cpp:1896`) is split into a shortcuts tab and an About dialog. `ComputeSettingsOverlaySurfaceRect` is deleted.
- **Popups:** `WorkspaceShellHoverPopup.cpp`, `CompletionAssist.cpp:381`, `CodeActionAssist.cpp:197`, `WorkspaceEditActionExecutor.cpp:57,71`, `NavigationAssist.cpp:274`, the rename prompt.
- **Menus:** `WorkspaceMenuRegistry.cpp`, the action availability rules (`ActionAvailability::DisabledReason`), the context-menu builders.
- **Feedback:** `NotificationService`, `GitOperationService.cpp:100` (`show_output_panel` on failure), `EditorBannerState` and `EditorBannerAction` (`WorkspaceProjectState.h:481`, `WorkspaceLayout.h:328`), `StatusBarModelService.cpp`.
- **Tabs and find:** `TabStripPaint.h`, `BottomPanelHeaderPaint.h`, the terminal title source, `ComputeFindWidget*` (`WorkspaceLayout.cpp:1237`).
- **New commands:** Find in Folder, Open Terminal Here and Reveal in File Manager. `keyboard-shortcuts` and `about` already exist and get their own surfaces. Each new command needs a README bullet and a regenerated man page.
- **Docs:** `dev-docs/design/remote-projects.md` §7.4 (dimmed-reason rule reversed, segment glyph), `docs/media` regenerated with `tools/capture-media.sh`.
