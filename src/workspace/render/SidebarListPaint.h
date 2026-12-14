#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "editor/WelcomeView.h"
#include "plugin/PluginHost.h"

#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/render/DerivedDamage.h"
#include "workspace/render/EmptyStateRowPaint.h"
#include "workspace/render/PreparedFrameState.h"

namespace microide::workspace {

struct SidebarListRow {
  std::string_view primary;
  std::string_view secondary;
  int depth = 0;
  bool collapsible = false;
  bool collapsed = false;
  SidebarRowStatus status = SidebarRowStatus::None;
  bool dimmed = false;
  std::optional<editor::WelcomeStageState> remote_state;
  bool trailing = false;
  std::optional<SidebarRowMeter> meter;
  SidebarRowGlyph glyph = SidebarRowGlyph::None;
  std::size_t max_lines = 0;
  std::string_view kind_letter;
  bool empty_state = false;
  std::optional<EmptyStateOffer> empty_offer;
};

SidebarListRow PluginSidebarListRow(const plugin::PluginHost::SidebarItem& item);
SidebarListRow ProblemsSidebarListRow(const ProblemsSidebarEntry& entry);
std::optional<SDL_Color> SidebarRowStatusColor(const render::Theme& theme, SidebarRowStatus status);
void DrawSidebarRowStatusMark(SDL_Renderer* renderer, const SDL_FRect& row, float slot_x, SDL_Color color, bool hollow);

float SidebarListRowLabelOffset(const SidebarListRow& row);

std::uint64_t SidebarListWrapKey(std::size_t count, const std::function<SidebarListRow(std::size_t)>& row_at,
                                 float row_width, const render::TextRenderer& text_renderer);

std::shared_ptr<const ScrollableListWrap> WrapSidebarListRows(std::uint64_t key, std::size_t count,
                                                              const std::function<SidebarListRow(std::size_t)>& row_at,
                                                              float row_width,
                                                              const render::TextRenderer& text_renderer);

SDL_FRect SidebarPlaceholderBox(const SDL_FRect& sidebar, const ScrollableListLayout& list);

struct SidebarListFieldInputs {
  SDL_FRect rect{};
  std::string_view text;
  bool placeholder = false;
  bool focused = false;
  std::uint64_t caret_key = 0;
};

struct SidebarListInputs {
  SDL_Renderer* renderer = nullptr;
  bool visible = false;
  SDL_FRect sidebar{};
  ScrollableListLayout list;
  std::size_t row_count = 0;
  std::size_t selected_index = 0;
  std::function<SidebarListRow(std::size_t)> row_at;
  std::string_view empty_sentence;
  std::optional<EmptyStateOffer> empty_offer;
  std::optional<SidebarListFieldInputs> field;
  bool scrollbar_active = false;
  const render::Theme* theme = nullptr;
  const render::TextRenderer* text_renderer = nullptr;
  std::function<bool(const SDL_FRect&)> pointer_over;
  std::function<void(const SDL_FRect&)> damage;
};

void PrepareSidebarListPaint(PreparedFrameState::SidebarListPaint& list, std::vector<DerivedDamage::Unit>& units,
                             const SidebarListInputs& inputs);
void PrepareSidebarListFrame(PreparedFrameState& frame, const SidebarListInputs& inputs);

std::optional<ActionId> SidebarEmptyStateActionAt(const PreparedFrameState& frame, SDL_FPoint point);

struct CutRowLabel {
  std::string_view label;
  SDL_FRect row{};
};

std::optional<CutRowLabel> CutSidebarListRowLabel(const PreparedFrameState::SidebarListPaint& list, SDL_FPoint point,
                                                  const render::TextRenderer& text_renderer);

void PaintSidebarListRows(SDL_Renderer* renderer, const PreparedFrameState::SidebarListPaint& list,
                          const render::Theme& theme, const render::TextRenderer& text_renderer);
void PaintSidebarList(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer);

}
