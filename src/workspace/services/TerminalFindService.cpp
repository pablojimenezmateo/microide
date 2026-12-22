#include "workspace/services/TerminalFindService.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "workspace/FindWidgetLayout.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

void TerminalFindService::ClearMatches() {
  matches_.clear();
  selected_index_ = 0;
  truncated_ = false;
  Invalidate();
}

void TerminalFindService::RebuildCountText() {
  count_text_.clear();
  if (query_.text().empty()) {
    return;
  }
  AppendFindCountText(count_text_, selected_index_, matches_.size(), truncated_);
}

void TerminalFindService::Open(TerminalPaneState* tab, const std::string_view seed) {
  visible_ = true;
  focused_ = true;
  if (!seed.empty()) {
    query_.SetText(std::string(seed));
    Invalidate();
  }
  query_.SelectAll();
  Refresh(tab);
  RevealSelected(tab);
}

void TerminalFindService::Close() {
  visible_ = false;
  focused_ = false;
  ClearMatches();
  count_text_.clear();
}

void TerminalFindService::ToggleCaseSensitive(TerminalPaneState* tab) {
  case_sensitive_ = !case_sensitive_;
  Refresh(tab);
}

void TerminalFindService::ToggleWholeWord(TerminalPaneState* tab) {
  whole_word_ = !whole_word_;
  Refresh(tab);
}

void TerminalFindService::Refresh(TerminalPaneState* tab) {
  if (!visible_ || tab == nullptr) {
    ClearMatches();
    count_text_.clear();
    return;
  }
  const std::string_view text = query_.text();
  if (text.empty()) {
    ClearMatches();
    count_text_.clear();
    return;
  }

  if (scanned_query_ != text || scanned_case_sensitive_ != case_sensitive_ || scanned_whole_word_ != whole_word_) {
    scanned_ = {};
  }
  std::optional<terminal::TerminalSearchMatch> previous;
  if (selected_index_ < matches_.size()) {
    previous = matches_[selected_index_];
  }

  const terminal::TerminalSearchScan scan =
      tab->session.FindMatches(terminal::MakeTerminalSearchQuery(text, case_sensitive_, whole_word_), scanned_,
                               kMaxMatches, scratch_, matches_);
  scanned_ = scan.position;
  scanned_query_.assign(text);
  scanned_case_sensitive_ = case_sensitive_;
  scanned_whole_word_ = whole_word_;
  truncated_ = scan.truncated;

  if (matches_.empty()) {
    selected_index_ = 0;
  } else if (previous.has_value() && !scan.full_rescan) {
    if (previous->row < scan.rows_trimmed) {
      previous = terminal::TerminalSearchMatch{};
    } else {
      previous->row -= scan.rows_trimmed;
    }
    const auto it = std::lower_bound(
        matches_.begin(), matches_.end(), *previous,
        [](const terminal::TerminalSearchMatch& lhs, const terminal::TerminalSearchMatch& rhs) {
          return lhs.row < rhs.row || (lhs.row == rhs.row && lhs.column < rhs.column);
        });
    selected_index_ = it == matches_.end() ? matches_.size() - 1
                                           : static_cast<std::size_t>(it - matches_.begin());
  } else {
    selected_index_ = matches_.size() - 1;
  }
  RebuildCountText();
}

bool TerminalFindService::SelectRelative(TerminalPaneState* tab, const int delta) {
  Refresh(tab);
  if (matches_.empty()) {
    return false;
  }
  const auto count = static_cast<std::ptrdiff_t>(matches_.size());
  auto index = static_cast<std::ptrdiff_t>(selected_index_) + delta;
  index %= count;
  if (index < 0) {
    index += count;
  }
  selected_index_ = static_cast<std::size_t>(index);
  RebuildCountText();
  RevealSelected(tab);
  return true;
}

void TerminalFindService::RevealSelected(TerminalPaneState* tab) const {
  if (tab == nullptr || selected_index_ >= matches_.size()) {
    return;
  }
  const std::size_t row = matches_[selected_index_].row;
  const std::size_t visible_rows = std::max<std::size_t>(1, tab->visible_lines_max_rows);
  const auto first_visible = static_cast<std::size_t>(std::max(0, tab->scroll_row));
  if (row >= first_visible && row < first_visible + visible_rows) {
    return;
  }
  tab->follow_tail = false;
  const std::size_t centered = row > visible_rows / 2 ? row - visible_rows / 2 : 0;
  tab->scroll_row = static_cast<int>(centered);
}

}
