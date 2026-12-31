#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "util/StringUtil.h"

namespace microide::editor {

inline bool IsIdentifierByte(char c) {
  return util::IsAsciiAlnum(static_cast<unsigned char>(c)) || c == '_';
}


enum class TextEncoding {
  ASCII,
  UTF8,
  Bytes,
};

struct TextPosition {
  std::size_t line = 0;
  std::size_t column = 0;
};

using LogicalPosition = TextPosition;

enum class WrapRowAffinity : std::uint8_t {
  kNextRow = 0,
  kPreviousRow = 1,
};

inline bool operator==(const TextPosition& lhs, const TextPosition& rhs) {
  return lhs.line == rhs.line && lhs.column == rhs.column;
}

inline bool PositionBefore(const TextPosition& lhs, const TextPosition& rhs) {
  return lhs.line < rhs.line || (lhs.line == rhs.line && lhs.column < rhs.column);
}

struct SelectionRange {
  TextPosition start;
  TextPosition end;
};

inline bool operator==(const SelectionRange& lhs, const SelectionRange& rhs) {
  return lhs.start == rhs.start && lhs.end == rhs.end;
}

inline SelectionRange OrderedRange(const SelectionRange& range) {
  return PositionBefore(range.end, range.start) ? SelectionRange{range.end, range.start} : range;
}

inline bool RangeContains(const SelectionRange& outer, const SelectionRange& inner) {
  return !PositionBefore(inner.start, outer.start) && !PositionBefore(outer.end, inner.end);
}

struct AppliedEdit {
  SelectionRange range_before;
  std::string replacement_text;
  std::string removed_on_end_line;
};

inline TextPosition AppliedEditInsertedEnd(const AppliedEdit& edit) {
  const TextPosition start = PositionBefore(edit.range_before.end, edit.range_before.start)
                                 ? edit.range_before.end
                                 : edit.range_before.start;
  const std::string& text = edit.replacement_text;
  const std::size_t last_break = text.find_last_of('\n');
  if (last_break == std::string::npos) {
    return TextPosition{start.line, start.column + text.size()};
  }
  const auto breaks = static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
  return TextPosition{start.line + breaks, text.size() - (last_break + 1)};
}

inline TextPosition MapPositionThroughEdit(const TextPosition& position, const AppliedEdit& edit) {
  const bool reversed = PositionBefore(edit.range_before.end, edit.range_before.start);
  const TextPosition before_start = reversed ? edit.range_before.end : edit.range_before.start;
  const TextPosition before_end = reversed ? edit.range_before.start : edit.range_before.end;
  const TextPosition new_end = AppliedEditInsertedEnd(edit);
  if (!PositionBefore(before_start, position)) {
    return position;
  }
  if (PositionBefore(position, before_end)) {
    return new_end;
  }
  if (position.line == before_end.line) {
    return TextPosition{new_end.line, new_end.column + (position.column - before_end.column)};
  }
  return TextPosition{position.line - before_end.line + new_end.line, position.column};
}

struct AppliedLineMove {
  std::size_t first_line = 0;
  std::size_t last_line = 0;
  std::size_t new_last_line = 0;
  bool pushes_first_line_down = false;
  bool empties_first_line = false;

  bool MovesNoLine() const { return first_line == last_line && new_last_line == last_line; }
};

inline AppliedLineMove LineMoveOfReplacing(const SelectionRange& removed, std::size_t inserted_breaks) {
  const SelectionRange before = OrderedRange(removed);
  return AppliedLineMove{
      .first_line = before.start.line,
      .last_line = before.end.line,
      .new_last_line = before.start.line + inserted_breaks,
      .pushes_first_line_down =
          before.start.line == before.end.line && before.start.column == 0 && before.end.column == 0,
      .empties_first_line = before.start.line < before.end.line && before.start.column == 0,
  };
}

inline AppliedLineMove LineMoveOf(const AppliedEdit& edit) {
  return LineMoveOfReplacing(edit.range_before,
                             static_cast<std::size_t>(std::count(edit.replacement_text.begin(),
                                                                 edit.replacement_text.end(), '\n')));
}

struct ReversibleLineMoves {
  std::vector<AppliedLineMove> forward;
  std::vector<AppliedLineMove> backward;

  bool empty() const { return forward.empty() && backward.empty(); }
  const std::vector<AppliedLineMove>& In(bool forward_direction) const {
    return forward_direction ? forward : backward;
  }
  void AppendEdit(const SelectionRange& removed, std::size_t inserted_breaks, std::size_t last_inserted_columns) {
    const SelectionRange before = OrderedRange(removed);
    const AppliedLineMove done = LineMoveOfReplacing(before, inserted_breaks);
    if (done.MovesNoLine()) {
      return;
    }
    forward.push_back(done);
    backward.insert(backward.begin(), MoveTakingBack(before, inserted_breaks, last_inserted_columns));
  }
  static ReversibleLineMoves OfReplacingEach(std::span<const SelectionRange> ordered_top_down,
                                             std::string_view replacement) {
    const auto breaks = static_cast<std::size_t>(std::ranges::count(replacement, '\n'));
    const std::size_t last_columns = replacement.size() - (replacement.rfind('\n') + 1);
    ReversibleLineMoves moves;
    for (const SelectionRange& range : ordered_top_down) {
      if (const AppliedLineMove done = LineMoveOfReplacing(range, breaks); !done.MovesNoLine()) {
        moves.forward.push_back(done);
        moves.backward.push_back(MoveTakingBack(range, breaks, last_columns));
      }
    }
    std::ranges::reverse(moves.forward);
    return moves;
  }
  void AppendLater(const ReversibleLineMoves& later) {
    forward.insert(forward.end(), later.forward.begin(), later.forward.end());
    backward.insert(backward.begin(), later.backward.begin(), later.backward.end());
  }

 private:
  static AppliedLineMove MoveTakingBack(const SelectionRange& before, std::size_t inserted_breaks,
                                        std::size_t last_inserted_columns) {
    const TextPosition inserted_end{before.start.line + inserted_breaks,
                                    inserted_breaks == 0 ? before.start.column + last_inserted_columns
                                                         : last_inserted_columns};
    return LineMoveOfReplacing(SelectionRange{before.start, inserted_end}, before.end.line - before.start.line);
  }
};

struct AppliedEditLineSpan {
  std::size_t old_start = 0;
  std::size_t old_end = 0;
  std::size_t new_end = 0;
};

}
