#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace microide::workspace {

struct PickerMatchSpan {
  std::uint32_t start = 0;
  std::uint32_t length = 0;
};

enum class PickerMatchRule : std::uint8_t { None, Fuzzy, Substring, EveryWord, Completion };

void AppendPickerMatchSpans(std::string_view label, std::string_view folded_query, PickerMatchRule rule,
                            std::vector<PickerMatchSpan>& out);

}
