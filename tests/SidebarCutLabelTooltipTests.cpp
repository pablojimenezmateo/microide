#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "support/GitSidebarWait.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using Access = microide::workspace::WorkspaceShell::TestAccess;

constexpr std::string_view kLongName = "a-remarkably-long-module-name-for-the-task-scheduling-subsystem.txt";

struct CutLabelFixture {
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     WriteFile(root / kLongName, "one\n");
                     WriteFile(root / "x.txt", "one\n");
                     WriteFile(root / "lib" / "deep.c", "int deep;\n");
                     InitializeGitRepo(root);
                     CommitAll(root, "base", "base");
                     WriteFile(root / kLongName, "two\n");
                     WriteFile(root / "x.txt", "two\n");
                   }};

  void Settle() {
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  }
  std::string TooltipOver(std::string_view element) {
    const std::optional<SDL_FRect> row = flow.ElementRect(element);
    Expect(row.has_value(), "the row " + std::string(element) + " is shown");
    if (!row.has_value()) {
      return {};
    }
    Access::SetMousePositionForTest(flow.shell, row->x + row->w * 0.5f, row->y + row->h * 0.5f);
    return Access::HoveredTooltipLabel(flow.shell);
  }
};

void TestACutFileNameShowsWholeInATooltip() {
  CutLabelFixture fixture;
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "the Files place shows");
  fixture.Settle();
  const std::string row = "row:tree/" + std::string(kLongName);
  Expect(fixture.TooltipOver(row) == kLongName, "a cut file name shows whole: " + fixture.TooltipOver(row));
  Expect(fixture.TooltipOver("row:tree/x.txt").empty(), "a name that fits has no tooltip");
  Access::SetTransientDragTarget(fixture.flow.shell, workspace::DragTarget::SidebarScrollbar);
  Expect(fixture.TooltipOver(row).empty(), "no row tooltip while a drag is active");
}

void TestACutChangedFileNameShowsWholeInATooltip() {
  CutLabelFixture fixture;
  Access::ShowGitSidebar(fixture.flow.shell);
  Expect(WaitForGitSidebarEntryCount(fixture.flow.shell, 2), "Changes lists both edits");
  fixture.Settle();
  const std::string row = "row:git/" + std::string(kLongName);
  Expect(fixture.TooltipOver(row) == kLongName, "a cut changed-file name shows whole: " + fixture.TooltipOver(row));
  Expect(fixture.TooltipOver("row:git/x.txt").empty(), "a name that fits has no tooltip");
}
void TestAFileRowTooltipBetweenFramesReadsTheFramesOwnText() {
  CutLabelFixture fixture;
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show tree"), "the Files place shows");
  fixture.Settle();
  const std::string long_row = "row:tree/" + std::string(kLongName);
  const std::optional<SDL_FRect> folder_rect = fixture.flow.ElementRect("row:tree/lib");
  const std::optional<SDL_FRect> short_rect = fixture.flow.ElementRect("row:tree/x.txt");
  const std::optional<SDL_FRect> long_rect = fixture.flow.ElementRect(long_row);
  Expect(folder_rect.has_value() && short_rect.has_value() && long_rect.has_value(),
         "the folder and both file rows are shown");
  if (!folder_rect.has_value() || !short_rect.has_value() || !long_rect.has_value()) {
    return;
  }
  (void)fixture.flow.DoubleClick(*folder_rect);
  const auto tooltip_at = [&](const SDL_FRect& rect) {
    Access::SetMousePositionForTest(fixture.flow.shell, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f);
    return Access::HoveredTooltipLabel(fixture.flow.shell);
  };
  Expect(tooltip_at(*short_rect).empty(),
         "after expanding a folder rebuilt the tree, a hover before the next frame reads the frame's own row text");
  Expect(tooltip_at(*long_rect) == kLongName,
         "the cut name still shows whole from the frame's own text: " + tooltip_at(*long_rect));
}

void TestAChangesRowTooltipAfterStagingReadsTheFramesOwnText() {
  CutLabelFixture fixture;
  Access::ShowGitSidebar(fixture.flow.shell);
  Expect(WaitForGitSidebarEntryCount(fixture.flow.shell, 2), "Changes lists both edits");
  fixture.Settle();
  const std::optional<SDL_FRect> long_rect = fixture.flow.ElementRect("row:git/" + std::string(kLongName));
  const std::optional<SDL_FRect> short_rect = fixture.flow.ElementRect("row:git/x.txt");
  Expect(short_rect.has_value() && long_rect.has_value(), "both changed rows are shown");
  if (!short_rect.has_value() || !long_rect.has_value()) {
    return;
  }
  Expect(Access::StageGitSidebarEntry(fixture.flow.shell, 1), "the second change stages");
  Expect(SettleGitSidebarRefresh(fixture.flow.shell), "the Changes list rebuilds after staging");
  const auto tooltip_at = [&](const SDL_FRect& rect) {
    Access::SetMousePositionForTest(fixture.flow.shell, rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f);
    return Access::HoveredTooltipLabel(fixture.flow.shell);
  };
  Expect(tooltip_at(*short_rect).empty(),
         "after staging rebuilt the list, a hover before the next frame reads the frame's own row text");
  Expect(tooltip_at(*long_rect) == kLongName,
         "the cut changed-file name still shows whole from the frame's own text: " + tooltip_at(*long_rect));
}

void TestACutDetailShowsTheWholeRowInATooltip() {
  FlowFixture flow{"main.c", "int add;\nint run;\n"};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show outline"), "the Outline shows");
  const std::string signature = "void (std::function<void ()> task, std::chrono::milliseconds delay, int priority)";
  Access::ApplyOutlineSymbols(
      flow.shell, flow.file,
      {plugin::PluginHost::DocumentSymbolNode{
           .name = "add", .detail = signature, .kind = "method", .line = 1, .column = 5, .end_line = 1},
       plugin::PluginHost::DocumentSymbolNode{
           .name = "run", .detail = "void ()", .kind = "method", .line = 2, .column = 5, .end_line = 2}});
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  (void)flow.shell.ConsumePendingRenderInvalidation();
  const auto tooltip_over = [&](std::string_view element) {
    const std::optional<SDL_FRect> row = flow.ElementRect(element);
    Expect(row.has_value(), "the row " + std::string(element) + " is shown");
    if (!row.has_value()) {
      return std::string();
    }
    Access::SetMousePositionForTest(flow.shell, row->x + row->w * 0.5f, row->y + row->h * 0.5f);
    return Access::HoveredTooltipLabel(flow.shell);
  };
  Expect(tooltip_over("row:outline/add") == "add \xc2\xb7 " + signature,
         "a name that fits beside a cut signature shows the whole row, name then detail: " +
             tooltip_over("row:outline/add"));
  Expect(tooltip_over("row:outline/run").empty(), "a row that fits whole has no tooltip");
}
}

void RegisterSidebarCutLabelTooltipTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SidebarCutLabelTooltip/ACutFileNameShowsWholeInATooltip", TestACutFileNameShowsWholeInATooltip);
  AddTest(tests, "SidebarCutLabelTooltip/ACutDetailShowsTheWholeRowInATooltip",
          TestACutDetailShowsTheWholeRowInATooltip);
  AddTest(tests, "SidebarCutLabelTooltip/ACutChangedFileNameShowsWholeInATooltip",
          TestACutChangedFileNameShowsWholeInATooltip);
  AddTest(tests, "SidebarCutLabelTooltip/AFileRowTooltipBetweenFramesReadsTheFramesOwnText",
          TestAFileRowTooltipBetweenFramesReadsTheFramesOwnText);
  AddTest(tests, "SidebarCutLabelTooltip/AChangesRowTooltipAfterStagingReadsTheFramesOwnText",
          TestAChangesRowTooltipAfterStagingReadsTheFramesOwnText);
}

}
