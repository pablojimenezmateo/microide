## Context

The design was settled with the user on 2026-12-10. Every board referenced below is on the canvas https://claude.ai/artifact/Css7hraHuVwTigNQqbAt22:
- Sidebar: "A — CHOSEN" and "Where every view goes in A".
- Debug pane: "Debug D2 — CHOSEN".
- Toolbars: "Toolbars".
- Merge header: "Merge header".
- Separators: "Text separators".

- Design system: "Design system" (D12).

The canvas is a visual reference. These specs are the contract. A review with the user on 2026-12-11 settled the points where the boards disagree with each other or with the app's minimalism; D12 records them, and they override the boards:
- A board that shows a bordered text button, a mark typed as a character (`◆ ✓ × ↑ ⌄`), `ns / fn / var` kinds, "1/1" or "Keep mine" is superseded on that detail.
- The folded dock shows no CPU figure (D3).

Current state:
- **Sidebar views.** `SidebarMode` has 11 values and the mode row has `kSidebarModeRowTabs = 4` (Agents, Project, Search, Git) plus a ⋯ menu. Contextual views (Host, Changed on Host, Conflicts) appear on their own.
- **Layout.** `ComputeLayout` gives the bottom panel the full window width, except when maximized. `panel-maximize-keeps-chrome` already made the maximized panel take the editor column, with the sidebar and debug pane beside it. The right pane copies `layout.sidebar.y/h`.
- **Debug pane.** It has four icon tabs (`DebugPaneMode`). Watch draws `DrawSearchGlyph` and Breakpoints draws a 2 px dot.
- **Merge toolbar.** It is laid out and hit-tested by label string (`ComputeMergeSecondaryToolbarButtonRect(..., "Mark Resolved")`, `hit("Unresolved")`).
- **Stale merge state.** `MergeResultState::Stale` has two causes, `index_stale` and `external_result_stale`. Validation tells the user to "refresh the resolver", but no action does that.
- **Breadcrumb.** The compare breadcrumb is `"path  |  from -> to"`, and `WorkspaceShellMouse.cpp:274` parses it back by finding `"  |  "`.

Constraints:
- Speed first, then correctness, then CPU and memory.
- Rendering stays host-owned, and repaint damage is derived (`DerivedDamage::Commit`).
- The shell's member file sits at its ratcheting cap, so new state lives on services.
- No comments in source.
- Icons are drawn with primitives, never image assets.

## Goals / Non-Goals

**Goals:**
- One layout rule: the side panes are full height and the bottom panel always sits in the editor column.
- Places you go (the rail) are kept apart from things happening (the dock). No view appears on its own.
- A zero-cost path: with no status reports and no host, the dock does not exist. A folded dock causes no host traffic.
- One toolbar mechanism keyed by `ActionId`, with overflow you can test without SDL.
- Merge stale state you can act on, and merge navigation that skips resolved conflicts.
- Separators with one meaning each, enforced by lint.
- One look across the app: one set of sizes, one meaning per mark, two text action styles, all enforced by rules that ratchet.

**Non-Goals:**
- No settings overlay redesign, command palette or Go to File changes, Git menu pruning, terminal tab titles or welcome buttons. These are audited on the canvas and are separate changes.
- No user-drawn or plugin-supplied icon images.
- No draggable section splitters in the debug pane or the dock.
- No change to the program status protocol or the remote activity protocol.

## Decisions

### D1 One panel rule in `ComputeLayout`
`layout.bottom_panel` always uses the editor column's x and width. `side_pane_bottom` is always `window_height - status_bar_height`. Maximized then only collapses the editor's tab strip, breadcrumb and surface, as it already does.
- **Alternative rejected:** a setting to keep the full-width panel. That means two geometries to test and a damage surface for each, and the user asked for one.
- **Consequence:** the terminal's column count follows the sidebar width.
  - Dragging the sidebar keeps the terminal grid at its old size, clipped or padded, until release, then resizes the session once.
  - Toggling the sidebar resizes once.
  - The maximized-panel path already resizes on sidebar toggle; reuse it.

### D2 Rail = places; plugin views get letter tiles
A rail model replaces the mode row:
- **Built-in places, in order:** Files, Search, Changes, Outline, Problems, Tests.
- **Plugin views:** after a divider, ordered and hidden through the existing `SidebarViewPolicy`.
- **Settings:** at the bottom.

Internal ids stay (`tree`, `search`, `git`, `outline`, `problems`, `tests`); only the labels change (Project → Files, Source Control → Changes). That keeps the control channel, persisted state and QA flows stable.

**Geometry.** The rail is 40 logical px wide with 38 px items, above the pointer-target minimums in `responsive-shell-layout`. When the items do not fit the height, the lowest-ranked ones move into a ⋯ rail item.

**Plugin items.** A plugin provider supplies a label, not an icon. Each plugin item draws the label's first letter as a tile, like project tabs. One generic plugin glyph for every plugin would make the items indistinguishable.

**Badges.** Each badge is an integer read from its producer:
- the change count from the git repository summary;
- the error count from `DiagnosticsStore`;
- the failed-test count from the tests provider.

Nothing is counted per frame. A rail item's damage fingerprint is place, active, hover, badge value and tone.

### D3 Live dock service and its cost
A `LiveDockService` owns the per-project folded/expanded state and the dock's view model. It is persisted per project.

**When the dock exists.** It is present only when at least one program status record exists in any open project, or the current project's host is connected. Otherwise its height is 0 and it commits no units.

**Folded.** One line of `kHeaderHeight`: "N need you" beside the accent dot, or "N working" when nothing needs the user, plus the host's name and connection state. The canvas mock shows a CPU figure folded; that is corrected here. A folded line never shows meters, because meters need an activity subscription, and `remote-host-activity` requires no requests while nothing shows them.

**Expanded:**
- The Agents roster: the existing row model, sort and wrapping, and its activation behaviour.
- Then, for a connected host:
  - the host row;
  - the CPU, Memory and Disk meters (the `host-view-meters` `MeterRow` model and colours);
  - a summary row, "server · N terminals · M processes", that opens the Host list (D4).

**Height and subscription.** The expanded dock takes at most 40 % of the sidebar's height and scrolls inside. It subscribes to host activity while expanded with a connected host, and unsubscribes when folded, hidden or disconnected.

**Repaints.** Roster rows are rebuilt only when the record table version changes (as today). Meter rows repaint only when their text or fill changes.

### D4 Host list is a panel detail opened on request
The full Host list (server, workspaces, terminals and processes, with Enter/Delete actions and Stop Host Server) is a panel detail with a back glyph in its header ("‹ Host · dev-box").
- **It opens** from the dock's summary row, from `Remote: Show Status` and from `sidebar-show host`.
- **The back glyph** returns to the last rail place.
- It has no rail item and never opens by itself, so the "no view appears on its own" goal holds.
- It reuses `RemoteHostActivityRows` unchanged. Its subscription follows it being open.

### D5 Changes absorbs the remote lists
The Changes panel shows these sections in order: Conflicts, Staged, Changes, Untracked, Outgoing. For a remote project it adds Host Conflicts (the mirror's conflicts) and Changed on Host.
- `remote-changes` and `remote-show-conflicts` open Changes and select that section.
- `remote-clear-changes` stays.
- The Changed on Host list keeps its own persistence (it outlives a restart today).

### D6 Retired view ids resolve; persisted ids map on read
| Old id | Resolves to |
| --- | --- |
| `agents` | expand the dock and focus its roster |
| `host` | the Host list |
| `host-changes` | Changes, at Changed on Host |
| `conflicts` | Changes, at Host Conflicts |

- A persisted `view_id` naming a retired id restores as `tree`.
- `kDefaultSidebarViewId` becomes `tree`.
- The persisted format does not change; this is a read-side mapping (forward-compatible per `persisted-state-format`).

### D7 Debug pane sections
The four `DebugPaneMode` painters become section bodies under one stacked layout:
- **Call Stack** takes its rows' height, up to 30 % of the pane.
- **Variables** takes the rest.
- **Watch and Breakpoints** are collapsed by default and show a count.

Collapse state persists per project. Sizes come from collapse state only, with no splitters.

**Header.** The pane header carries the step toolbar: continue/pause, step over, into, out, restart and stop, with the existing `Draw*Glyph` primitives. Under it is a one-line paused reason from the DAP `stopped` event ("Paused · breakpoint · main.cpp:9"). The toolbar floats in the focused editor pane only while the debug pane is closed.

**Rules that move:**
- `CheckTabSurfacesLayOutInTheFocusedPane` keeps the find widget. The debug toolbar's rule becomes "focused pane when the debug pane is closed, else the pane header". This is updated in `architecture-invariants.md` in the same change.
- The Variables content follows the selected frame, as today.

### D8 `ToolbarLayout`: pure, keyed by `ActionId`
`ToolbarLayout` lives at `src/workspace/ToolbarLayout.{h,cpp}`, the top-level shared vocabulary.

**Input:** the available rect, plus items with `ActionId`, glyph id, label, rank, kind (Primary, Glyph, Toggle, Text), enabled and toggled.

**Output:**
- placed rects;
- the overflow list (moved into ⋯ in rank order, lowest first);
- `HitTest(point) -> optional<ActionId>`.

Storage is a fixed-capacity `util::InlineVector`, so no allocation. It runs only when the surface's layout inputs change.

**How each kind is drawn** (D12):
- Primary: filled, at most one per surface.
- Text: a plain text action, no border.
- Toggle: text or glyph, with a neutral filled background when on.
- Glyph: a `kGlyphButtonWidth` × `kGlyphButtonHeight` button.

A pick-one control (User | Project in the next change) marks its chosen segment with the accent bar instead.

**Tooltips:**
- The text is the command label from `WorkspaceCommandRegistry` plus the bound chord from the keybinding registry, joined with `JoinHintSegments`, so tooltips match menus.
- They use the existing hover tooltip surface.
- Each item is one derived damage unit.

**Migration order:** the merge header first (removes label-string hit-testing), then the review header, the Source Control header and the Files header.

**Hunk actions** (mark reviewed, comment) are two glyph buttons drawn over the line-number gutter of the hunk's first row while that hunk is hovered or holds the caret. That row's line numbers are not drawn while the glyphs show. No column is reserved, so code never shifts and never loses width, and nothing paints over code.
- **Alternative rejected:** a reserved 48 px strip beside the gutter. It costs code width in every review for two buttons that show on one row at a time.
- **As built (6.4):** a tab that takes review marks keeps its line-number gutter at least two glyph widths (`kCompareHunkActionsWidth`), so both glyphs fit over it; the width is fixed for the tab, so hovering moves nothing. A marked hunk keeps its check glyph in place of the first row's line number after the pointer leaves: the glyph is the mark, which replaces the old text badge. The comment glyph shows only on hover or caret, and only while the hunk has no comment. The header row is one `ToolbarLayout` row (`TabHeader`, shared with the merge header): summary, then `Change N of M` and the reviewed count, then the previous/next glyphs and the Reviewed toggle, with ⋯ for what does not fit. Its damage units are the summary, the position and each button, so a selection step repaints the position and not the whole header.

A new lint, `CheckHeaderActionsUseToolbarLayout`, forbids hand-placed header buttons in the migrated surfaces. It uses `RequireRuleTarget` and fixtures both ways.

### D9 Merge navigation and the stale banner
**Navigation.** One rule for merge and review: Next and Previous go to the nearest item that still needs the user, wrapping, while any remain; once none remain they walk every item. An item already handled is revisited by clicking it.
- Merge: `MoveMergeSelection(±1)` moves among unresolved conflicts while `remaining > 0`. "Jump to next unresolved" remains an `ActionId` (Alt+] keeps working) but loses its header button.
- Review: `MoveCompareSelection(±1)` moves among unreviewed changes while any remain.
- **Alternative rejected:** merge skips and review walks everything. The two headers look the same, so their arrows must behave the same.

**The banner.** It is shown only in the Stale state, one per cause:
- **`index_stale`:** "Git's conflict state for this file changed." with **Reload**, which reopens the resolver from the index (the existing open path for that file).
- **`external_result_stale`:** "The merge result changed on disk after this merge opened." with:
  - **Reload:** discard the in-app result and load the disk file into the result, re-scanning conflicts;
  - **Keep my edits:** clear `external_result_stale` and re-baseline `disk_result_tick` and `persisted_output_baseline` to the current disk contents, so the next save overwrites.

The label is "Keep my edits", not "Keep mine": in a merge, "mine" reads as the Local side, and "my edits" can only mean the buffer. The file external-change banner takes the same label in `workspace-surfaces-redesign`.

The banner paints through the existing editor banner strip (`EditorBannerState`, `ComputeEditorBannerButtonRects`) as two new kinds, `MergeStaleIndex` and `MergeStaleResult` (one per cause, since their messages and actions differ), not through a merge-specific paint. A merge tab derives its banner from its own two flags; nothing is stored in `editor_banners`. Neither kind can be dismissed: the cause stays until Reload or Keep my edits. While a banner is up, the merge lays out below the strip. Its actions are plain text actions; a banner never holds a filled button (D12). `workspace-surfaces-redesign` D8 builds on that strip.

**When the index is stale.** A git conflict merge records, at open, this file's conflict state in the index: conflicted or not, the conflict kind, and `MERGE_HEAD`. A refresh marks the tab `index_stale` only when that per-file state differs, never because some other file or a plain refresh bumped the repository generation. If git data has not loaded yet at open, the first refresh with data sets the expectation. A Mark Resolved that microide performs itself moves the expectation to "not conflicted", so its own `git add` does not raise the banner. While stale, save and Mark Resolved are refused.

New `ActionId`s: `merge-reload` and `merge-keep-my-edits`. The validation messages that said "refresh the resolver" name the banner's action instead.

**Status line:** "Conflict 1 of 1 · 1 unresolved · 1 file". The result state word appears only for invalid ("conflict markers remain"). Dirty shows on the tab like any editor, and stale shows as the banner.

### D10 Separators as constants and a structured breadcrumb
`WorkspaceUiText.h` gains `kFactSeparator` (`" · "`, the hint separator), `kHierarchySeparator` (`" › "`) and `kDirectionArrow` (`" → "`).

**Breadcrumb.** The compare breadcrumb becomes a struct with separate path and sides fields. `WorkspaceShellMouse.cpp:274` reads the path field; it no longer cuts the label.

**Lint.** `CheckHintSegmentsUseTheSharedSeparator` extends to reject `" | "`, `"  |  "` and `" -> "` string literals in `src/workspace`, with fixtures both ways. Exempt:
- `control/` text that is protocol, not UI;
- tests;
- `tests/fixtures`.

### D11 Glyphs
New primitives go in `WorkspaceShellRenderPrimitives.h`, in the existing style: 1 px lines and 2×2 dots within ±5 px of the rect centre, drawn through `RenderClipStableLine` and `FillRectInDrawColor`, so they go through the draw recorder.
- **New:** outline, problems, settings, watch (eye), breakpoint (octagon), collapse, discard, comment, sync, up/down chevrons.
- **Reused:** folder, search, branch, check, prompt, ellipsis, plus and the debug step glyphs.

### D12 The design system
The screenshot pass showed one root cause behind most findings: each surface chose its own sizes and drew its own controls. This decision was first split across two changes (tokens here, lints and catalog in `workspace-surfaces-redesign`). The 2026-12-11 review moved all of it here, before phase 5, because the split had already let drift in: the rail, dock and Changes header landed with their own constants (`LiveDockService::kFoldedHeight = 30`, `SidebarRailPaint`'s `kGlyphSize` and `kPluginTileSize`, `GitSidebarHeaderLayout`'s `kInset = 10`) although they were meant to read only tokens.

**Tokens.** `src/workspace/UiMetrics.h` is the one home for UI sizes, in layout units and scaled like everything else:

| token | value | used by |
| --- | --- | --- |
| `kRowHeight` | 20 | every list row |
| `kControlHeight` | 22 | inputs, text actions, glyph buttons, the status bar |
| `kHeaderHeight` | 28 | the menu bar, panel headers, the breadcrumb, the find row, banners, the folded dock line |
| `kTabStripHeight` | 32 | the editor and project tab strips |
| `kGlyphButtonWidth` × `kGlyphButtonHeight` | 24 × 22 | glyph buttons |
| `kRailWidth` / `kRailItemHeight` | 40 / 38 | the rail |
| `kGapXs` / `kGapS` / `kGapM` / `kGapL` | 2 / 4 / 6 / 10 | every gap, padding and inset |
| `kAccentBar` | 2 | the selected mark |

`kBannerHeight` is deleted: a banner is a bar.

**Everything snaps now.** The code has seven strip heights today: menu bar 25, sidebar header and breadcrumb 26, bottom panel header 28, find row 24, banner and folded dock line 30, project tabs 32, editor tabs 34. Its spacing constants use 6 (22 times), 8 (21), 12 (15), 10 (13), 4 (7) and 16 (5). All of them move in this change:
- Each strip takes its token from the table. The status bar stays at 22 and reads `kControlHeight`. The editor column loses 3 px of height in total.
- Each 8 and 12 becomes 6 or 10, and each 16 becomes 10 or a sum of tokens. `kGapL` is the one content inset: text starts 10 from the left edge of every panel.
- A size with a single owner that no token names (a meter's height, the scrollbar thickness) stays a named constant in its layout unit and counts against the ratchet.
- **Alternative rejected:** snapping only heights now and letting spacing follow surface by surface. The user chose one visible change and one media regeneration over a long period with two rhythms on screen.
- **Alternative rejected:** adding 8 and 12 as tokens. That keeps two near-identical insets (10 and 12) legal.

**Tones.** One helper maps a tone (info, warning, error, accent, muted) to its foreground and background from `render::Theme` roles. Banners, toasts and the status bar use it. Colours were already disciplined (about 50 theme roles, 3 literals left); an `SDL_Color` literal cap holds at today's count.

**Marks are drawn, not typed.** The app has no image icons in chrome and keeps it that way. A mark that is not part of a sentence is a glyph primitive (D11), never a font character: a typed mark depends on the user's `editor.font_family` and never matches the 1 px strokes. Running text may hold letters, digits, `·`, `›`, `→` and `…` only. Known offenders to fix here: the banner's dismiss control is the letter "x" drawn as text (`WorkspaceShellRenderFrame.cpp`) while tabs use `DrawCloseGlyph`; the branch chip types `↑` and `↓`.

**Letters** stand in for a glyph in three ways only:
- one dim, unboxed letter for a symbol's kind (completion, Outline);
- a boxed tile for a thing the user named (a project, a plugin view);
- `Aa`, `ab` and `.*` in find, which show what they match.

**Bar and dot.**
- The 2 px accent bar means "the selected one" and nothing else: the active rail item, the active tab, the chosen segment of a pick-one control.
- A neutral dot means unsaved or modified.
- An accent dot means something wants attention: unseen output, a program that needs the user.

**Two text action styles.** One filled primary per surface, in its header or prompt. Everything else is a plain text action: banners, toasts, empty states, the welcome page, prompts. There are no bordered boxes and no destructive style; a destructive action is a text action ending in "…" that asks first. An on/off toggle shows "on" as a neutral fill. Today's bordered buttons (`ButtonTone::{Neutral, Accent, Destructive}`) ratchet to zero and are then deleted.
- **Alternative rejected:** keeping a bordered secondary style for banners and dialogs. Bordered text boxes are the habit this redesign set out to remove.

**Positions read "N of M"** everywhere: "Conflict 1 of 3", "Change 2 of 5", "3 of 11". Never "1/3".

**Catalog.** `guidelines/ui-shell.md` documents this vocabulary and each component with its states, tokens and owner (spec `ui-design-system`). `workspace-surfaces-redesign` adds the components it introduces.

**Enforcement.** Four rules, each with fixtures both ways and a `RequireRuleTarget` guard:
- **Sizes.** Count float declarations in `src/workspace` outside `UiMetrics.h` whose name ends in a size word (Height, Width, Size, Inset, Padding, Gap, Margin, Thickness, Slot) and whose value is a numeric literal. An expression of tokens is free. The cap is the count left after the migration and only goes down. A plain `constexpr float k…` count was rejected: it matches 289 declarations today including `kPi` and ratios, and it misses a `const float` or a name without the `k`.
- **Colour literals.** The `SDL_Color` literal cap.
- **Bordered buttons.** The count of call sites that draw one; down to zero, then the style is deleted.
- **Typed marks.** No mark character (`◆ ◐ ● ○ ◌ ✓ ✕ × ■ ▸ ▾ ⌄ ⌃ ‹ ↑ ↓ ⋯ ⇅`) in a `src/workspace` string literal. Exempt: `control/` protocol text, the operating-system window title, tests and fixtures.

**Gallery.** A test in `microide_tests` renders every catalogued component and every glyph in every state at 1.0, 1.5 and 2.0 under the draw recorder, from fixed fixture data. It fails on a draw outside its element and writes one contact sheet per scale into the lane's log directory (`SDL_SaveBMP` on the `SoftwareCanvas`, as `tests/support/RetainedRedraw.h` does). The user approves the glyph sheet once before any header in phases 5 to 7 replaces a label with a glyph. **Approved 2026-12-11:** the user approved every glyph on the 1.0x and 2.0x sheets rendered at 3dad0c620, the Watch eye and the Breakpoint octagon included.
- **Alternative rejected:** a hidden `ui-gallery` command and tab in the product. It needs a README bullet and a man page entry for something meant to be hidden, and the real surfaces are already captured at 2.0 by the `qa-scale` pass in `workspace-surfaces-redesign`.
- **Alternative rejected:** a retained widget toolkit. The shell's paint model (derived damage units, prepared snapshots) is the right one. What was missing was shared layout helpers and names, not an object tree.

## Risks / Trade-offs

- **Shell member and companion caps** → put new state on `LiveDockService`, `SidebarService` and the debug pane service. The shell gains glue only.
- **Terminal resize storms while dragging the sidebar** → resize once on release (D1). Add a test that a drag of N motion events produces exactly one session resize.
- **Renamed files make path-named lints vacuous** (`SidebarModeRowPaint` → rail paint) → repoint every rule target in the same commit, and use `RequireRuleTarget`/`ReadRuleTarget`.
- **QA flows and the soak name sidebar views and the mode row** (`tools/qa/flows_agents.py` and others) → the ids stay (D2, D6). Update flows that click mode-row geometry, and run the `qa` lane (redraw verifier) after each surface lands.
- **Pending changes overlap** (`host-view-meters`, `panel-maximize-keeps-chrome`) → archive both first; this change's MODIFIED blocks are written against their text.
- **Plugin letter tiles can collide** (two plugins starting with "T") → the tooltip carries the full label, and order is user-controlled through view policies. That is acceptable for the expected handful of plugins.
- **Dock height steals sidebar rows** → cap at 40 %, scroll inside, fold to one line.
- **Snapping every height and spacing moves every surface at once** → it is its own phase (4A) with nothing else in it: tokens first, then heights, then spacing, each a commit that ends green on `tests` and `qa`. Tests and QA flows that pin pixel geometry are rewritten against tokens, not new literals. `docs/media` is regenerated once, at the end of the phase.
- **Glyph-only headers depend on glyphs the user can tell apart** → the gallery's contact sheet is approved before phases 5 to 7 switch a label to a glyph. A glyph that fails the review keeps its text label until it is redrawn.
- **Removing bordered buttons touches surfaces the next change rewrites** → only the surfaces this change owns are converted here. The rest ratchet down as `workspace-surfaces-redesign` reaches them, and the rule stops new ones meanwhile.

## Migration Plan

Land in phases, each green on `tools/run-checks.sh tests`, with `qa` after any paint, damage or redraw work and `perf-tests` after view-model or render hot paths:
1. Layout rule (D1).
2. Glyph primitives (D11) and `ToolbarLayout` (D8), with unit tests.
3. Rail and panel (D2, D5, D6).
4. Live dock and Host list (D3, D4).
5. The design system (D12, task phase 4A): tokens and the snap, the tone helper, the four rules, the catalog, the gallery and the glyph sign-off. It lands before any further surface so that phases 5 to 7 are built under the rules.
6. Debug pane sections (D7).
7. Merge header and banner (D9), then the review, Source Control and Files headers (D8).
8. Separators and lint (D10).
9. Docs, README and man page, media regeneration, spec archive.

Rollback is a revert per phase. No persisted format changes, so older builds read newer state (unknown sidebar ids fall back to their default).

## Open Questions

None. Both earlier questions were settled with the user on 2026-12-11, as implemented:
- Outline and Tests always show on the rail, with an empty state when nothing serves the file. Rail positions never move.
- The Changes badge counts working-tree changes plus conflicts. Outgoing commits show in their section only.

Also confirmed then: Compact mode stands as specified (the rail stays, the panel is an overlay, the dock is a rail badge), and Regular mode gets no rail-only state; Ctrl+B is the one fold.
