#pragma once

#include <algorithm>

#include <SDL3/SDL.h>

namespace microide::editor {

inline constexpr float kGutterDiagnosticInset = 2.0f;

inline constexpr float kGutterMarkerInset = 4.0f;

inline constexpr float kGutterMarkerMaxExtent = 12.0f;

inline SDL_FRect GutterMarkerRect(float gutter_x, float y, float line_height) {
  const float extent = std::clamp(line_height * 0.55f, 6.0f, kGutterMarkerMaxExtent);
  return SDL_FRect{gutter_x + kGutterMarkerInset, y + std::max(0.0f, (line_height - extent) * 0.5f), extent, extent};
}

inline constexpr float kGutterLineNumberGap = 6.0f;

inline constexpr float kGutterLineNumberInset =
    kGutterMarkerInset + kGutterMarkerMaxExtent + kGutterLineNumberGap;

inline constexpr float kGutterFoldGap = 6.0f;

inline constexpr float kGutterFoldMarkerSize = 8.0f;
inline constexpr float kGutterFoldRightPad = 6.0f;
inline constexpr float kGutterFoldHitWidth = 18.0f;
inline constexpr float kGutterFoldColumnWidth = kGutterFoldMarkerSize + kGutterFoldRightPad;

inline constexpr float kGutterFoldHitLeft(float gutter_x, float gutter_width) {
  return gutter_x + gutter_width - kGutterFoldHitWidth;
}

}
