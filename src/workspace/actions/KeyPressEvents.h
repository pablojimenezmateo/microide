#pragma once

#include <functional>

#include <SDL3/SDL.h>

namespace microide::workspace {

using EventDispatch = std::function<void(const SDL_Event&)>;

void DispatchKeyPress(SDL_Keycode key, SDL_Keymod modifiers, const EventDispatch& dispatch);

}
