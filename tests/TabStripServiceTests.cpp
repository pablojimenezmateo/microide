#include "TestSupport.h"

#include "TerminalSessionTestAccess.h"
#include "perf/AllocationCounter.h"

#include "render/Theme.h"
#include "workspace/services/LayoutModeService.h"
#include "workspace/services/TabStripService.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceOutputChannels.h"
#include "workspace/WorkspaceTabStripChrome.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::BottomPanelTabKind;
using microide::workspace::PanelContentKind;
using microide::workspace::ProjectWorkspaceState;
using microide::workspace::LayoutModeService;
using microide::workspace::TabStripService;
using microide::workspace::WorkspaceContext;
using microide::workspace::WorkspaceTabStripChrome;
using microide::workspace::WorkspaceOutputChannels;

using ChannelInfo = WorkspaceOutputChannels::ChannelInfo;

void TestNoEditorTabLiesUnderAnOverflowChip() {
  microide::workspace::EditorGroup group;
  for (const char* name : {"binary-file-with-a-long-name.bin", "b.txt", "c.txt", "d.txt", "e.txt", "f.txt"}) {
    microide::workspace::TabEntry tab;
    tab.path = name;
    tab.title = name;
    group.open_tabs.push_back(std::move(tab));
  }
  const auto measure = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; };
  const auto title = [&group](std::size_t index) { return group.open_tabs[index].title; };
  std::size_t checked = 0;
  for (std::size_t active : {std::size_t{0}, std::size_t{3}, std::size_t{5}}) {
    group.active_tab_index = active;
    group.tab_scroll_index = static_cast<int>(active);
    for (float width = 60.0f; width <= 420.0f; width += 4.0f) {
      TabStripService service;
      const SDL_FRect strip{300.0f, 25.0f, width, 34.0f};
      const auto& tabs = service.ComputeVisibleEditorTabs(group, 0, strip, measure, title, title, 0);
      const auto overflow = service.ComputeEditorTabOverflowControls(strip, tabs, group);
      for (const auto& tab : tabs) {
        for (const auto& [chip, hidden] : {std::pair{overflow.button, overflow.hidden()}}) {
          if (hidden == 0) {
            continue;
          }
          ++checked;
          for (const SDL_FRect& part : {tab.rect, tab.close_rect}) {
            if (part.w <= 0.0f) {
              continue;
            }
            const float overlap = std::min(part.x + part.w, chip.x + chip.w) - std::max(part.x, chip.x);
            Expect(overlap <= 0.5f, "strip " + std::to_string(static_cast<int>(width)) + " px, active " +
                                        std::to_string(active) + ": tab " + std::to_string(tab.index) + " lies " +
                                        std::to_string(static_cast<int>(overlap)) + " px under an overflow chip");
          }
        }
      }
    }
  }
  Expect(checked > 0, "some width overflows the strip (the sweep's precondition)");
}

void TestNoPanelTabLiesUnderAnOverflowChip() {
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  std::vector<ChannelInfo> channels;
  for (int i = 0; i < 14; ++i) {
    const std::string id = "channel-" + std::to_string(i);
    state.panel.output.open_channel_ids.push_back(id);
    channels.push_back({id, "Output channel number " + std::to_string(i)});
  }
  state.panel.output.channel_id = channels.front().id;
  const auto measure = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; };
  std::size_t checked = 0;
  for (int scroll : {0, 1, 5, 12}) {
    state.panel.tab_scroll_index = scroll;
    for (float width = 160.0f; width <= 1200.0f; width += 13.0f) {
      TabStripService service;
      const SDL_FRect header{0.0f, 700.0f, width, 26.0f};
      const auto& tabs = service.ComputeVisibleBottomPanelTabs(
          state, header, microide::workspace::LayoutMode::Regular, measure, channels);
      const auto overflow = service.ComputeBottomPanelTabOverflowControls(
          state, header, microide::workspace::LayoutMode::Regular, tabs, channels);
      for (const auto& tab : tabs) {
        for (const auto& [chip, hidden] : {std::pair{overflow.button, overflow.hidden()}}) {
          if (hidden == 0) {
            continue;
          }
          ++checked;
          const float overlap = std::min(tab.rect.x + tab.rect.w, chip.x + chip.w) - std::max(tab.rect.x, chip.x);
          Expect(overlap <= 0.5f, "panel strip " + std::to_string(static_cast<int>(width)) + " px, scroll " +
                                      std::to_string(scroll) + ": tab " + std::to_string(tab.index) + " lies " +
                                      std::to_string(static_cast<int>(overlap)) + " px under an overflow chip");
        }
      }
    }
  }
  Expect(checked > 0, "some width overflows the panel strip (the sweep's precondition)");
}

void TestScrollingATabStripRequestsItsRepaint() {
  WorkspaceContext context;
  TabStripService tab_strip_service;
  LayoutModeService layout_mode_service;
  WorkspaceOutputChannels output_channels;
  WorkspaceTabStripChrome chrome;
  int strip_repaints = 0;
  int panel_repaints = 0;
  chrome.Configure(context, render::MakeDefaultTheme(), tab_strip_service, layout_mode_service, output_channels,
                   WorkspaceTabStripChrome::Operations{
                       .request_bottom_panel_frame = [&]() { ++panel_repaints; },
                       .request_frame = [&]() { ++strip_repaints; },
                   });
  microide::workspace::EditorGroup& group = context.current_project_state.focused_group();
  for (const char* name : {"a.txt", "b.txt", "c.txt"}) {
    microide::workspace::TabEntry tab;
    tab.path = name;
    tab.title = name;
    group.open_tabs.push_back(std::move(tab));
  }
  Expect(chrome.ScrollEditorTabStripForGroup(0, +1), "the strip scrolls one tab right");
  Expect(strip_repaints == 1, "scrolling the strip requests its repaint");
  group.tab_scroll_index = 0;
  Expect(!chrome.ScrollEditorTabStripForGroup(0, -1), "a strip at its start does not scroll left");
  Expect(strip_repaints == 1, "a scroll that changed nothing requests nothing");
  context.current_project_state.panel.content = PanelContentKind::Output;
  context.current_project_state.panel.output.open_channel_ids = {"build", "test"};
  if (chrome.ScrollBottomPanelTabStrip(+1)) {
    Expect(panel_repaints == 1, "scrolling the panel strip requests the panel's repaint");
  }
}

void TestBottomPanelTabsCacheReusesOnUnchangedState() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build", "test"};
  std::vector<ChannelInfo> channels = {{"build", "Build"}, {"test", "Test Results"}};

  const auto first = service.BuildBottomPanelTabs(state, channels);
  Expect(first.size() == 2, "two output tabs are built");
  Expect(first[0].kind == BottomPanelTabKind::Output, "first tab is an output tab");
  Expect(first[0].label == "Build", "output label resolves from channel info");
  Expect(first[1].label == "Test Results", "second output label resolves");

  const auto second = service.BuildBottomPanelTabs(state, channels);
  Expect(second.size() == first.size(), "cache hit returns the same tab count");
  Expect(second[1].label == first[1].label, "cache hit returns the same labels");
}

void TestBottomPanelTabsCacheInvalidatesOnLabelChange() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build"};
  std::vector<ChannelInfo> channels = {{"build", "Build"}};

  const auto before = service.BuildBottomPanelTabs(state, channels);
  Expect(before.size() == 1 && before[0].label == "Build", "initial label is Build");

  channels[0].label = "Build (Debug)";
  const auto after = service.BuildBottomPanelTabs(state, channels);
  Expect(after.size() == 1, "still one tab after relabel");
  Expect(after[0].label == "Build (Debug)", "relabel is not served stale from the cache");
}

void TestBottomPanelTabsCacheInvalidatesOnOpenIdChange() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build"};
  std::vector<ChannelInfo> channels = {{"build", "Build"}, {"test", "Test"}};

  const auto before = service.BuildBottomPanelTabs(state, channels);
  Expect(before.size() == 1, "one open tab before");

  state.panel.output.open_channel_ids = {"build", "test"};
  const auto after = service.BuildBottomPanelTabs(state, channels);
  Expect(after.size() == 2, "opening a second channel misses the cache and rebuilds");
  Expect(after[1].output_channel_id == "test", "the newly opened channel appears");
}

void TestATerminalTitleChangeReusesTheTabListsBuffers() {
  TabStripService service;
  ProjectWorkspaceState state;
  for (int tab = 0; tab < 3; ++tab) {
    auto pane = std::make_unique<microide::workspace::TerminalPaneState>();
    TerminalSessionTestAccess::Reset(pane->session, 24, 80);
    state.terminal_tabs.push_back(microide::workspace::MakeTerminalTab(std::move(pane)));
  }
  state.panel.content = PanelContentKind::Terminal;
  state.active_terminal_tab_index = 0;
  microide::terminal::TerminalSession& session = state.terminal_tabs[0]->active()->session;
  const std::vector<ChannelInfo> channels;
  const SDL_FRect header{0.0f, 700.0f, 1200.0f, 26.0f};
  const TabStripService::MeasureWidthFn measure = [](std::string_view text) {
    return static_cast<float>(text.size()) * 8.0f;
  };
  const std::array<std::string, 2> spinner = {"\x1b]2;  | Fix the parser of the build log \x07",
                                              "\x1b]2;  / Fix the parser of the build log \x07"};
  const auto change = [&](std::size_t step) -> const std::vector<microide::workspace::VisibleStripTab>& {
    TerminalSessionTestAccess::AppendOutput(session, spinner[step % spinner.size()]);
    return service.ComputeVisibleBottomPanelTabs(state, header, microide::workspace::LayoutMode::Regular, measure,
                                                 channels);
  };
  Expect(change(0).size() == 3 && change(0)[0].display_title == "| Fix the parser of the build log",
         "the tab reads the title the program set, trimmed");
  Expect(change(1)[0].display_title == "/ Fix the parser of the build log", "and the next one");
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before_titles = perf::Allocations::Snapshot();
  for (std::size_t step = 0; step < 10; ++step) {
    TerminalSessionTestAccess::AppendOutput(session, spinner[step % spinner.size()]);
  }
  const std::int64_t title_allocations = perf::Allocations::DeltaSince(before_titles).allocations;
  Expect(title_allocations == 0, "a title of the length of the last one is written into the session's own buffer, " +
                                     std::to_string(title_allocations) + " allocations over 10 changes");
  const perf::AllocationSnapshot before_tabs = perf::Allocations::Snapshot();
  for (std::size_t step = 0; step < 10; ++step) {
    (void)change(step);
  }
  const std::int64_t tab_allocations = perf::Allocations::DeltaSince(before_tabs).allocations;
  Expect(tab_allocations == 0, "a changed title patches the tab list where it is, " +
                                   std::to_string(tab_allocations) + " allocations over 10 changes");
  const perf::AllocationSnapshot before_settled = perf::Allocations::Snapshot();
  for (int frame = 0; frame < 10; ++frame) {
    (void)service.ComputeVisibleBottomPanelTabs(state, header, microide::workspace::LayoutMode::Regular, measure,
                                                channels);
  }
  const std::int64_t settled_allocations = perf::Allocations::DeltaSince(before_settled).allocations;
  Expect(settled_allocations == 0, "an unchanged tab list is read without a copy of a title, " +
                                       std::to_string(settled_allocations) + " allocations over 10 frames");
#endif
  const auto& tabs = change(0);
  Expect(tabs.size() == 3 && tabs[0].display_title == "| Fix the parser of the build log" &&
             tabs[0].tooltip_label == tabs[0].display_title && tabs[0].active && !tabs[1].active,
         "the patched list reads the newest title and keeps its other fields");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]2;ok\x07");
  const auto& shorter = service.ComputeVisibleBottomPanelTabs(state, header, microide::workspace::LayoutMode::Regular,
                                                              measure, channels);
  Expect(shorter[0].display_title == "ok" && shorter[0].rect.w < 220.0f,
         "a shorter title leaves nothing of the longer one and lays the tab out again");
  state.terminal_tabs.pop_back();
  state.panel.output.open_channel_ids = {"build"};
  const std::vector<ChannelInfo> with_output = {{"build", "Build"}};
  const auto& reshaped = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, with_output);
  Expect(reshaped.size() == 3 && reshaped[2].display_title == "Build" &&
             reshaped[2].panel_kind == BottomPanelTabKind::Output && reshaped[1].panel_kind == BottomPanelTabKind::Terminal,
         "a list of another shape takes nothing over from the tabs it replaces");
  const auto& model = service.BuildBottomPanelTabs(state, with_output);
  Expect(model.size() == 3 && model[2].output_channel_id == "build" && model[2].terminal_index == 0 &&
             !model[2].attention && model[2].failed_exit_code == 0 && !model[2].detached && model[1].output_channel_id.empty(),
         "and a slot that held a terminal holds only the output tab's fields");
}

void TestAPanelTabLeavesItsLabelTheRoomItIsPaintedIn() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build", "test", "lint"};
  const std::vector<ChannelInfo> channels = {{"build", "Build"}, {"test", "Test Results"}, {"lint", "taskflow"}};
  const SDL_FRect header{0.0f, 700.0f, 1200.0f, 26.0f};
  const auto measure = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; };
  const auto& tabs = service.ComputeVisibleBottomPanelTabs(state, header, microide::workspace::LayoutMode::Regular,
                                                           measure, channels);
  Expect(tabs.size() == 3, "the three output tabs are laid out");
  for (const auto& tab : tabs) {
    const float room = tab.rect.w - microide::workspace::kPanelTabTextInset -
                       microide::workspace::kStripTabLeadingGlyphAdvance - microide::workspace::kPanelTabCloseReserve;
    Expect(room >= measure(tab.display_title),
           "'" + tab.display_title + "' is painted whole: " + std::to_string(room) + " of " +
               std::to_string(measure(tab.display_title)) + " px");
  }
}

void TestBottomPanelVisibleTabsAreMemoized() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build", "test", "lint"};
  std::vector<ChannelInfo> channels = {
      {"build", "Build"}, {"test", "Test Results"}, {"lint", "Lint"}};
  const SDL_FRect header{0.0f, 700.0f, 1200.0f, 26.0f};
  int measure_calls = 0;
  const auto measure = [&](std::string_view text) {
    ++measure_calls;
    return static_cast<float>(text.size()) * 8.0f;
  };

  const auto& first = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, channels);
  Expect(first.size() == 3, "three output tabs are laid out");
  const int calls_after_first = measure_calls;

  for (int i = 0; i < 4; ++i) {
    const auto& repeat = service.ComputeVisibleBottomPanelTabs(
        state, header, microide::workspace::LayoutMode::Regular, measure, channels);
    Expect(repeat.size() == 3, "repeat calls return the same laid-out strip");
  }
  Expect(measure_calls == calls_after_first, "repeat calls measure no text at all");
  Expect(&first == &service.ComputeVisibleBottomPanelTabs(
                       state, header, microide::workspace::LayoutMode::Regular, measure, channels),
         "the memoized vector is returned by reference");

  state.panel.tab_scroll_index = 1;
  const auto& scrolled = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, channels);
  Expect(!scrolled.empty() && scrolled.front().index == 1,
         "scrolling the strip re-lays it out rather than serving the old scroll");

  const SDL_FRect narrow{0.0f, 700.0f, 200.0f, 26.0f};
  const auto& resized = service.ComputeVisibleBottomPanelTabs(
      state, narrow, microide::workspace::LayoutMode::Regular, measure, channels);
  Expect(resized.size() <= scrolled.size(), "a narrower header fits no more tabs than a wide one");

  state.panel.tab_scroll_index = 0;
  channels[0].label = "Build (Debug)";
  const auto& relabelled = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, channels);
  bool found_relabelled = false;
  for (const auto& tab : relabelled) {
    found_relabelled = found_relabelled || tab.display_title == "Build (Debug)";
  }
  Expect(found_relabelled, "a relabelled channel is not served stale from the layout cache");
}

void TestBottomPanelVisibleTabsMissOnGeometryEpoch() {
  TabStripService service;
  ProjectWorkspaceState state;
  state.panel.content = PanelContentKind::Output;
  state.panel.output.channel_id = "build";
  state.panel.output.open_channel_ids = {"build", "test"};
  std::vector<ChannelInfo> channels = {{"build", "Build"}, {"test", "Test Results"}};
  const SDL_FRect header{0.0f, 700.0f, 1200.0f, 26.0f};

  float glyph_width = 8.0f;
  const auto measure = [&](std::string_view text) {
    return static_cast<float>(text.size()) * glyph_width;
  };

  const auto& before = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, channels);
  Expect(before.size() == 2, "two output tabs are laid out");
  const float width_before = before[0].rect.w;

  glyph_width = 16.0f;
  service.InvalidateTabStripGeometry();
  const auto& after = service.ComputeVisibleBottomPanelTabs(
      state, header, microide::workspace::LayoutMode::Regular, measure, channels);
  Expect(!after.empty(), "the strip still lays out after the font change");
  Expect(after[0].rect.w > width_before,
         "a geometry-epoch bump re-measures instead of serving the old font's widths");
}

struct ProjectStripHarness {
  WorkspaceContext context;
  TabStripService tab_strip_service;
  LayoutModeService layout_mode_service;
  WorkspaceOutputChannels output_channels;
  WorkspaceTabStripChrome chrome;
  int title_calls = 0;
  int tooltip_calls = 0;

  explicit ProjectStripHarness(std::size_t project_count) {
    for (std::size_t i = 0; i < project_count; ++i) {
      auto project = std::make_unique<ProjectWorkspaceState>();
      WorkspaceContext::RebindProjectState(*project);
      project->root = std::filesystem::path("/tmp/project") / std::to_string(i);
      context.project_catalog.entries.push_back(std::move(project));
    }
    context.current_project_state.root = context.project_catalog.entries[0]->root;
    chrome.Configure(context, render::MakeDefaultTheme(), tab_strip_service, layout_mode_service, output_channels,
                     WorkspaceTabStripChrome::Operations{
                         .project_tab_display_title =
                             [this](std::size_t index) {
                               ++title_calls;
                               return context.project_catalog.entries[index]->root.filename().string();
                             },
                         .project_tab_tooltip_label =
                             [this](std::size_t index) {
                               ++tooltip_calls;
                               return context.project_catalog.entries[index]->root.string();
                             },
                         .project_catalog_entry =
                             [this](std::size_t index) -> const ProjectWorkspaceState* {
                               return context.project_catalog.entries[index].get();
                             },
                         .project_catalog_root =
                             [this](std::size_t index) -> const std::filesystem::path& {
                               return context.project_catalog.entries[index]->root;
                             },
                         .current_window_rect =
                             []() { return std::optional<SDL_FRect>(SDL_FRect{0, 0, 1200, 800}); },
                         .measure_width =
                             [](std::string_view text) {
                               return static_cast<float>(text.size()) * 8.0f;
                             },
                     });
  }

  const std::vector<microide::workspace::VisibleStripTab>& Compute() {
    return chrome.ComputeVisibleProjectTabs(SDL_FRect{0.0f, 0.0f, 1200.0f, 28.0f});
  }
};

void TestProjectStripSourcesAreMemoized() {
  ProjectStripHarness harness(3);
  const auto& first = harness.Compute();
  Expect(first.size() == 3, "three project tabs are laid out");
  const int title_calls_after_first = harness.title_calls;
  Expect(title_calls_after_first == 3, "each project produced its title once");

  for (int i = 0; i < 5; ++i) {
    const auto& repeat = harness.Compute();
    Expect(repeat.size() == 3, "repeat calls return the same laid-out strip");
  }
  Expect(harness.title_calls == title_calls_after_first,
         "repeat calls produce no titles at all");
  Expect(harness.tooltip_calls == 3, "repeat calls produce no tooltip labels either");
  Expect(&first == &harness.Compute(), "the memoized vector is returned by reference");
}

void TestProjectStripCacheMissesOnDirtyFlip() {
  ProjectStripHarness harness(2);
  const auto& before = harness.Compute();
  Expect(before.size() == 2, "two project tabs before");
  const int titles_before = harness.title_calls;

  microide::workspace::TabEntry tab;
  tab.kind = microide::workspace::TabEntry::Kind::Editor;
  tab.editor_state.emplace();
  tab.editor_state->viewport.InsertText("dirty");
  harness.context.current_project_state.focused_group().open_tabs.push_back(std::move(tab));

  harness.Compute();
  Expect(harness.title_calls > titles_before, "a dirty flip rebuilds the strip sources");
}

void TestProjectStripCacheMissesOnGeometryEpochAndLayoutMode() {
  ProjectStripHarness harness(2);
  harness.Compute();
  const int titles_before = harness.title_calls;

  harness.tab_strip_service.InvalidateTabStripGeometry();
  harness.Compute();
  Expect(harness.title_calls > titles_before, "a geometry-epoch bump rebuilds the sources");

  const int titles_after_epoch = harness.title_calls;
  harness.layout_mode_service.SetCurrentMode(microide::workspace::LayoutMode::Compact);
  const auto& compact = harness.Compute();
  Expect(harness.title_calls > titles_after_epoch, "a layout-mode change rebuilds the sources");
  Expect(!compact.empty() && !compact.front().show_badge, "compact mode drops the project badge");
}

void TestEditorStripContentsStayInsideAShortStrip() {
  microide::workspace::EditorGroup group;
  for (const char* name : {"a-rather-long-file-name.txt", "b.txt", "c.txt", "d.txt", "e.txt", "f.txt"}) {
    microide::workspace::TabEntry tab;
    tab.path = name;
    tab.title = name;
    group.open_tabs.push_back(std::move(tab));
  }
  group.active_tab_index = 3;
  group.tab_scroll_index = 3;
  const auto measure = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; };
  const auto title = [&group](std::size_t index) { return group.open_tabs[index].title; };
  const auto below = [](const SDL_FRect& r, const SDL_FRect& strip) {
    return r.h > 0.0f && r.y + r.h > strip.y + strip.h + 0.01f;
  };
  for (float height : {34.0f, 23.0f, 18.0f, 11.0f, 5.0f}) {
    TabStripService service;
    const SDL_FRect strip{300.0f, 183.0f, 260.0f, height};
    const auto& tabs = service.ComputeVisibleEditorTabs(group, 0, strip, measure, title, title, 0);
    Expect(!tabs.empty(), "the fixture lays out at least one tab");
    for (const auto& tab : tabs) {
      Expect(!below(tab.rect, strip) && !below(tab.close_rect, strip),
             "a tab and its close button stay inside a " + std::to_string(height) + " px strip");
    }
    const auto overflow = service.ComputeEditorTabOverflowControls(strip, tabs, group);
    Expect(overflow.hidden_left > 0, "the fixture scrolls tabs off the left");
    Expect(!below(overflow.button, strip), "the overflow button stays inside a " + std::to_string(height) + " px strip");
    if (height >= 34.0f) {
      Expect(overflow.button.y == strip.y + 4.0f && overflow.button.h == strip.h - 8.0f,
             "a full-height strip keeps the button's geometry");
    }
  }
}

void TestEditorStripContentsStayInsideANarrowStrip() {
  microide::workspace::EditorGroup group;
  for (const char* name : {"Welcome", "main.cpp", "a-rather-long-file-name.txt"}) {
    microide::workspace::TabEntry tab;
    tab.path = name;
    tab.title = name;
    group.open_tabs.push_back(std::move(tab));
  }
  const auto measure = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; };
  const auto title = [&group](std::size_t index) { return group.open_tabs[index].title; };
  const auto past = [](const SDL_FRect& r, const SDL_FRect& strip) {
    return r.w > 0.0f && r.x + r.w > strip.x + strip.w + 0.001f;
  };
  for (float width : {260.0f, 120.0f, 75.5f, 61.25f, 40.0f, 36.5f, 18.0f}) {
    for (std::size_t active = 0; active < group.open_tabs.size(); ++active) {
      group.active_tab_index = active;
      group.tab_scroll_index = 0;
      TabStripService service;
      const SDL_FRect strip{500.25f, 183.0f, width, 34.0f};
      const auto& tabs = service.ComputeVisibleEditorTabs(group, 0, strip, measure, title, title, 0);
      for (const auto& tab : tabs) {
        Expect(!past(tab.rect, strip) && !past(tab.close_rect, strip),
               "a tab and its close button stay inside a " + std::to_string(width) +
                   " px wide strip (tab ends at " + std::to_string(tab.rect.x + tab.rect.w) +
                   ", strip at " + std::to_string(strip.x + strip.w) + ")");
      }
      const auto overflow = service.ComputeEditorTabOverflowControls(strip, tabs, group);
      Expect(!past(overflow.button, strip), "the overflow button stays inside a " + std::to_string(width) + " px wide strip");
    }
  }
}

void TestHiddenEditorTabRowsReuseTheStripsTitles() {
  WorkspaceContext context;
  TabStripService tab_strip_service;
  LayoutModeService layout_mode_service;
  WorkspaceOutputChannels output_channels;
  WorkspaceTabStripChrome chrome;
  int title_calls = 0;
  microide::workspace::EditorGroup& group = context.current_project_state.focused_group();
  for (int i = 0; i < 40; ++i) {
    microide::workspace::TabEntry tab;
    tab.path = "f" + std::to_string(i) + ".txt";
    tab.title = tab.path.string();
    group.open_tabs.push_back(std::move(tab));
  }
  chrome.Configure(context, render::MakeDefaultTheme(), tab_strip_service, layout_mode_service, output_channels,
                   WorkspaceTabStripChrome::Operations{
                       .editor_tab_display_title =
                           [&](std::size_t, std::size_t index) {
                             ++title_calls;
                             return group.open_tabs[index].title;
                           },
                       .editor_tab_tooltip_label =
                           [&](std::size_t, std::size_t index) { return group.open_tabs[index].path.string(); },
                       .measure_width = [](std::string_view text) { return static_cast<float>(text.size()) * 8.0f; },
                   });
  const SDL_FRect strip{0.0f, 0.0f, 400.0f, 28.0f};
  const auto& visible = chrome.ComputeVisibleTabsForGroup(0, strip);
  Expect(!visible.empty() && visible.size() < group.open_tabs.size(), "a 400 px strip hides some of 40 tabs");
  const int titled_by_the_strip = title_calls;
  std::size_t rows = 0;
  for (int probe = 0; probe < 50; ++probe) {
    const auto items = chrome.HiddenEditorTabMenuItems(0, chrome.ComputeVisibleTabsForGroup(0, strip));
    rows = items.size();
    for (const auto& item : items) {
      Expect(item.label.size() >= 5 && item.label.front() == 'f', "a hidden row is labelled by its tab's title");
    }
  }
  Expect(rows + visible.size() == group.open_tabs.size(), "every hidden tab has a row");
  Expect(title_calls == titled_by_the_strip,
         "the hidden-tab rows reuse the titles the strip laid out: the ui query asks for them once per element, and "
         "titling 401 tabs per ask stalled the app 38 s (soak d3f7c53a3cd7); " +
             std::to_string(title_calls - titled_by_the_strip) + " titles were recomputed");
}
}

void RegisterTabStripServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TabStripService/EditorStripContentsStayInsideAShortStrip",
          TestEditorStripContentsStayInsideAShortStrip);
  AddTest(tests, "TabStripService/EditorStripContentsStayInsideANarrowStrip",
          TestEditorStripContentsStayInsideANarrowStrip);
  AddTest(tests, "TabStripService/NoEditorTabLiesUnderAnOverflowChip", TestNoEditorTabLiesUnderAnOverflowChip);
  AddTest(tests, "TabStripService/NoPanelTabLiesUnderAnOverflowChip", TestNoPanelTabLiesUnderAnOverflowChip);
  AddTest(tests, "TabStripService/ScrollingATabStripRequestsItsRepaint", TestScrollingATabStripRequestsItsRepaint);
  AddTest(tests, "TabStripService/APanelTabLeavesItsLabelTheRoomItIsPaintedIn",
          TestAPanelTabLeavesItsLabelTheRoomItIsPaintedIn);
  AddTest(tests, "TabStripService/BottomPanelVisibleTabsAreMemoized",
          TestBottomPanelVisibleTabsAreMemoized);
  AddTest(tests, "TabStripService/BottomPanelVisibleTabsMissOnGeometryEpoch",
          TestBottomPanelVisibleTabsMissOnGeometryEpoch);
  AddTest(tests, "TabStripService/ProjectStripSourcesAreMemoized",
          TestProjectStripSourcesAreMemoized);
  AddTest(tests, "TabStripService/ProjectStripCacheMissesOnDirtyFlip",
          TestProjectStripCacheMissesOnDirtyFlip);
  AddTest(tests, "TabStripService/ProjectStripCacheMissesOnGeometryEpochAndLayoutMode",
          TestProjectStripCacheMissesOnGeometryEpochAndLayoutMode);
  AddTest(tests, "TabStripService/ATerminalTitleChangeReusesTheTabListsBuffers",
          TestATerminalTitleChangeReusesTheTabListsBuffers);
  AddTest(tests, "TabStripService/BottomPanelTabsCacheReusesOnUnchangedState",
          TestBottomPanelTabsCacheReusesOnUnchangedState);
  AddTest(tests, "TabStripService/BottomPanelTabsCacheInvalidatesOnLabelChange",
          TestBottomPanelTabsCacheInvalidatesOnLabelChange);
  AddTest(tests, "TabStripService/BottomPanelTabsCacheInvalidatesOnOpenIdChange",
          TestBottomPanelTabsCacheInvalidatesOnOpenIdChange);
  AddTest(tests, "TabStripService/HiddenEditorTabRowsReuseTheStripsTitles",
          TestHiddenEditorTabRowsReuseTheStripsTitles);
}

}
