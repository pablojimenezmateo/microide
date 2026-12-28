#include "TestSupport.h"

#include "render/TextRenderer.h"
#include "workspace/TabHeader.h"
#include "workspace/PanelHeader.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/ToolbarTooltip.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/UiMetrics.h"

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

#include <array>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::ActionId;
using workspace::LayoutToolbar;
using workspace::ToolbarGlyph;
using workspace::ToolbarItem;
using workspace::ToolbarItemKind;
using workspace::ToolbarLayout;

constexpr SDL_FRect kWide{100.0f, 40.0f, 600.0f, 28.0f};

std::array<ToolbarItem, 5> HeaderItems() {
  return {{
      {.action = ActionId::ComparePreviousChange, .glyph = ToolbarGlyph::ChevronUp, .label = "Previous", .rank = 5},
      {.action = ActionId::CompareNextChange, .glyph = ToolbarGlyph::ChevronDown, .label = "Next", .rank = 6},
      {.action = ActionId::GitSync, .glyph = ToolbarGlyph::Sync, .label = "Sync", .rank = 2},
      {.action = ActionId::GitRefresh, .glyph = ToolbarGlyph::Collapse, .label = "Refresh", .rank = 1},
      {.action = ActionId::GitCommit,
       .label = "Commit",
       .label_width = 44.0f,
       .rank = 0,
       .kind = ToolbarItemKind::Primary},
  }};
}

float RowRight(const ToolbarLayout& layout) {
  float right = layout.overflow_button.w > 0.0f ? layout.overflow_button.x + layout.overflow_button.w : 0.0f;
  for (const auto& entry : layout.placed) {
    right = std::max(right, entry.rect.x + entry.rect.w);
  }
  return right;
}

void TestEverythingFitsRightAligned() {
  const auto items = HeaderItems();
  const ToolbarLayout layout = LayoutToolbar(kWide, items);
  Expect(layout.placed.size() == items.size() && !layout.HasOverflow() && layout.overflow_button.w == 0.0f,
         "a wide header places every item and shows no ⋯");
  for (std::size_t i = 0; i < layout.placed.size(); ++i) {
    Expect(layout.placed[i].item == i, "items keep their display order");
    Expect(layout.placed[i].rect.h == workspace::ui::kControlHeight &&
               layout.placed[i].rect.y == kWide.y + (kWide.h - workspace::ui::kControlHeight) * 0.5f,
           "items are control height, centred in the row");
    if (i > 0) {
      const SDL_FRect& previous = layout.placed[i - 1].rect;
      Expect(layout.placed[i].rect.x == previous.x + previous.w + workspace::ui::kGapS, "items are kGapS apart");
    }
  }
  Expect(RowRight(layout) == kWide.x + kWide.w, "the row ends at the right edge");
  Expect(layout.placed[0].rect.w == workspace::ui::kGlyphButtonWidth, "a glyph item is a glyph button");
  Expect(layout.placed[4].rect.w == 44.0f + 2.0f * workspace::ui::kGapL, "the primary fits its label");
}

void TestOverflowFollowsRankLowestFirst() {
  const auto items = HeaderItems();
  const float full = LayoutToolbar(kWide, items).placed.back().rect.x + 64.0f - LayoutToolbar(kWide, items).placed[0].rect.x;
  std::vector<std::size_t> overflowed_before;
  for (float width = full; width >= 0.0f; width -= 1.0f) {
    const ToolbarLayout layout = LayoutToolbar(SDL_FRect{kWide.x, kWide.y, width, kWide.h}, items);
    std::vector<std::size_t> overflowed(layout.overflow.begin(), layout.overflow.end());
    Expect(overflowed.size() >= overflowed_before.size() &&
               std::equal(overflowed_before.begin(), overflowed_before.end(), overflowed.begin()),
           "narrowing only adds to the overflow, never reorders it (width " + std::to_string(width) + ")");
    for (std::size_t i = 1; i < overflowed.size(); ++i) {
      const bool previous_primary = items[overflowed[i - 1]].kind == ToolbarItemKind::Primary;
      const bool current_primary = items[overflowed[i]].kind == ToolbarItemKind::Primary;
      Expect(previous_primary <= current_primary, "the primary is never in ⋯ before a glyph");
      if (previous_primary == current_primary) {
        Expect(items[overflowed[i - 1]].rank <= items[overflowed[i]].rank, "glyphs overflow lowest rank first");
      }
    }
    Expect(layout.HasOverflow() == (layout.overflow_button.w > 0.0f) || layout.placed.empty(),
           "⋯ shows exactly when something overflowed");
    if (layout.overflow_button.w > 0.0f) {
      Expect(RowRight(layout) <= kWide.x + width + 1e-3f && layout.overflow_button.x >= kWide.x,
             "the row with ⋯ still fits the width");
    }
    overflowed_before = std::move(overflowed);
  }
  const std::vector<std::size_t> expected{3, 2, 0, 1, 4};
  Expect(overflowed_before == expected, "at zero width everything is in ⋯ in rank order, the primary last");
}

void TestPrimaryOutlastsGlyphsWithTheLowestRank() {
  const auto items = HeaderItems();
  const float primary_and_menu =
      44.0f + 2.0f * workspace::ui::kGapL + workspace::ui::kGapS + workspace::ui::kGlyphButtonWidth;
  const ToolbarLayout layout = LayoutToolbar(SDL_FRect{0.0f, 0.0f, primary_and_menu, 28.0f}, items);
  Expect(layout.placed.size() == 1 && layout.placed[0].item == 4, "only the primary stays, rank 0 or not");
  Expect(layout.overflow.size() == 4, "every glyph went into ⋯");
  Expect(layout.overflow_button.x + layout.overflow_button.w + workspace::ui::kGapS == layout.placed[0].rect.x,
         "⋯ sits just before the primary");
}

void TestMenuOnlyItemsAlwaysOverflow() {
  std::array<ToolbarItem, 3> items{{
      {.action = ActionId::CompareNextChange, .glyph = ToolbarGlyph::ChevronDown, .label = "Next", .rank = 4},
      {.action = ActionId::CompareCopyPath, .label = "Open Result File", .rank = 1, .kind = ToolbarItemKind::Text,
       .menu_only = true},
      {.action = ActionId::GitCommit, .label = "Save", .label_width = 30.0f, .kind = ToolbarItemKind::Primary},
  }};
  const ToolbarLayout layout = LayoutToolbar(kWide, items);
  Expect(layout.overflow.size() == 1 && layout.overflow[0] == 1, "a menu-only item lives in ⋯ on a wide row");
  Expect(layout.placed.size() == 2 && layout.overflow_button.w > 0.0f, "the others are placed, with ⋯");
  Expect(layout.overflow_button.x > layout.placed[0].rect.x && layout.overflow_button.x < layout.placed[1].rect.x,
         "⋯ goes between the glyphs and the primary");
}

void TestSameInputsGiveTheSameLayout() {
  const auto items = HeaderItems();
  for (const float width : {600.0f, 120.0f, 61.0f, 10.0f}) {
    const SDL_FRect rect{3.5f, 7.25f, width, 26.0f};
    const ToolbarLayout first = LayoutToolbar(rect, items);
    const ToolbarLayout second = LayoutToolbar(rect, items);
    Expect(first.placed.size() == second.placed.size() && first.overflow.size() == second.overflow.size(),
           "same counts");
    for (std::size_t i = 0; i < first.placed.size(); ++i) {
      Expect(first.placed[i].item == second.placed[i].item && first.placed[i].rect.x == second.placed[i].rect.x &&
                 first.placed[i].rect.w == second.placed[i].rect.w,
             "same rects");
    }
    Expect(std::equal(first.overflow.begin(), first.overflow.end(), second.overflow.begin()), "same overflow");
  }
}

void TestLayoutAllocatesNothing() {
  const auto items = HeaderItems();
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  float sum = 0.0f;
  for (float width = 400.0f; width > 0.0f; width -= 7.0f) {
    const ToolbarLayout layout = LayoutToolbar(SDL_FRect{0.0f, 0.0f, width, 28.0f}, items);
    sum += static_cast<float>(layout.placed.size()) + layout.overflow_button.x;
    sum += layout.HitTest(items, width - 2.0f, 14.0f).has_value() ? 1.0f : 0.0f;
  }
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0, "toolbar layout and hit-testing allocate nothing, got " +
                                     std::to_string(delta.allocations));
#endif
  Expect(sum > 0.0f, "the loop laid something out");
}

void TestHitTestingAtTheEdges() {
  auto items = HeaderItems();
  items[2].enabled = false;
  const ToolbarLayout layout = LayoutToolbar(kWide, items);
  const SDL_FRect next = *layout.RectOf(1);
  const float mid_y = next.y + next.h * 0.5f;
  Expect(layout.HitTest(items, next.x, mid_y) == ActionId::CompareNextChange, "the left edge is inside");
  Expect(layout.HitTest(items, next.x + next.w - 0.01f, mid_y) == ActionId::CompareNextChange,
         "just before the right edge is inside");
  Expect(!layout.HitTest(items, next.x + next.w, mid_y).has_value(), "the right edge is the gap, not the button");
  Expect(!layout.HitTest(items, next.x + 1.0f, next.y - 0.01f).has_value(), "above the button misses");
  Expect(!layout.HitTest(items, next.x + 1.0f, next.y + next.h).has_value(), "the bottom edge misses");
  const SDL_FRect sync = *layout.RectOf(2);
  Expect(!layout.HitTest(items, sync.x + 2.0f, mid_y).has_value() && layout.ItemAt(sync.x + 2.0f, mid_y) == 2u,
         "a disabled item is found for its tooltip but answers no action");
  const ToolbarLayout narrow = LayoutToolbar(SDL_FRect{0.0f, 0.0f, 120.0f, 28.0f}, items);
  Expect(narrow.HasOverflow() && narrow.OverflowButtonContains(narrow.overflow_button.x, 14.0f) &&
             !narrow.HitTest(items, narrow.overflow_button.x, 14.0f).has_value(),
         "the ⋯ button is its own target, not an item's");
}

void TestTooltipIsTheCommandLabelAndItsChord() {
  const std::vector<workspace::ResolvedKeybinding> bindings = workspace::ResolveKeybindings(
      std::vector<plugin::PluginHost::ContributedKeybinding>{});
  const workspace::ActionSpec* next = workspace::FindWorkspaceActionSpec(ActionId::CompareNextChange);
  Expect(next != nullptr, "Next Change is a registered command");
  const std::string tooltip = workspace::ToolbarTooltipText(ActionId::CompareNextChange, bindings);
  Expect(tooltip == std::string(next->label) + " · Alt+]",
         "the Next tooltip reads the registry's label and its bound chord: " + tooltip);

  std::vector<workspace::ResolvedKeybinding> rebound = bindings;
  for (workspace::ResolvedKeybinding& binding : rebound) {
    if (binding.action == ActionId::CompareNextChange) {
      binding.key = SDLK_N;
      binding.modifiers = SDL_KMOD_CTRL;
    }
  }
  Expect(workspace::ToolbarTooltipText(ActionId::CompareNextChange, rebound) == std::string(next->label) + " · Ctrl+N",
         "a rebound key shows in the tooltip");

  const workspace::ActionSpec* copy_path = workspace::FindWorkspaceActionSpec(ActionId::CompareCopyPath);
  Expect(copy_path != nullptr && workspace::ToolbarTooltipText(ActionId::CompareCopyPath, bindings) ==
                                     std::string(copy_path->label),
         "an unbound command's tooltip is its label alone, with no dangling separator");
}

void TestARailTooltipIsTheViewLabelAndTheChordThatOpensIt() {
  const std::vector<workspace::ResolvedKeybinding> bindings = workspace::ResolveKeybindings(
      std::vector<plugin::PluginHost::ContributedKeybinding>{});
  Expect(workspace::SidebarViewTooltipText("Files", "tree", bindings) == "Files · Ctrl+Shift+E",
         "Files reads its sidebar-show binding");
  Expect(workspace::SidebarViewTooltipText("Search", "search", bindings) == "Search · Ctrl+Shift+F",
         "Search reads the project-search binding that opens it");
  Expect(workspace::SidebarViewTooltipText("Changes", "git", bindings) == "Changes · Ctrl+Shift+G",
         "Changes reads its sidebar-show binding, not another view's");
  Expect(workspace::SidebarViewTooltipText("Todo", "todo", bindings) == "Todo",
         "an unbound plugin view shows its label alone");
}

void TestAPanelHeaderShortensItsTitleToItsToolbar() {
  using workspace::LayOutPanelHeader;
  using workspace::SidebarMode;
  const SDL_FRect sidebar{40.0f, 25.0f, 260.0f, 600.0f};
  const workspace::PanelHeader files = LayOutPanelHeader(SidebarMode::Tree, sidebar, true, false, true);
  Expect(files.toolbar.placed.size() == 1 && files.toolbar.overflow.size() == 1 &&
             files.HitTest(files.toolbar.placed[0].rect.x + 1.0f, files.toolbar.placed[0].rect.y + 1.0f) ==
                 ActionId::TreeCollapseAll,
         "Files shows Collapse and keeps Refresh in ⋯");
  Expect(files.title.x == files.row.x && files.title.x + files.title.w < files.toolbar.placed[0].rect.x,
         "the title ends before the toolbar");
  const workspace::PanelHeader nothing_to_collapse = LayOutPanelHeader(SidebarMode::Tree, sidebar, false, false, true);
  const SDL_FRect collapse = nothing_to_collapse.toolbar.placed[0].rect;
  Expect(!nothing_to_collapse.HitTest(collapse.x + 1.0f, collapse.y + 1.0f).has_value() &&
             !nothing_to_collapse.ControlAt(collapse.x + 1.0f, collapse.y + 1.0f).has_value(),
         "a disabled Collapse answers no command and no hover");
  const workspace::PanelHeader changes = LayOutPanelHeader(SidebarMode::Git, sidebar, false, false, true);
  Expect(changes.toolbar.placed.size() == 1 && changes.toolbar.overflow.size() == 6,
         "Changes shows Sync and keeps Refresh, Fetch, Pull, Push and the two commits that ask first in ⋯");
  const workspace::PanelHeader outside = LayOutPanelHeader(SidebarMode::Git, sidebar, false, false, false);
  Expect(outside.toolbar.placed.empty() && outside.items.size() == 1 && outside.items.front().action == ActionId::GitRefresh,
         "outside a repository Changes offers Refresh alone: no Sync, Fetch, Pull or Push");
  const workspace::PanelHeader outline = LayOutPanelHeader(SidebarMode::Outline, sidebar, false, false, true);
  Expect(outline.items.empty() && outline.title.w == outline.row.w, "a place with no actions keeps the whole row");
  const workspace::PanelHeader hidden = LayOutPanelHeader(SidebarMode::Tree, SDL_FRect{}, true, false, true);
  Expect(hidden.toolbar.placed.empty() && hidden.toolbar.overflow_button.w == 0.0f, "no panel, no toolbar");
  Expect(files.back.w == 0.0f && !files.HitTest(files.row.x + 1.0f, files.row.y + files.row.h * 0.5f).has_value(),
         "a place has no back glyph");
  const workspace::PanelHeader host = LayOutPanelHeader(SidebarMode::Host, sidebar, false, true, true);
  Expect(host.back.x == host.row.x && host.back.w > 0.0f && host.title.x >= host.back.x + host.back.w &&
             host.title.x + host.title.w == host.row.x + host.row.w &&
             host.HitTest(host.back.x + 1.0f, host.back.y + 1.0f) == ActionId::SidebarBack &&
             host.ControlAt(host.back.x + 1.0f, host.back.y + 1.0f).has_value(),
         "a detail leads with a back glyph and its title follows it");
}

void TestAMergeHeaderIsOneRowOfNavigationTogglesAndSave() {
  using workspace::LayOutMergeHeader;
  using workspace::MergeHeader;
  using workspace::MergeHeaderState;
  const render::TextRenderer text;
  const SDL_FRect surface{200.0f, 60.0f, 900.0f, 500.0f};
  const MergeHeader header =
      LayOutMergeHeader(surface, MergeHeaderState{.has_conflicts = true, .base_visible = true}, text);
  Expect(header.row.y == surface.y && header.row.h == workspace::ui::kHeaderHeight,
         "the merge header is one header-height row at the top of the surface");
  const auto action_at = [&](std::size_t item) {
    const std::optional<SDL_FRect> rect = header.toolbar.RectOf(item);
    return rect.has_value() ? header.HitTest(rect->x + rect->w * 0.5f, rect->y + rect->h * 0.5f) : std::nullopt;
  };
  Expect(action_at(0) == ActionId::MergePreviousConflict && action_at(1) == ActionId::MergeNextConflict &&
             action_at(2) == ActionId::MergeToggleBase && action_at(3) == ActionId::MergeMarkResolved &&
             action_at(5) == ActionId::Save,
         "each control answers its command");
  Expect(header.Items()[0].glyph != ToolbarGlyph::None && header.Items()[1].glyph != ToolbarGlyph::None,
         "previous and next are glyphs");
  Expect(header.Items()[2].kind == ToolbarItemKind::Toggle && header.Items()[2].toggled &&
             header.Items()[3].kind == ToolbarItemKind::Toggle && !header.Items()[3].toggled,
         "Base and Resolved are toggles that show their state");
  Expect(header.Items()[5].kind == ToolbarItemKind::Primary &&
             header.toolbar.RectOf(5)->x > header.toolbar.overflow_button.x &&
             header.toolbar.overflow_button.x > header.toolbar.RectOf(3)->x,
         "the overflow sits between the toggles and Save, the last control");
  Expect(header.toolbar.overflow.size() == 1 && header.Items()[header.toolbar.overflow[0]].action ==
                                                    ActionId::MergeOpenResult,
         "Open Result File lives in the overflow menu");
  Expect(header.status.x == header.row.x && header.status.x + header.status.w < header.toolbar.RectOf(0)->x,
         "the position and counts end before the first control");

  const MergeHeader resolved = LayOutMergeHeader(surface, MergeHeaderState{.marked_resolved = true}, text);
  const SDL_FRect previous = *resolved.toolbar.RectOf(0);
  Expect(resolved.Items()[3].toggled && !resolved.HitTest(previous.x + 1.0f, previous.y + 1.0f).has_value(),
         "a merge with no conflicts disables the arrows and shows Resolved on");

  const MergeHeader narrow = LayOutMergeHeader(SDL_FRect{surface.x, surface.y, 160.0f, 500.0f},
                                               MergeHeaderState{.has_conflicts = true}, text);
  Expect(narrow.toolbar.RectOf(5).has_value() && !narrow.toolbar.RectOf(2).has_value(),
         "a narrow merge keeps Save and folds Base into the overflow first");
}

}

void RegisterToolbarLayoutTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ToolbarLayout/AMergeHeaderIsOneRowOfNavigationTogglesAndSave",
          TestAMergeHeaderIsOneRowOfNavigationTogglesAndSave);
  AddTest(tests, "ToolbarLayout/APanelHeaderShortensItsTitleToItsToolbar", TestAPanelHeaderShortensItsTitleToItsToolbar);
  AddTest(tests, "ToolbarLayout/EverythingFitsRightAligned", TestEverythingFitsRightAligned);
  AddTest(tests, "ToolbarLayout/ARailTooltipIsTheViewLabelAndTheChordThatOpensIt",
          TestARailTooltipIsTheViewLabelAndTheChordThatOpensIt);
  AddTest(tests, "ToolbarLayout/OverflowFollowsRankLowestFirst", TestOverflowFollowsRankLowestFirst);
  AddTest(tests, "ToolbarLayout/PrimaryOutlastsGlyphsWithTheLowestRank", TestPrimaryOutlastsGlyphsWithTheLowestRank);
  AddTest(tests, "ToolbarLayout/MenuOnlyItemsAlwaysOverflow", TestMenuOnlyItemsAlwaysOverflow);
  AddTest(tests, "ToolbarLayout/SameInputsGiveTheSameLayout", TestSameInputsGiveTheSameLayout);
  AddTest(tests, "ToolbarLayout/LayoutAllocatesNothing", TestLayoutAllocatesNothing);
  AddTest(tests, "ToolbarLayout/HitTestingAtTheEdges", TestHitTestingAtTheEdges);
  AddTest(tests, "ToolbarLayout/TooltipIsTheCommandLabelAndItsChord", TestTooltipIsTheCommandLabelAndItsChord);
}

}
