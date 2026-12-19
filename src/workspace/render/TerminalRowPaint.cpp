#include "workspace/render/TerminalRowPaint.h"

#include <algorithm>
#include <cmath>

namespace microide::workspace {

SDL_FRect TerminalCursorShapeRect(SDL_FRect cell, terminal::TerminalCursorShape shape) {
  switch (shape) {
    case terminal::TerminalCursorShape::Bar:
      cell.w = std::min(cell.w, std::max(2.0f, std::round(cell.w / 8.0f)));
      break;
    case terminal::TerminalCursorShape::Underline: {
      const float thickness = std::min(cell.h, std::max(2.0f, std::round(cell.h / 10.0f)));
      cell.y += cell.h - thickness;
      cell.h = thickness;
      break;
    }
    case terminal::TerminalCursorShape::Block:
      break;
  }
  return cell;
}

}
