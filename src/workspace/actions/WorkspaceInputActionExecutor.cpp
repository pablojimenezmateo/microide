#include "workspace/actions/ActionHandler.h"

#include <optional>
#include <string>
#include <string_view>

#include <SDL3/SDL.h>

#include "util/Parse.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

constexpr std::string_view kComposeUsage =
    "usage: compose edit <start> <length> <text>, compose commit <text>, or compose cancel";
constexpr std::string_view kPointerUsage =
    "usage: pointer [mods+]<move|down|up|click|wheel> <x> <y> [button|notches] [clicks], "
    "or pointer drop <x> <y> <path>";

std::optional<int> CountArgument(const ActionCall& call, std::size_t at, int most) {
  const std::optional<int> count = call.args.size() > at ? util::ParseInt(call.args[at]) : std::optional<int>(1);
  return count.has_value() && *count >= 1 && *count <= most ? count : std::nullopt;
}

Outcome PressKey(const ActionCall& call) {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod modifiers = SDL_KMOD_NONE;
  if (call.args.empty() || !ParseKeyChord(call.args[0], &key, &modifiers)) {
    return Outcome::Rejected("usage: key <chord> [count], e.g. key enter, key shift+tab 2");
  }
  const std::optional<int> count = CountArgument(call, 1, 1000);
  if (!count.has_value()) {
    return Outcome::Rejected("key: count must be 1-1000");
  }
  for (int i = 0; i < *count; ++i) {
    call.context.PressKey(key, modifiers);
  }
  return Outcome::Handled();
}

void ShowComposition(const ActionCall& call, const std::string& text, Sint32 start, Sint32 length) {
  SDL_Event event{};
  event.type = SDL_EVENT_TEXT_EDITING;
  event.edit.text = text.c_str();
  event.edit.start = start;
  event.edit.length = length;
  call.context.InjectInputEvent(event, SDL_KMOD_NONE);
}

Outcome EditComposition(const ActionCall& call) {
  const std::string text = JoinCommandArguments(call.args, 3);
  const std::optional<int> start = call.args.size() > 2 ? util::ParseInt(call.args[1]) : std::nullopt;
  const std::optional<int> length = call.args.size() > 2 ? util::ParseInt(call.args[2]) : std::nullopt;
  if (!start.has_value() || !length.has_value() || text.empty()) {
    return Outcome::Rejected(std::string(kComposeUsage));
  }
  ShowComposition(call, text, *start, *length);
  return Outcome::HandledIf(call.context.CompositionInFlight(),
                            "nothing here takes a composition: no text input is active");
}

void CommitText(const ActionCall& call, const std::string& text) {
  SDL_Event event{};
  event.type = SDL_EVENT_TEXT_INPUT;
  event.text.text = text.c_str();
  call.context.InjectInputEvent(event, SDL_KMOD_NONE);
}

Outcome Compose(const ActionCall& call) {
  const std::string verb = call.args.empty() ? std::string() : util::ToLowerAscii(call.args[0]);
  if (verb == "edit") {
    return EditComposition(call);
  }
  const std::string text = JoinCommandArguments(call.args, 1);
  const bool commits = verb == "commit" && !text.empty();
  if (!commits && (verb != "cancel" || call.args.size() != 1)) {
    return Outcome::Rejected(std::string(kComposeUsage));
  }
  if (commits) {
    CommitText(call, text);
  }
  ShowComposition(call, std::string(), 0, 0);
  return Outcome::Handled();
}

std::optional<Uint8> ParseButton(std::string_view name) {
  const std::string lower = util::ToLowerAscii(name);
  if (lower == "left" || lower == "1") {
    return SDL_BUTTON_LEFT;
  }
  if (lower == "middle" || lower == "2") {
    return SDL_BUTTON_MIDDLE;
  }
  if (lower == "right" || lower == "3") {
    return SDL_BUTTON_RIGHT;
  }
  return std::nullopt;
}

struct PointerInput {
  const ActionCall& call;
  std::string verb;
  SDL_Keymod modifiers = SDL_KMOD_NONE;
  float x = 0.0f;
  float y = 0.0f;

  void Move(SDL_MouseButtonFlags held) const {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.x = x;
    event.motion.y = y;
    event.motion.state = held;
    call.context.InjectInputEvent(event, modifiers);
  }

  void Press(Uint8 button, bool down, int clicks) const {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = button;
    event.button.down = down;
    event.button.clicks = static_cast<Uint8>(clicks);
    event.button.x = x;
    event.button.y = y;
    call.context.InjectInputEvent(event, modifiers);
  }
};

Outcome DropFile(const PointerInput& pointer) {
  const ActionCall& call = pointer.call;
  if (call.args.size() < 4 || call.args[3].empty()) {
    return Outcome::Rejected("usage: pointer drop <x> <y> <path>");
  }
  pointer.Move(0);
  SDL_Event event{};
  event.type = SDL_EVENT_DROP_FILE;
  event.drop.x = pointer.x;
  event.drop.y = pointer.y;
  event.drop.data = call.args[3].c_str();
  call.context.InjectInputEvent(event, pointer.modifiers);
  return Outcome::Handled();
}

Outcome TurnWheel(const PointerInput& pointer) {
  const ActionCall& call = pointer.call;
  const std::optional<int> notches = call.args.size() > 3 ? util::ParseInt(call.args[3]) : std::optional<int>(1);
  if (!notches.has_value() || *notches == 0 || *notches < -100 || *notches > 100) {
    return Outcome::Rejected("pointer: wheel notches are -100..100, not 0 (positive scrolls down)");
  }
  pointer.Move(0);
  SDL_Event event{};
  event.type = SDL_EVENT_MOUSE_WHEEL;
  event.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
  event.wheel.y = static_cast<float>(-*notches);
  event.wheel.integer_y = -*notches;
  event.wheel.mouse_x = pointer.x;
  event.wheel.mouse_y = pointer.y;
  call.context.InjectInputEvent(event, pointer.modifiers);
  return Outcome::Handled();
}

Outcome UseButton(const PointerInput& pointer) {
  const ActionCall& call = pointer.call;
  const std::optional<Uint8> named = call.args.size() > 3 ? ParseButton(call.args[3]) : std::nullopt;
  if (call.args.size() > 3 && !named.has_value()) {
    return Outcome::Rejected("pointer: button is left, middle or right");
  }
  const std::optional<int> clicks = CountArgument(call, 4, 3);
  if (!clicks.has_value()) {
    return Outcome::Rejected("pointer: clicks must be 1-3");
  }
  if (pointer.verb == "move") {
    pointer.Move(named.has_value() ? SDL_BUTTON_MASK(*named) : 0);
    return Outcome::Handled();
  }
  const Uint8 button = named.value_or(SDL_BUTTON_LEFT);
  pointer.Move(pointer.verb == "up" ? SDL_BUTTON_MASK(button) : 0);
  if (pointer.verb != "click") {
    pointer.Press(button, pointer.verb == "down", *clicks);
    return Outcome::Handled();
  }
  for (int count = 1; count <= *clicks; ++count) {
    pointer.Press(button, true, count);
    pointer.Press(button, false, count);
  }
  return Outcome::Handled();
}

bool ParseModifiers(std::string_view chord, SDL_Keymod* modifiers) {
  SDL_Keycode ignored = SDLK_UNKNOWN;
  return chord.empty() || ParseKeyChord(std::string(chord) + "a", &ignored, modifiers);
}

Outcome UsePointer(const ActionCall& call) {
  if (call.args.size() < 3) {
    return Outcome::Rejected(std::string(kPointerUsage));
  }
  const std::string_view chord = call.args[0];
  const std::size_t verb_at = chord.rfind('+') + 1;
  PointerInput pointer{.call = call, .verb = util::ToLowerAscii(chord.substr(verb_at))};
  if (!ParseModifiers(chord.substr(0, verb_at), &pointer.modifiers)) {
    return Outcome::Rejected(std::string(kPointerUsage));
  }
  const std::optional<float> x = util::ParseFloat(call.args[1]);
  const std::optional<float> y = util::ParseFloat(call.args[2]);
  if (!x.has_value() || !y.has_value()) {
    return Outcome::Rejected("pointer: x and y are numbers (layout units)");
  }
  pointer.x = *x;
  pointer.y = *y;
  if (pointer.verb == "drop") {
    return DropFile(pointer);
  }
  if (pointer.verb == "wheel") {
    return TurnWheel(pointer);
  }
  const bool button = pointer.verb == "move" || pointer.verb == "down" || pointer.verb == "up" || pointer.verb == "click";
  return button ? UseButton(pointer) : Outcome::Rejected(std::string(kPointerUsage));
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(PressKey, {Id::PressKey});
  table.Assign(Compose, {Id::Compose});
  table.Assign(UsePointer, {Id::Pointer});
  return table;
}();

}

ActionHandler InputActionHandler(ActionId id) { return kHandlers[id]; }

}
