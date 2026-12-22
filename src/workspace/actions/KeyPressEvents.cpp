#include "workspace/actions/KeyPressEvents.h"

#include <ranges>

namespace microide::workspace {

namespace {

struct ModifierKey {
  SDL_Keymod mask;
  SDL_Keycode key;
};

constexpr ModifierKey kModifierKeys[] = {
    {SDL_KMOD_CTRL, SDLK_LCTRL},
    {SDL_KMOD_SHIFT, SDLK_LSHIFT},
    {SDL_KMOD_ALT, SDLK_LALT},
    {SDL_KMOD_GUI, SDLK_LGUI},
};

SDL_Event KeyEvent(SDL_Keycode key, SDL_Keymod held, bool down) {
  SDL_Event event{};
  event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  event.key.key = key;
  event.key.mod = held;
  event.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
  event.key.down = down;
  return event;
}

SDL_Keycode TypedKey(SDL_Keycode key, SDL_Keymod modifiers) {
  if ((modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
    return SDLK_UNKNOWN;
  }
  return (modifiers & SDL_KMOD_SHIFT) != 0
             ? SDL_GetKeyFromScancode(SDL_GetScancodeFromKey(key, nullptr), SDL_KMOD_SHIFT, false)
             : key;
}

void DispatchTypedText(SDL_Keycode typed, const EventDispatch& dispatch) {
  if (typed < 0x20 || typed >= 0x7F) {
    return;
  }
  const char text[2] = {static_cast<char>(typed), '\0'};
  SDL_Event event{};
  event.type = SDL_EVENT_TEXT_INPUT;
  event.text.text = text;
  dispatch(event);
}

}

void DispatchKeyPress(SDL_Keycode key, SDL_Keymod modifiers, const EventDispatch& dispatch) {
  SDL_Keymod held = SDL_KMOD_NONE;
  for (const ModifierKey& modifier : kModifierKeys) {
    if ((modifiers & modifier.mask) != 0) {
      held = static_cast<SDL_Keymod>(held | (modifiers & modifier.mask));
      dispatch(KeyEvent(modifier.key, held, true));
    }
  }
  dispatch(KeyEvent(key, modifiers, true));
  DispatchTypedText(TypedKey(key, modifiers), dispatch);
  dispatch(KeyEvent(key, modifiers, false));
  for (const ModifierKey& modifier : std::views::reverse(kModifierKeys)) {
    if ((modifiers & modifier.mask) != 0) {
      held = static_cast<SDL_Keymod>(held & ~(modifiers & modifier.mask));
      dispatch(KeyEvent(modifier.key, held, false));
    }
  }
}

}
