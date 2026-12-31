#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "editor/PluginSurfaceStore.h"
#include "render/SurfaceTextureCache.h"
#include "support/FlowFixture.h"
#include "support/RetainedRedraw.h"
#include "support/TinyPng.h"
#include "util/Waker.h"
#include "workspace/PluginRasterSize.h"
#include "workspace/PluginSurfacePreview.h"
#include "workspace/UiMetrics.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <variant>

#include "WorkspaceShellEventHelpers.h"

namespace microide::tests {
namespace {

using microide::editor::RasterHandle;
using microide::editor::SurfaceContent;
using microide::editor::SurfaceHitRegion;
using microide::workspace::FindPluginSurfacePreviewHitRegion;
using microide::workspace::kPluginSurfacePreviewPadding;
using microide::workspace::MaxPluginSurfacePreviewScroll;
using microide::workspace::PanelContentKind;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;

SurfaceContent TallSurface(float intrinsic_height) {
  SurfaceContent content;
  content.body = RasterHandle{.content_hash = 7, .width = 200,
                              .height = static_cast<int>(intrinsic_height)};
  content.intrinsic_width = 200.0f;
  content.intrinsic_height = intrinsic_height;
  return content;
}

void ShowPreviewPanel(WorkspaceShell& shell, SurfaceContent content) {
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  state.EnsurePluginPresentation().surfaces.ReplaceForOwnerSurface("plug", "chart",
                                                                   std::move(content));
  state.panel.content = PanelContentKind::PluginSurface;
  state.panel.surface_owner = "plug";
  state.panel.surface_id = "chart";
  state.panel.surface_scroll_y = 0;
}

void TestThePanelTabOfASurfaceIsTheActiveOne() {
  EnsureDummySdlVideoInitialized();
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  const auto* const second_terminal = state.terminal_tabs[1].get();
  for (const char* id : {"chart", "table"}) {
    SurfaceContent content = TallSurface(200.0f);
    content.preview = microide::editor::SurfacePreviewSlot::Bottom;
    state.EnsurePluginPresentation().surfaces.ReplaceForOwnerSurface("plug", id, std::move(content));
  }

  const auto press = [&](std::size_t index) {
    const SDL_FRect rect = WorkspaceShellTestAccess::VisibleBottomPanelTabs(shell).at(index).rect;
    Expect(SendMouseDown(shell, rect.x + rect.w * 0.3f, rect.y + rect.h * 0.5f, SDL_BUTTON_LEFT),
           "a press on a panel tab is handled");
    return rect;
  };
  const auto expect_active = [&](std::size_t active) {
    const auto tabs = WorkspaceShellTestAccess::VisibleBottomPanelTabs(shell);
    Expect(tabs.size() == 4, "two terminals and two surfaces have a tab");
    for (std::size_t i = 0; i < tabs.size(); ++i) {
      Expect(tabs[i].active == (i == active),
             "only the shown tab is marked: tab " + std::to_string(i) + " with " + std::to_string(active) + " shown");
    }
  };
  const SDL_FRect chart = press(2);
  expect_active(2);
  SendMouseMotion(shell, 4.0f, chart.y + chart.h * 0.5f, SDL_BUTTON_LMASK);
  SendMouseUp(shell, 4.0f, chart.y + chart.h * 0.5f, SDL_BUTTON_LEFT);
  Expect(state.terminal_tabs[1].get() == second_terminal, "dragging a surface's tab moves no terminal");
  press(3);
  expect_active(3);
}

void TestAPreviewClosedBehindAHiddenPanelIsNotBroughtBack() {
  using microide::workspace::ActionId;
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  WriteFile(root / "file.txt", "alpha\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  WorkspaceShellTestAccess::AddTerminalTab(shell);
  SurfaceContent content = TallSurface(200.0f);
  content.preview = microide::editor::SurfacePreviewSlot::Bottom;
  ShowPreviewPanel(shell, std::move(content));
  const auto& panel = WorkspaceShellTestAccess::CurrentProjectState(shell).panel;
  const auto toggle = [&] {
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::PanelToggle, {}), "the panel toggles");
  };

  toggle();
  Expect(panel.content == PanelContentKind::None, "the panel is hidden");
  toggle();
  Expect(panel.content == PanelContentKind::PluginSurface, "an open preview comes back");
  toggle();
  WorkspaceShellTestAccess::ClearPluginSurface(shell, "plug", "chart");
  toggle();
  Expect(panel.content == PanelContentKind::Terminal, "a closed preview gives way to the terminal");
}

void TestHitRegionMappingIsScrollAndPaddingAware() {
  SurfaceContent content = TallSurface(2000.0f);
  content.hit_regions.push_back(
      SurfaceHitRegion{.rect = {10.0f, 100.0f, 80.0f, 20.0f}, .command = "first"});
  content.hit_regions.push_back(
      SurfaceHitRegion{.rect = {10.0f, 100.0f, 80.0f, 20.0f}, .command = "second"});
  content.hit_regions.push_back(
      SurfaceHitRegion{.rect = {0.0f, 0.0f, -8.0f, 4.0f}, .command = "degenerate"});

  const SDL_FRect body{100.0f, 400.0f, 300.0f, 150.0f};
  const float pad = kPluginSurfacePreviewPadding;

  Expect(FindPluginSurfacePreviewHitRegion(content, body, 0.0f, body.x + pad + 15.0f,
                                           body.y + pad + 5.0f) == nullptr,
         "a point above the region should not hit");
  const float scroll = 90.0f;
  const SurfaceHitRegion* hit = FindPluginSurfacePreviewHitRegion(
      content, body, scroll, body.x + pad + 15.0f, body.y + pad + (105.0f - scroll));
  Expect(hit != nullptr && hit->command == "second",
         "the topmost (last-published) overlapping region should win");
  Expect(FindPluginSurfacePreviewHitRegion(content, body, scroll, body.x + pad + 95.0f,
                                           body.y + pad + (105.0f - scroll)) == nullptr,
         "a point right of the region should not hit");

  Expect(MaxPluginSurfacePreviewScroll(content, 150.0f) ==
             static_cast<int>(2000.0f + 2.0f * pad - 150.0f),
         "max scroll should be the padded content overflow");
  Expect(MaxPluginSurfacePreviewScroll(content, 3000.0f) == 0,
         "a fitting surface should not scroll");
}

void TestWheelScrollsAndClampsPreview() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  ShowPreviewPanel(shell, TallSurface(5000.0f));
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  Expect(layout.bottom_panel.h > 0.0f,
         "a plugin surface preview should reserve the bottom panel in the layout");
  const float body_height = layout.bottom_panel.h - microide::workspace::ui::kHeaderHeight;
  const float in_x = layout.bottom_panel.x + 40.0f;
  const float in_y = layout.bottom_panel.y + microide::workspace::ui::kHeaderHeight + 30.0f;

  Expect(SendMouseWheel(shell, in_x, in_y, -3),
         "wheel over the preview should be handled");
  const int after_first = state.panel.surface_scroll_y;
  Expect(after_first > 0, "wheel down should scroll the preview content");

  Expect(SendMouseWheel(shell, in_x, in_y, -100000),
         "a large wheel should still be handled");
  const SurfaceContent* content =
      state.plugin_presentation_if_present()->surfaces.Find("plug", "chart");
  Expect(content != nullptr, "the preview surface should stay published");
  Expect(state.panel.surface_scroll_y ==
             MaxPluginSurfacePreviewScroll(*content, body_height),
         "wheel scroll should clamp to the content overflow");
  Expect(SendMouseWheel(shell, in_x, in_y, 100000),
         "wheel up should be handled");
  Expect(state.panel.surface_scroll_y == 0, "wheel up should clamp back to zero");
}

void TestKeyboardScrollsAndClampsPreview() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  ShowPreviewPanel(shell, TallSurface(5000.0f));
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  WorkspaceShellTestAccess::SetFocusPanel(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const float body_height = layout.bottom_panel.h - microide::workspace::ui::kHeaderHeight;

  Expect(SendKeyDown(shell, SDLK_DOWN, SDL_KMOD_NONE),
         "a focused preview should answer Down");
  const int after_down = state.panel.surface_scroll_y;
  Expect(after_down > 0, "Down should scroll the preview content");
  Expect(SendKeyDown(shell, SDLK_PAGEDOWN, SDL_KMOD_NONE),
         "a focused preview should answer Page Down");
  Expect(state.panel.surface_scroll_y > after_down,
         "Page Down should scroll further than Down did");

  const SurfaceContent* content =
      state.plugin_presentation_if_present()->surfaces.Find("plug", "chart");
  Expect(content != nullptr, "the preview surface should stay published");
  Expect(SendKeyDown(shell, SDLK_END, SDL_KMOD_NONE),
         "a focused preview should answer End");
  Expect(state.panel.surface_scroll_y == MaxPluginSurfacePreviewScroll(*content, body_height),
         "End should land on the bottom of the preview");
  Expect(SendKeyDown(shell, SDLK_HOME, SDL_KMOD_NONE),
         "a focused preview should answer Home");
  Expect(state.panel.surface_scroll_y == 0, "Home should land back at the top");
}

void TestFocusLeavesThePanelAWithdrawnSurfaceHid() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  ShowPreviewPanel(shell, TallSurface(500.0f));
  WorkspaceShellTestAccess::SetFocusPanel(shell);
  WorkspaceShellTestAccess::ClearPluginSurface(shell, "plug", "chart");
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  Expect(state.panel.content == PanelContentKind::None, "the panel stops showing the withdrawn surface");
  Expect(!WorkspaceShellTestAccess::FocusIsPanel(shell), "and the keyboard leaves the hidden panel");
}

void TestHitRegionClickLeavesTheKeyboardWhereItsCommandPutIt() {
  FlowFixture flow("main.c", "int main;\n");
  WorkspaceShell& shell = flow.shell;
  SurfaceContent content = TallSurface(100.0f);
  content.hit_regions.push_back(
      SurfaceHitRegion{.rect = {0.0f, 0.0f, 120.0f, 24.0f}, .command = "split-right"});
  ShowPreviewPanel(shell, std::move(content));
  WorkspaceShellTestAccess::CurrentProjectState(shell).surface.focus = microide::workspace::FocusTarget::Sidebar;

  const auto panel = WorkspaceShellTestAccess::CurrentLayout(shell).bottom_panel;
  Expect(SendMouseDown(shell, panel.x + kPluginSurfacePreviewPadding + 20.0f,
                       panel.y + microide::workspace::ui::kHeaderHeight + kPluginSurfacePreviewPadding + 10.0f,
                       SDL_BUTTON_LEFT),
         "a click on the region is handled");
  Expect(WorkspaceShellTestAccess::CurrentProjectState(shell).surface.focus ==
             microide::workspace::FocusTarget::Editor,
         "a command that moves the keyboard to the editor leaves it there");
}

void TestHitRegionClickDispatchesCommand() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  SurfaceContent content = TallSurface(5000.0f);
  content.hit_regions.push_back(
      SurfaceHitRegion{.rect = {10.0f, 1500.0f, 120.0f, 24.0f}, .command = "sidebar-toggle"});
  ShowPreviewPanel(shell, std::move(content));
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const float body_y = layout.bottom_panel.y + microide::workspace::ui::kHeaderHeight;
  const float pad = kPluginSurfacePreviewPadding;

  state.panel.surface_scroll_y = 1490;
  const bool sidebar_before = state.sidebar.visible;
  const float click_x = layout.bottom_panel.x + pad + 20.0f;
  const float click_y = body_y + pad + (1510.0f - 1490.0f);
  Expect(SendMouseDown(shell, click_x, click_y, SDL_BUTTON_LEFT),
         "a click on the preview should be handled");
  Expect(state.sidebar.visible != sidebar_before,
         "a hit-region click should run its command");
  Expect(state.surface.focus == microide::workspace::FocusTarget::Panel,
         "a preview click should focus the panel");
  SendMouseUp(shell, click_x, click_y, SDL_BUTTON_LEFT);

  const bool sidebar_mid = state.sidebar.visible;
  const float click_x_after_toggle = WorkspaceShellTestAccess::CurrentLayout(shell).bottom_panel.x + pad + 20.0f;
  const float off_region_y = body_y + pad + 60.0f;
  Expect(SendMouseDown(shell, click_x_after_toggle, off_region_y, SDL_BUTTON_LEFT),
         "a click off-region should still be handled by the panel");
  Expect(state.sidebar.visible == sidebar_mid,
         "a click outside every hit region should not run a command");
  SendMouseUp(shell, click_x_after_toggle, off_region_y, SDL_BUTTON_LEFT);

  state.panel.surface_scroll_y = 0;
  Expect(SendMouseDown(shell, click_x_after_toggle, click_y, SDL_BUTTON_LEFT),
         "an unscrolled click should be handled");
  Expect(state.sidebar.visible == sidebar_mid,
         "hit-region mapping must account for the scroll offset");
  SendMouseUp(shell, click_x_after_toggle, click_y, SDL_BUTTON_LEFT);
}

void TestScrollbarDragScrollsPreview() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  ShowPreviewPanel(shell, TallSurface(5000.0f));
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);

  const auto layout = WorkspaceShellTestAccess::CurrentLayout(shell);
  const SDL_FRect body = microide::workspace::BottomPanelContentRect(layout);
  const SurfaceContent* content =
      state.plugin_presentation_if_present()->surfaces.Find("plug", "chart");
  const auto geometry = microide::workspace::MakeVerticalScrollbarGeometry(
      body, microide::workspace::PluginSurfacePreviewContentHeight(*content), body.h, 0.0f);
  Expect(geometry.has_value(), "an overflowing preview should have a scrollbar");

  const float track_x = geometry->track.x + geometry->track.w * 0.5f;
  const float grab_y = geometry->track.y + geometry->track.h * 0.75f;
  Expect(SendMouseDown(shell, track_x, grab_y, SDL_BUTTON_LEFT),
         "a scrollbar-track press should be handled");
  const int after_press = state.panel.surface_scroll_y;
  Expect(after_press > 0, "pressing the lower track should jump the scroll down");

  Expect(SendMouseMotion(shell, track_x, geometry->track.y + geometry->track.h,
                         SDL_BUTTON_LMASK),
         "a scrollbar drag should be handled");
  Expect(state.panel.surface_scroll_y == MaxPluginSurfacePreviewScroll(*content, body.h),
         "dragging to the track bottom should clamp to max scroll");
  Expect(SendMouseUp(shell, track_x, geometry->track.y + geometry->track.h, SDL_BUTTON_LEFT),
         "releasing the scrollbar should be handled");
}

void TestDecodedRasterIsLaidOutAtItsOwnSize() {
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 900, 700);
  render::SurfaceTextureCache& cache = WorkspaceShellTestAccess::RasterCache(shell);
  const Uint32 channel = SDL_RegisterEvents(1);
  cache.SetWakeChannel(channel);
  std::atomic<int> wakes{0};
  util::SetWakePusherForTesting([&wakes, channel](util::WakeChannel pushed) {
    if (pushed == channel) {
      wakes.fetch_add(1);
    }
    return true;
  });

  constexpr std::uint64_t kHash = 4711;
  SurfaceContent content;
  content.body = RasterHandle{.content_hash = kHash, .width = 0, .height = 0};
  ShowPreviewPanel(shell, std::move(content));
  cache.Request(kHash, render::SurfaceTextureCache::RasterFormat::Png, TinyPng(), 0, 0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (wakes.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  util::SetWakePusherForTesting(nullptr);
  Expect(wakes.load() == 1, "the decode should wake the loop");

  (void)shell.ConsumePendingRenderInvalidation();
  SDL_Event wake{};
  wake.type = channel;
  const auto result = shell.HandleEvent(wake);
  auto& state = WorkspaceShellTestAccess::CurrentProjectState(shell);
  const SurfaceContent* laid_out =
      state.plugin_presentation_if_present()->surfaces.Find("plug", "chart");
  Expect(laid_out != nullptr &&
             laid_out->intrinsic_width == static_cast<float>(kTinyPngWidth) &&
             laid_out->intrinsic_height == static_cast<float>(kTinyPngHeight),
         "the wake lays the surface out at the decoded size, got " +
             std::to_string(laid_out != nullptr ? laid_out->intrinsic_height : -1.0f));
  Expect(result.handled && result.redraw.HasAnyRedraw(),
         "the wake repaints the placeholder that was waiting for the image");

  SurfaceContent republished;
  republished.body = RasterHandle{.content_hash = kHash, .width = 0, .height = 0};
  workspace::ApplyKnownRasterSize(republished, cache);
  Expect(republished.intrinsic_height == static_cast<float>(kTinyPngHeight),
         "a republish of a decoded image takes its size before reaching the store");
}

void TestADecodedRasterReplacesItsPlaceholderFromAFrame() {
  EnsureDummySdlVideoInitialized();
  constexpr int kWidth = 900;
  constexpr int kHeight = 700;
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, kWidth, kHeight);
  SoftwareCanvas canvas(kWidth, kHeight);
  render::SurfaceTextureCache& cache = WorkspaceShellTestAccess::RasterCache(shell);
  const Uint32 channel = SDL_RegisterEvents(1);
  cache.SetWakeChannel(channel);
  std::atomic<int> wakes{0};
  util::SetWakePusherForTesting([&wakes, channel](util::WakeChannel pushed) {
    if (pushed == channel) {
      wakes.fetch_add(1);
    }
    return true;
  });

  constexpr std::uint64_t kHash = 4712;
  SurfaceContent content;
  content.body = RasterHandle{.content_hash = kHash, .width = kTinyPngWidth, .height = kTinyPngHeight};
  content.intrinsic_width = static_cast<float>(kTinyPngWidth);
  content.intrinsic_height = static_cast<float>(kTinyPngHeight);
  ShowPreviewPanel(shell, std::move(content));
  WorkspaceShellTestAccess::NoteLayoutInputsChanged(shell);
  shell.Render(canvas.renderer(), kWidth, kHeight);
  (void)shell.ConsumePendingRenderInvalidation();
  cache.Request(kHash, render::SurfaceTextureCache::RasterFormat::Png, TinyPng(), kTinyPngWidth,
                kTinyPngHeight);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (wakes.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  util::SetWakePusherForTesting(nullptr);
  Expect(wakes.load() == 1, "the decode should wake the loop");

  SDL_Event wake{};
  wake.type = channel;
  workspace::RenderInvalidation redraw = shell.HandleEvent(wake).redraw;
  redraw.Merge(shell.ConsumePendingRenderInvalidation());
  Expect(redraw.HasAnyRedraw(), "the decode's wake owes a frame");
  const auto diff = PaintAndDiffWithFullRepaint(shell, canvas, kWidth, kHeight, redraw);
  Expect(diff.identical(), "the decoded image should replace its placeholder; " + DescribePixelDiff(diff));
}

}

void RegisterPluginSurfacePreviewTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PluginSurfacePreview/APreviewClosedBehindAHiddenPanelIsNotBroughtBack",
          TestAPreviewClosedBehindAHiddenPanelIsNotBroughtBack);
  AddTest(tests, "PluginSurfacePreview/ThePanelTabOfASurfaceIsTheActiveOne", TestThePanelTabOfASurfaceIsTheActiveOne);
  AddTest(tests, "PluginSurfacePreview/HitRegionMappingIsScrollAndPaddingAware",
          TestHitRegionMappingIsScrollAndPaddingAware);
  AddTest(tests, "PluginSurfacePreview/KeyboardScrollsAndClampsPreview",
          TestKeyboardScrollsAndClampsPreview);
  AddTest(tests, "PluginSurfacePreview/WheelScrollsAndClampsPreview",
          TestWheelScrollsAndClampsPreview);
  AddTest(tests, "PluginSurfacePreview/FocusLeavesThePanelAWithdrawnSurfaceHid",
          TestFocusLeavesThePanelAWithdrawnSurfaceHid);
  AddTest(tests, "PluginSurfacePreview/HitRegionClickLeavesTheKeyboardWhereItsCommandPutIt",
          TestHitRegionClickLeavesTheKeyboardWhereItsCommandPutIt);
  AddTest(tests, "PluginSurfacePreview/HitRegionClickDispatchesCommand",
          TestHitRegionClickDispatchesCommand);
  AddTest(tests, "PluginSurfacePreview/ScrollbarDragScrollsPreview",
          TestScrollbarDragScrollsPreview);
  AddTest(tests, "PluginSurfacePreview/ADecodedRasterReplacesItsPlaceholderFromAFrame",
          TestADecodedRasterReplacesItsPlaceholderFromAFrame);
  AddTest(tests, "PluginSurfacePreview/DecodedRasterIsLaidOutAtItsOwnSize",
          TestDecodedRasterIsLaidOutAtItsOwnSize);
}

}
