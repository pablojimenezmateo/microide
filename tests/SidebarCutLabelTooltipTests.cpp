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

}

void RegisterSidebarCutLabelTooltipTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SidebarCutLabelTooltip/ACutFileNameShowsWholeInATooltip", TestACutFileNameShowsWholeInATooltip);
  AddTest(tests, "SidebarCutLabelTooltip/ACutChangedFileNameShowsWholeInATooltip",
          TestACutChangedFileNameShowsWholeInATooltip);
}

}
