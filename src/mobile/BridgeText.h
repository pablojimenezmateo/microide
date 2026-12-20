#pragma once

#include <cstdlib>
#include <cstring>
#include <string_view>

namespace microide::mobile {

inline char* BridgeText(std::string_view text) {
  char* out = static_cast<char*>(std::malloc(text.size() + 1));
  if (out != nullptr) {
    std::memcpy(out, text.data(), text.size());
    out[text.size()] = '\0';
  }
  return out;
}

}
