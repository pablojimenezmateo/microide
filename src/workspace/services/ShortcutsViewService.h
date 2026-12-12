#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "editor/SingleLineEditor.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"

namespace microide::workspace {

struct ShortcutRow {
  std::string label;
  std::string chord;
  std::string when;
};

std::vector<ShortcutRow> BuildShortcutRows(std::span<const ResolvedKeybinding> keybindings);
bool ShortcutRowMatches(const ShortcutRow& row, std::string_view query);

class ShortcutsViewService {
 public:
  void Open();
  void RebuildRows(std::vector<ShortcutRow> rows);
  bool RowsBuiltFrom(std::uint64_t inputs) const { return rows_valid_ && rows_inputs_ == inputs; }
  void NoteRowsBuiltFrom(std::uint64_t inputs) {
    rows_valid_ = true;
    rows_inputs_ = inputs;
  }

  editor::SingleLineEditor& QueryEditor() { return query_editor_; }
  const editor::SingleLineEditor& QueryEditor() const { return query_editor_; }
  void SyncQueryFromEditor();
  void ClearQuery();
  const std::string& Query() const { return query_; }

  std::span<const ShortcutRow> Rows() const { return rows_; }
  std::span<const std::size_t> Matches() const { return matches_; }
  const ShortcutRow* MatchAt(int index) const;

  int Selected() const { return selected_; }
  void SetSelected(int index);
  void MoveSelection(int delta);
  void SetVisibleRows(int rows) { visible_rows_ = std::max(1, rows); }
  int VisibleRows() const { return visible_rows_; }
  int Scroll() const { return scroll_; }
  void SetScroll(int first_row);

  std::uint64_t Generation() const { return generation_; }

 private:
  void Refilter();

  std::vector<ShortcutRow> rows_;
  std::vector<std::size_t> matches_;
  editor::SingleLineEditor query_editor_;
  std::string query_;
  int selected_ = 0;
  int scroll_ = 0;
  int visible_rows_ = 1;
  std::uint64_t generation_ = 0;
  std::uint64_t rows_inputs_ = 0;
  bool rows_valid_ = false;
};

}
