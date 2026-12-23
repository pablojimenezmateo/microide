#include "TestSupport.h"

#include "FoldingReference.h"
#include "editor/FoldingModel.h"
#include "editor/TextViewport.h"
#include "workspace/WorkspaceFoldingRefresh.h"
#include "workspace/WorkspaceLanguageContract.h"
#include "workspace/state/WorkspaceTabState.h"

#include <functional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::editor::FoldingModel;
using microide::editor::TextViewport;
using microide::workspace::EnsureFoldingModelFresh;
using microide::workspace::LanguageContract;
using microide::workspace::TabEntry;

FoldingModel::ComputeOptions DefaultCStyleOptions() {
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}, {'(', ')'}, {'[', ']'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  return options;
}

std::string JoinLinesWithTrailingNewline(const std::vector<std::string>& lines) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i != 0) {
      out.push_back('\n');
    }
    out += lines[i];
  }
  out.push_back('\n');
  return out;
}

void TestViewportDetachFoldingModelRestoresVisualRows() {
  TextViewport viewport;
  viewport.LoadContent("void f() {\n  a();\n  b();\n}\nafter();\n", "/tmp/editor-fold-detach.cpp");

  FoldingModel model;
  Expect(model.Compute(viewport.lines().Snapshot(), DefaultCStyleOptions()),
         "fold compute should succeed for detach fixture");
  Expect(model.Collapse(0), "outer fold should collapse");
  viewport.SetFoldingModel(&model);

  const int collapsed_visual_rows = viewport.VisualRowCount();
  Expect(collapsed_visual_rows < static_cast<int>(viewport.line_count()),
         "collapsed fold should shrink visible-row count vs logical lines");

  viewport.SetFoldingModel(nullptr);
  Expect(viewport.VisualRowCount() == static_cast<int>(viewport.line_count()),
         "detaching the folding model should expose every logical line again");
}

std::string ManySmallFunctions(int count) {
  std::string text;
  for (int function = 0; function < count; ++function) {
    text += "void f" + std::to_string(function) + "() {\n  a();\n  b();\n}\n";
  }
  return text;
}

void TestAttachingFoldsLeavesAViewScrolledAwayFromItsCaret() {
  TextViewport viewport;
  viewport.LoadContent(ManySmallFunctions(40), "/tmp/editor-fold-attach.cpp");
  viewport.SetViewportSize(20, 80);
  viewport.MoveCursorTo(2, 0);
  viewport.SetScrollLine(100);

  FoldingModel model;
  Expect(model.Compute(viewport.lines().Snapshot(), DefaultCStyleOptions()), "the folds are computed");
  viewport.SetFoldingModel(&model);
  Expect(viewport.scroll_line() == 100,
         "folds that hide nothing leave the view on row 100, not " + std::to_string(viewport.scroll_line()));

  viewport.SetFoldingModel(nullptr);
  Expect(viewport.scroll_line() == 100,
         "detaching them leaves the view there too, not at " + std::to_string(viewport.scroll_line()));

  Expect(model.Collapse(8), "a fold above the view collapses");
  viewport.SetFoldingModelKeepingTopLine(&model);
  Expect(viewport.VisualRowLineIndex(viewport.scroll_line()) == 100,
         "the view's top stays on line 100, not " +
             std::to_string(viewport.VisualRowLineIndex(viewport.scroll_line())));
}

void TestFoldingPrefixStateDoesNotSurviveAFullRecompute() {
  std::vector<std::string> deep;
  for (int block = 0; block < 6; ++block) {
    deep.push_back("void f" + std::to_string(block) + "() {");
    deep.push_back("  if (x) {");
    deep.push_back("    body();");
    deep.push_back("  }");
    deep.push_back("}");
  }
  std::vector<std::string> flat(deep.size(), "  body();");
  flat[0] = "void a() {";
  flat[1] = "  x();";
  flat[2] = "}";
  flat[3] = "void b() {";
  flat[flat.size() - 1] = "}";

  const auto options = DefaultCStyleOptions();
  FoldingModel model;
  Expect(model.Compute(deep, options), "seed compute on the deep document");
  deep[7] = "    body(); more();";
  model.Refresh(deep, options, 0, FoldingModel::kAllLines, 0,
                editor::LineEditSpan::SuffixReplacedFrom(7));

  Expect(model.Compute(flat, options), "full recompute on the flat document");

  flat[7] = "  body(); more();";
  model.Refresh(flat, options, 0, FoldingModel::kAllLines, 0,
                editor::LineEditSpan::SuffixReplacedFrom(7));

  const std::vector<editor::FoldRange> reference = ReferenceFolds(flat, options);
  Expect(model.resolved_ranges().size() == reference.size(),
         "an edit after a full recompute must not reuse the previous document's state");
  for (std::size_t i = 0; i < reference.size() && i < model.resolved_ranges().size(); ++i) {
    Expect(model.resolved_ranges()[i].opener_line == reference[i].opener_line &&
               model.resolved_ranges()[i].closer_line == reference[i].closer_line,
           "fold ranges after a cross-document edit must match the reference computation");
  }
}

void TestFoldingWhitespaceOnlyLinesAreNeitherOpenersNorDedents() {
  const std::vector<std::string> lines = {
      "def outer():",
      "    first()",
      "      \t  ",
      "    second()",
      "",
      "    third()",
      "done()",
  };

  FoldingModel model;
  editor::FoldingModel::ComputeOptions options;
  options.tab_size = 4;
  options.use_indent_source = true;
  Expect(model.Compute(lines, options), "indent-only fold compute should complete");

  bool found_outer = false;
  for (const editor::FoldRange& range : model.resolved_ranges()) {
    Expect(range.opener_line != 2 && range.opener_line != 4,
           "a whitespace-only line must never be a fold opener");
    if (range.opener_line == 0) {
      found_outer = true;
      Expect(range.closer_line == 5,
             "whitespace-only lines inside a block must not end it early — the block runs "
             "to the last indented line before the real dedent");
    }
  }
  Expect(found_outer, "the indented block under line 0 should produce a fold");
}

void TestViewportAttachFoldingModelKeepsWidthCaches() {
  TextViewport viewport;
  viewport.LoadContent("void f() {\n  a();\n  b();\n}\nafter();\n", "/tmp/editor-fold-cache.cpp");

  const auto warm_and_count_hits = [&viewport]() {
    viewport.ResetCacheStats();
    for (std::size_t line = 0; line < viewport.line_count(); ++line) {
      (void)viewport.VisibleLineLayoutRef(line);
    }
    return viewport.CacheStats().visible_line_hits;
  };

  (void)warm_and_count_hits();
  const std::size_t warm_hits = warm_and_count_hits();
  Expect(warm_hits == viewport.line_count(),
         "a warmed visible-line cache must serve every repeat query — otherwise this test "
         "cannot tell a preserved cache from a wiped one");

  FoldingModel model;
  Expect(model.Compute(viewport.lines().Snapshot(), DefaultCStyleOptions()),
         "fold compute should succeed for the cache fixture");
  viewport.SetFoldingModel(&model);
  Expect(warm_and_count_hits() == viewport.line_count(),
         "attaching a fold model must not invalidate the visible-line layout cache: folds "
         "change which lines are visible, not how wide any line is");

  viewport.SetFoldingModel(nullptr);
  Expect(warm_and_count_hits() == viewport.line_count(),
         "detaching a fold model must not invalidate the visible-line layout cache either");
}

void TestViewportPartialBudgetCollapsedFoldStillOmitsHiddenRows() {
  std::vector<std::string> lines = {
      "void f() {",
      "  a;",
      "}",
  };
  for (int i = 0; i < 400; ++i) {
    lines.push_back("void g" + std::to_string(i) + "() {");
    lines.push_back("  b;");
    lines.push_back("}");
  }

  FoldingModel model;
  Expect(!model.Refresh(lines, DefaultCStyleOptions(), 0, 2,
                        8),
         "a tight line budget should leave the model incomplete");
  Expect(!model.complete(), "partial fallback should report incomplete resolve");
  Expect(!model.resolved_ranges().empty(),
         "a partial resolve should still emit the folds it did reach");

  TextViewport viewport;
  viewport.LoadContent(JoinLinesWithTrailingNewline(lines), "/tmp/editor-fold-partial.cpp");
  Expect(model.Collapse(0), "first resolved fold should accept collapse");
  viewport.SetFoldingModel(&model);

  Expect(viewport.VisualRowCount() < static_cast<int>(viewport.line_count()),
         "collapsed resolved fold should still omit interior logical rows in the viewport");
}

LanguageContract MakeCStyleFoldContract() {
  LanguageContract contract;
  contract.language_id = "cpp";
  contract.bracket_pairs.push_back({"{", "}"});
  contract.bracket_pairs.push_back({"(", ")"});
  contract.bracket_pairs.push_back({"[", "]"});
  return contract;
}

TabEntry::EditorTabState MakeFoldingEditorTab() {
  return TabEntry::EditorTabState{};
}

void TestFoldingModelPointerStableAcrossTabVectorReallocation() {
  std::vector<TabEntry> tabs;
  tabs.reserve(1);

  TabEntry first_tab;
  first_tab.kind = TabEntry::Kind::Editor;
  first_tab.editor_state = MakeFoldingEditorTab();
  auto& editor_state = *first_tab.editor_state;
  auto& viewport = editor_state.viewport;
  viewport.LoadContent("void f() {\n  body();\n}\n", "/tmp/fold-stable.cpp");
  viewport.SetViewportSize(12, 80);
  const auto contract = MakeCStyleFoldContract();
  EnsureFoldingModelFresh(editor_state, viewport, &contract, 4, true, viewport.visible_lines());
  Expect(!editor_state.folding_model->resolved_ranges().empty(),
         "fixture should expose at least one fold range");
  Expect(editor_state.folding_model->Collapse(0),
         "fixture should collapse the top-level fold");
  const void* model_ptr_before = editor_state.folding_model.get();
  viewport.SetFoldingModel(editor_state.folding_model.get());
  const int collapsed_visual_rows = viewport.VisualRowCount();
  Expect(collapsed_visual_rows < static_cast<int>(viewport.line_count()),
         "collapsed fold should hide interior logical rows before reallocation");

  tabs.push_back(std::move(first_tab));
  for (int i = 0; i < 32; ++i) {
    TabEntry filler;
    filler.kind = TabEntry::Kind::Editor;
    filler.editor_state = MakeFoldingEditorTab();
    tabs.push_back(std::move(filler));
  }

  auto& stored = *tabs.front().editor_state;
  Expect(stored.folding_model.get() == model_ptr_before,
         "heap folding model address must stay stable across tab vector reallocation");
  Expect(stored.folding_model->IsLineHidden(1),
         "collapsed fold visibility must remain valid after tab vector reallocation");
  auto& rebound_viewport = stored.viewport;
  rebound_viewport.SetFoldingModel(stored.folding_model.get());
  Expect(rebound_viewport.VisualRowCount() == collapsed_visual_rows,
         "rebinding the stable folding model after reallocation must restore collapsed layout");
}

void TestTextViewportCopyClearsFoldingModelBinding() {
  TextViewport original;
  original.LoadContent("void f() {\n  a();\n}\n", "/tmp/fold-copy.cpp");
  FoldingModel model;
  Expect(model.Compute(original.lines().Snapshot(), DefaultCStyleOptions()),
         "fold compute should succeed for copy fixture");
  Expect(model.Collapse(0), "outer fold should collapse");
  original.SetFoldingModel(&model);
  const int collapsed_visual_rows = original.VisualRowCount();

  const TextViewport copy = original;
  Expect(copy.folding_revision() == 0,
         "copied viewport must not retain a non-owning folding model pointer");
  Expect(copy.VisualRowCount() == static_cast<int>(copy.line_count()),
         "copied viewport must show every logical row without a folding rebind");
  Expect(original.VisualRowCount() == collapsed_visual_rows,
         "source viewport folding binding should remain intact after copy");
}

void TestTextViewportMoveClearsFoldingModelBinding() {
  TextViewport original;
  original.LoadContent("void f() {\n  a();\n}\n", "/tmp/fold-move.cpp");
  FoldingModel model;
  Expect(model.Compute(original.lines().Snapshot(), DefaultCStyleOptions()),
         "fold compute should succeed for move fixture");
  Expect(model.Collapse(0), "outer fold should collapse");
  original.SetFoldingModel(&model);
  Expect(original.VisualRowCount() < static_cast<int>(original.line_count()),
         "move fixture should start from a collapsed fold layout");

  TextViewport moved = std::move(original);
  Expect(moved.folding_revision() == 0,
         "moved-to viewport must not retain a non-owning folding model pointer");
  Expect(moved.VisualRowCount() == static_cast<int>(moved.line_count()),
         "moved-to viewport must show every logical row without a folding rebind");
  Expect(original.folding_revision() == 0,
         "moved-from viewport must clear its folding model pointer");
  Expect(original.VisualRowCount() == static_cast<int>(original.line_count()),
         "moved-from viewport must not keep collapsed-row layout state");
}

void TestMarkdownProseParensDoNotFold() {
  TabEntry::EditorTabState editor_state = MakeFoldingEditorTab();
  auto& viewport = editor_state.viewport;
  viewport.LoadContent(
      "## Heading\n"
      "Which capabilities are subscription-only (Planner / Expert Modeler /\n"
      "Operations / Decision Owner) across tiers?\n"
      "When resolved, record the decision (ADR for engineering, a business\n"
      "page for the rest) and append to the log.\n",
      "/tmp/fold-markdown-prose.md");
  viewport.SetViewportSize(12, 80);

  LanguageContract contract;
  contract.language_id = "markdown";

  EnsureFoldingModelFresh(editor_state, viewport, &contract, 4, true, viewport.visible_lines());

  for (const auto& range : editor_state.folding_model->resolved_ranges()) {
    Expect(range.source != microide::editor::FoldSource::Bracket,
           "markdown prose parentheticals must not emit bracket fold ranges");
  }
}

void TestFoldingIncrementalCachesSurviveLineCountChanges() {
  std::vector<std::string> seed;
  for (int block = 0; block < 10; ++block) {
    seed.push_back("void f" + std::to_string(block) + "() {");
    seed.push_back("  if (x) {");
    seed.push_back("    body();");
    seed.push_back("  }");
    seed.push_back("}");
  }

  TextViewport viewport;
  viewport.LoadContent(JoinLinesWithTrailingNewline(seed), "/tmp/fold-splice.cpp");
  const auto options = DefaultCStyleOptions();

  FoldingModel incremental;
  Expect(incremental.Refresh(viewport.lines().Snapshot(), options, 0, FoldingModel::kAllLines,
                             0, viewport.ConsumeFoldEditSpan()),
         "seed compute should complete");

  const std::vector<std::pair<const char*, std::function<void(TextViewport&)>>> steps = {
      {"split a mid-file body line",
       [](TextViewport& v) { v.MoveCursorTo(22, 8); v.InsertNewline(); }},
      {"join it back",
       [](TextViewport& v) { v.MoveCursorTo(23, 0); v.Backspace(); }},
      {"paste a nested block above the middle",
       [](TextViewport& v) {
         v.MoveCursorTo(10, 0);
         v.InsertText("void extra() {\n  while (y) {\n    step();\n  }\n}\n");
       }},
      {"open a brace near the top",
       [](TextViewport& v) { v.MoveCursorTo(2, 0); v.InsertText("  {\n"); }},
      {"delete a whole line low in the file",
       [](TextViewport& v) {
         v.MoveCursorTo(40, 0);
         v.MoveCursorTo(41, 0, true);
         v.InsertText("");
       }},
      {"insert a closer that rebalances the top brace",
       [](TextViewport& v) { v.MoveCursorTo(6, 0); v.InsertText("  }\n"); }},
      {"edit a line in place after all the shifting",
       [](TextViewport& v) { v.MoveCursorTo(30, 0); v.InsertText("// note "); }},
  };

  for (const auto& [label, apply] : steps) {
    apply(viewport);
    const std::vector<std::string> snapshot = viewport.lines().Snapshot();
    incremental.Refresh(snapshot, options, 0, FoldingModel::kAllLines, 0,
                        viewport.ConsumeFoldEditSpan());

    const std::vector<editor::FoldRange> reference = ReferenceFolds(snapshot, options);

    const std::string context = std::string("after ") + label;
    Expect(incremental.resolved_ranges().size() == reference.size(),
           context + ": incremental fold count must match the reference computation");
    for (std::size_t i = 0; i < reference.size() && i < incremental.resolved_ranges().size(); ++i) {
      Expect(incremental.resolved_ranges()[i].opener_line == reference[i].opener_line &&
                 incremental.resolved_ranges()[i].closer_line == reference[i].closer_line &&
                 incremental.resolved_ranges()[i].source == reference[i].source,
             context + ": a spliced per-line cache must yield identical fold ranges");
    }
  }
}

void TestDeletingLinesAtManyCaretsKeepsTheCollapsedFolds() {
  TextViewport viewport;
  viewport.LoadContent("int a;\nvoid f() {\n  body();\n}\nint b;\nint c;\nint d;\n", "/tmp/fold-delete-lines.cpp");
  const auto options = DefaultCStyleOptions();
  FoldingModel model;
  const auto refresh = [&] {
    Expect(model.Refresh(viewport.lines().Snapshot(), options, 0, FoldingModel::kAllLines, 0,
                         viewport.ConsumeFoldEditSpan()),
           "the refresh should finish");
  };
  refresh();
  Expect(model.Collapse(1), "the function should collapse");

  viewport.MoveCursorTo(4, 0);
  viewport.AddSecondaryCaret(6, 0);
  Expect(viewport.DeleteCurrentLine(), "both lines should be deleted");
  refresh();
  Expect(model.collapsed_ranges().size() == 1 && model.IsCollapsedAtOpener(1),
         "lines deleted below a collapsed fold leave it where it is");

  Expect(viewport.Undo(), "the deletion should undo");
  refresh();
  viewport.MoveCursorTo(0, 0);
  viewport.AddSecondaryCaret(5, 0);
  Expect(viewport.DeleteCurrentLine(), "both lines should be deleted");
  refresh();
  Expect(model.collapsed_ranges().size() == 1 && model.IsCollapsedAtOpener(0),
         "of two deleted lines only the one above the fold moves it");
}

void TestViewportEditExposesFoldAnchorLineForIncrementalRefresh() {
  TextViewport viewport;
  viewport.LoadContent("aa\nbb\ncc\ndd\n", "/tmp/fold-anchor.cpp");
  Expect(viewport.ConsumeFoldEditSpan().begin() == 0u,
         "loading a document should invalidate the whole fold span");
  viewport.MoveCursorTo(2, 0);
  viewport.InsertText("Z");

  const editor::LineEditSpan span = viewport.ConsumeFoldEditSpan();
  Expect(span.begin() == 2u, "fold edit span should start at the first edited logical line");
  Expect(span.ResolvedCurrentEnd(4) == 3u,
         "a one-line in-place insert should report a one-line window, not the whole tail");
  Expect(viewport.ConsumeFoldEditSpan().empty(),
         "the fold edit span should be empty again after consume");
}

void TestHorizontalMotionStepsOverACollapsedFold() {
  TextViewport viewport;
  viewport.SetViewportSize(20, 60);
  viewport.LoadContent(
      "head\n"
      "void f() {\n"
      "  aaa;\n"
      "  bbb;\n"
      "}\n"
      "tail\n",
      "/tmp/fold-horizontal.cpp");

  FoldingModel folding;
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  Expect(folding.Compute(viewport.lines().Snapshot(), options), "the fold fixture computes");
  Expect(folding.Collapse(1), "the function fold collapses");
  viewport.SetFoldingModel(&folding);
  Expect(folding.IsLineHidden(2) && folding.IsLineHidden(3),
         "the body lines are hidden, or this proves nothing");
  std::size_t first_visible_after = 2;
  while (first_visible_after < viewport.line_count() &&
         folding.IsLineHidden(first_visible_after)) {
    ++first_visible_after;
  }
  Expect(first_visible_after > 2 && first_visible_after < viewport.line_count(),
         "there is a visible line after the collapsed run");

  const std::size_t opener_end = viewport.lines().LineLength(1);

  viewport.MoveCursorTo(1, opener_end);
  viewport.MoveCursorHorizontal(1);
  Expect(!folding.IsLineHidden(viewport.cursor_line()),
         "Right must not land inside the fold, got line " +
             std::to_string(viewport.cursor_line()));
  Expect(viewport.cursor_line() == first_visible_after && viewport.cursor_column() == 0,
         "Right lands on the first visible line after the region, got (" +
             std::to_string(viewport.cursor_line()) + "," +
             std::to_string(viewport.cursor_column()) + ")");

  viewport.MoveCursorHorizontal(-1);
  Expect(viewport.cursor_line() == 1 && viewport.cursor_column() == opener_end,
         "Left back over the region returns to the end of the opener, got (" +
             std::to_string(viewport.cursor_line()) + "," +
             std::to_string(viewport.cursor_column()) + ")");

  viewport.MoveCursorTo(1, opener_end);
  viewport.MoveCursorWord(1);
  Expect(!folding.IsLineHidden(viewport.cursor_line()),
         "Ctrl+Right must not land inside the fold either, got line " +
             std::to_string(viewport.cursor_line()));
  Expect(viewport.cursor_line() == first_visible_after,
         "Ctrl+Right crosses to the first visible line, got " +
             std::to_string(viewport.cursor_line()));

  viewport.MoveCursorTo(first_visible_after, 0);
  viewport.MoveCursorWord(-1);
  Expect(!folding.IsLineHidden(viewport.cursor_line()),
         "Ctrl+Left must not land inside the fold, got line " +
             std::to_string(viewport.cursor_line()));
  Expect(viewport.cursor_line() == 1,
         "Ctrl+Left lands on the opener, got " + std::to_string(viewport.cursor_line()));

  folding.ExpandAll();
  viewport.MoveCursorTo(1, opener_end);
  viewport.MoveCursorHorizontal(1);
  Expect(viewport.cursor_line() == 2 && viewport.cursor_column() == 0,
         "expanded, Right steps to the very next line");
}

void TestSiblingPaneFoldModelTracksAForeignEdit() {
  TextViewport pane_a;
  pane_a.SetViewportSize(40, 80);
  pane_a.LoadContent(
      "alpha\n"
      "bravo\n"
      "void f() {\n"
      "  body one;\n"
      "  body two;\n"
      "}\n"
      "tail\n",
      "/tmp/fold-sibling.cpp");
  TextViewport pane_b = pane_a;
  pane_b.SetViewportSize(40, 80);

  FoldingModel folding;
  FoldingModel::ComputeOptions options;
  options.bracket_pairs = {{'{', '}'}};
  options.use_indent_source = true;
  options.tab_size = 4;
  Expect(folding.Compute(pane_b.lines().Snapshot(), options), "the fold fixture computes");
  Expect(folding.Collapse(2), "the function fold collapses at its opener, line 2");
  pane_b.SetFoldingModel(&folding);
  Expect(folding.IsLineHidden(3) && folding.IsLineHidden(4),
         "the body lines are hidden before the foreign edit");
  Expect(!folding.IsLineHidden(1), "the line above the fold is visible");

  pane_a.MoveCursorTo(0, 0);
  pane_a.InsertText("inserted one\ninserted two\n");
  Expect(pane_b.line_count() == 10, "pane B sees the longer document, got " +
                                        std::to_string(pane_b.line_count()));
  Expect(pane_b.lines().LineView(4) == "void f() {",
         "the opener is now line 4, got \"" + std::string(pane_b.lines().LineView(4)) + "\"");

  folding.Refresh(pane_b.lines().Snapshot(), options, 0, pane_b.line_count() - 1,
                  0, pane_b.ConsumeFoldEditSpan(), &pane_b);

  Expect(folding.IsLineHidden(5) && folding.IsLineHidden(6),
         "the fold must hide the body where it NOW is (lines 5-6)");
  Expect(!folding.IsLineHidden(3), "line 3 is inserted text and must not be hidden");
  Expect(!folding.IsLineHidden(1), "line 1 is above the fold and must not be hidden");
}

}

void RegisterEditorFoldingTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorFolding/SiblingPaneFoldModelTracksAForeignEdit",
          TestSiblingPaneFoldModelTracksAForeignEdit);
  AddTest(tests, "EditorFolding/HorizontalMotionStepsOverACollapsedFold",
          TestHorizontalMotionStepsOverACollapsedFold);
  AddTest(tests, "EditorFolding/TabState/ModelPointerStableAcrossVectorReallocation",
          TestFoldingModelPointerStableAcrossTabVectorReallocation);
  AddTest(tests, "EditorFolding/Viewport/CopyClearsFoldingModelBinding",
          TestTextViewportCopyClearsFoldingModelBinding);
  AddTest(tests, "EditorFolding/Viewport/MoveClearsFoldingModelBinding",
          TestTextViewportMoveClearsFoldingModelBinding);
  AddTest(tests, "EditorFolding/Viewport/AttachingFoldsLeavesAViewScrolledAwayFromItsCaret",
          TestAttachingFoldsLeavesAViewScrolledAwayFromItsCaret);
  AddTest(tests, "EditorFolding/Viewport/DetachModelRestoresVisualRows",
          TestViewportDetachFoldingModelRestoresVisualRows);
  AddTest(tests, "EditorFolding/PrefixStateDoesNotSurviveAFullRecompute",
          TestFoldingPrefixStateDoesNotSurviveAFullRecompute);
  AddTest(tests, "EditorFolding/IncrementalCachesSurviveLineCountChanges",
          TestFoldingIncrementalCachesSurviveLineCountChanges);
  AddTest(tests, "EditorFolding/WhitespaceOnlyLinesAreNeitherOpenersNorDedents",
          TestFoldingWhitespaceOnlyLinesAreNeitherOpenersNorDedents);
  AddTest(tests, "EditorFolding/Viewport/AttachModelKeepsWidthCaches",
          TestViewportAttachFoldingModelKeepsWidthCaches);
  AddTest(tests, "EditorFolding/Viewport/PartialBudgetCollapseOmitsHiddenRows",
          TestViewportPartialBudgetCollapsedFoldStillOmitsHiddenRows);
  AddTest(tests, "EditorFolding/DeletingLinesAtManyCaretsKeepsTheCollapsedFolds",
          TestDeletingLinesAtManyCaretsKeepsTheCollapsedFolds);
  AddTest(tests, "EditorFolding/Viewport/EditExposesFoldAnchorForIncrementalRefresh",
          TestViewportEditExposesFoldAnchorLineForIncrementalRefresh);
  AddTest(tests, "EditorFolding/Markdown/ProseParensDoNotFold",
          TestMarkdownProseParensDoNotFold);
}

}
