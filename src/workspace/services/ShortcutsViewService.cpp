#include "workspace/services/ShortcutsViewService.h"

#include <algorithm>
#include <cctype>
#include <tuple>

#include "util/StringUtil.h"
#include "workspace/registries/ViewKeyBindings.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"

namespace microide::workspace {

namespace {

std::string_view WhenText(KeybindingContext context) {
  switch (context) {
    case KeybindingContext::Global:
      return "";
    case KeybindingContext::Editor:
      return "Editor focused";
    case KeybindingContext::Sidebar:
      return "Sidebar focused";
    case KeybindingContext::Terminal:
      return "Terminal focused";
  }
  return "";
}

std::string BindingLabel(const ResolvedKeybinding& binding) {
  const ActionSpec* spec = binding.command_name.empty() ? FindWorkspaceActionSpec(binding.action)
                                                        : FindWorkspaceActionByCommand(binding.command_name);
  std::string label(spec != nullptr && !spec->label.empty() ? spec->label
                    : spec != nullptr                       ? spec->command_name
                                                            : std::string_view(binding.command_name));
  if (label.empty()) {
    label = binding.id;
  }
  if (!binding.args.empty()) {
    const std::string_view place = spec != nullptr && spec->id == ActionId::SidebarShow && binding.args.size() == 1
                                       ? WorkspacePlaceName(binding.args[0])
                                       : std::string_view{};
    label += " (";
    if (!place.empty()) {
      label += place;
    } else {
      for (std::size_t i = 0; i < binding.args.size(); ++i) {
        label += i == 0 ? "" : " ";
        label += binding.args[i];
      }
    }
    label += ")";
  }
  return label;
}

bool IsAlnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

bool ChordStartsWith(std::string_view chord, std::string_view query) {
  if (query.size() > chord.size()) {
    return false;
  }
  for (std::size_t i = 0; i < query.size(); ++i) {
    if (util::ToLowerAsciiChar(chord[i]) != util::ToLowerAsciiChar(query[i])) {
      return false;
    }
  }
  return query.size() == chord.size() || !IsAlnum(query.back()) || !IsAlnum(chord[query.size()]);
}

}

std::vector<ShortcutRow> BuildShortcutRows(std::span<const ResolvedKeybinding> keybindings) {
  std::vector<ShortcutRow> rows;
  rows.reserve(keybindings.size() + kViewKeyBindings.size());
  for (const ResolvedKeybinding& binding : keybindings) {
    if (binding.key == SDLK_UNKNOWN) {
      continue;
    }
    rows.push_back(ShortcutRow{
        .label = BindingLabel(binding),
        .chord = FormatBindingKeys(binding),
        .when = std::string(WhenText(binding.context)),
    });
  }
  for (const ViewKeyBinding& view_key : kViewKeyBindings) {
    rows.push_back(ShortcutRow{
        .label = std::string(view_key.label),
        .chord = std::string(view_key.chord),
        .when = std::string(view_key.when),
    });
  }
  const auto key = [](const ShortcutRow& row) { return std::tie(row.label, row.chord, row.when); };
  std::stable_sort(rows.begin(), rows.end(), [&](const ShortcutRow& a, const ShortcutRow& b) { return key(a) < key(b); });
  rows.erase(std::unique(rows.begin(), rows.end(), [&](const ShortcutRow& a, const ShortcutRow& b) { return key(a) == key(b); }),
             rows.end());
  return rows;
}

bool ShortcutRowMatches(const ShortcutRow& row, std::string_view query) {
  if (query.empty()) {
    return true;
  }
  return util::FindCaseInsensitiveAscii(row.label, query) != std::string_view::npos ||
         util::FindCaseInsensitiveAscii(row.when, query) != std::string_view::npos || ChordStartsWith(row.chord, query);
}

void ShortcutsViewService::Open() {
  ++generation_;
  query_editor_.SetText("");
  query_.clear();
  selected_ = 0;
  scroll_ = 0;
  Refilter();
}

void ShortcutsViewService::RebuildRows(std::vector<ShortcutRow> rows) {
  ++generation_;
  rows_ = std::move(rows);
  Refilter();
}

void ShortcutsViewService::SyncQueryFromEditor() {
  ++generation_;
  query_ = query_editor_.text();
  selected_ = 0;
  scroll_ = 0;
  Refilter();
}

void ShortcutsViewService::ClearQuery() {
  query_editor_.SetText("");
  SyncQueryFromEditor();
}

const ShortcutRow* ShortcutsViewService::MatchAt(int index) const {
  if (index < 0 || index >= static_cast<int>(matches_.size())) {
    return nullptr;
  }
  return &rows_[matches_[static_cast<std::size_t>(index)]];
}

void ShortcutsViewService::SetSelected(int index) {
  ++generation_;
  selected_ = matches_.empty() ? 0 : std::clamp(index, 0, static_cast<int>(matches_.size()) - 1);
  const int shown = visible_rows_;
  if (selected_ < scroll_) {
    scroll_ = selected_;
  } else if (selected_ >= scroll_ + shown) {
    scroll_ = selected_ - shown + 1;
  }
}

void ShortcutsViewService::MoveSelection(int delta) { SetSelected(selected_ + delta); }

void ShortcutsViewService::SetScroll(int first_row) {
  ++generation_;
  scroll_ = std::clamp(first_row, 0, std::max(0, static_cast<int>(matches_.size()) - visible_rows_));
}

void ShortcutsViewService::Refilter() {
  matches_.clear();
  for (std::size_t i = 0; i < rows_.size(); ++i) {
    if (ShortcutRowMatches(rows_[i], query_)) {
      matches_.push_back(i);
    }
  }
  selected_ = matches_.empty() ? 0 : std::clamp(selected_, 0, static_cast<int>(matches_.size()) - 1);
}

}
