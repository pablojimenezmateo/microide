#include "architecture/InputGeometryArchitectureRules.h"

#include "TestSupport.h"
#include "architecture/ArchitectureFileScanner.h"
#include "architecture/SourcePattern.h"

#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {
namespace {

std::string FourthArgument(std::string_view code, std::size_t open) {
  int depth = 0;
  std::size_t argument = 0;
  std::size_t start = open + 1;
  for (std::size_t i = open; i < code.size(); ++i) {
    const char c = code[i];
    if (c == '(' || c == '[' || c == '{') {
      ++depth;
    } else if (c == ')' || c == ']' || c == '}') {
      if (--depth == 0) {
        return argument == 3 ? std::string(code.substr(start, i - start)) : std::string();
      }
    } else if (c == ',' && depth == 1) {
      if (argument == 3) {
        return std::string(code.substr(start, i - start));
      }
      ++argument;
      start = i + 1;
    }
  }
  return {};
}

std::string Trimmed(std::string text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  const auto last = text.find_last_not_of(" \t\r\n");
  return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

}

RuleResult CheckEditorMetricsNameTheirStickyBand(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "an editor metrics call names its sticky band: the viewport's, or editor::kNoStickyBand";
  result.hard_fail = true;
  const std::filesystem::path dir = repo_root / "src" / "workspace";
  if (!RequireRuleTarget(result, dir)) {
    return result;
  }
  const SourcePattern call(R"(\bComputeMetrics\s*\()");
  std::size_t calls = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    const std::filesystem::path extension = entry.path().extension();
    if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h" && extension != ".inc")) {
      continue;
    }
    if (entry.path().parent_path().filename() == "testaccess") {
      continue;
    }
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    std::string code = text;
    for (std::size_t i = 0; i < code.size() && i < is_code.size(); ++i) {
      if (!is_code[i] && code[i] != '\n') {
        code[i] = ' ';
      }
    }
    for (SourceMatchIterator it(code.begin(), code.end(), call), last; it != last; ++it) {
      const std::size_t open = static_cast<std::size_t>(it->position() + it->length()) - 1;
      const std::string band = Trimmed(FourthArgument(code, open));
      if (band.empty()) {
        continue;
      }
      ++calls;
      if (band != "0") {
        continue;
      }
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, static_cast<std::size_t>(it->position())),
          .message = "ComputeMetrics with a literal 0 sticky band: pass the viewport's sticky_band_rows(), "
                     "or editor::kNoStickyBand where the band cannot matter "
                     "(TD-2026-11-08-434's five sites laid rows out under a pinned band)",
      });
    }
  }
  if (calls == 0) {
    result.missing_targets.push_back(Violation{
        .path = dir,
        .line = 0,
        .message = "rule target moved -- no ComputeMetrics call found to scan; re-anchor "
                   "CheckEditorMetricsNameTheirStickyBand"});
  }
  return result;
}

void RunEditorMetricsStickyBandRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src" / "workspace");
  WriteFile(root / "src/workspace/Bad.cpp",
            "void A(){ auto m = editor::EditorViewRenderer::ComputeMetrics(r, v, rect, 0, numbers); }\n"
            "void B(){\n"
            "  // the sticky band does not matter here\n"
            "  auto m = ComputeMetrics(\n    r, v, rect, 0, numbers); }\n");
  Expect(CheckEditorMetricsNameTheirStickyBand(root).violations.size() == 2,
         "the sticky-band rule must flag every literal 0 band, on one line or two, comment or not");
  WriteFile(root / "src/workspace/Bad.cpp",
            "void A(){ auto m = ComputeMetrics(r, v, rect, v.sticky_band_rows(), numbers); }\n"
            "void B(){ auto m = ComputeMetrics(r, v, rect, editor::kNoStickyBand, numbers); }\n"
            "void C(){ auto m = ComputeMetrics(r, v, rect, sticky_rows, numbers); }\n"
            "const char* kDoc = \"ComputeMetrics(r, v, rect, 0, n)\";\n");
  Expect(CheckEditorMetricsNameTheirStickyBand(root).violations.empty(),
         "the sticky-band rule must accept the band passed, kNoStickyBand, a variable, and string text");
  WriteFile(root / "src/workspace/Bad.cpp", "int H(){ return 0; }\n");
  Expect(!CheckEditorMetricsNameTheirStickyBand(root).missing_targets.empty(),
         "the sticky-band rule must fail loudly when it finds no ComputeMetrics call");
}

RuleResult CheckTabSurfacesLayOutInTheFocusedPane(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "compare / merge / find widget lay out in the focused pane, not the column; the debug toolbar "
                 "is placed by PlaceDebugToolbar alone (pane header while the debug pane is open, else the "
                 "focused pane)";
  result.hard_fail = true;
  const std::filesystem::path dir = repo_root / "src" / "workspace";
  if (!RequireRuleTarget(result, dir)) {
    return result;
  }
  const SourcePattern call(
      R"(\b(Compute(Compare|Merge)(Surface|Scroll)Layout|Build(Compare|Merge)TextInputVisual|)"
      R"(Build(Merge|MergeResult)InteractionLayout|ComputeMergeHeader|ComputeMergeResultViewportRect|)"
      R"(CompareCollapsedContextBlockRect|CompareDividerHitRect|MergeDividerHitRects|)"
      R"(ComputeDebugToolbarLayout|ComputeFindWidgetRect|ComputeBufferFindWidgetLayout)\s*\(\s*)"
      R"(([A-Za-z_][A-Za-z_0-9]*)\s*(\([^()]*\))?\s*(\.|->)\s*editor_surface\b)");
  const SourcePattern any_call(
      R"(\b(Compute(Compare|Merge)(Surface|Scroll)Layout|ComputeDebugToolbarLayout|ComputeBufferFindWidgetLayout)\s*\()");
  const SourcePattern toolbar_layout(R"(\bCompute(DebugToolbarLayout|DebugPaneHeaderLayout)\s*\()");
  const std::filesystem::path placement_unit = dir / "debug" / "DebugToolbarSurface.cpp";
  const std::string_view placement_function = "DebugToolbarPlacement WorkspaceShell::PlaceDebugToolbar(";
  std::size_t calls = 0;
  std::size_t placed_layouts = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    const std::filesystem::path extension = entry.path().extension();
    if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h" && extension != ".inc")) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    std::string code = text;
    for (std::size_t i = 0; i < code.size() && i < is_code.size(); ++i) {
      if (!is_code[i] && code[i] != '\n') {
        code[i] = ' ';
      }
    }
    const bool declares_the_layouts = entry.path().filename() == "WorkspaceLayout.h" ||
                                      entry.path().filename() == "WorkspaceLayout.cpp";
    const std::size_t placement_start =
        entry.path() == placement_unit ? code.find(placement_function) : std::string::npos;
    const std::size_t placement_end =
        placement_start == std::string::npos ? std::string::npos : code.find("\n}\n", placement_start);
    for (SourceMatchIterator it(code.begin(), code.end(), toolbar_layout), last; !declares_the_layouts && it != last;
         ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      if (placement_start != std::string::npos && at > placement_start && at < placement_end) {
        ++placed_layouts;
        continue;
      }
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, at),
          .message = "debug toolbar laid out outside WorkspaceShell::PlaceDebugToolbar: the toolbar is in the debug "
                     "pane's header while the pane is open and floats in the focused pane only while it is closed, "
                     "and one resolver decides which -- read PlaceDebugToolbar(layout) instead",
      });
    }
    calls += static_cast<std::size_t>(
        std::distance(SourceMatchIterator(code.begin(), code.end(), any_call), SourceMatchIterator()));
    for (SourceMatchIterator it(code.begin(), code.end(), call), last; it != last; ++it) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, static_cast<std::size_t>(it->position())),
          .message = "laid out against the editor column: in a split that is not the pane the tab or "
                     "widget belongs to -- pass ActiveTabSurface(layout) (or FocusedGroupSurface) "
                     "(TD-2026-11-11-439)",
      });
    }
  }
  if (calls == 0) {
    result.missing_targets.push_back(Violation{
        .path = dir,
        .line = 0,
        .message = "rule target moved -- no compare/merge/find/toolbar layout call found to scan; "
                   "re-anchor CheckTabSurfacesLayOutInTheFocusedPane"});
  }
  if (placed_layouts < 2) {
    result.missing_targets.push_back(Violation{
        .path = placement_unit,
        .line = 0,
        .message = "rule target moved -- WorkspaceShell::PlaceDebugToolbar no longer lays out both the pane header "
                   "and the floating toolbar; re-anchor CheckTabSurfacesLayOutInTheFocusedPane"});
  }
  return result;
}

void RunTabSurfacesRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "src" / "workspace" / "debug");
  const std::string placement =
      "DebugToolbarPlacement WorkspaceShell::PlaceDebugToolbar(const WorkspaceLayout& layout) const {\n"
      "  placement.pane_header = ComputeDebugPaneHeaderLayout(layout.right_pane, reverse);\n"
      "  placement.floating = ComputeDebugToolbarLayout(ActiveTabSurface(layout), below, reverse);\n"
      "  return placement;\n"
      "}\n";
  WriteFile(root / "src/workspace/debug/DebugToolbarSurface.cpp", placement);
  WriteFile(root / "src/workspace/WorkspaceLayout.h",
            "DebugToolbarLayout ComputeDebugToolbarLayout(const SDL_FRect& editor_area, float y, bool r);\n"
            "DebugPaneHeaderLayout ComputeDebugPaneHeaderLayout(const SDL_FRect& pane, bool r);\n");
  WriteFile(root / "src/workspace/Bad.cpp",
            "void A(){ auto s = ComputeCompareSurfaceLayout(layout.editor_surface, tab); }\n"
            "void B(){ auto s = ComputeMergeScrollLayout(\n    layout_state->editor_surface, s, tab); }\n"
            "void D(){ auto f = ComputeBufferFindWidgetLayout(CurrentLayout(shell).editor_surface, r); }\n");
  Expect(CheckTabSurfacesLayOutInTheFocusedPane(root).violations.size() == 3,
         "the tab-surface rule must flag a compare, merge or find widget laid out in the column");
  WriteFile(root / "src/workspace/Bad.cpp",
            "void A(){ auto s = ComputeCompareSurfaceLayout(ActiveTabSurface(layout), tab); }\n"
            "void B(const SDL_FRect& editor_surface){ auto s = ComputeMergeSurfaceLayout(editor_surface, t); }\n"
            "// ComputeCompareSurfaceLayout(layout.editor_surface, tab)\n"
            "// ComputeDebugToolbarLayout(ActiveTabSurface(layout), y, r)\n"
            "const char* k = \"ComputeDebugToolbarLayout(layout.editor_surface\";\n"
            "void C(){ auto t = PlaceDebugToolbar(layout).Shown(); }\n");
  {
    const RuleResult clean = CheckTabSurfacesLayOutInTheFocusedPane(root);
    Expect(clean.violations.empty() && clean.missing_targets.empty(),
           "the tab-surface rule must pass the pane, a surface parameter, comments, strings, the layouts' "
           "declarations and a toolbar read through its placement");
  }
  WriteFile(root / "src/workspace/Bad.cpp",
            "void C(){ auto t = ComputeDebugToolbarLayout(ActiveTabSurface(layout), y, r); }\n"
            "void E(){ auto h = ComputeDebugPaneHeaderLayout(layout.right_pane, r); }\n");
  Expect(CheckTabSurfacesLayOutInTheFocusedPane(root).violations.size() == 2,
         "a debug toolbar laid out outside PlaceDebugToolbar must be flagged, floating or in the pane header");
  WriteFile(root / "src/workspace/Bad.cpp", "void A(){}\n");
  WriteFile(root / "src/workspace/debug/DebugToolbarSurface.cpp",
            placement + "void Later(){ auto t = ComputeDebugToolbarLayout(ActiveTabSurface(layout), y, r); }\n");
  Expect(CheckTabSurfacesLayOutInTheFocusedPane(root).violations.size() == 1,
         "a second layout call in the placement unit, outside the resolver, must be flagged");
  WriteFile(root / "src/workspace/debug/DebugToolbarSurface.cpp",
            "DebugToolbarPlacement WorkspaceShell::PlaceDebugToolbar(const WorkspaceLayout& layout) const {\n"
            "  placement.floating = ComputeDebugToolbarLayout(layout.editor_surface, below, reverse);\n"
            "  return placement;\n"
            "}\n");
  {
    const RuleResult column = CheckTabSurfacesLayOutInTheFocusedPane(root);
    Expect(column.violations.size() == 1 && !column.missing_targets.empty(),
           "a resolver that floats the toolbar in the column is flagged, and one that lost the pane header fails "
           "loudly");
  }
  std::filesystem::remove(root / "src/workspace/debug/DebugToolbarSurface.cpp");
  Expect(!CheckTabSurfacesLayOutInTheFocusedPane(root).missing_targets.empty(),
         "the tab-surface rule must fail loudly when the toolbar's resolver is gone");
  std::filesystem::remove(root / "src/workspace/WorkspaceLayout.h");
  Expect(!CheckTabSurfacesLayOutInTheFocusedPane(root).missing_targets.empty(),
         "the tab-surface rule must fail loudly when it finds nothing to scan");
}

}
