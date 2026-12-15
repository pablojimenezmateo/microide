#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "workspace/SidebarRail.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using Access = microide::workspace::WorkspaceShell::TestAccess;
using workspace::RailItemKind;

std::vector<std::string> RailPlaces(FlowFixture& flow) {
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  (void)flow.shell.ConsumePendingRenderInvalidation();
  const workspace::SidebarRailLayout rail = Access::SidebarRail(flow.shell);
  std::vector<std::string> ids;
  for (const workspace::RailItem& item : rail.items) {
    if (item.kind == RailItemKind::Place) {
      ids.emplace_back(item.view_id);
    }
  }
  for (const workspace::RailItem& item : rail.overflow) {
    if (item.kind == RailItemKind::Place) {
      ids.emplace_back(item.view_id);
    }
  }
  return ids;
}

std::string ShownPlace(FlowFixture& flow) { return Access::CurrentProjectState(flow.shell).sidebar.view_id; }

void TestAHiddenPlaceLeavesTheRail() {
  FlowFixture flow{"main.c", "int main;\n"};
  Expect(RailPlaces(flow) == std::vector<std::string>{"tree", "search", "git", "outline", "problems", "tests", "notes"},
         "every place is on the rail by default");
  Expect(Access::SetSettingValue(flow.shell, "sidebar.rail.problems", "false") &&
             Access::SetSettingValue(flow.shell, "sidebar.rail.tests", "false"),
         "the rail settings of Problems and Tests turn off");
  Expect(RailPlaces(flow) == std::vector<std::string>{"tree", "search", "git", "outline", "notes"},
         "Problems and Tests leave the rail and its overflow, and the places after them move up");
}

void TestAHiddenPlaceIsOnTheRailWhileItIsShown() {
  FlowFixture flow{"main.c", "int main;\n"};
  Expect(Access::SetSettingValue(flow.shell, "sidebar.rail.problems", "false"), "Problems is hidden");
  (void)DispatchEvents(flow.shell, {KeyDownEvent(SDLK_M, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT))});
  Expect(ShownPlace(flow) == "problems", "its chord still shows Problems: " + ShownPlace(flow));
  Expect(RailPlaces(flow) == std::vector<std::string>{"tree", "search", "git", "outline", "problems", "tests", "notes"},
         "the rail marks what the panel shows, so Problems is on it while shown");
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show tree"), "Files shows");
  Expect(RailPlaces(flow) == std::vector<std::string>{"tree", "search", "git", "outline", "tests", "notes"},
         "Problems leaves the rail once another place is shown");
}

void TestHidingTheShownPlaceChangesNothingUntilItIsLeft() {
  FlowFixture flow{"main.c", "int main;\n"};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "Notes shows");
  Expect(Access::SetSettingValue(flow.shell, "sidebar.rail.notes", "false"), "Notes is hidden while shown");
  Expect(ShownPlace(flow) == "notes" && RailPlaces(flow).back() == "notes",
         "the panel still shows Notes and its rail item stays");
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show git"), "Changes shows");
  Expect(RailPlaces(flow).back() == "tests", "Notes leaves the rail once it is left");
}

void TestARailBadgeGrowingAndShrinkingRepaintsWhatItCovered() {
  FlowFixture flow{"main.c", "int main;\n"};
  flow.ExpectFresh(workspace::RenderInvalidation{.full = true}, "the file in its tab");
  auto& git = Access::CurrentProjectState(flow.shell).sidebar.git;
  for (const std::size_t count : {std::size_t{2}, std::size_t{62}, std::size_t{2}, std::size_t{100}, std::size_t{9}}) {
    git.entries.assign(count, workspace::GitSidebarEntry{});
    workspace::RenderInvalidation unannounced;
    unannounced.rects.push_back(SDL_FRect{0.0f, 0.0f, 1.0f, 1.0f});
    flow.ExpectFresh(unannounced, "the Changes badge turning to " + std::to_string(count));
    const std::optional<workspace::SidebarRailItemPaint> painted =
        Access::PreparedRailItem(flow.shell, workspace::SidebarMode::Git);
    Expect(painted.has_value() && painted->badge == std::min<std::size_t>(count, 100),
           "the Changes item counts " + std::to_string(count) + " changes");
  }
}

void TestEveryRailSettingDescriptionFitsItsRowAt1280() {
  FlowFixture flow{"main.c", "int main;\n", 1280, 720};
  Access::OpenSettingsTab(flow.shell);
  Access::SetSettingsOverlayQueryAndRefresh(flow.shell, "sidebar.rail");
  flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  (void)flow.shell.ConsumePendingRenderInvalidation();
  const std::vector<std::pair<std::string, float>> rows = Access::SettingsShownDescriptionOverflow(flow.shell);
  Expect(rows.size() == 6, "the filter shows the six rail settings: " + std::to_string(rows.size()));
  for (const auto& [id, overflow] : rows) {
    Expect(id.starts_with("sidebar.rail.") && overflow <= 0.0f,
           id + "'s description fits its row at 1280 px wide, over by " + std::to_string(overflow));
  }
}

void TestBothFontDescriptionsFitTheirRowsAt1280() {
  FlowFixture flow{"main.c", "int main;\n", 1280, 720};
  Access::OpenSettingsTab(flow.shell);
  for (const std::string_view id : {"editor.font_family", "terminal.font_family"}) {
    Access::SetSettingsOverlayQueryAndRefresh(flow.shell, std::string(id));
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
    const std::vector<std::pair<std::string, float>> rows = Access::SettingsShownDescriptionOverflow(flow.shell);
    Expect(rows.size() == 1 && rows.front().first == id,
           "the filter shows " + std::string(id) + ": " + std::to_string(rows.size()) + " rows");
    for (const auto& [shown, overflow] : rows) {
      Expect(overflow <= 0.0f, shown + "'s description fits beside its text field at 1280 px, over by " +
                                   std::to_string(overflow));
    }
  }
}

}

void RegisterSidebarRailPlacesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SidebarRailPlaces/AHiddenPlaceLeavesTheRail", TestAHiddenPlaceLeavesTheRail);
  AddTest(tests, "SidebarRailPlaces/AHiddenPlaceIsOnTheRailWhileItIsShown", TestAHiddenPlaceIsOnTheRailWhileItIsShown);
  AddTest(tests, "SidebarRailPlaces/HidingTheShownPlaceChangesNothingUntilItIsLeft",
          TestHidingTheShownPlaceChangesNothingUntilItIsLeft);
  AddTest(tests, "SidebarRailPlaces/ARailBadgeGrowingAndShrinkingRepaintsWhatItCovered",
          TestARailBadgeGrowingAndShrinkingRepaintsWhatItCovered);
  AddTest(tests, "SidebarRailPlaces/EveryRailSettingDescriptionFitsItsRowAt1280",
          TestEveryRailSettingDescriptionFitsItsRowAt1280);
  AddTest(tests, "SettingsDescriptions/BothFontDescriptionsFitTheirRowsAt1280",
          TestBothFontDescriptionsFitTheirRowsAt1280);
}

}
