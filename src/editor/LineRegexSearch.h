#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "util/RegexUtil.h"

namespace microide::editor {

struct SlottedRegex {
  const util::CompiledRegex* regex = nullptr;
  std::size_t slot = 0;
  util::RegexMatchData* match_data = nullptr;
};

class LineRegexSearch {
 public:
  void Begin(std::string_view line);

  std::optional<util::RegexMatchRange> FirstInTail(std::size_t from, const SlottedRegex& pattern,
                                                   const SlottedRegex* skip);

  std::size_t scans() const { return scans_; }

 private:
  struct Skipped {
    std::size_t slot = 0;
    std::size_t searched_from = 0;
    bool complete = false;
    std::uint64_t subject_id = 0;
    std::vector<util::RegexMatchRange> spans;
    std::string masked;
  };
  struct Subject {
    std::string_view line;
    std::uint64_t id = 0;
  };
  struct Ahead {
    std::size_t slot = 0;
    std::uint64_t subject_id = 0;
    std::size_t searched_from = 0;
    std::optional<util::RegexMatchRange> match;
  };

  Subject SubjectWithout(std::size_t from, const SlottedRegex* skip);
  bool StillSkips(const Skipped& skipped, std::size_t from, const SlottedRegex& skip) const;
  void Mask(Skipped& skipped, std::size_t from, const SlottedRegex& skip);
  std::optional<util::RegexMatchRange> Scan(const Subject& subject, std::size_t from, const SlottedRegex& pattern);

  std::string_view line_;
  std::vector<Skipped> skipped_;
  std::size_t skipped_in_use_ = 0;
  std::vector<Ahead> ahead_;
  std::uint64_t subjects_made_ = 0;
  std::size_t scans_ = 0;
};

inline constexpr std::size_t kMaxRegexMatchesPerLine = 8192;

std::size_t NextCodePointIn(std::string_view text, std::size_t offset);

void AppendNonEmptyMatches(std::string_view text, const SlottedRegex& pattern, bool at_line_start,
                           std::vector<util::RegexMatchRange>& matches);

}
