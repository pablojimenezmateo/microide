#include "workspace/render/SidebarDockPaint.h"

#include <algorithm>

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/TonePaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"
#include "workspace/services/LiveDockService.h"

namespace microide::workspace {

using namespace detail;

SDL_FRect SidebarDockLineRect(const SDL_FRect& dock) {
  return SDL_FRect{dock.x, dock.y, dock.w, std::min(dock.h, ui::kHeaderHeight)};
}

ScrollableListLayout SidebarDockList(const SDL_FRect& dock, const std::shared_ptr<const ScrollableListWrap>& wrap,
                                     int scroll_row) {
  ScrollableListLayout list = ComputeScrollableListLayout(
      dock, dock.y + ui::kHeaderHeight, wrap != nullptr ? wrap->lines.size() : 0, scroll_row,
      kSidebarRowInset, ui::kRowHeight, ui::kRowHeight - 2.0f);
  list.wrap = wrap;
  return list;
}

std::shared_ptr<const ScrollableListWrap> WrapSidebarDockRows(
    const std::vector<plugin::PluginHost::SidebarItem>* rows, float dock_width, float max_height,
    const render::TextRenderer& text_renderer, std::shared_ptr<const ScrollableListWrap> previous) {
  const std::size_t count = rows != nullptr ? rows->size() : 0;
  if (count == 0) {
    return nullptr;
  }
  const std::function<SidebarListRow(std::size_t)> row_at = [rows](std::size_t i) {
    return PluginSidebarListRow((*rows)[i]);
  };
  const auto wrap_at = [&](float row_width) {
    const std::uint64_t key = SidebarListWrapKey(count, row_at, row_width, text_renderer);
    if (previous == nullptr || previous->key != key) {
      previous = WrapSidebarListRows(key, count, row_at, row_width, text_renderer);
    }
    return previous;
  };
  const auto list_at = [&](std::size_t lines) {
    const float height = std::min(
        ui::kHeaderHeight + static_cast<float>(lines) * ui::kRowHeight, max_height);
    return ComputeScrollableListLayout(SDL_FRect{0.0f, 0.0f, dock_width, height}, ui::kHeaderHeight,
                                       lines, 0, kSidebarRowInset, ui::kRowHeight,
                                       ui::kRowHeight - 2.0f);
  };
  std::shared_ptr<const ScrollableListWrap> wrap = wrap_at(list_at(0).row_width);
  if (const ScrollableListLayout scrolled = list_at(wrap->lines.size()); scrolled.max_scroll > 0) {
    wrap = wrap_at(scrolled.row_width);
  }
  return wrap;
}

void PrepareSidebarDockFrame(PreparedFrameState& frame, const SidebarDockInputs& inputs) {
  PreparedFrameState::SidebarDockPaint& dock = frame.sidebar_dock;
  dock.visible = inputs.dock.h > 0.0f && inputs.dock.w > 0.0f;
  dock.line = dock.visible ? SidebarDockLineRect(inputs.dock) : SDL_FRect{};
  dock.expanded = inputs.expanded;
  dock.attention = inputs.attention;
  dock.line_hovered = dock.visible && inputs.pointer_over(dock.line);
  dock.folded_text.assign(dock.visible ? inputs.folded_text : std::string_view{});
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::SidebarDock);
  const render::Theme& theme = *inputs.theme;
  const std::uint64_t style = PaintFingerprint()
                                  .Add(theme.chrome_background)
                                  .Add(theme.row_highlight)
                                  .Add(theme.border)
                                  .Add(theme.text_secondary)
                                  .Add(theme.text_muted)
                                  .Add(theme.diagnostic_warning)
                                  .Add(inputs.text_renderer->MetricsGeneration())
                                  .value();
  units.push_back(DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, dock.line),
                                      .fingerprint = PaintFingerprint()
                                                         .Add(style)
                                                         .Add(dock.line)
                                                         .Add(dock.expanded)
                                                         .Add(dock.attention)
                                                         .Add(dock.line_hovered)
                                                         .Add(std::string_view(dock.folded_text))
                                                         .value()});
  dock.rows = dock.visible && dock.expanded ? inputs.rows : nullptr;
  const std::size_t count = dock.rows != nullptr ? dock.rows->size() : 0;
  const std::vector<plugin::PluginHost::SidebarItem>* rows = dock.rows.get();
  PrepareSidebarListPaint(dock.roster, units,
                          SidebarListInputs{
                              .renderer = inputs.renderer,
                              .visible = count > 0,
                              .sidebar = inputs.dock,
                              .list = SidebarDockList(inputs.dock, count > 0 ? inputs.wrap : nullptr, inputs.scroll_row),
                              .row_count = count,
                              .selected_index = inputs.selected_index,
                              .row_at = [rows](std::size_t i) { return PluginSidebarListRow((*rows)[i]); },
                              .scrollbar_active = inputs.scrollbar_active,
                              .theme = inputs.theme,
                              .text_renderer = inputs.text_renderer,
                              .pointer_over = inputs.pointer_over,
                              .damage = inputs.damage,
                          });
  frame.derived_damage.Commit(DerivedSurface::SidebarDock, inputs.damage);
}

void PaintSidebarDock(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer) {
  const PreparedFrameState::SidebarDockPaint& dock = frame.sidebar_dock;
  if (!dock.visible) {
    return;
  }
  {
    const render::PaintElement element(renderer, dock.line, "sidebar-dock-line");
    const SDL_Color background = dock.line_hovered ? theme.row_highlight : theme.chrome_background;
    FillRect(renderer, dock.line, background);
    render::FillHairline(renderer, SDL_FRect{dock.line.x, dock.line.y, dock.line.w, 1.0f}, theme.border);
    const float chevron_x = dock.line.x + kSidebarInset;
    DrawChevron(renderer, chevron_x, dock.line.y + dock.line.h * 0.5f, dock.expanded, theme.text_muted);
    const float text_x = SidebarRowLabelAfterMark(chevron_x);
    const float text_width = std::max(0.0f, dock.line.x + dock.line.w - kSidebarInset - text_x);
    DrawVCenteredTextOn(text_renderer, renderer, SDL_FRect{text_x, dock.line.y, text_width, dock.line.h}, 0.0f,
                        ToneForeground(theme, dock.attention ? StatusTone::Warning : StatusTone::Default,
                                       theme.text_secondary),
                        background,
                        text_renderer.FitWholeSegmentsEphemeralView(dock.folded_text, kFactSeparator, text_width));
  }
  PaintSidebarListRows(renderer, dock.roster, theme, text_renderer);
}

}
