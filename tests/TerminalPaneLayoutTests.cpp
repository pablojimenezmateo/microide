#include "TestSupport.h"

#include "workspace/TerminalPaneLayout.h"
#include "workspace/WorkspaceLayout.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace microide::tests {
namespace {

using microide::workspace::ComputeLayout;
using microide::workspace::ComputeTerminalPaneRects;
using microide::workspace::InsertTerminalPaneWeight;
using microide::workspace::kMaxTerminalPanes;
using microide::workspace::kTerminalPaneDividerThickness;
using microide::workspace::kTerminalPaneMinShare;
using microide::workspace::RemoveTerminalPaneWeight;
using microide::workspace::ResizeTerminalPaneDivider;
using microide::workspace::TerminalPaneIndexAt;
using microide::workspace::TerminalPaneRectsLayout;
using microide::workspace::TerminalPaneWeights;
using microide::workspace::WorkspaceLayout;
using microide::workspace::WorkspaceLayoutInputs;

float Sum(const TerminalPaneWeights& weights) {
  float total = 0.0f;
  for (float w : weights) {
    total += w;
  }
  return total;
}

void ExpectNormalised(const TerminalPaneWeights& weights, const std::string& context) {
  Expect(!weights.empty(), context + ": weights never empty while a pane exists");
  Expect(std::abs(Sum(weights) - 1.0f) < 1e-4f, context + ": weights sum to 1");
  for (float w : weights) {
    Expect(w > 0.0f && w <= 1.0f, context + ": every pane keeps a positive share");
  }
}

void ExpectTiles(const SDL_FRect& body, const TerminalPaneWeights& weights,
                 const std::string& context) {
  const TerminalPaneRectsLayout rects =
      ComputeTerminalPaneRects(body, std::span<const float>(weights.data(), weights.size()));
  Expect(rects.panes.size() == weights.size(), context + ": one rect per weight");
  Expect(rects.dividers.size() + 1 == rects.panes.size(), context + ": one divider per pair");
  float x = body.x;
  for (std::size_t i = 0; i < rects.panes.size(); ++i) {
    const SDL_FRect& pane = rects.panes[i];
    Expect(std::abs(pane.x - x) < 1e-3f, context + ": pane starts where the previous ended");
    Expect(pane.y == body.y && pane.h == body.h, context + ": panes share the body's height");
    Expect(pane.w >= 0.0f, context + ": pane width never negative");
    x = pane.x + pane.w;
    if (i + 1 < rects.panes.size()) {
      const auto& divider = rects.dividers[i];
      Expect(divider.boundary == i, context + ": divider addresses its left pane");
      Expect(std::abs(divider.rect.x - x) < 1e-3f, context + ": divider follows the pane");
      Expect(divider.rect.w == kTerminalPaneDividerThickness, context + ": divider width");
      Expect(std::abs(divider.pair_start - pane.x) < 1e-3f, context + ": pair starts at left pane");
      x = divider.rect.x + divider.rect.w;
    }
  }
  Expect(std::abs(x - (body.x + body.w)) < 1e-3f, context + ": the tiling ends at the body edge");
  for (const auto& divider : rects.dividers) {
    const SDL_FRect& right = rects.panes[divider.boundary + 1];
    Expect(std::abs(divider.pair_extent - (right.x + right.w - divider.pair_start)) < 1e-3f,
           context + ": pair extent spans both panes");
  }
}

void TestTerminalPaneWeightsSplitHalvesTheSplitPane() {
  TerminalPaneWeights weights;
  InsertTerminalPaneWeight(weights, 0);
  ExpectNormalised(weights, "first pane");
  Expect(weights.size() == 1 && weights[0] == 1.0f, "a lone pane owns the body");

  InsertTerminalPaneWeight(weights, 1);
  ExpectNormalised(weights, "two panes");
  Expect(std::abs(weights[0] - 0.5f) < 1e-5f && std::abs(weights[1] - 0.5f) < 1e-5f,
         "splitting halves the split pane");

  InsertTerminalPaneWeight(weights, 2);
  ExpectNormalised(weights, "three panes");
  Expect(std::abs(weights[0] - 0.5f) < 1e-5f, "a pane not being split keeps its share");
  Expect(std::abs(weights[1] - 0.25f) < 1e-5f && std::abs(weights[2] - 0.25f) < 1e-5f,
         "the split pane's share is halved between it and the new pane");

  InsertTerminalPaneWeight(weights, 0);
  ExpectNormalised(weights, "front insert");
  Expect(std::abs(weights[0] - 0.25f) < 1e-5f && std::abs(weights[1] - 0.25f) < 1e-5f,
         "a front insert halves the first pane");

  while (weights.size() < kMaxTerminalPanes) {
    InsertTerminalPaneWeight(weights, weights.size());
  }
  const TerminalPaneWeights full = weights;
  InsertTerminalPaneWeight(weights, 2);
  Expect(weights.size() == kMaxTerminalPanes, "a full row takes no more panes");
  for (std::size_t i = 0; i < full.size(); ++i) {
    Expect(weights[i] == full[i], "a refused insert leaves the weights untouched");
  }
}

void TestTerminalPaneWeightsRemoveGivesShareToTheLeftNeighbour() {
  TerminalPaneWeights weights{0.5f, 0.25f, 0.25f};
  RemoveTerminalPaneWeight(weights, 2);
  ExpectNormalised(weights, "remove last");
  Expect(std::abs(weights[1] - 0.5f) < 1e-5f, "the left neighbour inherits the removed share");

  RemoveTerminalPaneWeight(weights, 0);
  ExpectNormalised(weights, "remove first");
  Expect(weights.size() == 1 && std::abs(weights[0] - 1.0f) < 1e-5f,
         "removing the first pane hands its share to the new first pane");

  RemoveTerminalPaneWeight(weights, 5);
  Expect(weights.size() == 1, "an out-of-range remove is a no-op");
}

void TestTerminalPaneDividerResizeMovesOnlyThePair() {
  TerminalPaneWeights weights{0.25f, 0.25f, 0.5f};
  Expect(ResizeTerminalPaneDivider(weights, 0, 0.8f), "a live divider resizes");
  ExpectNormalised(weights, "resized");
  Expect(std::abs(weights[0] - 0.4f) < 1e-5f && std::abs(weights[1] - 0.1f) < 1e-5f,
         "the pair redistributes its combined half");
  Expect(std::abs(weights[2] - 0.5f) < 1e-5f, "a pane outside the pair does not move");

  Expect(ResizeTerminalPaneDivider(weights, 0, 0.0f), "a clamped resize still answers true");
  Expect(std::abs(weights[0] - 0.5f * kTerminalPaneMinShare) < 1e-5f,
         "a pane cannot be dragged below its minimum share");
  Expect(!ResizeTerminalPaneDivider(weights, 2, 0.5f), "there is no divider after the last pane");
  Expect(!ResizeTerminalPaneDivider(weights, 0, std::nanf("")), "NaN is refused");
}

void TestTerminalPaneRectsTileTheBodyForEveryWeightMix() {
  const SDL_FRect body{40.0f, 300.0f, 1013.0f, 211.0f};
  TerminalPaneWeights one{1.0f};
  ExpectTiles(body, one, "single pane");
  const TerminalPaneRectsLayout single =
      ComputeTerminalPaneRects(body, std::span<const float>(one.data(), one.size()));
  Expect(single.panes[0].x == body.x && single.panes[0].w == body.w,
         "one pane is the body itself");

  TerminalPaneWeights uneven{0.1f, 0.6f, 0.3f};
  ExpectTiles(body, uneven, "uneven thirds");
  TerminalPaneWeights degenerate{0.0f, 0.0f};
  ExpectTiles(body, degenerate, "all-zero weights fall back to even");
  const TerminalPaneRectsLayout even =
      ComputeTerminalPaneRects(body, std::span<const float>(degenerate.data(), degenerate.size()));
  Expect(std::abs(even.panes[0].w - even.panes[1].w) <= 1.0f, "zero weights split evenly");

  std::uint64_t state = 0x9E3779B97F4A7C15ull;
  const auto next = [&state]() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  for (int step = 0; step < 500; ++step) {
    TerminalPaneWeights weights;
    const std::size_t count = 1 + static_cast<std::size_t>(next() % kMaxTerminalPanes);
    for (std::size_t i = 0; i < count; ++i) {
      weights.push_back(0.05f + static_cast<float>(next() % 1000) / 1000.0f);
    }
    const SDL_FRect random_body{static_cast<float>(next() % 50), 0.0f,
                                static_cast<float>(100 + next() % 1900), 150.0f};
    ExpectTiles(random_body, weights, "random step " + std::to_string(step));
  }

  const TerminalPaneRectsLayout rects =
      ComputeTerminalPaneRects(body, std::span<const float>(uneven.data(), uneven.size()));
  Expect(TerminalPaneIndexAt(rects, rects.panes[1].x + 1.0f, body.y + 1.0f) == 1,
         "a point inside the second pane resolves to it");
  Expect(TerminalPaneIndexAt(rects, rects.dividers[0].rect.x + 1.0f, body.y + 1.0f) ==
             rects.panes.size(),
         "a point on a divider belongs to no pane");
  Expect(TerminalPaneIndexAt(rects, body.x - 1.0f, body.y + 1.0f) == rects.panes.size(),
         "a point outside the body belongs to no pane");
}

void TestMaximizedPanelLayoutTakesTheEditorColumn() {
  WorkspaceLayoutInputs inputs;
  inputs.window_width = 1440.0f;
  inputs.window_height = 900.0f;
  inputs.sidebar_visible = true;
  inputs.sidebar_width = 288.0f;
  inputs.bottom_panel_visible = true;
  inputs.bottom_panel_height = 156.0f;
  inputs.reserve_status_bar = true;
  inputs.right_pane_visible = true;
  inputs.right_pane_width = 320.0f;
  inputs.project_tab_strip_visible = true;

  const WorkspaceLayout regular = ComputeLayout(inputs);
  inputs.bottom_panel_maximized = true;
  const WorkspaceLayout maximized = ComputeLayout(inputs);

  Expect(maximized.panel_maximized && !regular.panel_maximized, "the layout records the mode");
  Expect(maximized.menu_bar.h == regular.menu_bar.h && maximized.project_tab_strip.h ==
                                                            regular.project_tab_strip.h,
         "the menu bar and the project strip keep their bands");
  const float chrome_bottom = maximized.project_tab_strip.y + maximized.project_tab_strip.h;
  Expect(std::abs(maximized.bottom_panel.y - chrome_bottom) < 1e-3f,
         "the panel starts right under the project strip");
  Expect(maximized.status_bar.h == regular.status_bar.h && maximized.status_bar.h > 0.0f &&
             maximized.status_bar.y == regular.status_bar.y,
         "the status bar keeps its band");
  Expect(std::abs(maximized.bottom_panel.y + maximized.bottom_panel.h - maximized.status_bar.y) < 1e-3f,
         "the panel reaches the status bar");
  Expect(maximized.bottom_panel.x == regular.editor_area.x && maximized.bottom_panel.w == regular.editor_area.w,
         "the panel takes the editor column, between the sidebar and the right pane");
  Expect(regular.bottom_panel.x == regular.editor_area.x && regular.bottom_panel.w == regular.editor_area.w,
         "the regular panel takes the editor column too");
  Expect(maximized.tab_strip.h == 0.0f && maximized.editor_area.h == 0.0f &&
             maximized.editor_surface.h == 0.0f && maximized.breadcrumb.h == 0.0f,
         "the editor column collapses to zero height");
  Expect(maximized.sidebar.w == regular.sidebar.w && maximized.right_pane.w == regular.right_pane.w &&
             maximized.right_pane.x == regular.right_pane.x,
         "the side panes keep their width and place");
  Expect(maximized.sidebar.y == chrome_bottom &&
             std::abs(maximized.sidebar.y + maximized.sidebar.h - maximized.status_bar.y) < 1e-3f &&
             maximized.right_pane.y == maximized.sidebar.y && maximized.right_pane.h == maximized.sidebar.h,
         "the side panes reach from the project strip to the status bar");
  Expect(maximized.overlay_anchor.y == maximized.bottom_panel.y &&
             maximized.overlay_anchor.h == maximized.bottom_panel.h,
         "centred overlays anchor to the panel while it is maximized");
  Expect(regular.overlay_anchor.x == regular.editor_area.x &&
             regular.overlay_anchor.h == regular.editor_area.h,
         "centred overlays anchor to the editor area otherwise");
  Expect(microide::workspace::BottomPanelResizeHandleRect(maximized).h == 0.0f,
         "a maximized panel has no resize handle");
  Expect(microide::workspace::BottomPanelResizeHandleRect(regular).h > 0.0f,
         "the regular panel keeps its resize handle");

  inputs.bottom_panel_visible = false;
  const WorkspaceLayout hidden = ComputeLayout(inputs);
  Expect(!hidden.panel_maximized && hidden.editor_area.h > regular.editor_area.h,
         "a hidden panel is never laid out maximized");

  inputs.bottom_panel_visible = true;
  inputs.project_tab_strip_visible = false;
  const WorkspaceLayout no_strip = ComputeLayout(inputs);
  Expect(std::abs(no_strip.bottom_panel.y - no_strip.menu_bar.h) < 1e-3f,
         "without a project strip the panel starts under the menu bar");

  inputs.sidebar_visible = false;
  inputs.right_pane_visible = false;
  const WorkspaceLayout alone = ComputeLayout(inputs);
  Expect(alone.bottom_panel.x == 0.0f && alone.bottom_panel.w == inputs.window_width,
         "with no side pane shown the maximized panel spans the window width");
}

void TestPanelAlwaysTakesTheEditorColumn() {
  struct Case {
    const char* name;
    bool sidebar;
    bool right_pane;
    bool panel;
    bool maximized;
  };
  constexpr std::array<Case, 6> kCases{{
      {"sidebar open, panel shown", true, false, true, false},
      {"sidebar hidden, panel shown", false, false, true, false},
      {"sidebar and right pane open, panel shown", true, true, true, false},
      {"right pane open alone, panel shown", false, true, true, false},
      {"sidebar and right pane open, panel maximized", true, true, true, true},
      {"sidebar and right pane open, panel hidden", true, true, false, false},
  }};
  for (const Case& c : kCases) {
    WorkspaceLayoutInputs inputs;
    inputs.window_width = 1440.0f;
    inputs.window_height = 900.0f;
    inputs.sidebar_visible = c.sidebar;
    inputs.sidebar_width = 288.0f;
    inputs.right_pane_visible = c.right_pane;
    inputs.right_pane_width = 320.0f;
    inputs.bottom_panel_visible = c.panel;
    inputs.bottom_panel_height = 240.0f;
    inputs.bottom_panel_maximized = c.maximized;
    inputs.reserve_status_bar = true;
    inputs.project_tab_strip_visible = true;
    const WorkspaceLayout layout = ComputeLayout(inputs);
    const std::string name = c.name;
    const float status_top = layout.status_bar.y;
    if (c.panel) {
      Expect(layout.bottom_panel.x == layout.editor_area.x && layout.bottom_panel.w == layout.editor_area.w &&
                 layout.bottom_panel.w > 0.0f,
             name + ": the panel takes the editor column's x and width");
      Expect(std::abs(layout.bottom_panel.y + layout.bottom_panel.h - status_top) < 1e-3f,
             name + ": the panel ends at the status bar");
    } else {
      Expect(layout.bottom_panel.h == 0.0f, name + ": a hidden panel has no height");
    }
    if (c.sidebar) {
      Expect(layout.sidebar.w > 0.0f && std::abs(layout.sidebar.y + layout.sidebar.h - status_top) < 1e-3f,
             name + ": the sidebar runs to the status bar");
      Expect(layout.bottom_panel.x >= layout.sidebar.x + layout.sidebar.w, name + ": the panel is beside the sidebar");
    } else {
      Expect(layout.sidebar.w == 0.0f && layout.editor_area.x == 0.0f, name + ": the editor column starts at 0");
    }
    if (c.right_pane) {
      Expect(layout.right_pane.w > 0.0f && std::abs(layout.right_pane.y + layout.right_pane.h - status_top) < 1e-3f,
             name + ": the right pane runs to the status bar");
      Expect(layout.bottom_panel.x + layout.bottom_panel.w <= layout.right_pane.x,
             name + ": the panel ends before the right pane");
    }
    Expect(layout.editor_area.y + layout.editor_area.h <= (c.panel ? layout.bottom_panel.y : status_top) + 1e-3f,
           name + ": the editor area ends above the panel");
  }
}

}

void RegisterTerminalPaneLayoutTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalPaneLayout/SplitHalvesTheSplitPane",
          TestTerminalPaneWeightsSplitHalvesTheSplitPane);
  AddTest(tests, "TerminalPaneLayout/RemoveGivesShareToTheLeftNeighbour",
          TestTerminalPaneWeightsRemoveGivesShareToTheLeftNeighbour);
  AddTest(tests, "TerminalPaneLayout/DividerResizeMovesOnlyThePair",
          TestTerminalPaneDividerResizeMovesOnlyThePair);
  AddTest(tests, "TerminalPaneLayout/RectsTileTheBodyForEveryWeightMix",
          TestTerminalPaneRectsTileTheBodyForEveryWeightMix);
  AddTest(tests, "WorkspaceLayout/PanelAlwaysTakesTheEditorColumn", TestPanelAlwaysTakesTheEditorColumn);
  AddTest(tests, "WorkspaceLayout/MaximizedPanelTakesTheEditorColumn",
          TestMaximizedPanelLayoutTakesTheEditorColumn);
}

}
