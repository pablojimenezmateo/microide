#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "editor/SingleLineEditor.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"

namespace microide::workspace {

enum class SettingsControlKind {
  None,
  Checkbox,
  Stepper,
  Choice,
  TextEdit,
};

enum class SettingsPane {
  Filter,
  Categories,
  Values,
  Count,
};

std::string_view SettingsCategoryLabel(std::string_view group);

struct SettingsOverlayRow {
  std::string id;
  std::string label;
  std::string value;
  std::string value_display;
  std::string description;
  std::string group;
  SettingType type = SettingType::String;
  SettingScope scope = SettingScope::Project;
  SettingsControlKind control_kind = SettingsControlKind::None;
  bool modified = false;
  bool editable = false;
  bool suggests_fonts = false;
  std::vector<std::string> choices;
  std::vector<std::string> choice_labels;
};

class SettingsViewService {
 public:
  static constexpr int kPickerVisibleFamilies = 10;

  void OpenSettings();

  std::uint64_t Generation() const { return generation_; }
  bool CatalogBuiltFrom(std::uint64_t inputs) const { return catalog_valid_ && catalog_inputs_ == inputs; }
  void NoteCatalogBuiltFrom(std::uint64_t inputs) {
    catalog_valid_ = true;
    catalog_inputs_ = inputs;
  }
  SettingScope WriteScope() const { return write_scope_; }
  void SetWriteScope(SettingScope scope);
  bool ModifiedOnly() const { return modified_only_; }
  void SetModifiedOnly(bool modified_only);
  SettingScope WriteScopeFor(SettingScope setting_scope) const {
    return setting_scope == SettingScope::User ? SettingScope::User : write_scope_;
  }
  int ScrollRow() const { return scroll_row_; }
  void SetScrollRow(int row);
  int CategoryScrollRow() const { return category_scroll_row_; }
  void SetCategoryScrollRow(int row);
  const std::string& Query() const { return query_; }
  void SetQuery(std::string query);

  editor::SingleLineEditor& QueryEditor() { return query_editor_; }
  const editor::SingleLineEditor& QueryEditor() const { return query_editor_; }
  void SyncQueryFromEditor();

  editor::SingleLineEditor& ValueEditor() { return value_editor_; }
  const editor::SingleLineEditor& ValueEditor() const { return value_editor_; }
  bool EditingValue() const { return editing_value_; }
  const std::string& EditingRowId() const { return editing_row_id_; }
  void BeginValueEdit(std::string row_id, const std::string& initial_text);
  void CancelValueEdit();
  std::string ValueEditText() const;

  void BeginFontValueEdit(std::string row_id, std::vector<std::string> families);
  bool EditingFonts() const { return editing_fonts_; }
  const std::vector<std::string_view>& FilteredFontFamilies() const;
  int PickerRowCount() const;
  int PickerChooseFileIndex() const;
  int PickerHighlight() const { return picker_highlight_; }
  void SetPickerHighlight(int index);
  void MovePickerHighlight(int delta);
  void ResetPickerHighlight();
  int PickerScroll() const { return picker_scroll_; }
  void SetPickerScroll(int top);

  void RebuildSettingsRows(const std::vector<SettingInfo>& settings,
                           const std::vector<std::pair<std::string, std::string>>& user_settings,
                           const std::vector<std::pair<std::string, std::string>>& project_settings,
                           const std::vector<SettingsOverlayRow>& extra_rows = {});

  const std::vector<SettingsOverlayRow>& SettingsRows() const { return settings_rows_; }
  std::size_t VisibleRowCount() const { return settings_rows_.size(); }
  std::size_t TotalRowCount() const { return settings_rows_total_; }

  const std::vector<std::string>& Categories() const { return categories_; }
  int SelectedCategory() const { return selected_category_; }
  void SetSelectedCategory(int category);
  int SelectedRow() const { return selected_row_; }
  void SetSelectedRow(int row);
  void MoveCategory(int delta);
  void MoveRow(int delta);
  SettingsPane FocusedPane() const { return focused_pane_; }
  void SetFocusedPane(SettingsPane pane) {
    ++generation_;
    focused_pane_ = pane;
  }
  void CycleFocusedPane(int delta);

  std::size_t RowCountInSelectedCategory() const;
  std::size_t RowCountInCategory(int category) const;
  const SettingsOverlayRow* RowAtVisibleIndex(int category, int row_in_category) const;
  const SettingsOverlayRow* SelectedSettingRow() const;

  void OpenChoiceMenu(const SettingsOverlayRow& row);
  const std::string& ChoiceMenuSetting() const { return choice_menu_setting_; }
  std::span<const MenuItemSpec> ChoiceMenuItems() const { return choice_menu_items_; }
  bool ChoiceMenuItemChecked(const MenuItemSpec& item) const;
  const std::string* ChoiceMenuValue(std::size_t index) const;

 private:
  bool RowMatchesQuery(std::string_view label, std::string_view detail,
                       std::string_view description = {}) const;
  void ClampSelection();

  std::uint64_t generation_ = 0;
  std::uint64_t catalog_inputs_ = 0;
  bool catalog_valid_ = false;
  SettingScope write_scope_ = SettingScope::User;
  bool modified_only_ = false;
  std::string default_scratch_;
  std::string default_display_scratch_;
  std::string value_display_scratch_;
  int scroll_row_ = 0;
  int category_scroll_row_ = 0;
  std::string query_;
  editor::SingleLineEditor query_editor_;
  editor::SingleLineEditor value_editor_;
  bool editing_value_ = false;
  bool editing_fonts_ = false;
  std::string editing_row_id_;
  std::vector<std::string> font_families_;
  mutable std::vector<std::string_view> filtered_font_cache_;
  mutable std::string filtered_font_cache_query_;
  mutable bool filtered_font_cache_valid_ = false;
  int picker_highlight_ = -1;
  int picker_scroll_ = 0;
  std::vector<SettingsOverlayRow> settings_rows_;
  std::size_t settings_rows_total_ = 0;
  std::vector<std::string> categories_;
  std::vector<std::vector<int>> category_row_indices_;
  std::vector<std::pair<std::string_view, const std::string*>> user_layer_index_;
  std::vector<std::pair<std::string_view, const std::string*>> project_layer_index_;
  std::vector<std::pair<std::string_view, int>> category_index_;
  int selected_category_ = 0;
  int selected_row_ = 0;
  SettingsPane focused_pane_ = SettingsPane::Filter;
  std::string choice_menu_setting_;
  std::string choice_menu_current_;
  std::vector<std::string> choice_menu_values_;
  std::vector<std::string> choice_menu_labels_;
  std::vector<MenuItemSpec> choice_menu_items_;
};

}
