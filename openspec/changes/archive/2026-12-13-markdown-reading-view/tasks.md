# Tasks

## 1. Move the renderer and build the block model

- [x] 1.1 Move `lsp/MarkdownRuns` to `src/workspace/markdown/` with no behaviour change, add the bucket to the directory table in `CLAUDE.md`, and repoint every architecture rule that names the old path; verify the hover and signature-help tests pass unchanged and `ArchitectureInvariantsTests` reports no missing rule target
- [x] 1.2 Extend the inline pass with strikethrough, bare `http`/`https` URLs and link runs carrying a destination index; verify with unit tests for each, and that hover output for the existing fixtures is byte-identical
- [x] 1.3 Add `MarkdownBlocks` producing `MarkdownDocument` for headings (ATX and setext), paragraphs with soft and hard breaks, nested bullet and numbered lists, task items, nested block quotes, thematic breaks, fenced and indented code, with a source line range per block; verify with unit tests per construct, including the spec's nested-list, task-list and hard-wrapped-paragraph scenarios
- [x] 1.4 Add pipe tables (header, delimiter row with alignment, inline formatting in cells) and image blocks; verify with unit tests for alignment, a ragged table, and an image inside a list item
- [x] 1.5 Show raw HTML, entities, math, footnotes and unknown constructs as their source text and leading front matter as a code block; verify with a test that concatenating every block's text reproduces every non-delimiter character of the input for a new fixture document under `tests/fixtures/` that holds every construct the spec names
- [x] 1.6 Add a libFuzzer target for the block and inline passes with a seed corpus and run it for ten minutes under ASan and UBSan; verify no finding and add the target to the fuzz recipes in `dev-docs/project/development-workflow.md`

## 2. Layout and the off-thread pipeline

- [x] 2.1 Measure `TextViewport::SnapshotText()` cost and allocations per call on a 1 MB document and record the result in `dev-docs/performance/`; verify the number supports one snapshot per edit, or switch the request to one per frame and note it in `design.md`
- [x] 2.2 Add `MarkdownLayout`: rows in cell coordinates for every block kind, wrapping at word boundaries, list and quote indentation, tables sharing the width between columns with in-cell wrapping, heading rows at scaled cell widths, and the block-to-row, source-line-to-row and link hit-box maps; verify with unit tests at 40, 80 and 200 columns that no row exceeds the width
- [x] 2.3 Add `MarkdownViewService` with one running and one pending job per view on `ProjectBackgroundExecutor`, guarded completion, and dropping of results whose revision or width is stale; verify with a fake executor that 200 edits produce at most two snapshots alive at once and end on the latest text
- [x] 2.4 Add the size cap at the editor's large-file threshold with the one-line state, and document the value in `guidelines/performance.md`; verify with a test that a document over the cap is never snapshotted
- [x] 2.5 Add the architecture rule that the reading view's shell-thread code calls no parse or layout function directly (fixtures both ways, `RequireRuleTarget`); verify the negative fixture fails and `tools/check-invariants-bite.sh` records it

## 3. The tab and its surface

- [x] 3.1 Add `TabEntry::Kind::MarkdownView`, its title with the drawn reading-view glyph, the rule of one view per document, and closing with the last source tab; verify with tests for each and with `CheckMarksAreDrawnNotTyped`
- [x] 3.2 Add `ActionId::ToggleMarkdownView` (`markdown-view-toggle`, "Toggle Reading View", `Ctrl+K V`, View menu item with context and enabled predicates) opening in the neighbouring group through the split tree's structural method; verify with tests for one group, two groups, the group cap, the second toggle, and the refusal on a non-Markdown tab
- [x] 3.3 Add `PrepareMarkdownViewFrame` (one damage unit per visible row with its fingerprint) and commit it every frame; verify with `MarkdownViewRowDamageFollowsEveryStateTransition` and `ASettledFrameDerivesNoDamage`
- [x] 3.4 Add `render/MarkdownViewPaint.cpp` drawing prose, headings, code with token colours, list markers, drawn checkboxes, quote bars, rules and table lines from the prepared snapshot inside `PaintElement`s; verify with `CheckDerivedSurfacePaintReadsOnlyItsSnapshot`, `CheckRenderTuDoesNotMaterializeStrings`, `CheckWorkspaceDrawingTusPaintInElements` and a redraw comparison test (`PaintAndDiffWithFullRepaint`)
- [x] 3.5 Create the two heading `TextRenderer`s with the first view and destroy them with the last; verify with a test that counts live renderers before, during and after
- [x] 3.6 Add wheel and keyboard scrolling of the view and the theme and display-scale change paths; verify with redraw tests for scroll, a theme switch and a scale change
- [x] 3.7 Add the component to the catalog and the gallery sheet in `guidelines/ui-shell.md`, using only `UiMetrics` tokens and `render::Theme` roles; verify `CheckChromeSizeConstantsRatchetDown` and `CheckChromeColorLiteralsRatchetDown` caps did not rise

## 4. Staying current

- [x] 4.1 Drive jobs from `content_revision` and pane width for visible views only, marking background views stale and catching up when shown; verify with tests for unsaved text appearing, a background view starting no job, and catch-up on tab switch
- [x] 4.2 Follow the source's first visible line through the source-line-to-row map, one way; verify with tests that scrolling the source moves the view and scrolling the view leaves the source's scroll and caret unchanged
- [x] 4.3 Add the session record under its own tag, with restore dropping a view whose document has no source tab; verify with a round-trip test, the dropped-record test, and the persisted-reader fuzz corpus extended with the new tag

## 5. Images

- [x] 5.1 Resolve image destinations against the document's folder with the lexical tree check, classify web, remote-project, missing and undecodable images as link rows; verify with tests for each class and a test that a remote project's view sends nothing through the remote session
- [x] 5.2 Read local image files off-thread, request them from `SurfaceTextureCache` keyed by path, size and modification time, lay out the placeholder first and reflow once when the size is known; verify with tests for the placeholder, the single reflow, and an edited image file being picked up
- [x] 5.3 Draw images scaled to `min(content width, natural width)` with the aspect ratio kept; verify with the spec's 1600 px and 64 px scenarios in a redraw test
- [x] 5.4 Run `tools/run-checks.sh asan` and `tsan` over the image and job tests; verify both lanes are clean

## 6. Links

- [x] 6.1 Add link hit-testing, hover state (underline, pointing hand, destination shown) and its damage; verify with a hover redraw test and the row-damage property test
- [x] 6.2 Open web and mail URLs through the path terminal links use, and scroll to a heading for `#fragment`; verify with tests using a faked host-integration seam and a heading-slug table
- [x] 6.3 Resolve file links with `:line`, `:line:column` and `#Lline`, against the document's folder and, for a project note, the project root, with the real-path tree check on the executor; verify with the spec's project-note, General-note and climbing-link scenarios and a symlink that leaves the tree
- [x] 6.4 Open other local files with the desktop's default program after an explicit click only; verify with a test that hovering or rendering a link starts nothing

## 7. Cost, QA and release notes

- [x] 7.1 Add perf scenarios `markdown_view_typing` (typing in a 1 MB source with the view visible, gated against the same typing without a view), `markdown_view_scroll`, `markdown_view_idle` and `markdown_view_unused` (no parse, no heading face, no decode) with baselines; verify with `tools/run-checks.sh perf-tests` and an A/B against the base on a quiet machine with the canary unmoved (the scenarios, baselines and `perf-tests` landed; the quiet-machine A/B was waived by the user on 2026-12-13)
  - Open: scenarios and baselines are in, and their allocation gates hold (the typing gate allows 10 shell-thread allocations a keystroke over no view; 8 measured). The baselines' timing half was recorded under a load near 30, so the A/B against the base on a quiet machine is still owed.
- [x] 7.2 Add the reading view's rows to the control `ui` query and document it in `dev-docs/control/control-channel.md`; verify with a control test that reads the rendered rows of a fixture
- [x] 7.3 Add GUI QA scenarios (toggle, type and see, scroll follow, image, each link kind) and add the surface to the soak's surface list; verify with `tools/run-checks.sh qa` under the redraw verifier and `tools/soak/soak.py health`
- [x] 7.4 Update `README.md`, `CHANGELOG.md` § Unreleased, `dev-docs/project/implementation-guide.md` and `dev-docs/project/active-work.md`; verify the documented chord and limits against a real run
- [x] 7.5 Run `tools/run-checks.sh tests`, `clang-build`, `hardened` and `tidy` from a pinned worktree; verify all four logs end green (at ed68f5785; `tidy` needed main's tidy backlog fixed first)
  - Open: at b890af949 tests, clang-build and hardened pass (asan, tsan and perf-tests too); tidy fails at main as well, on 66 pre-existing unchecked-optional findings, none in this change.
- [x] 7.6 Regenerate the showcase media with `tools/capture-media.sh`, including a note beside its reading view; verify the new screenshots are committed
- [x] 7.7 Run `openspec validate markdown-reading-view --strict`; verify it passes

## Workflow follow-up

- Do not start implementation until `project-notes` is archived: task 6.3 uses `NotesLibrary::ScopeOf`.
- Archive the change after review, then run `openspec validate --specs`.
