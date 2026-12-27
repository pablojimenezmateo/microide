#include "workspace/render/RenderViewModelBuilder.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "render/TextRenderer.h"
#include "util/StringUtil.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/ChoiceGeometry.h"
#include "workspace/render/SingleLineViewMetrics.h"

namespace microide::workspace {

namespace {

constexpr float kSettingsPad = ui::kGapL;
constexpr float kSettingsFilterH = 26.0f;
constexpr float kSettingsCatRowH = 28.0f;
constexpr float kSettingsRowPadTop = 6.0f;
constexpr float kSettingsRowPadBottom = ui::kGapM;
constexpr float kSettingsScrollbarMargin = ui::kGapL + ui::kGapS;
constexpr float kSettingsFooterH = 24.0f;
constexpr float kSettingsValueSlotW = 100.0f;
constexpr float kSettingsSegW = 132.0f;
constexpr float kSettingsTextEditW = 180.0f;
constexpr float kSettingsCheckBox = 18.0f;
constexpr float kSettingsControlGap = ui::kGapM;
constexpr float kSettingsMinLabelW = 48.0f;

std::string_view SettingsSectionSubtitle(std::string_view category) {
  if (category == "Editor") return "Text editing, indentation, saving, and fonts";
  if (category == "Appearance") return "Theme, interface scale, layout, and chrome";
  if (category == "Terminal") return "Integrated terminal shell and appearance";
  if (category == "Diagnostics") return "How problems are surfaced";
  if (category == "LSP") return "Language server features and capabilities";
  if (category == "Debugger") return "Debug adapter integration";
  if (category == "Plugins") return "Installed plugins and their toggles";
  if (category == "Control") return "External control channel for automation";
  if (category == "Workspace") return "Project files, sessions, and tabs";
  if (category == "Sidebar") return "Sidebar appearance";
  if (category == "General") return "Miscellaneous settings";
  return {};
}

std::string_view SettingsSubsectionLabel(std::string_view group) {
  const std::size_t arrow = group.find(" → ");
  if (arrow == std::string_view::npos) {
    return {};
  }
  return group.substr(arrow + std::string_view(" → ").size());
}

class SettingsControlPlacer {
 public:
  SettingsControlPlacer(float band_top, float band_h, float content_left, float content_right)
      : line_top_(band_top),
        band_h_(band_h),
        content_left_(content_left),
        content_right_(content_right),
        cursor_(content_right),
        leftmost_(content_right) {}

  SDL_FRect Place(float width, float height) {
    const float w = std::min(width, std::max(0.0f, content_right_ - content_left_));
    wrapped_ = wrapped_ || w < width;
    if (cursor_ - w < content_left_ && cursor_ < content_right_) {
      line_top_ += band_h_ + kSettingsControlGap;
      cursor_ = content_right_;
      wrapped_ = true;
    }
    const float x = cursor_ - w;
    cursor_ = x - kSettingsControlGap;
    leftmost_ = std::min(leftmost_, x);
    return MakeRect(x, line_top_ + (band_h_ - height) * 0.5f, w, height);
  }

  bool fits_one_band() const { return !wrapped_; }
  float leftmost() const { return leftmost_; }
  float bottom() const { return line_top_ + band_h_; }

 private:
  float line_top_;
  float band_h_;
  float content_left_;
  float content_right_;
  float cursor_;
  float leftmost_;
  bool wrapped_ = false;
};

SettingsControlPlacer LayoutSettingsRowControls(SettingsRowViewModel& rvm, const SettingsOverlayRow& row,
                                                SettingsControlPlacer placer, const SettingsViewService& service,
                                                const render::TextRenderer& text_renderer) {
  rvm.reset_rect = {};
  SettingsControlViewModel& control = rvm.control;
  control = {};
  control.kind = row.control_kind;
  control.display_value = row.value_display;
  switch (row.control_kind) {
    case SettingsControlKind::Checkbox: {
      control.checkbox_rect = placer.Place(kSettingsCheckBox, kSettingsCheckBox);
      control.checkbox_on = !util::IsFalseyToken(row.value);
      break;
    }
    case SettingsControlKind::Choice: {
      control.value_rect =
          placer.Place(ChoiceWidth(text_renderer, row.value_display, kSettingsSegW), ui::kControlHeight);
      break;
    }
    case SettingsControlKind::TextEdit: {
      control.value_rect = placer.Place(kSettingsTextEditW, ui::kControlHeight);
      if (service.EditingValue() && service.EditingRowId() == row.id) {
        control.editing = true;
        control.display_value = service.ValueEditor().text();
      }
      break;
    }
    case SettingsControlKind::Stepper: {
      const SDL_FRect strip = placer.Place(2.0f * ui::kGlyphButtonWidth + kSettingsValueSlotW, ui::kGlyphButtonHeight);
      const float button_w = std::min(ui::kGlyphButtonWidth, strip.w * 0.5f);
      control.dec_rect = MakeRect(strip.x, strip.y, button_w, strip.h);
      control.inc_rect = MakeRect(strip.x + strip.w - button_w, strip.y, button_w, strip.h);
      control.value_rect = MakeRect(strip.x + button_w, strip.y, strip.w - 2.0f * button_w, strip.h);
      break;
    }
    case SettingsControlKind::None:
      break;
  }

  if (control.kind == SettingsControlKind::Choice || control.kind == SettingsControlKind::Stepper ||
      control.kind == SettingsControlKind::TextEdit) {
    control.value_is_placeholder =
        control.kind == SettingsControlKind::TextEdit && control.display_value.empty() && !control.editing;
    const float room = control.kind == SettingsControlKind::Choice ? ChoiceLabelRoom(control.value_rect.w)
                                                                   : control.value_rect.w - 2.0f * ui::kGapM;
    control.shown_value =
        control.editing
            ? ComputeSingleLineViewMetrics(text_renderer, service.ValueEditor(), "", std::max(1.0f, room)).displayed_text
            : text_renderer.TruncateToWidth(
                  control.value_is_placeholder ? std::string_view("(default)") : control.display_value, room);
  }

  if (row.modified) {
    rvm.reset_rect = placer.Place(ui::kGlyphButtonWidth, ui::kGlyphButtonHeight);
  }
  return placer;
}

class SettingsPageLayout {
 public:
  SettingsPageLayout(SettingsOverlayViewModel& vm, const SettingsViewService& service,
                     const render::TextRenderer& text_renderer)
      : vm_(vm), service_(service), text_(text_renderer), line_height_(text_renderer.LineHeight()) {}

  void Build() {
    LayoutBands();
    LayoutScopeSegments();
    LayoutModifiedOnlyToggle();
    FillQuery();
    LayoutPanes();
    LayoutCategories();
    LayoutRows();
    ScrollRows();
    LayoutFontPicker();
  }

 private:
  void LayoutBands() {
    const float view_bottom = vm_.rect.y + vm_.rect.h;
    const SDL_FRect filter = MakeRect(vm_.rect.x + kSettingsPad, vm_.rect.y + ui::kGapM,
                                      vm_.rect.w - 2.0f * kSettingsPad, kSettingsFilterH);
    const SDL_FRect footer = MakeRect(vm_.rect.x + 1.0f, view_bottom - kSettingsFooterH - 1.0f, vm_.rect.w - 2.0f,
                                      kSettingsFooterH);
    filter_fits_ = filter.y + filter.h <= view_bottom;
    if (filter_fits_) {
      vm_.filter_rect = filter;
    }
    if (footer.y >= (filter_fits_ ? filter.y + filter.h : vm_.rect.y)) {
      vm_.footer_rect = footer;
    }
    content_top_ = filter.y + filter.h + ui::kGapM;
    content_height_ = std::max(0.0f, footer.y - kSettingsPad - content_top_);
    vm_.footer_summary = BuildFilteredCountSummary(service_.VisibleRowCount(), service_.TotalRowCount(), "settings");
    vm_.footer_hint = "Tab pane · Up/Down move · Enter edit";
    vm_.filter_placeholder = "Type to filter settings…";
  }

  std::optional<SDL_FRect> TakeFromFilterRow(float width, float gap) {
    if (!filter_fits_ || vm_.filter_rect.w - width - gap < width) {
      return std::nullopt;
    }
    vm_.filter_rect.w -= width + gap;
    return MakeRect(vm_.filter_rect.x + vm_.filter_rect.w + gap,
                    vm_.filter_rect.y + (vm_.filter_rect.h - ui::kControlHeight) * 0.5f, width, ui::kControlHeight);
  }

  float ToggleWidth(std::string_view label) const { return text_.MeasureWidth(label) + 2.0f * ui::kGapL; }

  void LayoutScopeSegments() {
    constexpr std::array<std::pair<SettingScope, std::string_view>, 2> kScopes{
        {{SettingScope::User, "User"}, {SettingScope::Project, "Project"}}};
    float width = 0.0f;
    for (const auto& [scope, label] : kScopes) {
      width += ToggleWidth(label);
    }
    const std::optional<SDL_FRect> strip = TakeFromFilterRow(width, ui::kGapL);
    if (!strip.has_value()) {
      return;
    }
    float x = strip->x;
    for (std::size_t i = 0; i < kScopes.size(); ++i) {
      const auto& [scope, label] = kScopes[i];
      vm_.scope_segments[i] = SettingsScopeSegmentViewModel{.scope = scope,
                                                            .label = label,
                                                            .rect = MakeRect(x, strip->y, ToggleWidth(label), strip->h),
                                                            .chosen = service_.WriteScope() == scope};
      x += vm_.scope_segments[i].rect.w;
    }
  }

  void LayoutModifiedOnlyToggle() {
    vm_.modified_only = service_.ModifiedOnly();
    vm_.modified_only_rect =
        TakeFromFilterRow(ToggleWidth(kSettingsModifiedOnlyLabel), ui::kGapM).value_or(SDL_FRect{});
  }

  void FillQuery() {
    if (vm_.query_empty) {
      return;
    }
    const editor::SingleLineEditor& editor = service_.QueryEditor();
    const float available = std::max(0.0f, vm_.filter_rect.w - 2.0f * ui::kGapM);
    if (text_.MeasureWidth(vm_.query) <= available) {
      vm_.query_display_view = vm_.query;
      return;
    }
    SingleLineViewMetrics metrics = ComputeSingleLineViewMetrics(text_, editor, "", available);
    vm_.query_display_storage = std::move(metrics.displayed_text);
    vm_.query_display_owned = true;
  }

  float HeadBand() const { return kSettingsRowPadTop + 2.0f * line_height_ + kSettingsRowPadBottom; }

  void LayoutPanes() {
    const float left_w =
        std::min(std::max(0.0f, vm_.rect.w), std::clamp(vm_.rect.w * 0.26f, 150.0f, 240.0f));
    const float right_w = std::max(0.0f, vm_.rect.w - left_w);
    const float header_h = HeadBand();
    vm_.left_pane_rect = MakeRect(vm_.rect.x, content_top_, left_w, content_height_);
    if (service_.VisibleRowCount() == 0 && ui::kGapS + line_height_ <= content_height_) {
      vm_.empty_label = "No setting matches this filter.";
    }
    if (header_h <= content_height_) {
      vm_.section_header_rect = MakeRect(vm_.rect.x + left_w, content_top_, right_w, header_h);
    }
    const std::vector<std::string>& categories = service_.Categories();
    const int selected = service_.SelectedCategory();
    if (selected >= 0 && selected < static_cast<int>(categories.size())) {
      vm_.section_title = categories[static_cast<std::size_t>(selected)];
      vm_.section_subtitle = SettingsSectionSubtitle(vm_.section_title);
    }
    vm_.right_pane_rect = MakeRect(vm_.rect.x + left_w, content_top_ + header_h, right_w,
                                   std::max(0.0f, content_height_ - header_h));
  }

  void LayoutCategories() {
    const std::vector<std::string>& categories = service_.Categories();
    const int count = static_cast<int>(categories.size());
    vm_.category_visible_rows = std::max(1, static_cast<int>(content_height_ / kSettingsCatRowH));
    vm_.category_max_scroll = std::max(0, count - vm_.category_visible_rows);
    vm_.category_scroll_row = std::clamp(service_.CategoryScrollRow(), 0, vm_.category_max_scroll);
    vm_.categories.reserve(categories.size());
    for (int i = 0; i < count; ++i) {
      vm_.categories.push_back(SettingsCategoryViewModel{
          .label = categories[static_cast<std::size_t>(i)],
          .count_text = std::to_string(service_.RowCountInCategory(i)),
          .rect = MakeRect(vm_.left_pane_rect.x,
                           vm_.left_pane_rect.y + static_cast<float>(i - vm_.category_scroll_row) * kSettingsCatRowH,
                           vm_.left_pane_rect.w, kSettingsCatRowH),
          .selected = i == service_.SelectedCategory(),
      });
    }
    if (vm_.category_max_scroll > 0) {
      vm_.category_scrollbar = MakeVerticalScrollbarGeometry(
          vm_.left_pane_rect, static_cast<float>(count), static_cast<float>(vm_.category_visible_rows),
          static_cast<float>(vm_.category_scroll_row), false);
    }
  }

  float RowWidth() const { return vm_.right_pane_rect.w - kSettingsScrollbarMargin; }
  float ContentRight() const { return vm_.right_pane_rect.x + RowWidth() - kSettingsPad; }

  void LayoutRows() {
    if (ContentRight() - (vm_.right_pane_rect.x + kSettingsPad) < kSettingsMinLabelW) {
      return;
    }
    vm_.rows.reserve(service_.RowCountInSelectedCategory());
    float y = vm_.right_pane_rect.y;
    std::string_view previous_subsection;
    for (int i = 0;; ++i) {
      const SettingsOverlayRow* row = service_.RowAtVisibleIndex(service_.SelectedCategory(), i);
      if (row == nullptr) {
        return;
      }
      const std::string_view subsection = SettingsSubsectionLabel(row->group);
      const bool starts_subsection = !subsection.empty() && subsection != previous_subsection;
      previous_subsection = subsection;
      vm_.rows.push_back(MakeRow(*row, i, y, starts_subsection ? subsection : std::string_view{}));
      y += vm_.rows.back().advance_height;
    }
  }

  SettingsRowViewModel MakeRow(const SettingsOverlayRow& row, int index, float y, std::string_view subheader) const {
    SettingsRowViewModel made;
    made.id = row.id;
    made.label = row.label;
    made.description = row.description;
    made.row_in_category = index;
    made.selected = index == service_.SelectedRow();
    made.modified = row.modified;
    made.group_subheader = subheader;
    const float subheader_h = subheader.empty() ? 0.0f : line_height_;
    const float top = y + subheader_h;
    made.row_rect = MakeRect(vm_.right_pane_rect.x, top, RowWidth(), HeadBand());
    if (made.modified) {
      made.dot_rect = MakeRect(made.row_rect.x, top + kSettingsRowPadTop, kSettingsPad, line_height_);
    }
    made.row_rect.h = PlaceControls(made, row, top);
    made.advance_height = made.row_rect.h + subheader_h;
    return made;
  }

  float PlaceControls(SettingsRowViewModel& made, const SettingsOverlayRow& row, float top) const {
    const float text_x = made.row_rect.x + kSettingsPad;
    const float right = ContentRight();
    const SettingsControlPlacer beside_label = LayoutSettingsRowControls(
        made, row, SettingsControlPlacer(top, HeadBand(), text_x + kSettingsMinLabelW, right), service_, text_);
    if (beside_label.fits_one_band()) {
      made.label_right = beside_label.leftmost();
      return HeadBand();
    }
    made.label_right = right;
    const float band_top = top + HeadBand() - kSettingsRowPadBottom + kSettingsControlGap;
    const SettingsControlPlacer below_text = LayoutSettingsRowControls(
        made, row, SettingsControlPlacer(band_top, ui::kControlHeight, text_x, right), service_, text_);
    return below_text.bottom() + kSettingsRowPadBottom - top;
  }

  int RowsFittingFromBottom() const {
    float height = 0.0f;
    int fitting = 0;
    for (auto row = vm_.rows.rbegin(); row != vm_.rows.rend(); ++row) {
      height += row->advance_height;
      if (height > vm_.right_pane_rect.h) {
        break;
      }
      ++fitting;
    }
    return fitting;
  }

  int RowsFittingFrom(int first) const {
    const float limit = vm_.right_pane_rect.y + vm_.right_pane_rect.h + 0.5f;
    float bottom = vm_.right_pane_rect.y;
    int fitting = 0;
    for (std::size_t i = static_cast<std::size_t>(first); i < vm_.rows.size(); ++i) {
      bottom += vm_.rows[i].advance_height;
      if (bottom > limit) {
        break;
      }
      ++fitting;
    }
    return fitting;
  }

  void ScrollRows() {
    const int total = static_cast<int>(vm_.rows.size());
    vm_.max_scroll = std::clamp(total - RowsFittingFromBottom(), 0, std::max(0, total - 1));
    vm_.scroll_row = std::clamp(vm_.scroll_row, 0, vm_.max_scroll);
    float offset = 0.0f;
    for (int i = 0; i < vm_.scroll_row; ++i) {
      offset += vm_.rows[static_cast<std::size_t>(i)].advance_height;
    }
    for (SettingsRowViewModel& row : vm_.rows) {
      for (SDL_FRect* rect : {&row.row_rect, &row.reset_rect, &row.dot_rect, &row.control.checkbox_rect,
                              &row.control.dec_rect, &row.control.inc_rect, &row.control.value_rect}) {
        rect->y -= offset;
      }
    }
    vm_.visible_rows = std::max(1, RowsFittingFrom(vm_.scroll_row));
    if (vm_.max_scroll > 0) {
      vm_.scrollbar = MakeVerticalScrollbarGeometry(vm_.right_pane_rect, static_cast<float>(total),
                                                    static_cast<float>(vm_.visible_rows),
                                                    static_cast<float>(vm_.scroll_row), false);
    }
  }

  SDL_FRect FontPickerCard(const SDL_FRect& value, float height) const {
    const float width = std::max(value.w, 220.0f);
    const float top = vm_.rect.y + 4.0f;
    const float bottom = vm_.rect.y + vm_.rect.h - 4.0f;
    const float left = vm_.rect.x + 4.0f;
    const float below = value.y + value.h + 2.0f;
    const float above = value.y - 2.0f - height;
    const auto fits = [&](float y) { return y >= top && y + height <= bottom; };
    const float y = fits(below)   ? below
                    : fits(above) ? above
                                  : std::clamp(below, top, std::max(top, bottom - height));
    const float x = std::clamp(value.x, left, std::max(left, vm_.rect.x + vm_.rect.w - width - 4.0f));
    return MakeRect(x, y, width, height);
  }

  void LayoutFontPicker() {
    const auto edited = std::ranges::find_if(vm_.rows, [](const auto& row) { return row.control.editing; });
    if (!service_.EditingFonts() || edited == vm_.rows.end()) {
      return;
    }
    constexpr int kMaxVisibleFamilies = SettingsViewService::kPickerVisibleFamilies;
    constexpr float kPickerRowH = 22.0f;
    const std::vector<std::string_view>& families = service_.FilteredFontFamilies();
    const int count = static_cast<int>(families.size());
    SettingsPickerViewModel& picker = vm_.value_picker;
    picker.visible = true;
    picker.max_scroll = std::max(0, count - kMaxVisibleFamilies);
    const int start = std::clamp(service_.PickerScroll(), 0, picker.max_scroll);
    const int end = std::min(count, start + kMaxVisibleFamilies);
    const float families_h = static_cast<float>(end - start) * kPickerRowH;
    picker.rect = FontPickerCard(edited->control.value_rect, families_h + kPickerRowH + ui::kGapXs * 2.0f);
    const SDL_FRect list = MakeRect(picker.rect.x, picker.rect.y + ui::kGapXs, picker.rect.w, families_h);
    if (picker.max_scroll > 0) {
      picker.scrollbar =
          MakeVerticalScrollbarGeometry(list, static_cast<float>(count), static_cast<float>(kMaxVisibleFamilies),
                                        static_cast<float>(start), false);
    }
    const auto add = [&](std::string_view text, int index, bool choose_file) {
      const float y = list.y + static_cast<float>(picker.items.size()) * kPickerRowH;
      picker.items.push_back(SettingsPickerItemViewModel{.text = text,
                                                         .rect = MakeRect(list.x, y, list.w, kPickerRowH),
                                                         .highlighted = service_.PickerHighlight() == index,
                                                         .is_choose_file = choose_file,
                                                         .dropdown_index = index});
    };
    picker.items.reserve(static_cast<std::size_t>(end - start) + 1);
    for (int i = start; i < end; ++i) {
      add(families[static_cast<std::size_t>(i)], i, false);
    }
    add("Choose file…", count, true);
  }

  SettingsOverlayViewModel& vm_;
  const SettingsViewService& service_;
  const render::TextRenderer& text_;
  float line_height_;
  bool filter_fits_ = false;
  float content_top_ = 0.0f;
  float content_height_ = 0.0f;
};

}

SDL_FRect EditedSettingValueRect(const SettingsOverlayViewModel& settings) {
  const auto edited = std::ranges::find_if(settings.rows, [&settings](const SettingsRowViewModel& row) {
    return row.control.editing && SettingsRowShownIn(settings.right_pane_rect, row.row_rect);
  });
  return settings.visible && edited != settings.rows.end() ? edited->control.value_rect : SDL_FRect{};
}

SettingsOverlayViewModel RenderViewModelBuilder::BuildSettingsOverlay(const WorkspaceLayout& layout,
                                                                      const SettingsViewService& service,
                                                                      const render::TextRenderer& text_renderer) const {
  SettingsOverlayViewModel vm;
  vm.scroll_row = service.ScrollRow();
  vm.focused_pane = service.FocusedPane();
  vm.query = service.Query();
  vm.query_empty = service.Query().empty();
  if (const std::optional<SDL_FRect> placement = ToolTabSurface(layout, TabEntry::Kind::Settings)) {
    vm.visible = true;
    vm.rect = *placement;
    SettingsPageLayout(vm, service, text_renderer).Build();
  }
  return vm;
}

}
