#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "util/RegexUtil.h"

namespace microide::tests::architecture {

class SourcePattern {
 public:
  enum class Option : std::uint32_t {
    None = 0,
    IgnoreCase = PCRE2_CASELESS,
    Multiline = PCRE2_MULTILINE,
  };

  explicit SourcePattern(const std::string& pattern, Option option = Option::None);

 private:
  friend class SourceMatch;

  util::CompiledRegex compiled_;
};

class SourceMatch {
 public:
  struct Group {
    bool matched = false;
    std::string_view text;

    std::string str() const { return std::string(text); }
  };

  bool Find(std::string_view subject, const SourcePattern& pattern, std::size_t from, bool allow_empty = true);

  bool found() const { return !groups_.empty(); }
  Group operator[](std::size_t group) const;
  std::string str(std::size_t group = 0) const { return (*this)[group].str(); }
  std::ptrdiff_t position(std::size_t group = 0) const;
  std::ptrdiff_t length(std::size_t group = 0) const {
    return static_cast<std::ptrdiff_t>((*this)[group].text.size());
  }

 private:
  struct Span {
    std::size_t begin = std::string_view::npos;
    std::size_t end = std::string_view::npos;
  };

  std::string_view subject_;
  std::vector<Span> groups_;
};

class SourceMatchIterator {
 public:
  using iterator_category = std::forward_iterator_tag;
  using value_type = SourceMatch;
  using difference_type = std::ptrdiff_t;
  using pointer = const SourceMatch*;
  using reference = const SourceMatch&;

  SourceMatchIterator() = default;
  template <typename Iterator>
  SourceMatchIterator(Iterator first, Iterator last, const SourcePattern& pattern)
      : subject_(first, last), pattern_(&pattern) {
    (void)match_.Find(subject_, pattern, 0);
  }

  reference operator*() const { return match_; }
  pointer operator->() const { return &match_; }
  SourceMatchIterator& operator++();
  bool operator==(const SourceMatchIterator& other) const;

 private:
  std::string_view subject_;
  const SourcePattern* pattern_ = nullptr;
  SourceMatch match_;
};

bool Search(std::string_view text, const SourcePattern& pattern);
bool Search(std::string_view text, SourceMatch& match, const SourcePattern& pattern);
bool MatchesWhole(std::string_view text, const SourcePattern& pattern);
bool MatchesWhole(std::string_view text, SourceMatch& match, const SourcePattern& pattern);
std::string EraseMatches(std::string_view text, const SourcePattern& pattern);

}
