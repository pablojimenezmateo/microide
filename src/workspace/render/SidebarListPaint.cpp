#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "util/PerformanceCounters.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/EditorRowUnits.h"
#include "workspace/render/EmptyStateRowPaint.h"
#include "workspace/render/KindLetter.h"
#include "workspace/render/SidebarListPaint.h"

namespace microide::workspace {

using namespace detail;

namespace {

constexpr float kRowTextRightPadding = ui::kGapM;

SDL_Color MeterFillColor(const render::Theme& theme, SidebarRowMeter::Level level) {
  switch (level) {
    case SidebarRowMeter::Level::Normal:
      return theme.diff_added;
    case SidebarRowMeter::Level::High:
      return theme.diagnostic_warning;
    case SidebarRowMeter::Level::Critical:
      return theme.diagnostic_error;
  }
  return theme.diff_added;
}


}

std::optional<SDL_Color> SidebarRowStatusColor(const render::Theme& theme, SidebarRowStatus status) {
  switch (status) {
    case SidebarRowStatus::None:
      return std::nullopt;
    case SidebarRowStatus::Idle:
      return theme.text_muted;
    case SidebarRowStatus::Working:
      return theme.accent;
    case SidebarRowStatus::Blocked:
      return theme.diagnostic_warning;
    case SidebarRowStatus::Done:
      return theme.diff_added;
    case SidebarRowStatus::Error:
      return theme.diagnostic_error;
  }
  return std::nullopt;
}

void DrawSidebarRowStatusMark(SDL_Renderer* renderer, const SDL_FRect& row, float slot_x, SDL_Color color, bool hollow) {
  constexpr float kMark = 7.0f;
  const SDL_FRect mark{std::floor(slot_x + (kWorkspaceSidebarTreeChevronSlotWidth - kMark) * 0.5f),
                       std::floor(row.y + (row.h - kMark) * 0.5f), kMark, kMark};
  if (hollow) {
    OutlineRect(renderer, mark, color);
  } else {
    FillRect(renderer, mark, color);
  }
}

SidebarListRow PluginSidebarListRow(const plugin::PluginHost::SidebarItem& item) {
  return SidebarListRow{.primary = item.label,
                        .secondary = item.detail,
                        .depth = item.depth,
                        .collapsible = item.collapsible,
                        .collapsed = item.collapsed,
                        .status = item.status,
                        .dimmed = item.dimmed,
                        .remote_state = item.remote_state,
                        .trailing = item.detail_trailing,
                        .label_first = item.label_first,
                        .meter = item.meter,
                        .glyph = item.mark == plugin::PluginHost::SidebarItem::Mark::Attention ? SidebarRowGlyph::Attention
                                 : item.mark == plugin::PluginHost::SidebarItem::Mark::Reminder ? SidebarRowGlyph::Clock
                                                                                                 : SidebarRowGlyph::None,
                        .kind_letter = SymbolKindLetter(item.kind),
                        .empty_state = item.empty_state};
}

namespace {


bool HasMarkSlot(const SidebarListRow& row) {
  return row.depth > 0 || row.collapsible || row.status != SidebarRowStatus::None ||
         row.glyph != SidebarRowGlyph::None || !row.kind_letter.empty();
}

struct TrailingFit {
  float room = 0.0f;
  float reserve = 0.0f;
};

TrailingFit FitWrappedTrailing(std::string_view primary, std::string_view secondary, bool trailing, bool label_first,
                               float width, const render::TextRenderer& text_renderer) {
  if (!trailing || secondary.empty()) {
    return {};
  }
  if (!label_first) {
    return {.room = width, .reserve = text_renderer.MeasureWidth(secondary) + ui::kGapM};
  }
  const float room = TrailingRowTextRoom(text_renderer, 0.0f, width, primary, secondary, true, ui::kGapM);
  const float shown = text_renderer.MeasureWidth(text_renderer.TruncateToWidthEphemeralView(secondary, room));
  return shown > 0.0f ? TrailingFit{.room = room, .reserve = shown + ui::kGapM} : TrailingFit{};
}

float WrapWidth(const SidebarListRow& row, float row_width, const render::TextRenderer& text_renderer) {
  const float width = row_width - SidebarListRowLabelOffset(row) - kRowTextRightPadding;
  return std::max(1.0f, width - FitWrappedTrailing(row.primary, row.secondary, row.trailing, row.label_first,
                                                    std::max(0.0f, width), text_renderer)
                                    .reserve);
}

void DrawSidebarRowGlyph(SDL_Renderer* renderer, const render::Theme& theme, const SDL_FRect& row, float slot_x,
                         SidebarRowGlyph glyph) {
  const float size = std::min(row.h, kWorkspaceSidebarTreeChevronSlotWidth);
  const SDL_FRect slot{slot_x + std::floor((kWorkspaceSidebarTreeChevronSlotWidth - size) * 0.5f),
                       row.y + std::floor((row.h - size) * 0.5f), size, size};
  switch (glyph) {
    case SidebarRowGlyph::Error:
      DrawErrorGlyph(renderer, slot, theme.diagnostic_error);
      return;
    case SidebarRowGlyph::Warning:
      DrawProblemsGlyph(renderer, slot, theme.diagnostic_warning);
      return;
    case SidebarRowGlyph::Info:
      DrawSidebarRowStatusMark(renderer, row, slot_x, theme.text_muted, true);
      return;
    case SidebarRowGlyph::Clock:
      DrawClockGlyph(renderer, slot, theme.text_muted);
      return;
    case SidebarRowGlyph::Attention:
      DrawDirtyDotGlyph(renderer, slot, theme.accent);
      return;
    case SidebarRowGlyph::None:
      return;
  }
}

}

SidebarListRow ProblemsSidebarListRow(const ProblemsSidebarEntry& entry) {
  if (entry.kind == ProblemsSidebarEntry::Kind::File) {
    return SidebarListRow{.primary = entry.primary_label, .secondary = entry.detail_label, .trailing = true};
  }
  const SidebarRowGlyph glyph = entry.diagnostic.severity == editor::DiagnosticSeverity::Error     ? SidebarRowGlyph::Error
                                : entry.diagnostic.severity == editor::DiagnosticSeverity::Warning ? SidebarRowGlyph::Warning
                                                                                                    : SidebarRowGlyph::Info;
  return SidebarListRow{.primary = entry.primary_label,
                        .secondary = entry.detail_label,
                        .depth = 1,
                        .trailing = true,
                        .glyph = glyph,
                        .max_lines = 2};
}

float SidebarListRowLabelOffset(const SidebarListRow& row) {
  return SidebarRowLabelOffset(row.depth, HasMarkSlot(row));
}

std::uint64_t SidebarListWrapKey(std::size_t count, const std::function<SidebarListRow(std::size_t)>& row_at,
                                 float row_width, const render::TextRenderer& text_renderer) {
  std::uint64_t key = util::MixHash(0x57a9u, text_renderer.MetricsGeneration());
  for (std::size_t i = 0; i < count; ++i) {
    const SidebarListRow row = row_at(i);
    key = MixRowKeyText(MixRowKeyText(key, row.primary), row.secondary);
    key = util::MixHash(util::MixHash(key, RowKeyFloatBits(WrapWidth(row, row_width, text_renderer))), row.max_lines);
  }
  return util::MixHash(key, count);
}

std::shared_ptr<const ScrollableListWrap> WrapSidebarListRows(std::uint64_t key, std::size_t count,
                                                              const std::function<SidebarListRow(std::size_t)>& row_at,
                                                              float row_width,
                                                              const render::TextRenderer& text_renderer) {
  util::AddPerformanceCounter(util::PerfCounterId::SidebarListWraps);
  auto wrap = std::make_shared<ScrollableListWrap>();
  wrap->key = key;
  wrap->item_first_line.reserve(count + 1);
  for (std::size_t i = 0; i < count; ++i) {
    const SidebarListRow row = row_at(i);
    const std::size_t first = wrap->lines.size();
    wrap->item_first_line.push_back(static_cast<std::uint32_t>(first));
    const float width = WrapWidth(row, row_width, text_renderer);
    const auto add = [&](std::string_view text, bool secondary, std::size_t max_lines) {
      const std::size_t start = wrap->lines.size();
      text_renderer.ForEachWrappedLine(text, width, kFactSeparator, [&](std::string_view line) {
        const auto at = static_cast<std::uint32_t>(line.data() - text.data());
        if (max_lines > 0 && wrap->lines.size() - start == max_lines) {
          ScrollableListLine& last = wrap->lines.back();
          last.length = static_cast<std::uint32_t>(text.size()) - last.at;
          return false;
        }
        wrap->lines.push_back(ScrollableListLine{.item = static_cast<std::uint32_t>(i),
                                                 .at = at,
                                                 .length = static_cast<std::uint32_t>(line.size()),
                                                 .secondary = secondary});
        return true;
      });
    };
    add(row.primary, false, row.max_lines);
    if (wrap->lines.size() == first) {
      wrap->lines.push_back(ScrollableListLine{.item = static_cast<std::uint32_t>(i)});
    }
    if (!row.trailing) {
      add(row.secondary, true, 0);
    }
  }
  wrap->item_first_line.push_back(static_cast<std::uint32_t>(wrap->lines.size()));
  return wrap;
}

namespace {

std::uint64_t PrepareEmptyStateRow(PreparedFrameState::SidebarListRowPaint& painted, const SidebarListRow& item,
                                   const render::TextRenderer& text_renderer,
                                   const std::function<bool(const SDL_FRect&)>& pointer_over, std::uint64_t key) {
  if (item.empty_offer.has_value()) {
    painted.empty_action = EmptyStateAction{.action = item.empty_offer->action,
                                            .label = item.empty_offer->label,
                                            .label_width = text_renderer.MeasureWidth(item.empty_offer->label)};
  }
  const float right_edge = painted.rect.x + painted.rect.w - kRowTextRightPadding;
  const EmptyStateRowLayout& layout = painted.empty_layout.emplace(LayOutEmptyStateRow(
      MakeRect(painted.label_x, painted.rect.y, std::max(0.0f, right_edge - painted.label_x), painted.rect.h),
      EmptyStateRow{item.primary, text_renderer.MeasureWidth(item.primary), painted.empty_action,
                    text_renderer.LineHeight()}));
  painted.empty_action_hovered = layout.action.has_value() && pointer_over && pointer_over(*layout.action);
  PaintFingerprint fingerprint;
  fingerprint.Add(key).Add(layout.sentence).Add(painted.empty_action_hovered);
  if (painted.empty_action.has_value() && layout.action.has_value()) {
    fingerprint.Add(*layout.action).Add(painted.empty_action->label);
  }
  return fingerprint.value();
}

}

SDL_FRect SidebarPlaceholderBox(const SDL_FRect& sidebar, const ScrollableListLayout& list) {
  const float top = list.row_y + 4.0f;
  return MakeRect(sidebar.x + kSidebarInset, top, sidebar.w - kSidebarInset * 2.0f,
                  std::max(0.0f, list.list_rect.y + list.list_rect.h - top));
}

void PrepareSidebarListPaint(PreparedFrameState::SidebarListPaint& list, std::vector<DerivedDamage::Unit>& units,
                             const SidebarListInputs& inputs) {
  list.visible = false;
  list.rows.clear();
  list.lines.clear();
  list.text.clear();
  list.empty.shown = false;
  list.scrollbar.reset();
  list.field.reset();
  if (inputs.visible) {
    list.visible = true;
    const render::Theme& theme = *inputs.theme;
    std::uint64_t style = util::MixHash(0x5157u, inputs.text_renderer->MetricsGeneration());
    for (const SDL_Color color : {theme.row_highlight, theme.surface_background, theme.text_primary,
                                  theme.text_secondary, theme.text_muted, theme.diff_deleted, theme.accent,
                                  theme.diff_added, theme.diagnostic_warning, theme.diagnostic_error,
                                  theme.text_disabled, theme.border}) {
      style = util::MixHash(style, RowKeyColorBits(color));
    }
    const ScrollableListLayout& layout = inputs.list;
    const int scroll_row = layout.scroll_row;
    const auto [first_item, end_item] = ScrollableListVisibleItems(layout, inputs.row_count);
    std::size_t bytes = 0;
    for (std::size_t index = first_item; index < end_item; ++index) {
      const SidebarListRow item = inputs.row_at(index);
      bytes += item.primary.size() + item.secondary.size() + item.kind_letter.size();
    }
    list.text.reserve(bytes + (inputs.field.has_value() ? inputs.field->text.size() : 0));
    std::uint64_t field_key = 1u;
    if (inputs.field.has_value()) {
      const SidebarListFieldInputs& field = *inputs.field;
      list.field = PreparedFrameState::SidebarListFieldPaint{.rect = field.rect,
                                                             .text_at = list.text.size(),
                                                             .text_length = field.text.size(),
                                                             .placeholder = field.placeholder,
                                                             .focused = field.focused};
      list.text.append(field.text);
      field_key = util::MixHash(util::MixHash(MixRowKeyText(MixRowKeyRect(style, field.rect), field.text),
                                      (field.placeholder ? 1u : 0u) | (field.focused ? 2u : 0u)),
                            field.caret_key);
    }
    units.push_back(DerivedDamage::Unit{
        .rect = list.field.has_value() ? render::SnapToDevicePixelsF(inputs.renderer, list.field->rect) : SDL_FRect{},
        .fingerprint = field_key});
    PrepareEmptyState(list.empty,
                      inputs.empty_sentence.empty() ? SDL_FRect{} : SidebarPlaceholderBox(inputs.sidebar, layout),
                      inputs.empty_sentence, inputs.empty_offer, *inputs.text_renderer, inputs.pointer_over);
    units.push_back(DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, list.empty.layout.row),
                                        .fingerprint = EmptyStateFingerprint(list.empty, style)});
    if (const auto geometry = MakeVerticalScrollbarGeometry(
            layout.list_rect, static_cast<float>(ScrollableListUnitCount(layout, inputs.row_count)), layout.visible_units,
            static_cast<float>(scroll_row));
        geometry.has_value()) {
      list.scrollbar = PanelScrollbarPaint{
          .track = geometry->track, .thumb = geometry->thumb, .active = inputs.scrollbar_active};
    }
    units.push_back(DerivedDamage::Unit{
        .rect = list.scrollbar.has_value() ? render::SnapToDevicePixelsF(inputs.renderer, list.scrollbar->track)
                                           : SDL_FRect{},
        .fingerprint = list.scrollbar.has_value() ? util::MixHash(MixRowKeyRect(MixRowKeyRect(style, list.scrollbar->track),
                                                                            list.scrollbar->thumb),
                                                              list.scrollbar->active ? 3u : 2u)
                                                  : 1u});
    for (std::size_t index = first_item; index < end_item; ++index) {
      const SidebarListRow item = inputs.row_at(index);
      PreparedFrameState::SidebarListRowPaint& painted = list.rows.emplace_back();
      painted.rect = ScrollableListItemRect(layout, index);
      painted.selected = index == inputs.selected_index;
      painted.emphasized = painted.selected || inputs.pointer_over(painted.rect);
      painted.label_x = painted.rect.x + SidebarListRowLabelOffset(item);
      if (HasMarkSlot(item)) {
        painted.tree_x =
            painted.rect.x + SidebarRowMarkOffset(static_cast<float>(item.depth) * kWorkspaceSidebarTreeIndentWidth);
        painted.chevron = item.collapsible;
        painted.collapsed = item.collapsed;
      }
      painted.primary_at = list.text.size();
      list.text.append(item.primary);
      painted.primary_length = item.primary.size();
      if (layout.wrap == nullptr || item.trailing) {
        painted.secondary_at = list.text.size();
        list.text.append(item.secondary);
        painted.secondary_length = item.secondary.size();
      }
      std::uint64_t key = MixRowKeyRect(style, painted.rect);
      key = MixRowKeyText(MixRowKeyText(key, item.primary), item.secondary);
      if (layout.wrap != nullptr) {
        const auto& starts = layout.wrap->item_first_line;
        const std::size_t first_line = std::max<std::size_t>(starts[index], static_cast<std::size_t>(scroll_row));
        const std::size_t end_line =
            std::min<std::size_t>(starts[index + 1], static_cast<std::size_t>(scroll_row + layout.visible_rows));
        painted.first_line = list.lines.size();
        for (std::size_t line = first_line; line < end_line; ++line) {
          const ScrollableListLine& wrapped = layout.wrap->lines[line];
          const std::string_view source = wrapped.secondary ? item.secondary : item.primary;
          const std::string_view text = source.substr(std::min<std::size_t>(wrapped.at, source.size()), wrapped.length);
          const PreparedFrameState::SidebarListLinePaint& painted_line =
              list.lines.emplace_back(PreparedFrameState::SidebarListLinePaint{
                  .slot = ScrollableListRowRect(layout, static_cast<int>(line) - scroll_row),
                  .at = list.text.size(),
                  .length = text.size(),
                  .secondary = wrapped.secondary,
                  .leads = line == starts[index]});
          list.text.append(text);
          key = util::MixHash(MixRowKeyText(MixRowKeyRect(key, painted_line.slot), text),
                          (painted_line.secondary ? 1u : 0u) | (painted_line.leads ? 2u : 0u));
        }
        painted.line_count = list.lines.size() - painted.first_line;
      }
      key = util::MixHash(key, RowKeyFloatBits(painted.label_x) << 32 | RowKeyFloatBits(painted.tree_x));
      if (item.empty_state) {
        key = PrepareEmptyStateRow(painted, item, *inputs.text_renderer, inputs.pointer_over, key);
      }
      painted.status = item.status;
      painted.dimmed = item.dimmed;
      painted.remote_state = item.remote_state;
      painted.trailing = item.trailing;
      painted.label_first = item.label_first;
      painted.meter = item.meter;
      painted.glyph = item.glyph;
      key = util::MixHash(key, static_cast<std::uint64_t>(painted.glyph));
      painted.kind_at = list.text.size();
      list.text.append(item.kind_letter);
      painted.kind_length = item.kind_letter.size();
      key = MixRowKeyText(key, item.kind_letter);
      key = util::MixHash(key, (painted.selected ? 1u : 0u) | (painted.emphasized ? 2u : 0u) |
                               (painted.chevron ? 4u : 0u) | (painted.collapsed ? 8u : 0u) |
                               (painted.dimmed ? 16u : 0u) | (painted.trailing ? 32u : 0u) |
                               (painted.label_first ? 64u : 0u) |
                               (static_cast<std::uint64_t>(painted.status) << 8) |
                               (painted.remote_state.has_value()
                                    ? (1u + static_cast<std::uint64_t>(*painted.remote_state)) << 16
                                    : 0u) |
                               (painted.meter.has_value()
                                    ? (1u + static_cast<std::uint64_t>(painted.meter->level)) << 24 |
                                          static_cast<std::uint64_t>(painted.meter->permille) << 32
                                    : 0u));
      units.push_back(
          DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, painted.rect), .fingerprint = key});
    }
  }
}

void PrepareSidebarListFrame(PreparedFrameState& frame, const SidebarListInputs& inputs) {
  PrepareSidebarListPaint(frame.sidebar_list, frame.derived_damage.Begin(DerivedSurface::SidebarList), inputs);
  frame.derived_damage.Commit(DerivedSurface::SidebarList, inputs.damage);
}

void PaintSidebarList(SDL_Renderer* renderer, const PreparedFrameState& frame, const render::Theme& theme,
                      const render::TextRenderer& text_renderer) {
  PaintSidebarListRows(renderer, frame.sidebar_list, theme, text_renderer);
}

std::optional<ActionId> SidebarEmptyStateActionAt(const PreparedFrameState& frame, SDL_FPoint point) {
  if (frame.sidebar_list.visible) {
    if (const auto action = EmptyStateActionAt(frame.sidebar_list.empty, point)) {
      return action;
    }
  }
  if (frame.search_sidebar.visible) {
    if (const auto action = EmptyStateActionAt(frame.search_sidebar.empty, point)) {
      return action;
    }
  }
  if (frame.git_panel.visible) {
    for (const GitPanelRowPaint& row : frame.git_panel.rows) {
      if (row.kind != GitSidebarLine::Kind::Empty) {
        continue;
      }
      if (const auto action =
              EmptyStateActionAt(row.empty_layout, EmptyStateRow{row.label, row.label_width, row.empty_action}, point)) {
        return action;
      }
    }
  }
  return std::nullopt;
}

void PaintSidebarListRows(SDL_Renderer* renderer, const PreparedFrameState::SidebarListPaint& list,
                          const render::Theme& theme, const render::TextRenderer& text_renderer) {
  if (!list.visible) {
    return;
  }
  const std::string_view text(list.text);
  if (list.field.has_value()) {
    const PreparedFrameState::SidebarListFieldPaint& field = *list.field;
    const render::PaintElement element(renderer, field.rect, "sidebar-list-field");
    DrawTextFieldFrame(renderer, theme, field.rect, field.focused);
    DrawSingleLineTextTail(text_renderer, renderer, field.rect.x + ui::kGapM,
                           field.rect.y + std::floor(std::max(0.0f, field.rect.h - text_renderer.LineHeight()) * 0.5f),
                           field.rect.w - 2.0f * ui::kGapM, field.placeholder ? theme.text_disabled : theme.text_primary,
                           text.substr(field.text_at, field.text_length));
  }
  for (const PreparedFrameState::SidebarListRowPaint& row : list.rows) {
    const render::PaintElement element(renderer, row.rect, "sidebar-list-row");
    const SDL_Color background = row.emphasized ? theme.row_highlight : theme.surface_background;
    DrawSelectableRowBackground(renderer, theme, row.rect, theme.surface_background, row.emphasized, row.selected);
    if (row.empty_layout.has_value()) {
      PaintEmptyStateRow(renderer, theme, text_renderer, *row.empty_layout,
                         EmptyStateRow{text.substr(row.primary_at, row.primary_length), row.empty_layout->sentence.w,
                                       row.empty_action},
                         row.empty_action_hovered, background);
      continue;
    }
    const auto draw_marks = [&](const SDL_FRect& lead) {
      if (row.chevron) {
        DrawChevron(renderer, row.tree_x, lead.y + lead.h * 0.5f, !row.collapsed, theme.text_muted);
      } else if (row.glyph != SidebarRowGlyph::None) {
        DrawSidebarRowGlyph(renderer, theme, lead, row.tree_x, row.glyph);
      } else if (row.kind_length > 0) {
        const std::string_view letter = text.substr(row.kind_at, row.kind_length);
        text_renderer.DrawStringOn(
            renderer,
            std::floor(row.tree_x + (kWorkspaceSidebarTreeChevronSlotWidth - text_renderer.MeasureWidth(letter)) * 0.5f),
            lead.y + std::floor(std::max(0.0f, lead.h - text_renderer.LineHeight()) * 0.5f), theme.text_muted,
            background, letter);
      } else if (const std::optional<SDL_Color> color = SidebarRowStatusColor(theme, row.status); color.has_value()) {
        DrawSidebarRowStatusMark(renderer, lead, row.tree_x, row.dimmed ? theme.text_disabled : *color,
                       row.status == SidebarRowStatus::Idle || row.dimmed);
      }
      if (constexpr int kCorner = 6; row.remote_state.has_value() && lead.h >= kCorner && lead.w >= kCorner) {
        DrawRemoteCorner(renderer, lead.x, lead.y, kCorner, editor::WelcomeStageColor(theme, *row.remote_state));
      }
    };
    const float right_edge = row.rect.x + row.rect.w - kRowTextRightPadding;
    const SDL_Color primary_color = row.dimmed       ? theme.text_muted
                                    : row.emphasized ? theme.text_primary
                                                     : theme.text_secondary;
    const SDL_Color secondary_color = row.dimmed || !row.emphasized ? theme.text_muted : theme.text_secondary;
    if (row.line_count > 0) {
      const std::string_view trailing = text.substr(row.secondary_at, row.secondary_length);
      const float full_width = std::max(0.0f, right_edge - row.label_x);
      const TrailingFit fit = FitWrappedTrailing(text.substr(row.primary_at, row.primary_length), trailing,
                                                 row.trailing, row.label_first, full_width, text_renderer);
      const float text_width = std::max(0.0f, full_width - fit.reserve);
      for (std::size_t i = row.first_line; i < row.first_line + row.line_count; ++i) {
        const PreparedFrameState::SidebarListLinePaint& line = list.lines[i];
        const float y = line.slot.y + std::floor(std::max(0.0f, line.slot.h - text_renderer.LineHeight()) * 0.5f);
        if (line.leads) {
          draw_marks(line.slot);
          if (row.trailing && !trailing.empty()) {
            const std::string_view fitted = text_renderer.TruncateToWidthEphemeralView(trailing, fit.room);
            text_renderer.DrawStringOn(renderer, right_edge - text_renderer.MeasureWidth(fitted), y, secondary_color,
                                       background, fitted);
          }
        }
        text_renderer.DrawStringOn(renderer, row.label_x, y, line.secondary ? secondary_color : primary_color,
                                   background,
                                   text_renderer.TruncateToWidthEphemeralView(text.substr(line.at, line.length),
                                                                              text_width));
      }
      continue;
    }
    draw_marks(row.rect);
    const std::string_view primary = text.substr(row.primary_at, row.primary_length);
    const std::string_view secondary = text.substr(row.secondary_at, row.secondary_length);
    if (!row.trailing) {
      DrawPrimarySecondaryRowText(text_renderer, renderer, row.rect, row.label_x, right_edge, primary_color,
                                  secondary_color, background, primary, secondary, kPrimaryShareBesideSecondary);
      continue;
    }
    const RowTextGap gap = DrawTrailingRowText(text_renderer, renderer, row.rect, row.label_x, right_edge,
                                               primary_color, secondary_color, background, primary, secondary,
                                               row.label_first);
    constexpr float kMeterMargin = ui::kGapM;
    constexpr float kMeterMinWidth = 24.0f;
    constexpr float kMeterHeight = 6.0f;
    if (const float width = gap.right - gap.left - kMeterMargin * 2.0f;
        row.meter.has_value() && width >= kMeterMinWidth && row.rect.h >= kMeterHeight) {
      DrawMeterBar(renderer,
                   MakeRect(std::floor(gap.left + kMeterMargin), std::floor(row.rect.y + (row.rect.h - kMeterHeight) * 0.5f),
                            std::floor(width), kMeterHeight),
                   static_cast<float>(row.meter->permille) / 1000.0f, MeterTrackColor(theme, background),
                   MeterFillColor(theme, row.meter->level));
    }
  }
  PaintPreparedEmptyState(renderer, theme, text_renderer, list.empty, theme.surface_background);
  if (list.scrollbar.has_value()) {
    const render::PaintElement element(renderer, list.scrollbar->track, "sidebar-list-scrollbar");
    DrawScrollbar(renderer, theme, list.scrollbar->track, list.scrollbar->thumb, list.scrollbar->active);
  }
}

std::optional<CutRowLabel> CutSidebarListRowLabel(const PreparedFrameState::SidebarListPaint& list, SDL_FPoint point,
                                                  const render::TextRenderer& text_renderer) {
  if (!list.visible) {
    return std::nullopt;
  }
  const auto row = std::ranges::find_if(list.rows, [point](const PreparedFrameState::SidebarListRowPaint& candidate) {
    return SDL_PointInRectFloat(&point, &candidate.rect);
  });
  if (row == list.rows.end() || row->empty_layout.has_value() || row->primary_length == 0) {
    return std::nullopt;
  }
  const std::string_view text = list.text;
  const std::string_view primary = text.substr(row->primary_at, row->primary_length);
  const std::string_view secondary = text.substr(row->secondary_at, row->secondary_length);
  const float right_edge = row->rect.x + row->rect.w - kRowTextRightPadding;
  bool cut = false;
  if (row->line_count > 0) {
    const float full_width = std::max(0.0f, right_edge - row->label_x);
    const TrailingFit fit =
        FitWrappedTrailing(primary, secondary, row->trailing, row->label_first, full_width, text_renderer);
    const float text_width = std::max(0.0f, full_width - fit.reserve);
    cut = row->trailing && text_renderer.MeasureWidth(secondary) > fit.room;
    for (std::size_t i = row->first_line; i < row->first_line + row->line_count && !cut; ++i) {
      const PreparedFrameState::SidebarListLinePaint& line = list.lines[i];
      cut = !line.secondary && text_renderer.MeasureWidth(text.substr(line.at, line.length)) > text_width;
    }
  } else if (row->trailing) {
    const float room =
        TrailingRowTextRoom(text_renderer, row->label_x, right_edge, primary, secondary, row->label_first);
    cut = text_renderer.MeasureWidth(primary) >
              TrailingRowTextPrimaryWidth(text_renderer, row->label_x, right_edge, secondary, room) ||
          text_renderer.MeasureWidth(secondary) > room;
  } else {
    const float width = PrimaryRowTextWidth(row->label_x, right_edge, !secondary.empty(), kPrimaryShareBesideSecondary);
    const float primary_width = text_renderer.MeasureWidth(primary);
    cut = primary_width > width || SecondaryRowTextCut(text_renderer, row->label_x, right_edge,
                                                       std::min(primary_width, width), secondary, false);
  }
  return cut ? std::optional<CutRowLabel>(CutRowLabel{.label = primary, .detail = secondary, .row = row->rect})
             : std::nullopt;
}

}
