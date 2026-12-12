#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace microide::workspace {

inline constexpr std::size_t kFindWidgetMaxToggles = 4;

enum class BufferFindToggle : std::size_t {
  MatchCase = 0,
  WholeWord = 1,
  Regex = 2,
  InSelection = 3,
  Count = 4,
};
inline constexpr std::size_t kBufferFindToggleCount = static_cast<std::size_t>(BufferFindToggle::Count);
static_assert(kBufferFindToggleCount <= kFindWidgetMaxToggles);
inline constexpr std::size_t kTerminalFindToggleCount = 2;

enum class FindWidgetKind : std::uint8_t {
  Buffer,
  Terminal,
};

struct FindWidgetLayout {
  SDL_FRect widget{};
  SDL_FRect disclosure{};
  SDL_FRect search_frame{};
  SDL_FRect search_field{};
  SDL_FRect replace_field{};
  SDL_FRect count_rect{};
  std::array<SDL_FRect, kFindWidgetMaxToggles> toggle_buttons{};
  std::size_t toggle_count = 0;
  SDL_FRect prev_button{};
  SDL_FRect next_button{};
  SDL_FRect close_button{};
  SDL_FRect replace_button{};
  SDL_FRect replace_all_button{};
  bool replace_mode = false;
};

SDL_FRect ComputeFindWidgetRect(const SDL_FRect& area, bool replace_mode, std::optional<SDL_FRect> bounds = std::nullopt);
FindWidgetLayout ComputeFindWidgetLayout(const SDL_FRect& area,
                                         FindWidgetKind kind,
                                         bool replace_mode,
                                         std::optional<SDL_FRect> bounds = std::nullopt);
FindWidgetLayout ComputeBufferFindWidgetLayout(const SDL_FRect& editor_area, bool replace_mode);

void AppendFindCountText(std::string& out, std::size_t selected_index, std::size_t match_count, bool more);

}
