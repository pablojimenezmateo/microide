#include "mobile/ShownText.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include "mobile/Utf16.h"
#include "util/StringUtil.h"

namespace microide::mobile {

namespace {

struct Place {
  std::size_t in_bytes = 0;
  std::size_t in_shown = 0;
};

template <typename Reached>
Place Walk(std::string_view bytes, const Reached& reached) {
  Place at;
  std::string one;
  while (at.in_bytes < bytes.size()) {
    const std::size_t size = std::max<std::size_t>(util::Utf8SequenceLength(bytes, at.in_bytes), 1);
    one.clear();
    util::AppendUtf8(one, util::DecodeUtf8Codepoint(bytes.substr(at.in_bytes, size)));
    if (reached(at, one.size())) {
      break;
    }
    at.in_bytes += size;
    at.in_shown += one.size();
  }
  return at;
}

std::size_t SharedStart(std::string_view left, std::string_view right) {
  return static_cast<std::size_t>(std::distance(left.begin(), std::ranges::mismatch(left, right).in1));
}

std::size_t SharedEnd(std::string_view left, std::string_view right) {
  return static_cast<std::size_t>(
      std::distance(left.rbegin(), std::mismatch(left.rbegin(), left.rend(), right.rbegin(), right.rend()).first));
}

}

std::string ShownText(std::string_view bytes) {
  std::string shown;
  shown.reserve(bytes.size());
  ForEachCodepoint(bytes, [&](char32_t codepoint) { util::AppendUtf8(shown, codepoint); });
  return shown;
}

std::string WithShownEdit(std::string_view bytes, std::string_view shown, std::string_view edited) {
  const std::size_t start = SharedStart(shown, edited);
  const std::size_t rest = std::min(shown.size(), edited.size()) - start;
  const std::size_t end = shown.size() - std::min(rest, SharedEnd(shown, edited));
  const Place first = Walk(bytes, [&](const Place& at, std::size_t width) { return at.in_shown + width > start; });
  const Place last = Walk(bytes, [&](const Place& at, std::size_t) { return at.in_shown >= end; });
  std::string result(bytes.substr(0, first.in_bytes));
  result += edited.substr(first.in_shown, edited.size() - (shown.size() - last.in_shown) - first.in_shown);
  result += bytes.substr(last.in_bytes);
  return result;
}

}
