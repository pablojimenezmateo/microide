#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "terminal/TerminalSession.h"

namespace microide::workspace {

terminal::TerminalSession::MouseButton TerminalMouseButtonFromSdl(Uint8 button);

inline constexpr std::size_t kDefaultLastTerminalCommandMaxLines = 20000;
inline constexpr std::size_t kDefaultLastTerminalCommandMaxBytes = 8u * 1024u * 1024u;

std::string BuildLastTerminalCommandTranscript(
    const std::vector<std::string>& rows,
    std::string_view trimmed_prompt_prefix,
    std::string_view invocation_first_line,
    bool source_truncated,
    std::size_t max_bytes = kDefaultLastTerminalCommandMaxBytes);

}
