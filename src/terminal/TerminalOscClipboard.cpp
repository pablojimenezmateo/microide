#include "terminal/TerminalOscClipboard.h"

#include "terminal/TerminalBase64.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <string>

namespace microide::terminal {

void AssignSanitizedOscTitle(std::string& title, std::string_view text) {
  constexpr std::size_t kMaxOscTitleBytes = 256;
  title.clear();
  for (unsigned char character : text) {
    if (character < 0x20 || character == 0x7f) {
      continue;
    }
    title.push_back(static_cast<char>(character));
    if (title.size() > kMaxOscTitleBytes) {
      break;
    }
  }
  title.resize(util::Utf8ByteBudgetPrefixLength(title, kMaxOscTitleBytes));
  const std::size_t last = title.find_last_not_of(' ');
  title.erase(last == std::string::npos ? 0 : last + 1);
  title.erase(0, title.find_first_not_of(' '));
}

std::optional<std::string> DecodeOsc52ClipboardPayload(std::string_view osc_body) {
  if (osc_body.empty() || osc_body.front() != ']') {
    return std::nullopt;
  }

  const std::string_view body = osc_body.substr(1);
  const std::size_t separator = body.find(';');
  if (separator == std::string_view::npos) {
    return std::nullopt;
  }

  const std::string_view command = body.substr(0, separator);
  if (command != "52") {
    return std::nullopt;
  }

  const std::string_view remainder = body.substr(separator + 1);
  const std::size_t second_separator = remainder.find(';');
  if (second_separator == std::string_view::npos) {
    return std::nullopt;
  }

  const std::string_view selection = remainder.substr(0, second_separator);
  const std::string_view encoded = remainder.substr(second_separator + 1);
  if ((!selection.empty() && selection != "c") || encoded == "?") {
    return std::nullopt;
  }

  const auto decoded = DecodeBase64(encoded);
  if (!decoded.has_value() || !ClipboardPayloadIsText(*decoded)) {
    return std::nullopt;
  }
  return *decoded;
}

}
