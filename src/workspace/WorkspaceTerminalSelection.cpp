#include "workspace/WorkspaceTerminalSelection.h"

#include "util/StringUtil.h"

namespace microide::workspace {

terminal::TerminalSession::MouseButton TerminalMouseButtonFromSdl(Uint8 button) {
  switch (button) {
    case SDL_BUTTON_LEFT:
      return terminal::TerminalSession::MouseButton::Left;
    case SDL_BUTTON_MIDDLE:
      return terminal::TerminalSession::MouseButton::Middle;
    case SDL_BUTTON_RIGHT:
      return terminal::TerminalSession::MouseButton::Right;
    default:
      return terminal::TerminalSession::MouseButton::None;
  }
}

std::string BuildLastTerminalCommandTranscript(
    const std::vector<std::string>& rows,
    std::string_view trimmed_prompt_prefix,
    std::string_view invocation_first_line,
    bool source_truncated,
    std::size_t max_bytes) {
  std::size_t end_row = rows.size();
  while (end_row > 0 && rows[end_row - 1].empty()) {
    --end_row;
  }
  if (end_row == 0) {
    return {};
  }

  const std::string& last_line = rows[end_row - 1];
  if ((!trimmed_prompt_prefix.empty() &&
       (last_line == trimmed_prompt_prefix || last_line.starts_with(trimmed_prompt_prefix))) ||
      (!last_line.empty() && invocation_first_line.size() > last_line.size() &&
       invocation_first_line.starts_with(last_line))) {
    --end_row;
    while (end_row > 0 && rows[end_row - 1].empty()) {
      --end_row;
    }
  }
  if (end_row == 0) {
    return {};
  }

  std::string transcript;
  for (std::size_t row = 0; row < end_row; ++row) {
    if (!transcript.empty()) {
      transcript.push_back('\n');
    }
    transcript += rows[row];
    if (transcript.size() >= max_bytes) {
      transcript.resize(util::Utf8ByteBudgetPrefixLength(transcript, max_bytes));
      transcript += "\n[output truncated]";
      return transcript;
    }
  }
  if (source_truncated) {
    transcript += "\n[output truncated]";
  }
  return transcript;
}

}
