#include "TestSupport.h"

#include "editor/EditorInsetLayout.h"

#include <vector>

#include "editor/FoldingModel.h"
#include "editor/PluginDecorationStore.h"
#include "editor/PluginSurfaceStore.h"
#include "editor/TextViewport.h"

namespace microide::tests {
namespace {

using microide::editor::InsetGapOptions;
using microide::editor::PluginDecorationStore;
using microide::editor::PluginSurfaceStore;
using microide::editor::RasterHandle;
using microide::editor::ResolveInsetClick;
using microide::editor::SurfaceAnchor;
using microide::editor::SurfaceContent;
using microide::editor::TextViewport;

SurfaceContent AnchoredInset(const std::filesystem::path& path, std::uint32_t line, float height) {
  SurfaceContent content;
  content.body = RasterHandle{.content_hash = 7, .width = 32, .height = 16};
  content.intrinsic_width = 32;
  content.intrinsic_height = height;
  content.anchor = SurfaceAnchor{.path = path, .line = line};
  return content;
}

TextViewport MakeViewport(const char* path) {
  TextViewport viewport;
  viewport.LoadContent("l0\nl1\nl2\nl3\nl4\nl5\nl6\nl7\n", path);
  viewport.SetViewportSize(6, 8);
  return viewport;
}

void TestResolveRowIgnoresGapsWhenDisabled() {
  const char* path = "/tmp/inset_disabled.txt";
  TextViewport viewport = MakeViewport(path);
  PluginSurfaceStore surfaces;
  PluginDecorationStore decorations;
  surfaces.ReplaceForOwnerSurface("p", "s", AnchoredInset(path, 2, 20.0f));

  const auto result = ResolveInsetClick(surfaces, decorations, viewport, 0.0f,
                                        10.0f, 6, 52.0f,
                                        InsetGapOptions{.inline_surfaces = false});
  Expect(result.hit.row == 5 && !result.hit.in_gap,
         "with inline surfaces off the click resolves with the legacy y/line_height row");
}

void TestResolveRowAccountsForSurfaceGap() {
  const char* path = "/tmp/inset_enabled.txt";
  TextViewport viewport = MakeViewport(path);
  PluginSurfaceStore surfaces;
  PluginDecorationStore decorations;
  surfaces.ReplaceForOwnerSurface("p", "s", AnchoredInset(path, 2, 20.0f));

  const auto result = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, 52.0f,
                                        InsetGapOptions{.inline_surfaces = true});
  Expect(result.hit.row == 3 && !result.hit.in_gap,
         "with inline surfaces on the click below the gap resolves to the correct row");

  const auto gap = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, 40.0f,
                                     InsetGapOptions{.inline_surfaces = true});
  Expect(gap.hit.row == 2 && gap.hit.in_gap, "a click in the inert inset gap is reported in_gap");
}

void TestTwoInsetsBelowOneLineStackInTheirOrder() {
  const char* path = "/tmp/inset_stacked.txt";
  TextViewport viewport = MakeViewport(path);
  PluginSurfaceStore surfaces;
  PluginDecorationStore decorations;
  SurfaceContent first = AnchoredInset(path, 2, 20.0f);
  first.intrinsic_width = 1;
  SurfaceContent second = AnchoredInset(path, 2, 30.0f);
  second.intrinsic_width = 2;
  surfaces.ReplaceForOwnerSurface("p", "b", second);
  surfaces.ReplaceForOwnerSurface("p", "a", first);
  const InsetGapOptions options{.inline_surfaces = true};
  const auto width_at = [&](float y) {
    const auto hit = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, y, options);
    return hit.hit.in_gap && hit.hit.row == 2 && hit.gap_content.surface != nullptr
               ? hit.gap_content.surface->intrinsic_width
               : 0.0f;
  };
  Expect(width_at(30.0f) == 1.0f && width_at(49.0f) == 1.0f,
         "the first inset, by owner then surface id, takes the first 20 px below the line");
  Expect(width_at(50.0f) == 2.0f && width_at(79.0f) == 2.0f, "the second one the 30 px below that");
  const auto below = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, 80.0f, options);
  Expect(below.hit.row == 3 && !below.hit.in_gap, "and the next line starts under both");

  std::vector<microide::editor::RowGap> gaps;
  std::vector<microide::editor::RowGapContent> contents;
  microide::editor::BuildRowGapsForWindow(surfaces, decorations, viewport, 6, options, gaps, contents);
  const microide::editor::EditorRowYLayout layout(0.0f, 10.0f, 0, gaps);
  Expect(gaps.size() == 2 && layout.GapTop(0) == 30.0f && layout.GapTop(1) == 50.0f,
         "each inset is drawn where the layout keeps its room");
}

void TestASurfaceInsideACollapsedFoldHasNoGap() {
  const char* path = "/tmp/inset_folded.txt";
  TextViewport viewport;
  viewport.LoadContent("f() {\n  a\n  b\n}\nl4\nl5\nl6\nl7\n", path);
  viewport.SetViewportSize(5, 8);
  editor::FoldingModel folding;
  editor::FoldingModel::ComputeOptions fold_options;
  fold_options.bracket_pairs = {{'{', '}'}};
  fold_options.tab_size = 4;
  Expect(folding.Compute(viewport.lines().Snapshot(), fold_options), "folds compute");
  Expect(folding.Collapse(0) && folding.IsLineHidden(1), "the block is collapsed over line 1");
  viewport.SetFoldingModel(&folding);
  PluginSurfaceStore surfaces;
  PluginDecorationStore decorations;
  std::vector<editor::RowGap> gaps;
  std::vector<editor::RowGapContent> contents;
  const InsetGapOptions options{.inline_surfaces = true};

  surfaces.ReplaceForOwnerSurface("p", "s", AnchoredInset(path, 1, 20.0f));
  editor::BuildRowGapsForWindow(surfaces, decorations, viewport, 5, options, gaps, contents);
  Expect(gaps.empty() && contents.empty(), "a surface on a hidden line does not move under a visible one");

  surfaces.ReplaceForOwnerSurface("p", "s", AnchoredInset(path, 4, 20.0f));
  editor::BuildRowGapsForWindow(surfaces, decorations, viewport, 5, options, gaps, contents);
  Expect(gaps.size() == 1 && gaps.front().visual_row == viewport.VisualRowForLine(4),
         "a surface on a visible line below the fold keeps its gap");
}

void TestAboveLensGapAndClick() {
  const char* path = "/tmp/inset_lens.txt";
  TextViewport viewport = MakeViewport(path);
  PluginSurfaceStore surfaces;
  PluginDecorationStore decorations;
  editor::PluginDecorationData data;
  data.code_lenses.push_back(
      editor::CodeLensDecoration{.line = 2, .text = "2 refs", .command = "refs.show"});
  decorations.ReplaceForOwnerFile("plug", path, std::move(data));

  const InsetGapOptions options{.code_lens_above = true, .code_lens_height = 10.0f};
  const auto in_strip = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, 24.0f,
                                          options);
  Expect(in_strip.hit.row == 2 && in_strip.hit.in_gap,
         "a click in the above-line lens strip is reported in_gap on the lensed row");
  Expect(in_strip.gap_content.code_lens != nullptr &&
             in_strip.gap_content.code_lens->command == "refs.show",
         "the above-lens click resolves the lens command");

  const auto in_text = ResolveInsetClick(surfaces, decorations, viewport, 0.0f, 10.0f, 6, 32.0f,
                                         options);
  Expect(in_text.hit.row == 2 && !in_text.hit.in_gap && in_text.gap_content.code_lens == nullptr,
         "a click on the lensed line's text is not treated as a lens click");
}

}

void RegisterEditorInsetLayoutTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EditorInsetLayout/ResolveRowIgnoresGapsWhenDisabled",
          TestResolveRowIgnoresGapsWhenDisabled);
  AddTest(tests, "EditorInsetLayout/ResolveRowAccountsForSurfaceGap",
          TestResolveRowAccountsForSurfaceGap);
  AddTest(tests, "EditorInsetLayout/TwoInsetsBelowOneLineStackInTheirOrder",
          TestTwoInsetsBelowOneLineStackInTheirOrder);
  AddTest(tests, "EditorInsetLayout/ASurfaceInsideACollapsedFoldHasNoGap",
          TestASurfaceInsideACollapsedFoldHasNoGap);
  AddTest(tests, "EditorInsetLayout/AboveLensGapAndClick", TestAboveLensGapAndClick);
}

}
