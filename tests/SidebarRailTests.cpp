#include "TestSupport.h"

#include "workspace/SidebarRail.h"
#include "workspace/UiMetrics.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

#include <algorithm>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::ComputeSidebarRail;
using workspace::RailItemKind;
using workspace::SidebarMode;
using workspace::SidebarRailLayout;
using workspace::SidebarViewInfo;

std::vector<SidebarViewInfo> OrderedViewsWithPlugins(int plugins) {
  static const std::vector<std::string> kIds{"todo", "tasks", "journal", "bookmarks", "timeline", "docker"};
  std::vector<SidebarViewInfo> views{
      {.id = "tree", .label = "Files", .mode = SidebarMode::Tree},
      {.id = "search", .label = "Search", .mode = SidebarMode::Search},
      {.id = "git", .label = "Changes", .mode = SidebarMode::Git},
      {.id = "problems", .label = "Problems", .mode = SidebarMode::Problems},
      {.id = "tests", .label = "Tests", .mode = SidebarMode::Tests},
      {.id = "outline", .label = "Outline", .mode = SidebarMode::Outline},
      {.id = "notes", .label = "Notes", .mode = SidebarMode::Notes},
  };
  for (int i = 0; i < plugins; ++i) {
    views.push_back(SidebarViewInfo{.id = kIds[static_cast<std::size_t>(i)],
                                    .label = kIds[static_cast<std::size_t>(i)],
                                    .mode = SidebarMode::Plugin});
  }
  return views;
}

std::vector<std::string> IdsOf(const SidebarRailLayout& rail) {
  std::vector<std::string> ids;
  for (const auto& item : rail.items) {
    ids.emplace_back(item.kind == RailItemKind::Settings   ? "<settings>"
                     : item.kind == RailItemKind::Overflow ? "<more>"
                     : item.kind == RailItemKind::Dock     ? "<dock>"
                                                           : std::string(item.view_id));
  }
  return ids;
}

void TestPlacesThenPluginsThenSettings() {
  const auto views = OrderedViewsWithPlugins(2);
  const SidebarRailLayout rail = ComputeSidebarRail(SDL_FRect{0.0f, 57.0f, 40.0f, 800.0f}, views, "search", false);
  const std::vector<std::string> expected{"tree",  "search", "git",  "outline", "problems",
                                          "tests", "notes",  "todo", "tasks",   "<settings>"};
  Expect(IdsOf(rail) == expected, "the rail lists the seven places, the plugin views in policy order, then Settings");
  Expect(rail.overflow.empty(), "a tall rail overflows nothing");
  Expect(rail.items[0].label == "Files" && rail.items[2].label == "Changes",
         "Project and Source Control read Files and Changes");
  Expect(rail.items[7].kind == RailItemKind::Plugin && rail.items[0].kind == RailItemKind::Place,
         "plugin views are plugin tiles");
  Expect(rail.items[6].label == "Notes" && rail.items[6].mode == SidebarMode::Notes &&
             rail.items[6].kind == RailItemKind::Place,
         "Notes is the last place");
  for (const auto& item : rail.items) {
    Expect(item.rect.x == 0.0f && item.rect.w == 40.0f && item.rect.h == workspace::ui::kRailItemHeight,
           "every item spans the rail and is one rail item tall");
  }
  Expect(rail.divider.h == 1.0f && rail.divider.y > rail.items[6].rect.y + rail.items[6].rect.h &&
             rail.divider.y < rail.items[7].rect.y,
         "a divider sits between the places and the plugin views");
  Expect(rail.items.back().rect.y + rail.items.back().rect.h == 857.0f, "Settings sits at the bottom of the rail");
  Expect(rail.FindView("agents") == nullptr, "Agents is not a place");
  Expect(rail.title == "Search", "the title is the active view's label");
  Expect(ComputeSidebarRail(SDL_FRect{0.0f, 57.0f, 40.0f, 800.0f}, views, "tasks", false).title == "tasks",
         "a plugin view titles the panel with its label");
  Expect(ComputeSidebarRail(SDL_FRect{0.0f, 57.0f, 40.0f, 800.0f}, views, "git", false).title == "Changes",
         "a built-in view titles the panel even when the ordered list omits it");
}

void TestNoPluginsNoDivider() {
  const auto views = OrderedViewsWithPlugins(0);
  const SidebarRailLayout rail = ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, 600.0f}, views, "search", false);
  Expect(rail.items.size() == 8 && rail.divider.h == 0.0f, "seven places and Settings, no divider");
  Expect(rail.items[6].rect.y + rail.items[6].rect.h == rail.items[0].rect.y + 7.0f * workspace::ui::kRailItemHeight,
         "places stack with no gaps");
}

void TestAShortRailOverflowsTheLowestRankFirst() {
  const auto views = OrderedViewsWithPlugins(3);
  std::size_t last_shown = 100;
  for (float height = 600.0f; height >= workspace::ui::kRailItemHeight; height -= 1.0f) {
    const SidebarRailLayout rail = ComputeSidebarRail(SDL_FRect{0.0f, 10.0f, 40.0f, height}, views, "search", false);
    const std::vector<std::string> ids = IdsOf(rail);
    if (height < 2.0f * workspace::ui::kRailItemHeight) {
      Expect(ids == std::vector<std::string>{"<more>"} && rail.overflow.size() == 11 &&
                 rail.overflow.back().kind == RailItemKind::Settings,
             "a one-item rail is ⋯ holding every view and Settings, at " + std::to_string(height));
      continue;
    }
    Expect(ids.back() == "<settings>", "Settings stays at " + std::to_string(height));
    for (const auto& item : rail.items) {
      Expect(item.rect.y >= 10.0f && item.rect.y + item.rect.h <= 10.0f + height + 1e-3f,
             "no item is drawn clipped at height " + std::to_string(height));
      if (item.kind != RailItemKind::Settings) {
        Expect(item.rect.y + item.rect.h <= rail.items.back().rect.y + 1e-3f, "items stay above Settings");
      }
    }
    const bool more = std::find(ids.begin(), ids.end(), "<more>") != ids.end();
    Expect(more == !rail.overflow.empty(), "⋯ shows exactly when items overflowed");
    const std::size_t shown = rail.items.size() - 1 - (more ? 1 : 0);
    Expect(shown + rail.overflow.size() == 10, "every view is placed or in ⋯");
    Expect(shown <= last_shown, "a shorter rail never shows more");
    last_shown = shown;
    for (std::size_t i = 0; i < rail.overflow.size(); ++i) {
      const std::size_t rank_position = shown + i;
      const std::vector<std::string> ranked{"tree",  "search", "git",  "outline", "problems",
                                            "tests", "notes",  "todo", "tasks",   "journal"};
      Expect(rail.overflow[i].view_id == ranked[rank_position],
             "⋯ holds the lowest-ranked views in order at height " + std::to_string(height));
    }
  }
}

void TestItemAtFindsTheItemUnderThePointer() {
  const auto views = OrderedViewsWithPlugins(1);
  const SidebarRailLayout rail = ComputeSidebarRail(SDL_FRect{0.0f, 50.0f, 40.0f, 700.0f}, views, "search", false);
  const auto search = rail.ItemAt(20.0f, rail.items[1].rect.y);
  Expect(search.has_value() && rail.items[*search].view_id == "search", "the top edge of Search hits Search");
  Expect(!rail.ItemAt(40.0f, rail.items[1].rect.y + 3.0f).has_value(), "the rail's right edge is outside it");
  Expect(!rail.ItemAt(20.0f, rail.divider.y).has_value(), "the divider band is not an item");
  const auto settings = rail.ItemAt(5.0f, 749.0f);
  Expect(settings.has_value() && rail.items[*settings].kind == RailItemKind::Settings, "the bottom hits Settings");
}

void TestTheDockItemSitsAboveSettingsWhileItFits() {
  const auto views = OrderedViewsWithPlugins(1);
  const SidebarRailLayout tall = ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, 600.0f}, views, "search", true);
  const std::vector<std::string> expected{"tree",  "search", "git",    "outline",   "problems",
                                          "tests", "notes",  "todo", "<dock>", "<settings>"};
  Expect(IdsOf(tall) == expected, "the dock item is the last one above Settings");
  const auto& dock = tall.items[8];
  Expect(dock.view_id == "agents" && dock.label == "Agents" && dock.mode == SidebarMode::Agents,
         "it shows the Agents view");
  Expect(dock.rect.y + dock.rect.h == tall.items[9].rect.y && dock.rect.h == workspace::ui::kRailItemHeight,
         "it sits directly on Settings");
  Expect(IdsOf(ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, 600.0f}, views, "search", false)).size() == 9,
         "a rail asked for no dock item has none");

  for (float height = 600.0f; height >= workspace::ui::kRailItemHeight; height -= 1.0f) {
    const SidebarRailLayout rail = ComputeSidebarRail(SDL_FRect{0.0f, 10.0f, 40.0f, height}, views, "search", true);
    std::size_t placed = 0;
    std::size_t in_menu = 0;
    for (const auto& item : rail.items) {
      placed += item.kind == RailItemKind::Dock ? 1 : 0;
      Expect(item.rect.y >= 10.0f && item.rect.y + item.rect.h <= 10.0f + height + 1e-3f,
             "no item is clipped at height " + std::to_string(height));
      for (const auto& other : rail.items) {
        Expect(&item == &other || item.rect.y + item.rect.h <= other.rect.y + 1e-3f ||
                   other.rect.y + other.rect.h <= item.rect.y + 1e-3f,
               "no two items overlap at height " + std::to_string(height));
      }
    }
    for (const auto& item : rail.overflow) {
      in_menu += item.kind == RailItemKind::Dock ? 1 : 0;
    }
    Expect(placed + in_menu == 1, "the dock item is on the rail or in ⋯, once, at height " + std::to_string(height));
    Expect(in_menu == 0 || IdsOf(rail).front() == "<more>" || IdsOf(rail)[IdsOf(rail).size() - 2] == "<more>",
           "a dock item in ⋯ has a ⋯ to open at height " + std::to_string(height));
  }
}

void TestMoreViewsThanTheRailHoldsKeepItsFixedItems() {
  std::vector<std::string> ids;
  for (int i = 0; i < 40; ++i) {
    ids.push_back("plugin-" + std::to_string(i));
  }
  std::vector<SidebarViewInfo> views;
  for (const std::string& id : ids) {
    views.push_back(SidebarViewInfo{.id = id, .label = id, .mode = SidebarMode::Plugin});
  }
  const SidebarRailLayout tall = ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, 4000.0f}, views, "tree", true);
  const std::vector<std::string> tall_ids = IdsOf(tall);
  Expect(tall.items.size() == workspace::kMaxRailViews + 2 && tall_ids.back() == "<settings>" &&
             tall_ids[tall_ids.size() - 2] == "<dock>",
         "a rail with room for every view it ranks still ends in the dock item and Settings: " +
             std::to_string(tall.items.size()));
  const SidebarRailLayout shorter = ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, 400.0f}, views, "tree", true);
  const std::vector<std::string> short_ids = IdsOf(shorter);
  Expect(short_ids.back() == "<settings>" && short_ids[short_ids.size() - 2] == "<dock>" &&
             short_ids[short_ids.size() - 3] == "<more>",
         "a shorter one ends in ⋯, the dock item and Settings");
  const SidebarRailLayout one = ComputeSidebarRail(SDL_FRect{0.0f, 0.0f, 40.0f, workspace::ui::kRailItemHeight},
                                                   views, "tree", true);
  Expect(one.overflow.size() == workspace::kMaxRailViews + 2 && one.overflow.back().kind == RailItemKind::Settings,
         "a one-item rail keeps every ranked view, the dock item and Settings in ⋯");
}

}

void RegisterSidebarRailTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SidebarRail/PlacesThenPluginsThenSettings", TestPlacesThenPluginsThenSettings);
  AddTest(tests, "SidebarRail/NoPluginsNoDivider", TestNoPluginsNoDivider);
  AddTest(tests, "SidebarRail/AShortRailOverflowsTheLowestRankFirst", TestAShortRailOverflowsTheLowestRankFirst);
  AddTest(tests, "SidebarRail/ItemAtFindsTheItemUnderThePointer", TestItemAtFindsTheItemUnderThePointer);
  AddTest(tests, "SidebarRail/TheDockItemSitsAboveSettingsWhileItFits", TestTheDockItemSitsAboveSettingsWhileItFits);
  AddTest(tests, "SidebarRail/MoreViewsThanTheRailHoldsKeepItsFixedItems",
          TestMoreViewsThanTheRailHoldsKeepItsFixedItems);
}

}
