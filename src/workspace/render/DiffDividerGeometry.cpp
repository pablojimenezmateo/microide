#include "workspace/render/DiffDividerGeometry.h"

#include <algorithm>

#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

namespace {

SDL_FRect CenteredGrabRect(const SDL_FRect& editor_surface, float top, float divider_left,
                           float divider_width) {
  const float hit_width = std::max(kDiffDividerHitWidth, divider_width);
  const float center_x = divider_left + divider_width * 0.5f;
  const float left = std::max(editor_surface.x, center_x - hit_width * 0.5f);
  const float right = std::min(editor_surface.x + editor_surface.w, center_x + hit_width * 0.5f);
  return MakeRect(left, top, std::max(0.0f, right - left),
                  std::max(0.0f, editor_surface.y + editor_surface.h - top));
}

}

float DiffDividerTop(const SDL_FRect& editor_surface, float columns_header_y) {
  return std::max(editor_surface.y, columns_header_y - 1.0f);
}

SDL_FRect CompareDividerHitRect(const SDL_FRect& editor_surface, const workspace::CompareSurfaceLayout& surface) {
  return CenteredGrabRect(editor_surface, DiffDividerTop(editor_surface, surface.header_y), surface.center_x,
                          surface.divider_width);
}

std::array<SDL_FRect, 2> MergeDividerHitRects(const SDL_FRect& editor_surface,
                                              const workspace::MergeSurfaceLayout& surface) {
  const float top = DiffDividerTop(editor_surface, surface.header_y);
  return {
      CenteredGrabRect(editor_surface, top, surface.center_x - surface.divider_width, surface.divider_width),
      CenteredGrabRect(editor_surface, top, surface.right_x - surface.divider_width, surface.divider_width),
  };
}

}
