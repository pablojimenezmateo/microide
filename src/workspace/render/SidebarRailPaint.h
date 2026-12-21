#pragma once

#include <SDL3/SDL.h>

#include <functional>
#include <string_view>

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/PanelHeader.h"
#include "workspace/SidebarRail.h"
#include "workspace/render/DerivedDamage.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

constexpr bool SidebarViewUsesTheList(SidebarMode mode) {
  return UsesPluginItemSurface(mode) || mode == SidebarMode::Problems || mode == SidebarMode::Tests;
}

constexpr DerivedSurface SidebarViewSurface(SidebarMode mode) {
  return mode == SidebarMode::Tree     ? DerivedSurface::SidebarTree
         : mode == SidebarMode::Git    ? DerivedSurface::GitPanel
         : mode == SidebarMode::Search ? DerivedSurface::SidebarSearch
         : SidebarViewUsesTheList(mode) ? DerivedSurface::SidebarList
                                        : DerivedSurface::Count;
}

struct RailBadgeCounts {
  std::size_t changes = 0;
  bool conflicts = false;
  std::size_t errors = 0;
  std::size_t failed_tests = 0;
  std::size_t needs_you = 0;
  std::size_t notes_due = 0;
};

struct SidebarRailInputs {
  SDL_Renderer* renderer = nullptr;
  bool visible = false;
  const SidebarRailLayout* rail = nullptr;
  const PanelHeader* header = nullptr;
  bool header_menu_open = false;
  std::string_view title_detail;
  std::string_view active_view_id;
  RailBadgeCounts badges;
  bool overflow_menu_open = false;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  std::function<bool(const SDL_FRect&)> pointer_over;
  std::function<void(const SDL_FRect&)> damage;
};

float RailGlyphEmptyTopRows(RailItemKind kind, SidebarMode mode);
SDL_FRect RailGlyphBox(const SidebarRailItemPaint& item);
float RailItemInkTop(const SidebarRailItemPaint& item);
SDL_FRect RailBadgeFill(const SidebarRailItemPaint& item, float text_width);

void PrepareSidebarRailFrame(PreparedFrameState& frame, const SidebarRailInputs& inputs);

void PaintSidebarRail(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer);

void PaintSidebarPanelBase(SDL_Renderer* renderer, const WorkspaceLayout& layout, const render::Theme& theme,
                           bool divider_lit);

}
