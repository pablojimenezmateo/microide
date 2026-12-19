#pragma once

#include <SDL3/SDL.h>

#include "terminal/TerminalCell.h"

namespace microide::workspace {

SDL_FRect TerminalCursorShapeRect(SDL_FRect cell, terminal::TerminalCursorShape shape);

}
