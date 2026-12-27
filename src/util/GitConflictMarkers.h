#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace microide::util {

inline constexpr std::size_t kConflictMarkerSize = 7;

inline bool IsConflictMarkerLine(std::string_view line, char marker) {
  if (line.size() < kConflictMarkerSize || line.find_first_not_of(marker) < kConflictMarkerSize) {
    return false;
  }
  line.remove_prefix(kConflictMarkerSize);
  return line.empty() || line.front() == ' ' || line.front() == '\t' || line.front() == '\r';
}
inline bool IsConflictStartLine(std::string_view line) { return IsConflictMarkerLine(line, '<'); }
inline bool IsConflictBaseLine(std::string_view line) { return IsConflictMarkerLine(line, '|'); }
inline bool IsConflictEndLine(std::string_view line) { return IsConflictMarkerLine(line, '>'); }
inline bool IsConflictSeparatorLine(std::string_view line) { return IsConflictMarkerLine(line, '='); }

bool ContainsCompleteConflictMarkers(std::string_view text);
bool StagedDiffIntroducesConflictMarker(std::string_view diff);

std::optional<std::size_t> FirstConflictMarkerLine(std::span<const std::string> lines);

struct ConflictMarkerScan {
  bool complete = false;
  std::optional<std::size_t> first_marker_line;
};

template <typename LinesLike>
ConflictMarkerScan ScanConflictMarkers(const LinesLike& lines) {
  bool has_ours = false;
  bool has_base = false;
  bool has_theirs = false;
  std::optional<std::size_t> first_line;
  const std::size_t count = lines.size();
  for (std::size_t i = 0; i < count; ++i) {
    const std::string_view line = lines[i];
    if (IsConflictStartLine(line)) {
      has_ours = true;
    } else if (IsConflictSeparatorLine(line)) {
      has_base = true;
      continue;
    } else if (IsConflictEndLine(line)) {
      has_theirs = true;
    } else {
      continue;
    }
    if (!first_line.has_value()) {
      first_line = i;
    }
  }
  return ConflictMarkerScan{has_ours && has_base && has_theirs, first_line};
}

}
