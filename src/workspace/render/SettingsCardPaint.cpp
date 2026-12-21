#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>

#include "render/DevicePixelSnap.h"
#include "workspace/render/EditorRowUnits.h"
#include "workspace/render/SettingsCardPaint.h"

namespace microide::workspace {

using namespace detail;

namespace {

class Key {
 public:
  explicit Key(std::uint64_t seed) : hash_(seed) {}
  Key& Add(std::uint64_t value) {
    hash_ = util::MixHash(hash_, value);
    return *this;
  }
  Key& Add(bool value) { return Add(std::uint64_t{value ? 1u : 2u}); }
  Key& Add(int value) { return Add(static_cast<std::uint64_t>(static_cast<std::int64_t>(value))); }
  Key& Add(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return Add(std::uint64_t{bits});
  }
  Key& Add(std::string_view text) {
    hash_ = MixRowKeyBytes(hash_, text.data(), text.size());
    return *this;
  }
  Key& Add(const SDL_FRect& rect) { return Add(rect.x).Add(rect.y).Add(rect.w).Add(rect.h); }
  Key& Add(SDL_Color color) {
    return Add((static_cast<std::uint64_t>(color.r) << 24) | (static_cast<std::uint64_t>(color.g) << 16) |
               (static_cast<std::uint64_t>(color.b) << 8) | color.a);
  }
  Key& Add(const std::optional<ScrollbarGeometry>& bar, bool active) {
    Add(bar.has_value());
    if (bar.has_value()) {
      Add(bar->track).Add(bar->thumb).Add(active);
    }
    return *this;
  }
  std::uint64_t value() const { return hash_; }

 private:
  std::uint64_t hash_;
};

constexpr std::uint64_t kCardSeed = 0x73657474696e6773ull;

PreparedFrameState::SettingsControlPart ControlPartUnder(const SettingsControlViewModel& control,
                                                         const SettingsCardInputs& inputs) {
  using Part = PreparedFrameState::SettingsControlPart;
  switch (control.kind) {
    case SettingsControlKind::Stepper:
      return inputs.pointer_over(control.dec_rect)   ? Part::Decrease
             : inputs.pointer_over(control.inc_rect) ? Part::Increase
                                                     : Part::None;
    case SettingsControlKind::Choice:
      return inputs.pointer_over(control.value_rect) ? Part::Choice : Part::None;
    case SettingsControlKind::None:
    case SettingsControlKind::Checkbox:
    case SettingsControlKind::TextEdit:
      return Part::None;
  }
  return Part::None;
}

std::uint64_t RowKey(const SettingsRowViewModel& row, std::uint64_t style, bool hovered, bool pane_focused) {
  const SettingsControlViewModel& control = row.control;
  Key key(style);
  key.Add(row.row_rect)
      .Add(row.selected)
      .Add(hovered)
      .Add(row.selected && pane_focused)
      .Add(row.label)
      .Add(row.description)
      .Add(row.label_right)
      .Add(row.group_subheader)
      .Add(row.modified)
      .Add(row.dot_rect)
      .Add(row.reset_rect)
      .Add(static_cast<int>(control.kind))
      .Add(control.checkbox_on)
      .Add(control.display_value)
      .Add(control.editing)
      .Add(std::string_view(control.shown_value))
      .Add(control.value_is_placeholder)
      .Add(control.caret_offset_x)
      .Add(control.checkbox_rect)
      .Add(control.dec_rect)
      .Add(control.inc_rect)
      .Add(control.value_rect);
  return key.value();
}

void AddEditorState(Key& key, const editor::SingleLineEditor& editor) {
  key.Add(std::string_view(editor.text()))
      .Add(static_cast<std::uint64_t>(editor.caret()))
      .Add(editor.selection_anchor().has_value())
      .Add(static_cast<std::uint64_t>(editor.selection_anchor().value_or(0)));
}

}

std::uint64_t SettingsViewModelKey(const SettingsViewService& service, const std::optional<SDL_FRect>& placement,
                                   std::uint64_t metrics_generation) {
  Key key(kCardSeed);
  AddEditorState(key, service.QueryEditor());
  AddEditorState(key, service.ValueEditor());
  return key
      .Add(service.Generation())
      .Add(placement.has_value())
      .Add(placement.value_or(SDL_FRect{}))
      .Add(metrics_generation)
      .value();
}

void PrepareSettingsCardFrame(PreparedFrameState& frame, SettingsCardInputs inputs) {
  PreparedFrameState::SettingsCardPaint& card = frame.settings_card;
  card.hovered_category = -1;
  card.hovered_row = -1;
  card.pointer_row = -1;
  card.pointer_part = PreparedFrameState::SettingsControlPart::None;
  card.open_choice_row = -1;
  card.hovered_scope = -1;
  card.modified_only_hovered = false;
  card.scrollbar_active = inputs.scrollbar_dragged;
  card.category_scrollbar_active = inputs.category_scrollbar_dragged;
  card.picker_scrollbar_active = inputs.picker_scrollbar_dragged;
  const SettingsOverlayViewModel& vm = card.vm;
  std::vector<DerivedDamage::Unit>& units = frame.derived_damage.Begin(DerivedSurface::SettingsCard);
  if (vm.visible) {
    const render::Theme& theme = *inputs.theme;
    const render::TextRenderer& text = *inputs.text_renderer;
    const std::uint64_t style = Key(kCardSeed)
                                    .Add(theme.surface_background)
                                    .Add(theme.chrome_background)
                                    .Add(theme.editor_background)
                                    .Add(theme.border)
                                    .Add(theme.accent)
                                    .Add(theme.text_primary)
                                    .Add(theme.text_secondary)
                                    .Add(theme.text_muted)
                                    .Add(theme.text_disabled)
                                    .Add(theme.selection_strong)
                                    .Add(theme.row_highlight)
                                    .Add(static_cast<std::uint64_t>(text.MetricsGeneration()))
                                    .value();
    const auto unit = [&](const SDL_FRect& rect, std::uint64_t fingerprint) {
      units.push_back(
          DerivedDamage::Unit{.rect = render::SnapToDevicePixelsF(inputs.renderer, rect), .fingerprint = fingerprint});
    };
    const bool settings = vm.empty_label.empty();

    {
      Key key(style);
      key.Add(vm.rect)
          .Add(vm.filter_rect)
          .Add(static_cast<int>(vm.focused_pane))
          .Add(vm.query_empty)
          .Add(vm.query_empty ? vm.filter_placeholder : vm.query_display())
          .Add(vm.query_caret_x)
          .Add(vm.footer_rect)
          .Add(std::string_view(vm.footer_summary))
          .Add(vm.footer_hint)
          .Add(vm.empty_label)
          .Add(vm.left_pane_rect)
          .Add(vm.right_pane_rect)
          .Add(vm.section_header_rect)
          .Add(vm.section_title)
          .Add(vm.section_subtitle)
          .Add(vm.scrollbar, card.scrollbar_active)
          .Add(vm.category_scrollbar, card.category_scrollbar_active);
      unit(vm.rect, key.value());
    }

    for (std::size_t index = 0; index < vm.scope_segments.size(); ++index) {
      const SettingsScopeSegmentViewModel& segment = vm.scope_segments[index];
      const bool hovered = !segment.chosen && inputs.pointer_over(segment.rect);
      if (hovered) {
        card.hovered_scope = static_cast<int>(index);
      }
      unit(segment.rect, Key(style).Add(segment.rect).Add(segment.label).Add(segment.chosen).Add(hovered).value());
    }
    card.modified_only_hovered = inputs.pointer_over(vm.modified_only_rect);
    unit(vm.modified_only_rect,
         Key(style).Add(vm.modified_only_rect).Add(vm.modified_only).Add(card.modified_only_hovered).value());

    if (settings && vm.value_picker.visible) {
      const SettingsPickerViewModel& picker = vm.value_picker;
      Key key(style);
      key.Add(picker.rect).Add(picker.scrollbar, card.picker_scrollbar_active);
      for (const SettingsPickerItemViewModel& item : picker.items) {
        key.Add(item.rect).Add(item.text).Add(item.highlighted).Add(item.is_choose_file);
      }
      unit(picker.rect, key.value());
    } else {
      unit(SDL_FRect{}, 0);
    }

    if (settings) {
      const bool rail_focused = vm.focused_pane == SettingsPane::Categories;
      for (std::size_t index = 0; index < vm.categories.size(); ++index) {
        const SettingsCategoryViewModel& category = vm.categories[index];
        if (!SettingsRowShownIn(vm.left_pane_rect, category.rect)) {
          continue;
        }
        const bool hovered = !category.selected && inputs.pointer_over(category.rect);
        if (hovered) {
          card.hovered_category = static_cast<int>(index);
        }
        unit(category.rect, Key(style)
                                .Add(category.rect)
                                .Add(category.label)
                                .Add(std::string_view(category.count_text))
                                .Add(category.selected)
                                .Add(hovered)
                                .Add(category.selected && rail_focused)
                                .value());
      }
      const bool values_focused = vm.focused_pane == SettingsPane::Values;
      const float line_height = text.LineHeight();
      for (std::size_t index = 0; index < vm.rows.size(); ++index) {
        const SettingsRowViewModel& row = vm.rows[index];
        if (!SettingsRowShownIn(vm.right_pane_rect, row.row_rect)) {
          continue;
        }
        const bool hovered = !row.selected && inputs.pointer_over(row.row_rect);
        if (hovered) {
          card.hovered_row = static_cast<int>(index);
        }
        PreparedFrameState::SettingsControlPart part = ControlPartUnder(row.control, inputs);
        if (part != PreparedFrameState::SettingsControlPart::None) {
          card.pointer_row = static_cast<int>(index);
          card.pointer_part = part;
        } else if (row.control.kind == SettingsControlKind::Choice && !inputs.open_choice.empty() &&
                   row.id == inputs.open_choice) {
          card.open_choice_row = static_cast<int>(index);
          part = PreparedFrameState::SettingsControlPart::Choice;
        }
        SDL_FRect rect = row.row_rect;
        if (!row.group_subheader.empty()) {
          rect.y -= line_height;
          rect.h += line_height;
        }
        SDL_FRect shown{};
        if (!SDL_GetRectIntersectionFloat(&rect, &vm.right_pane_rect, &shown)) {
          continue;
        }
        unit(shown, Key(RowKey(row, style, hovered, values_focused)).Add(static_cast<int>(part)).value());
      }
    }
  }
  frame.derived_damage.Commit(DerivedSurface::SettingsCard, inputs.damage);
}

std::optional<CutRowLabel> CutSettingsRowText(const PreparedFrameState::SettingsCardPaint& card,
                                              const SettingsViewService& service, SDL_FPoint point,
                                              const render::TextRenderer& text_renderer) {
  if (!card.vm_built || !card.vm.visible || card.vm_service_generation != service.Generation() ||
      !SDL_PointInRectFloat(&point, &card.vm.right_pane_rect) ||
      (card.vm.value_picker.visible && SDL_PointInRectFloat(&point, &card.vm.value_picker.rect))) {
    return std::nullopt;
  }
  const auto row = std::ranges::find_if(card.vm.rows, [&](const SettingsRowViewModel& candidate) {
    return SettingsRowShownIn(card.vm.right_pane_rect, candidate.row_rect) &&
           SDL_PointInRectFloat(&point, &candidate.row_rect);
  });
  if (row == card.vm.rows.end()) {
    return std::nullopt;
  }
  const SettingsOverlayRow* setting = service.RowAtVisibleIndex(service.SelectedCategory(), row->row_in_category);
  if (setting == nullptr) {
    return std::nullopt;
  }
  const float width = SettingsRowTextWidth(*row);
  if (text_renderer.MeasureWidth(setting->label) <= width && text_renderer.MeasureWidth(setting->description) <= width) {
    return std::nullopt;
  }
  return CutRowLabel{.label = setting->label, .detail = setting->description, .row = row->row_rect};
}

}
