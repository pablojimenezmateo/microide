#include "TestSupport.h"

#include "util/Parse.h"

#include "editor/PluginDecorationStore.h"
#include "editor/PluginSurfaceStore.h"
#include "plugin/PluginHost.h"
#include "plugin/PluginRegistryInterop.h"
#include "render/PluginDisplayList.h"

#include <cstddef>
#include <unordered_map>

#include <variant>
#include "workspace/registries/WorkspaceFileIconRegistry.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/registries/WorkspaceStatusRegistry.h"
#include "support/PluginQueries.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::plugin::PluginHost;
using microide::workspace::BuiltinKeybindingSpecs;
using microide::workspace::BuiltinSettingSpecs;
using microide::workspace::BuiltinSidebarViewSpecs;
using microide::workspace::ContributedMenuItems;
using microide::workspace::DefaultSettingValue;
using microide::workspace::FindBuiltinKeybinding;
using microide::workspace::FindBuiltinKeybindingByKey;
using microide::workspace::FindBuiltinSettingSpec;
using microide::workspace::FindKeybinding;
using microide::workspace::FormatKeyChord;
using microide::workspace::KeybindingContext;
using microide::workspace::MenuId;
using microide::workspace::OrderedSidebarViews;
using microide::workspace::ParseKeyChord;
using microide::workspace::ParseSettingValue;
using microide::workspace::PersistedProjectConfigState;
using microide::workspace::PersistedUserConfigState;
using microide::workspace::ResolveKeybindings;
using microide::workspace::ResolveStatusItems;
using microide::workspace::SerializeSettingValue;
using microide::workspace::StatusItemCache;
using microide::workspace::StatusTone;
using microide::workspace::WorkspaceFileIconRegistry;
using microide::workspace::SettingType;

void TestKeybindingRegistryBuiltinsNonEmpty() {
  Expect(!BuiltinKeybindingSpecs().empty(),
         "BuiltinKeybindingSpecs should be non-empty");
}

void TestKeybindingRegistryFindById() {
  const auto* spec = FindBuiltinKeybinding("save");
  Expect(spec != nullptr, "should find built-in keybinding 'save'");
  Expect(spec->action == microide::workspace::ActionId::Save,
         "save keybinding should map to ActionId::Save");
}

void TestKeybindingRegistryFindUnknown() {
  Expect(FindBuiltinKeybinding("no-such-binding") == nullptr,
         "unknown keybinding id should return nullptr");
}


void TestBuiltinKeybindingsDoNotShadowEachOther() {
  using microide::workspace::KeybindingContext;
  using microide::workspace::ResolveKeybindings;
  const auto bindings = ResolveKeybindings(std::vector<microide::plugin::PluginHost::ContributedKeybinding>{});
  std::string offenders;
  for (std::size_t i = 0; i < bindings.size(); ++i) {
    for (std::size_t j = i + 1; j < bindings.size(); ++j) {
      const auto& a = bindings[i];
      const auto& b = bindings[j];
      if (a.key != b.key || microide::workspace::NormalizedKeyModifiers(a.modifiers) !=
                                microide::workspace::NormalizedKeyModifiers(b.modifiers) ||
          a.leader_key != b.leader_key ||
          microide::workspace::NormalizedKeyModifiers(a.leader_modifiers) !=
              microide::workspace::NormalizedKeyModifiers(b.leader_modifiers)) {
        continue;
      }
      if (!microide::workspace::KeybindingContextsOverlap(a.context, a.skips_terminal, b.context,
                                                          b.skips_terminal)) {
        continue;
      }
      if (b.shares_chord) {
        continue;
      }
      offenders += a.id + " vs " + b.id + " (" + microide::workspace::FormatBindingKeys(a) + "); ";
    }
  }
  for (const auto& single : bindings) {
    if (single.leader_key != SDLK_UNKNOWN) {
      continue;
    }
    for (const auto& chord : bindings) {
      if (chord.leader_key == single.key &&
          microide::workspace::NormalizedKeyModifiers(chord.leader_modifiers) ==
              microide::workspace::NormalizedKeyModifiers(single.modifiers) &&
          microide::workspace::KeybindingContextsOverlap(single.context, single.skips_terminal,
                                                          chord.context, chord.skips_terminal)) {
        offenders += single.id + " takes the leader of " + chord.id + "; ";
      }
    }
  }
  Expect(offenders.empty(), ("built-in bindings shadow each other: " + offenders).c_str());
}

void TestKeybindingContextsOverlapFollowsDispatch() {
  using microide::workspace::KeybindingContext;
  using microide::workspace::KeybindingContextsOverlap;
  Expect(KeybindingContextsOverlap(KeybindingContext::Global, false, KeybindingContext::Editor, false),
         "a Global binding is active with the editor focused");
  Expect(KeybindingContextsOverlap(KeybindingContext::Global, false, KeybindingContext::Sidebar, false),
         "and with the tree focused");
  Expect(!KeybindingContextsOverlap(KeybindingContext::Global, false, KeybindingContext::Terminal, false),
         "but not in a focused terminal, which owns the keyboard");
  Expect(KeybindingContextsOverlap(KeybindingContext::Global, true, KeybindingContext::Terminal, false),
         "unless it skips the shell");
  Expect(!KeybindingContextsOverlap(KeybindingContext::Editor, false, KeybindingContext::Sidebar, false),
         "two specific contexts overlap only when equal");
  Expect(KeybindingContextsOverlap(KeybindingContext::Terminal, false, KeybindingContext::Terminal, false),
         "a context overlaps itself");
}

void TestParseKeyChordSingleKey() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(ParseKeyChord("F8", &key, &mods), "ParseKeyChord should succeed for F8");
  Expect(key != SDLK_UNKNOWN, "F8 should resolve to a valid keycode");
  Expect(mods == SDL_KMOD_NONE, "F8 should have no modifiers");
}

void TestParseKeyChordNamesTheKeysADriverSends() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(ParseKeyChord("Menu", &key, &mods) && key == SDLK_APPLICATION && mods == SDL_KMOD_NONE,
         "Menu is the context-menu key X11 reports as SDLK_APPLICATION");
  Expect(ParseKeyChord("ctrl+KP_Add", &key, &mods) && key == SDLK_KP_PLUS && mods == SDL_KMOD_CTRL,
         "KP_Add is the keypad's plus");
  Expect(ParseKeyChord("ctrl+KP_Subtract", &key, &mods) && key == SDLK_KP_MINUS && mods == SDL_KMOD_CTRL,
         "KP_Subtract is the keypad's minus");
}

void TestParseKeyChordResolvesKeycodesByName() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(ParseKeyChord("ctrl+z", &key, &mods) && key == SDLK_Z, "z is SDLK_Z");
  Expect(ParseKeyChord("Ctrl+Y", &key, &mods) && key == SDLK_Y, "Y is SDLK_Y, case-insensitive");
  Expect(ParseKeyChord("alt+1", &key, &mods) && key == SDLK_1 && (mods & SDL_KMOD_ALT) != 0,
         "a digit is its keycode");
  Expect(ParseKeyChord("ctrl+-", &key, &mods) && key == SDLK_MINUS, "'-' is SDLK_MINUS");
  Expect(ParseKeyChord("ctrl+=", &key, &mods) && key == SDLK_EQUALS, "'=' is SDLK_EQUALS");
  Expect(ParseKeyChord("ctrl+[", &key, &mods) && key == SDLK_LEFTBRACKET, "'[' is its keycode");
  Expect(ParseKeyChord("ctrl+/", &key, &mods) && key == SDLK_SLASH, "'/' is SDLK_SLASH");
  Expect(ParseKeyChord("ctrl+`", &key, &mods) && key == SDLK_GRAVE, "'`' is SDLK_GRAVE");
  Expect(ParseKeyChord("F12", &key, &mods) && key == SDLK_F12, "F12 is SDLK_F12");
  Expect(ParseKeyChord("shift+enter", &key, &mods) && key == SDLK_RETURN &&
             (mods & SDL_KMOD_SHIFT) != 0,
         "enter is SDLK_RETURN");
  Expect(ParseKeyChord("escape", &key, &mods) && key == SDLK_ESCAPE, "escape is SDLK_ESCAPE");
  Expect(ParseKeyChord("ctrl+pagedown", &key, &mods) && key == SDLK_PAGEDOWN,
         "pagedown is SDLK_PAGEDOWN");
  Expect(ParseKeyChord("super+space", &key, &mods) && key == SDLK_SPACE &&
             (mods & SDL_KMOD_GUI) != 0,
         "space is SDLK_SPACE and super is the GUI modifier");
  Expect(!ParseKeyChord("ctrl+nosuchkey", &key, &mods), "an unknown key name fails");
  Expect(!ParseKeyChord("ctrl+", &key, &mods), "a trailing modifier with no key fails");
}

void TestParseKeyChordWithModifiers() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(ParseKeyChord("Ctrl+S", &key, &mods), "ParseKeyChord should succeed for Ctrl+S");
  Expect(key != SDLK_UNKNOWN, "Ctrl+S key should be valid");
  Expect((mods & SDL_KMOD_CTRL) != 0, "Ctrl+S should have Ctrl modifier");
}

void TestParseKeyChordMultipleModifiers() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(ParseKeyChord("Ctrl+Shift+F", &key, &mods),
         "ParseKeyChord should succeed for Ctrl+Shift+F");
  Expect((mods & SDL_KMOD_CTRL) != 0, "should have Ctrl");
  Expect((mods & SDL_KMOD_SHIFT) != 0, "should have Shift");
}

void TestParseKeyChordInvalid() {
  SDL_Keycode key = SDLK_UNKNOWN;
  SDL_Keymod mods = SDL_KMOD_NONE;
  Expect(!ParseKeyChord("NotAKey", &key, &mods),
         "ParseKeyChord should fail for unknown key name");
}

void TestFormatKeyChordRoundTrip() {
  std::size_t checked = 0;
  for (const microide::workspace::KeybindingSpec& spec : BuiltinKeybindingSpecs()) {
    if (spec.key == SDLK_UNKNOWN) {
      continue;
    }
    const std::string formatted = FormatKeyChord(spec.key, spec.modifiers);
    SDL_Keycode key = SDLK_UNKNOWN;
    SDL_Keymod mods = SDL_KMOD_NONE;
    Expect(ParseKeyChord(formatted, &key, &mods),
           "the formatted chord of '" + std::string(spec.id) + "' must parse: " + formatted);
    Expect(key == spec.key,
           "the formatted chord of '" + std::string(spec.id) + "' must name its key: " + formatted);
    Expect(microide::workspace::NormalizedKeyModifiers(mods) ==
               microide::workspace::NormalizedKeyModifiers(spec.modifiers),
           "the formatted chord of '" + std::string(spec.id) + "' must keep its modifiers: " +
               formatted);
    ++checked;
  }
  Expect(checked > 50, "the builtin table was enumerated");
  for (int mask = 0; mask < 16; ++mask) {
    SDL_Keymod modifiers = SDL_KMOD_NONE;
    if (mask & 1) modifiers = static_cast<SDL_Keymod>(modifiers | SDL_KMOD_CTRL);
    if (mask & 2) modifiers = static_cast<SDL_Keymod>(modifiers | SDL_KMOD_SHIFT);
    if (mask & 4) modifiers = static_cast<SDL_Keymod>(modifiers | SDL_KMOD_ALT);
    if (mask & 8) modifiers = static_cast<SDL_Keymod>(modifiers | SDL_KMOD_GUI);
    for (const SDL_Keycode key : {SDLK_RETURN, SDLK_KP_ENTER, SDLK_PAGEUP, SDLK_EQUALS, SDLK_A,
                                  SDLK_F12, SDLK_SPACE, SDLK_GRAVE, SDLK_ESCAPE}) {
      const std::string formatted = FormatKeyChord(key, modifiers);
      SDL_Keycode parsed_key = SDLK_UNKNOWN;
      SDL_Keymod parsed_mods = SDL_KMOD_NONE;
      Expect(ParseKeyChord(formatted, &parsed_key, &parsed_mods), "chord parses: " + formatted);
      const SDL_Keycode expected_key = key == SDLK_KP_ENTER ? SDLK_RETURN : key;
      Expect(parsed_key == expected_key && parsed_mods == modifiers,
             "chord round-trips: " + formatted);
    }
  }
}

void TestFindBuiltinKeybindingByKey() {
  const auto* save_spec = FindBuiltinKeybinding("save");
  Expect(save_spec != nullptr, "save spec should exist");
  const auto* found = FindBuiltinKeybindingByKey(save_spec->key, save_spec->modifiers,
                                                  KeybindingContext::Global);
  Expect(found != nullptr, "should find save keybinding by key");
  Expect(found->id == save_spec->id, "found spec should be save");
}

void TestFindBuiltinKeybindingByLeftCtrlKey() {
  const auto* palette_spec = FindBuiltinKeybinding("command-palette");
  Expect(palette_spec != nullptr, "command palette spec should exist");
  const auto* found = FindBuiltinKeybindingByKey(
      palette_spec->key, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT, KeybindingContext::Global);
  Expect(found != nullptr, "left control/shift should match Ctrl+Shift bindings");
  Expect(found->id == palette_spec->id,
         "left modifiers should resolve the command palette shortcut");
}

void TestResolveKeybindingsEmpty() {
  PluginHost host;
  const auto bindings = ResolveKeybindings(host);
  Expect(!bindings.empty(), "resolved keybindings should include at least built-ins");
}

void TestResolveKeybindingsDisabled() {
  PluginHost host;
  const auto all = ResolveKeybindings(host);
  const auto without_save = ResolveKeybindings(host, {"save"});
  Expect(without_save.size() < all.size(), "disabling a keybinding should reduce the count");
  const bool has_save = std::any_of(without_save.begin(), without_save.end(),
                                     [](const auto& rb) { return rb.id == "save"; });
  Expect(!has_save, "disabled keybinding should not appear in resolved list");
}

void TestResolveKeybindingsFindLeftCtrlMatch() {
  PluginHost host;
  const auto bindings = ResolveKeybindings(host);
  const auto* found = FindKeybinding(bindings, SDLK_P, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT,
                                     KeybindingContext::Global);
  Expect(found != nullptr, "resolved bindings should match left-modifier shortcuts");
  Expect(found->id == "command-palette",
         "left modifiers should resolve to the command palette shortcut");
}

void TestFindKeybindingTerminalOwnsGlobalChordsUnlessSkipped() {
  PluginHost host;
  const auto bindings = ResolveKeybindings(host);
  const auto id_at = [&](SDL_Keycode key, SDL_Keymod mods, KeybindingContext context) {
    const auto* found = FindKeybinding(bindings, key, mods, context);
    return found == nullptr ? std::string("<none>") : found->id;
  };
  Expect(id_at(SDLK_O, SDL_KMOD_CTRL, KeybindingContext::Editor) == "open-file",
         "Ctrl+O opens a file from the editor");
  Expect(id_at(SDLK_O, SDL_KMOD_CTRL, KeybindingContext::Sidebar) == "open-file",
         "Ctrl+O opens a file from the sidebar");
  Expect(id_at(SDLK_O, SDL_KMOD_CTRL, KeybindingContext::Terminal) == "<none>",
         "Ctrl+O belongs to the terminal");
  Expect(id_at(SDLK_S, SDL_KMOD_CTRL, KeybindingContext::Terminal) == "<none>",
         "Ctrl+S belongs to the terminal");
  for (const auto& [key, mods, what] :
       {std::tuple<SDL_Keycode, SDL_Keymod, const char*>{SDLK_J, SDL_KMOD_CTRL, "Ctrl+J"},
        {SDLK_P, SDL_KMOD_CTRL, "Ctrl+P"},
        {SDLK_Q, SDL_KMOD_CTRL, "Ctrl+Q"},
        {SDLK_F, SDL_KMOD_CTRL, "Ctrl+F"},
        {SDLK_MINUS, SDL_KMOD_CTRL, "Ctrl+-"},
        {SDLK_COMMA, SDL_KMOD_CTRL, "Ctrl+,"},
        {SDLK_F1, SDL_KMOD_NONE, "F1"},
        {SDLK_F5, SDL_KMOD_NONE, "F5"},
        {SDLK_F6, SDL_KMOD_NONE, "F6"},
        {SDLK_F10, SDL_KMOD_NONE, "F10"},
        {SDLK_LEFT, SDL_KMOD_ALT, "Alt+Left"}}) {
    Expect(id_at(key, mods, KeybindingContext::Terminal) == "<none>",
           std::string(what) + " belongs to the terminal: " + id_at(key, mods, KeybindingContext::Terminal));
  }
  Expect(id_at(SDLK_GRAVE, SDL_KMOD_CTRL, KeybindingContext::Terminal) == "terminal-toggle",
         "Ctrl+` skips the shell");
  Expect(id_at(SDLK_P, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
               KeybindingContext::Terminal) == "command-palette",
         "Ctrl+Shift+P skips the shell");
  Expect(id_at(SDLK_F, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
               KeybindingContext::Terminal) == "terminal-find",
         "a Terminal-context binding still matches in the terminal: Ctrl+Shift+F finds");
  Expect(id_at(SDLK_F, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
               KeybindingContext::Editor) == "project-search",
         "and stays find-in-files everywhere else");
  const auto* builtin = FindBuiltinKeybindingByKey(SDLK_O, SDL_KMOD_CTRL, KeybindingContext::Terminal);
  Expect(builtin == nullptr, "the built-in lookup applies the same terminal rule");

  std::vector<PluginHost::ContributedKeybinding> contributed(2);
  contributed[0].id = "plugin.terminal-ctrl-o";
  contributed[0].key_chord = "Ctrl+O";
  contributed[0].action = "plugin.term";
  contributed[0].context = "terminal";
  contributed[1].id = "plugin.terminal-ctrl-p";
  contributed[1].key_chord = "Ctrl+P";
  contributed[1].action = "plugin.term";
  contributed[1].context = "terminal";
  const auto with_plugin = ResolveKeybindings(contributed);
  const auto* terminal_o = FindKeybinding(with_plugin, SDLK_O, SDL_KMOD_CTRL, KeybindingContext::Terminal);
  Expect(terminal_o != nullptr && terminal_o->id == "plugin.terminal-ctrl-o",
         "a terminal Ctrl+O contribution does not collide with the Global open-file");
  contributed[1].key_chord = "Ctrl+Shift+P";
  const auto with_palette = ResolveKeybindings(contributed);
  const bool has_ctrl_shift_p = std::any_of(with_palette.begin(), with_palette.end(),
                                            [](const auto& rb) { return rb.id == "plugin.terminal-ctrl-p"; });
  Expect(!has_ctrl_shift_p, "a terminal Ctrl+Shift+P contribution collides with the skip-shell palette");
}

void TestBuiltinsActiveInATerminalAreReservedChords() {
  std::string offenders;
  for (const auto& binding :
       ResolveKeybindings(std::vector<PluginHost::ContributedKeybinding>{})) {
    const bool active_in_terminal =
        binding.context == KeybindingContext::Terminal ||
        (binding.context == KeybindingContext::Global && binding.skips_terminal);
    if (active_in_terminal && binding.leader_key == SDLK_UNKNOWN &&
        !microide::workspace::IsTerminalReservedChord(binding.key, binding.modifiers)) {
      offenders += binding.id + " (" + microide::workspace::FormatBindingKeys(binding) + "); ";
    }
  }
  Expect(offenders.empty(), "built-ins that take a key from a focused terminal: " + offenders);
  Expect(microide::workspace::IsTerminalReservedChord(SDLK_C, static_cast<SDL_Keymod>(SDL_KMOD_LCTRL | SDL_KMOD_RSHIFT)),
         "Ctrl+Shift+<key> is reserved, either side's modifiers");
  Expect(!microide::workspace::IsTerminalReservedChord(SDLK_J, SDL_KMOD_CTRL), "Ctrl+J is not");
  Expect(!microide::workspace::IsTerminalReservedChord(SDLK_F5, SDL_KMOD_NONE), "F5 is not");
  Expect(!microide::workspace::IsTerminalReservedChord(SDLK_LEFT, SDL_KMOD_ALT), "Alt+Left is not");
}

void TestResolveKeybindingsSkipShellOverrides() {
  const auto id_at = [](const std::vector<microide::workspace::ResolvedKeybinding>& bindings, SDL_Keycode key,
                        SDL_Keymod mods) {
    const auto* found = FindKeybinding(bindings, key, mods, KeybindingContext::Terminal);
    return found == nullptr ? std::string("<none>") : found->id;
  };
  constexpr auto kCtrlShift = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
  const auto edited = ResolveKeybindings(std::vector<PluginHost::ContributedKeybinding>{}, {},
                                         {"-command-palette", "open-file"});
  Expect(id_at(edited, SDLK_P, kCtrlShift) == "<none>",
         "'-command-palette' gives Ctrl+Shift+P back to the shell");
  Expect(id_at(edited, SDLK_O, SDL_KMOD_CTRL) == "open-file",
         "'open-file' makes Ctrl+O skip the shell");
  Expect(id_at(edited, SDLK_E, kCtrlShift) == "sidebar-explorer",
         "unlisted defaults keep skipping the shell");
  const auto last_wins = ResolveKeybindings(std::vector<PluginHost::ContributedKeybinding>{}, {},
                                            {"-command-palette", "command-palette"});
  Expect(id_at(last_wins, SDLK_P, kCtrlShift) == "command-palette",
         "the last entry for an id wins");

  std::vector<PluginHost::ContributedKeybinding> contributed(3);
  contributed[0].id = "plugin.global-skips";
  contributed[0].key_chord = "Ctrl+Alt+Y";
  contributed[0].action = "plugin.cmd";
  contributed[0].skips_terminal = true;
  contributed[1].id = "plugin.global-stays";
  contributed[1].key_chord = "Ctrl+Alt+U";
  contributed[1].action = "plugin.cmd";
  contributed[2].id = "plugin.terminal-ctrl-shift-p";
  contributed[2].key_chord = "Ctrl+Shift+P";
  contributed[2].action = "plugin.term";
  contributed[2].context = "terminal";
  const auto with_plugin = ResolveKeybindings(contributed, {}, {"-command-palette"});
  Expect(id_at(with_plugin, SDLK_Y, SDL_KMOD_CTRL | SDL_KMOD_ALT) == "plugin.global-skips",
         "a plugin Global binding with skips_terminal fires in a terminal");
  Expect(id_at(with_plugin, SDLK_U, SDL_KMOD_CTRL | SDL_KMOD_ALT) == "<none>",
         "a plugin Global binding without it yields to the terminal");
  Expect(id_at(with_plugin, SDLK_P, kCtrlShift) == "plugin.terminal-ctrl-shift-p",
         "a terminal Ctrl+Shift+P contribution takes the chord the user gave back to the shell");
  const auto overridden = ResolveKeybindings(contributed, {}, {"-plugin.global-skips"});
  Expect(id_at(overridden, SDLK_Y, SDL_KMOD_CTRL | SDL_KMOD_ALT) == "<none>",
         "the setting overrides a plugin's own skips_terminal");
}

void TestSettingsRegistryBuiltinsNonEmpty() {
  Expect(!BuiltinSettingSpecs().empty(), "BuiltinSettingSpecs should be non-empty");
}

void TestSettingsRegistryFindById() {
  const auto* spec = FindBuiltinSettingSpec("editor.tab_size");
  Expect(spec != nullptr, "should find built-in setting 'editor.tab_size'");
  Expect(spec->type == SettingType::Int, "editor.tab_size should be Int type");
}

void TestSettingsRegistryWrapSpecAndEnumValues() {
  const auto* spec = FindBuiltinSettingSpec("editor.wrap");
  Expect(spec != nullptr, "should find built-in setting 'editor.wrap'");
  Expect(spec->type == SettingType::Enum, "editor.wrap should be Enum type");
  Expect(spec->enum_values.size() == 2 && spec->enum_values[0].value == "off" &&
             spec->enum_values[1].value == "word",
         "editor.wrap enum should expose 'off' and 'word' values");
}

void TestSettingsRegistryFindUnknown() {
  Expect(FindBuiltinSettingSpec("no.such.setting") == nullptr,
         "unknown setting id should return nullptr");
}

void TestParseSettingValueBool() {
  const auto* spec = FindBuiltinSettingSpec("editor.soft_tabs");
  Expect(spec != nullptr, "editor.soft_tabs spec required");
  const auto v = ParseSettingValue(*spec, "true");
  Expect(v.has_value(), "should parse 'true'");
  Expect(std::get<bool>(*v) == true, "parsed value should be true");
  const auto v2 = ParseSettingValue(*spec, "false");
  Expect(v2.has_value(), "should parse 'false'");
  Expect(std::get<bool>(*v2) == false, "parsed value should be false");
}

void TestParseSettingValueInt() {
  const auto* spec = FindBuiltinSettingSpec("editor.tab_size");
  Expect(spec != nullptr, "editor.tab_size spec required");
  const auto v = ParseSettingValue(*spec, "4");
  Expect(v.has_value(), "should parse '4'");
  Expect(std::get<int>(*v) == 4, "parsed value should be 4");
}

void TestParseSettingValueFloat() {
  const auto* spec = FindBuiltinSettingSpec("ui.scale");
  Expect(spec != nullptr, "ui.scale spec required");
  const auto v = ParseSettingValue(*spec, "1.5");
  Expect(v.has_value(), "should parse '1.5'");
  Expect(std::abs(std::get<float>(*v) - 1.5f) < 0.001f, "parsed float should be ~1.5");
}

void TestParseSettingValueInvalid() {
  const auto* spec = FindBuiltinSettingSpec("editor.tab_size");
  Expect(spec != nullptr, "editor.tab_size spec required");
  Expect(!ParseSettingValue(*spec, "not-a-number").has_value(),
         "should not parse non-numeric string as int");
}

void TestParseSettingValueWrapEnum() {
  const auto* spec = FindBuiltinSettingSpec("editor.wrap");
  Expect(spec != nullptr, "editor.wrap spec required");
  const auto word = ParseSettingValue(*spec, "word");
  Expect(word.has_value(), "editor.wrap should parse 'word'");
  Expect(std::get<std::string>(*word) == "word", "parsed editor.wrap value should be 'word'");
  Expect(!ParseSettingValue(*spec, "bounded").has_value(),
         "editor.wrap should reject unsupported enum values");
}

void TestSerializeSettingValueRoundTrip() {
  const std::string text = SerializeSettingValue(42);
  Expect(text == "42", "serialised int should be '42'");
  const std::string btext = SerializeSettingValue(true);
  Expect(btext == "true", "serialised bool should be 'true'");
  Expect(SerializeSettingValue(1.5f) == "1.5", "serialised float is the shortest form");
  Expect(SerializeSettingValue(1.0f) == "1", "an integral float has no fraction digits");
  Expect(SerializeSettingValue(0.75f) == "0.75", "0.75 round-trips exactly");
  Expect(microide::util::ParseFloat(SerializeSettingValue(1.25f)).value_or(0) == 1.25f,
         "the serialised form parses back");
}

void TestDefaultSettingValue() {
  const auto* spec = FindBuiltinSettingSpec("editor.tab_size");
  Expect(spec != nullptr, "spec required");
  const auto dv = DefaultSettingValue(*spec);
  Expect(std::get<int>(dv) == 4, "default tab_size should be 4");
}

void TestPluginContributedSettingsDeclare() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-settings" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.settings",
  setup = function(ctx)
    ctx.settings.declare({
      id = "my_setting",
      type = "string",
      default = "hello",
      label = "My Setting",
      scope = "project",
    })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(!host.ContributedSettings().empty(),
         "plugin should have contributed at least one setting");
  Expect(host.ContributedSettings().front().id == "contrib.settings.my_setting",
         "setting id should be plugin-prefixed");
  Expect(host.ContributedSettings().front().type == "string",
         "setting type should be string");
}

void TestPluginContributedMenuEntries() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-menu" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.menu",
  setup = function(ctx)
    ctx.commands.add("contrib.menu.greet", function() end)
    ctx.menus.add({
      id = "greet",
      menu = "file",
      action = "contrib.menu.greet",
      label = "Greet",
    })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(!host.ContributedMenuEntries().empty(), "plugin should contribute menu entries");
  Expect(host.ContributedMenuEntries().front().menu == "file",
         "contributed entry should target 'file' menu");

  const auto file_items = ContributedMenuItems(MenuId::File, host);
  Expect(!file_items.empty(), "ContributedMenuItems for File should return plugin entries");
  Expect(file_items.front().label == "Greet", "menu item label should match");
}

void TestPluginMenuEntriesNameTheMenuBar() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-menus" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.menus",
  setup = function(ctx)
    ctx.commands.add("contrib.menus.greet", function() end)
    ctx.menus.add({ id = "a", menu = "File", action = "contrib.menus.greet", label = "In File" })
    ctx.menus.add({ id = "b", menu = "git", action = "contrib.menus.greet", label = "In Git" })
    ctx.menus.add({ id = "c", menu = "Debug", action = "contrib.menus.greet", label = "In Debug" })
    ctx.menus.add({ id = "d", menu = "Help", action = "contrib.menus.greet", label = "In Help" })
    local ok, err = pcall(ctx.menus.add,
                          { id = "e", menu = "Tools", action = "contrib.menus.greet", label = "Nowhere" })
    ctx.log("tools:" .. tostring(ok) .. ":" .. tostring(err))
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  const auto label_in = [&](MenuId menu) {
    const auto items = ContributedMenuItems(menu, host);
    return items.empty() ? std::string() : items.front().label;
  };
  Expect(label_in(MenuId::File) == "In File", "\"File\" should reach the File menu: " + label_in(MenuId::File));
  Expect(label_in(MenuId::Git) == "In Git", "\"git\" should reach the Git menu");
  Expect(label_in(MenuId::Debug) == "In Debug", "\"Debug\" should reach the Debug menu");
  Expect(label_in(MenuId::Help) == "In Help", "\"Help\" should reach the Help menu");
  Expect(host.ContributedMenuEntries().size() == 4, "the unknown menu should not be registered");
  bool told = false;
  for (const std::string& line : host.Messages()) {
    told = told || (line.find("tools:false") != std::string::npos && line.find("Tools") != std::string::npos);
  }
  Expect(told, "registering into a menu that does not exist should fail, naming it");
}

void TestPluginMenuNamesAreTheBarsMenus() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  using microide::workspace::IsMenuBarTopLevelMenu;
  using microide::workspace::WorkspaceMenuSpecs;
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  std::string adds;
  std::size_t bar_menus = 0;
  for (const auto& spec : WorkspaceMenuSpecs()) {
    if (IsMenuBarTopLevelMenu(spec.id)) {
      ++bar_menus;
      const std::string label(spec.label);
      adds += "    ctx.menus.add({ id = \"" + label + "\", menu = \"" + label +
              "\", action = \"contrib.bar.run\", label = \"In " + label + "\" })\n";
    }
  }
  WriteFile(plugins_dir / "contrib-bar" / "init.lua", "local ide = require(\"microide\")\n"
                                                       "return ide.plugin({\n"
                                                       "  id = \"contrib.bar\",\n"
                                                       "  setup = function(ctx)\n"
                                                       "    ctx.commands.add(\"contrib.bar.run\", function() end)\n" +
                                                           adds +
                                                           "  end,\n"
                                                           "})\n");
  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(host.ContributedMenuEntries().size() == bar_menus,
         "every bar menu should accept a plugin entry by its label: " +
             std::to_string(host.ContributedMenuEntries().size()) + " of " + std::to_string(bar_menus));
  for (const auto& spec : WorkspaceMenuSpecs()) {
    if (IsMenuBarTopLevelMenu(spec.id)) {
      const auto items = ContributedMenuItems(spec.id, host);
      Expect(items.size() == 1 && items.front().label == "In " + std::string(spec.label),
             "the entry named \"" + std::string(spec.label) + "\" should reach that menu");
    }
  }
}

void TestPluginContributedKeybindings() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-kb" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.kb",
  setup = function(ctx)
    ctx.keybindings.add({
      id = "save-alias",
      action = "save",
      key = "Ctrl+Shift+S",
      context = "editor",
    })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(!host.ContributedKeybindings().empty(), "plugin should contribute keybindings");
  Expect(host.ContributedKeybindings().front().key_chord == "Ctrl+Shift+S",
         "keybinding chord should match");
  Expect(host.ContributedKeybindings().front().context == "editor",
         "keybinding context should be editor");
}

void TestResolveKeybindingsSkipsBuiltinCollision() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "collide-kb" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "collide.kb",
  setup = function(ctx)
    -- Collides with the built-in Ctrl+S "save" (a Global binding matches the editor
    -- context), so this contribution must NOT win.
    ctx.keybindings.add({ id = "shadow-save", action = "save", key = "Ctrl+S", context = "editor" })
    -- A free chord: no built-in owns Ctrl+Alt+Y, so this one survives.
    ctx.keybindings.add({ id = "free", action = "save", key = "Ctrl+Alt+Y", context = "editor" })
    ctx.keybindings.add({ id = "no-key", action = "save", key = "Ctrl+Nokey" })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  const auto bindings = ResolveKeybindings(host);

  const auto* ctrl_s =
      FindKeybinding(bindings, SDLK_S, SDL_KMOD_CTRL, KeybindingContext::Editor);
  Expect(ctrl_s != nullptr, "Ctrl+S should resolve");
  Expect(!ctrl_s->from_plugin && ctrl_s->id == "save",
         "a colliding plugin Ctrl+S must not shadow the built-in save binding");
  const bool shadow_present = std::any_of(bindings.begin(), bindings.end(), [](const auto& rb) {
    return rb.id == "collide.kb.shadow-save";
  });
  Expect(!shadow_present, "the colliding plugin binding must be dropped, not advertised");
  const auto refused = microide::workspace::RefusedContributedKeybindings(host.ContributedKeybindings());
  Expect(refused.size() == 2 && refused.front().id == "collide.kb.shadow-save" && refused.front().chord == "Ctrl+S" &&
             refused.front().why == "save already uses it",
         "the shadowed plugin binding is reported with the built-in that holds Ctrl+S");
  Expect(refused.back().id == "collide.kb.no-key" && refused.back().chord == "Ctrl+Nokey" &&
             refused.back().why == "it names no key",
         "and a binding whose chord names no key is reported as written");

  const auto* free_chord = FindKeybinding(
      bindings, SDLK_Y, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
      KeybindingContext::Editor);
  Expect(free_chord != nullptr && free_chord->from_plugin,
         "a non-colliding plugin chord must still resolve as a plugin binding");
}

void TestResolveKeybindingsSkipsSecondPluginSameChord() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "kb-a" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "kb.a",
  setup = function(ctx)
    ctx.keybindings.add({ id = "u", action = "save", key = "Ctrl+Alt+U", context = "editor" })
  end,
})
)");
  WriteFile(plugins_dir / "kb-b" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "kb.b",
  setup = function(ctx)
    ctx.keybindings.add({ id = "u", action = "save", key = "Ctrl+Alt+U", context = "editor" })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  const auto bindings = ResolveKeybindings(host);
  const int u_matches = static_cast<int>(std::count_if(bindings.begin(), bindings.end(),
                                                       [](const auto& rb) {
                                                         return rb.key == SDLK_U && rb.from_plugin;
                                                       }));
  Expect(u_matches == 1,
         "two plugins registering the same chord must resolve to exactly one binding");
}

void TestStatusItemUpdateIndexCache() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  namespace registry_interop = microide::plugin::registry_interop;
  using ContributedStatusItem = PluginHost::ContributedStatusItem;

  std::vector<ContributedStatusItem> order = {
      ContributedStatusItem{.id = "p.a", .text = "a0"},
      ContributedStatusItem{.id = "p.b", .text = "b0"},
      ContributedStatusItem{.id = "p.c", .text = "c0"},
  };
  std::unordered_map<std::string, std::size_t> index;

  const auto text_update = [](const std::string& id, const std::string& text) {
    registry_interop::StatusItemUpdate u;
    u.full_id = id;
    u.has_text = true;
    u.text = text;
    return u;
  };

  Expect(registry_interop::ApplyStatusItemUpdate(text_update("p.b", "b1"), &order, &index),
         "update finds an existing item");
  Expect(order[1].text == "b1", "the right row is updated");
  Expect(!registry_interop::ApplyStatusItemUpdate(text_update("p.missing", "x"), &order, &index),
         "an unknown id reports no match");

  order.erase(order.begin());
  Expect(registry_interop::ApplyStatusItemUpdate(text_update("p.c", "c1"), &order, &index),
         "update resolves after a structural shrink");
  Expect(order[1].text == "c1", "the surviving row updates at its new position");
  Expect(!registry_interop::ApplyStatusItemUpdate(text_update("p.a", "x"), &order, &index),
         "the removed id no longer resolves");

  order[0].id = "p.d";
  order[0].text = "d0";
  Expect(registry_interop::ApplyStatusItemUpdate(text_update("p.d", "d1"), &order, &index),
         "a same-size id swap still resolves via the id-verify fallback");
  Expect(order[0].text == "d1", "the swapped-in row updates");
}

void TestPluginContributedStatusItems() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-status" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.status",
  setup = function(ctx)
    ctx.status.add({
      id = "info",
      text = "ready",
      tooltip = "Plugin is ready",
      alignment = "right",
      priority = 10,
    })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(!host.ContributedStatusItems().empty(), "plugin should contribute status items");
  Expect(host.ContributedStatusItems().front().text == "ready", "status text should match");
  Expect(host.ContributedStatusItems().front().alignment == "right",
         "status alignment should be right");

  const auto views = ResolveStatusItems(host);
  Expect(!views.empty(), "ResolveStatusItems should return resolved items");
  Expect(views.front().text == "ready", "resolved status item text should match");
}

void TestPluginStatusItemsEqualPriorityKeepRegistrationOrder() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-order" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.order",
  setup = function(ctx)
    ctx.status.add({ id = "first",  text = "first",  alignment = "right", priority = 10 })
    ctx.status.add({ id = "second", text = "second", alignment = "right", priority = 10 })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  const auto& contribs = host.ContributedStatusItems();
  Expect(contribs.size() == 2, "both equal-priority status items should be contributed");
  const auto views = ResolveStatusItems(host);
  Expect(views.size() == 2, "both equal-priority status items should resolve");
  Expect(views[0].id == contribs[0].id && views[1].id == contribs[1].id,
         "equal alignment+priority items must keep contribution order (stable_sort, no jitter)");
}

void TestPluginStatusItemUpdate() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "update-status" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "update.status",
  setup = function(ctx)
    ctx.status.add({ id = "counter", text = "0" })
    ctx.commands.add("update.status.tick", function(c, args)
      ctx.status.update("counter", { text = "1" })
    end)
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(host.ContributedStatusItems().front().text == "0", "initial status text should be 0");
  host.ExecuteCommand("update.status.tick", {});
  Expect(host.ContributedStatusItems().front().text == "1",
         "status text should update after command");
}

void TestStatusItemCacheInvalidatesOnRevisionBump() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "cache-status" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "cache.status",
  setup = function(ctx)
    ctx.status.add({ id = "counter", text = "0" })
    ctx.commands.add("cache.status.tick", function()
      ctx.status.update("counter", { text = "1" })
    end)
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  StatusItemCache cache;
  const auto& first = ResolveStatusItems(host, cache);
  Expect(first.size() == 1 && first.front().text == "0", "cached resolve sees the initial item");
  const auto& second = ResolveStatusItems(host, cache);
  Expect(&first == &second, "an unchanged host returns the cached view by reference");

  host.ExecuteCommand("cache.status.tick", {});
  const auto& third = ResolveStatusItems(host, cache);
  Expect(third.size() == 1 && third.front().text == "1",
         "a status update invalidates the cache and rebuilds the resolved view");
}

void TestPluginStatusItemEnrichment() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "rich-status" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "rich.status",
  setup = function(ctx)
    ctx.status.add({
      id = "build",
      text = "building",
      icon = "dot",
      tone = "warning",
      command = "rich.status.cancel",
      progress = 0.5,
      alignment = "left",
    })
    ctx.commands.add("rich.status.cancel", function() end)
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  const auto views = ResolveStatusItems(host);
  Expect(!views.empty(), "ResolveStatusItems should return the enriched item");
  const auto& item = views.front();
  Expect(item.icon == "dot", "icon should round-trip");
  Expect(item.tone == StatusTone::Warning, "tone should resolve to Warning");
  Expect(item.command == "rich.status.cancel", "command should round-trip");
  Expect(item.progress > 0.49f && item.progress < 0.51f, "progress should round-trip ~0.5");
}

void TestPluginFileIconTheme() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "contrib-icons" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "contrib.icons",
  setup = function(ctx)
    ctx.file_icons.add({
      id = "demo",
      rules = {
        { ext = "csv", icon = "diamond", color = "#80c080" },
        { name = "Makefile", icon = "square", color = "#888888" },
      },
    })
  end,
})
)");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  Expect(!host.ContributedFileIconThemes().empty(), "plugin should contribute a file-icon theme");

  WorkspaceFileIconRegistry registry;
  registry.Rebuild(host);

  const auto csv = registry.Resolve("data.csv");
  Expect(csv.has_value() && csv->shape == editor::GutterIconShape::Diamond,
         "plugin extension rule should map .csv to a diamond");
  const auto makefile = registry.Resolve("Makefile");
  Expect(makefile.has_value() && makefile->shape == editor::GutterIconShape::Square,
         "plugin filename rule should map Makefile to a square");
  const auto cpp = registry.Resolve("main.cpp");
  Expect(cpp.has_value() && cpp->shape == editor::GutterIconShape::Dot,
         "built-in default should map .cpp to a dot");
  Expect(!registry.Resolve("mystery.zzz").has_value(),
         "unknown extension should resolve to no icon");
}

void TestSidebarOrderedViewsListEveryPlace() {
  PluginHost host;
  const auto ordered = OrderedSidebarViews(host);
  const auto all = microide::workspace::BuiltinSidebarViewSpecs();
  const auto listed = std::count_if(all.begin(), all.end(), [](const auto& spec) { return !spec.contextual; });
  Expect(ordered.size() == static_cast<std::size_t>(listed) && listed + 4 == static_cast<long>(all.size()),
         "every place is listed, Agents, Changed on Host, Host and Conflicts on request only");
}

void TestSidebarRailLeavesOffAHiddenPlaceUnlessItIsShown() {
  PluginHost host;
  const auto ids = [](const auto& views) {
    std::vector<std::string_view> out;
    for (const auto& view : views) {
      out.push_back(view.id);
    }
    return out;
  };
  const std::array<std::string_view, 2> hidden = {"problems", "tests"};
  Expect(ids(microide::workspace::RailSidebarViews(host, hidden, "tree")) ==
             std::vector<std::string_view>{"tree", "search", "git", "outline", "notes"},
         "hidden places leave the rail and the places after them move up");
  Expect(ids(microide::workspace::RailSidebarViews(host, hidden, "tests")) ==
             std::vector<std::string_view>{"tree", "search", "git", "tests", "outline", "notes"},
         "a hidden place is on the rail, in its place, while it is the one shown");
}

void TestSidebarHiddenRailPlacesComeFromTheirSettings() {
  const auto hidden = microide::workspace::HiddenRailPlacesFromSettings(
      [](std::string_view id) { return id != "sidebar.rail.problems" && id != "sidebar.rail.tests"; });
  Expect(std::vector<std::string_view>(hidden.begin(), hidden.end()) ==
             std::vector<std::string_view>{"problems", "tests"},
         "a place whose rail setting is off is hidden");
  for (const auto& spec : microide::workspace::BuiltinSidebarViewSpecs()) {
    if (!spec.rail_setting.empty()) {
      Expect(microide::workspace::FindBuiltinSettingSpec(spec.rail_setting) != nullptr,
             "every rail setting is a registered setting: " + std::string(spec.rail_setting));
    }
  }
  Expect(microide::workspace::FindBuiltinSidebarView("tree")->rail_setting.empty(),
         "Files has no rail setting, so the rail is never empty");
}

void TestRenameAndDeleteRowsShowTheirViewKeys() {
  using microide::workspace::TreeContextTargetKind;
  for (const TreeContextTargetKind target :
       {TreeContextTargetKind::File, TreeContextTargetKind::Directory, TreeContextTargetKind::NoteRow}) {
    std::vector<std::string> keys;
    for (const auto& item : microide::workspace::WorkspaceTreeContextMenuItems(target)) {
      const bool renames = item.action == microide::workspace::ActionId::RenamePath ||
                           item.action == microide::workspace::ActionId::RenameNote;
      const bool deletes = item.action == microide::workspace::ActionId::DeletePath ||
                           item.action == microide::workspace::ActionId::DeleteNote;
      if (!item.separator && (renames || deletes)) {
        keys.emplace_back(item.accelerator);
      }
    }
    Expect(keys == std::vector<std::string>{"F2", "Delete"},
           "a row menu's Rename and Delete show F2 and Delete, the keys that do them in the list");
  }
}

void TestCutCopyPasteRowsShowTheirViewKeys() {
  using microide::workspace::ActionId;
  using microide::workspace::TreeContextTargetKind;
  for (const TreeContextTargetKind target : {TreeContextTargetKind::File, TreeContextTargetKind::Directory}) {
    std::vector<std::string> keys;
    for (const auto& item : microide::workspace::WorkspaceTreeContextMenuItems(target)) {
      if (!item.separator && (item.action == ActionId::TreeCut || item.action == ActionId::TreeCopy ||
                              item.action == ActionId::TreePaste)) {
        keys.emplace_back(item.accelerator);
      }
    }
    Expect(keys == std::vector<std::string>{"Ctrl+X", "Ctrl+C", "Ctrl+V"},
           "a file or folder menu's Cut, Copy and Paste show the keys that do them on the selected row");
  }
  const auto paste_key = [](TreeContextTargetKind target) {
    for (const auto& item : microide::workspace::WorkspaceTreeContextMenuItems(target)) {
      if (!item.separator && item.action == ActionId::TreePaste) {
        return std::string(item.accelerator);
      }
    }
    return std::string("no Paste row");
  };
  Expect(paste_key(TreeContextTargetKind::Root) == "Ctrl+V",
         "the root row's menu opens on the selected root, where Ctrl+V pastes too");
  Expect(paste_key(TreeContextTargetKind::Background).empty(),
         "the background menu pastes into the root whatever is selected, which Ctrl+V does not, so it shows no key");
}

void TestPluginBoolSettingDefaults() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "bool-defaults" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "bools",
  setup = function(ctx)
    ctx.settings.declare({ id = "lua_true", type = "bool", default = true, label = "A" })
    ctx.settings.declare({ id = "lua_false", type = "bool", default = false, label = "B" })
    ctx.settings.declare({ id = "yes", type = "bool", default = "yes", label = "C" })
    ctx.settings.declare({ id = "upper", type = "bool", default = "True", label = "D" })
    ctx.settings.declare({ id = "no", type = "bool", default = "no", label = "E" })
  end,
})
)");
  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  const auto default_of = [&](std::string_view id) -> std::optional<bool> {
    const auto info = microide::workspace::FindSettingInfo(id, host);
    if (!info.has_value()) {
      return std::nullopt;
    }
    if (const bool* value = std::get_if<bool>(&info->default_value)) {
      return *value;
    }
    return std::nullopt;
  };
  Expect(default_of("bools.lua_true") == true, "default = true (a Lua boolean) is on");
  Expect(default_of("bools.lua_false") == false, "default = false is off");
  Expect(default_of("bools.yes") == true, "default = \"yes\" is on");
  Expect(default_of("bools.upper") == true, "default = \"True\" is on");
  Expect(default_of("bools.no") == false, "default = \"no\" is off");
}

void TestPluginSettingsGetCallback() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "settings-get" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "settings.get",
  setup = function(ctx)
    ctx.settings.declare({
      id = "my_val",
      type = "string",
      default = "default-val",
      label = "Val",
    })
    ctx.commands.add("settings.get.read", function(c, args)
      local v = ctx.settings.get("settings.get.my_val")
      ctx.log("value=" .. (v or "nil"))
    end)
  end,
})
)");

  PluginHost host;
  bool get_setting_called = false;
  PluginHost::Callbacks callbacks;
  callbacks.get_setting = [&](std::string_view id) -> std::optional<std::string> {
    get_setting_called = true;
    if (id == "settings.get.my_val") {
      return std::string("custom-value");
    }
    return std::nullopt;
  };
  host.SetCallbacks(std::move(callbacks));
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  host.ExecuteCommand("settings.get.read", {});
  Expect(get_setting_called, "get_setting callback should be called");
  const bool logged_custom = std::any_of(
      host.Messages().begin(), host.Messages().end(),
      [](const std::string& m) { return m.find("custom-value") != std::string::npos; });
  Expect(logged_custom, "plugin should receive the custom value from the callback");
}

void TestPluginSettingsSnapshotCacheInvalidation() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "settings-rev" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "settings.rev",
  setup = function(ctx)
    ctx.settings.declare({
      id = "my_val",
      type = "string",
      default = "default-val",
      label = "Val",
    })
    ctx.commands.add("settings.rev.read", function(c, args)
      local v = ctx.settings.get("settings.rev.my_val")
      ctx.log("value=" .. (v or "nil"))
    end)
  end,
})
)");

  PluginHost host;
  std::string current_value = "first";
  std::uint64_t revision = 1;
  int resolve_calls = 0;
  PluginHost::Callbacks callbacks;
  callbacks.get_setting = [&](std::string_view id) -> std::optional<std::string> {
    if (id == "settings.rev.my_val") {
      ++resolve_calls;
      return current_value;
    }
    return std::nullopt;
  };
  callbacks.settings_revision = [&]() { return revision; };
  host.SetCallbacks(std::move(callbacks));
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  const auto last_logged_value = [&]() -> std::string {
    for (auto it = host.Messages().rbegin(); it != host.Messages().rend(); ++it) {
      const auto pos = it->find("value=");
      if (pos != std::string::npos) {
        return it->substr(pos + 6);
      }
    }
    return "<none>";
  };

  host.ExecuteCommand("settings.rev.read", {});
  Expect(last_logged_value() == "first", "plugin should read the resolved value 'first'");
  const int calls_after_first = resolve_calls;

  current_value = "second";
  host.ExecuteCommand("settings.rev.read", {});
  Expect(last_logged_value() == "first",
         "with the revision pinned, the cached resolved value must be reused (no stale re-resolve)");
  Expect(resolve_calls == calls_after_first,
         "an unchanged revision must not re-resolve the setting through get_setting");

  revision = 2;
  host.ExecuteCommand("settings.rev.read", {});
  Expect(last_logged_value() == "second",
         "advancing the settings revision must invalidate the cache and resolve the new value");
  Expect(resolve_calls > calls_after_first,
         "a bumped revision must re-resolve the setting through get_setting");
}

void TestPluginTreeSidebarToggle() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "tree" / "init.lua", R"lua(
local ide = require("microide")
local expanded = true
return ide.plugin({
  id = "tree",
  setup = function(ctx)
    ctx.sidebar.add({
      id = "tree",
      label = "Tree",
      snapshot = function()
        local rows = {
          { id = "root", label = "Root", depth = 0, collapsible = true, collapsed = not expanded },
        }
        if expanded then
          rows[#rows + 1] = { label = "Child", depth = 1, path = "child.txt", line = 3 }
        end
        return rows
      end,
      on_toggle = function(item)
        if item.id == "root" then expanded = not expanded end
      end,
    })
    -- A flat sidebar with no on_toggle: toggling must be a silent no-op.
    ctx.sidebar.add({
      id = "flat",
      label = "Flat",
      snapshot = function()
        return { { label = "Only", path = "only.txt" } }
      end,
    })
  end,
})
)lua");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  std::vector<PluginHost::SidebarItem> items;
  std::string error;
  Expect(SnapshotSidebar(host, "tree", &items, &error), "tree sidebar should snapshot");
  Expect(items.size() == 2, "expanded tree should expose root + child");
  Expect(items[0].id == "root" && items[0].collapsible && !items[0].collapsed &&
             items[0].depth == 0,
         "root row should be a collapsible depth-0 node");
  Expect(items[1].depth == 1, "child row should report depth 1");

  Expect(RunSidebarAction(host, PluginHost::SidebarAction::Toggle, "tree", items[0], &error),
         "toggling a collapsible row should invoke on_toggle");
  Expect(SnapshotSidebar(host, "tree", &items, &error), "tree sidebar should re-snapshot");
  Expect(items.size() == 1 && items[0].collapsed,
         "collapsing the root should hide its child and mark it collapsed");

  std::vector<PluginHost::SidebarItem> flat_items;
  Expect(SnapshotSidebar(host, "flat", &flat_items, &error) && flat_items.size() == 1,
         "flat sidebar should snapshot its single row");
  Expect(!RunSidebarAction(host, PluginHost::SidebarAction::Toggle, "flat", flat_items[0], &error) && error.empty(),
         "toggling a sidebar without on_toggle should be a silent no-op");
}

void TestPluginLanguageProviders() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "lang" / "init.lua", R"lua(
local ide = require("microide")
return ide.plugin({
  id = "lang",
  setup = function(ctx)
    ctx.definition.add({
      id = "defn", language_id = "lua",
      provide = function(buffer, position)
        return { { path = buffer.path, line = position.line, column = position.column } }
      end,
    })
    ctx.references.add({
      id = "refs", language_id = "lua",
      provide = function(buffer, position, include_declaration)
        local out = { { path = buffer.path, line = position.line, column = 1 } }
        if include_declaration then out[#out + 1] = { path = buffer.path, line = 1, column = 1 } end
        return out
      end,
    })
    ctx.signature_help.add({
      id = "sig", language_id = "lua",
      provide = function(_, _)
        return {
          active_signature = 0,
          signatures = {
            { label = "greet(name)", documentation = "doc", active_parameter = 0,
              parameters = { { label = "name" } } },
          },
        }
      end,
    })
    ctx.document_symbols.add({
      id = "sym", language_id = "lua",
      provide = function(_)
        return {
          { name = "Widget", kind = "class", line = 4, column = 1,
            children = { { name = "draw", kind = "method", line = 8, column = 3 } } },
          { name = "main", kind = "function", line = 40, column = 1 },
        }
      end,
    })
  end,
})
)lua");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  const std::filesystem::path file = temp.path() / "project" / "src" / "main.lua";

  using LangKind = PluginHost::ContributedLanguageProvider::Kind;
  Expect(host.ContributedLanguageProviders().size() == 4,
         "definition, references, signature-help and document-symbol providers are published "
         "to the UI-thread snapshot");
  const auto* signature_provider = host.FindLanguageProvider(LangKind::SignatureHelp, "lua");
  Expect(signature_provider != nullptr && signature_provider->trigger_characters == "(,",
         "a signature-help provider opens on `(` and `,` unless it names its own triggers");
  Expect(host.HasLanguageProvider(LangKind::Definition, "lua") &&
             host.HasLanguageProvider(LangKind::References, "lua") &&
             !host.HasLanguageProvider(LangKind::Definition, "python"),
         "HasLanguageProvider answers per kind and language");

  std::string error;
  std::vector<PluginHost::LocationResult> definitions;
  host.QueryDefinitionAsync("lua", file, 12, 5,
                            [&](std::vector<PluginHost::LocationResult> found, std::string) {
                              definitions = std::move(found);
                            });
  Expect(definitions.size() == 1 && definitions.front().line == 12 &&
             definitions.front().column == 5 && !definitions.front().path.empty(),
         "definition provider should return the queried position");

  std::vector<PluginHost::LocationResult> references;
  host.QueryReferencesAsync("lua", file, 12, 5, true,
                            [&](std::vector<PluginHost::LocationResult> found, std::string) {
                              references = std::move(found);
                            });
  Expect(references.size() == 2, "references provider should include the declaration");

  PluginHost::SignatureHelpResult signature;
  Expect(QuerySignatureHelp(host, "lua", file, 12, 5, &signature, &error),
         "signature help provider should resolve");
  Expect(signature.signatures.size() == 1 && signature.signatures.front().label == "greet(name)" &&
             signature.signatures.front().parameters.size() == 1,
         "signature help should carry label and parameters");

  const auto symbols = QueryDocumentSymbols(host, "lua", file, &error);
  Expect(symbols.size() == 2 && symbols.front().name == "Widget" &&
             symbols.front().children.size() == 1 &&
             symbols.front().children.front().name == "draw",
         "document symbols should preserve nesting");

  bool python_answered = false;
  host.QueryDefinitionAsync("python", file, 1, 1,
                            [&](std::vector<PluginHost::LocationResult> found, std::string) {
                              python_answered = found.empty();
                            });
  Expect(python_answered, "unmatched language should yield no plugin definitions");
}

void TestASilentSignatureProviderLeavesNoIndexBehind() {
#if MICROIDE_HAS_LUA_PLUGINS
  TemporaryDirectory temp;
  WriteFile(temp.path() / "config" / "microide" / "plugins" / "lang" / "init.lua", R"lua(
local ide = require("microide")
return ide.plugin({
  id = "lang",
  setup = function(ctx)
    ctx.signature_help.add({
      id = "silent", language_id = "lua",
      provide = function() return { active_signature = 1, signatures = {} } end,
    })
    ctx.signature_help.add({
      id = "speaking", language_id = "lua",
      provide = function() return { signatures = { { label = "first()" }, { label = "second()" } } } end,
    })
  end,
})
)lua");
  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  PluginHost::SignatureHelpResult help;
  std::string error;
  Expect(QuerySignatureHelp(host, "lua", temp.path() / "project" / "main.lua", 1, 1, &help, &error),
         "the second provider answers");
  Expect(help.signatures.size() == 2 && help.active_signature == 0,
         "with its own active signature, not the one of a provider that had none to show");
#endif
}

void TestPluginDocumentSymbolsBoundedAgainstAdversarialArray() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "sym" / "init.lua", R"lua(
local ide = require("microide")
return ide.plugin({
  id = "sym",
  setup = function(ctx)
    ctx.document_symbols.add({
      id = "adversarial", language_id = "lua",
      provide = function(_)
        local real = {
          { name = "Alpha", kind = "class", line = 1, column = 1 },
          { name = "Beta", kind = "function", line = 2, column = 1 },
        }
        -- __index returns a fresh nameless table for every out-of-range key, so a
        -- naive lua_geti walk would never hit nil.
        return setmetatable(real, { __index = function() return {} end })
      end,
    })
  end,
})
)lua");

  PluginHost host;
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");
  const std::filesystem::path file = temp.path() / "project" / "src" / "main.lua";

  std::string error;
  const auto symbols = QueryDocumentSymbols(host, "lua", file, &error);
  Expect(symbols.size() == 2, "harvest must stop at the array length, not the metatable");
  Expect(symbols.front().name == "Alpha" && symbols.back().name == "Beta",
         "harvest should return exactly the real array entries");
}

}

void TestPluginSurfacePublish() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory temp;
  const std::filesystem::path plugins_dir = temp.path() / "config" / "microide" / "plugins";
  WriteFile(plugins_dir / "surface-test" / "init.lua", R"(
local ide = require("microide")
return ide.plugin({
  id = "surface.test",
  setup = function(ctx)
    ctx.commands.add("surface.test.publish", function()
      ctx.surface.set("chart", {
        title = "Chart",
        preview = "bottom",
        display_list = { width = 100, height = 50, ops = {
          { op = "rect", x = 0, y = 0, w = 10, h = 10, color = "#112233" },
          { op = "text", x = 2, y = 2, text = "hi", color = "#ffffff" },
        } },
        hit_regions = { { x = 0, y = 0, w = 100, h = 14, command = "surface.test.publish" } },
      })
    end)
    ctx.commands.add("surface.test.bad", function()
      -- Both bodies at once must be rejected by the host (no publish).
      ctx.surface.set("bad", { display_list = { ops = {} }, raster = { format = "rgba8", bytes = "x" } })
    end)
  end,
})
)");

  PluginHost host;
  std::string published_owner;
  std::string published_id;
  editor::SurfaceContent published;
  int publish_count = 0;
  PluginHost::Callbacks callbacks;
  callbacks.publish_surface = [&](std::string_view owner, std::string_view id,
                                  editor::SurfaceContent content) {
    published_owner = std::string(owner);
    published_id = std::string(id);
    published = std::move(content);
    ++publish_count;
  };
  host.SetCallbacks(std::move(callbacks));
  ScopedPluginConfigHomeEnv config_home(temp.path() / "config");
  host.Reload(temp.path() / "project");

  host.ExecuteCommand("surface.test.publish", {});
  Expect(publish_count == 1, "a valid surface.set should publish exactly once");
  Expect(published_owner == "surface.test", "publish carries the plugin id as owner");
  Expect(published_id == "chart", "publish carries the surface id");
  Expect(published.preview == editor::SurfacePreviewSlot::Bottom, "preview slot is parsed");
  Expect(published.intrinsic_width == 100.0f && published.intrinsic_height == 50.0f,
         "intrinsic size comes from the display list");
  Expect(published.hit_regions.size() == 1 && published.hit_regions[0].command == "surface.test.publish",
         "hit regions and their commands are parsed");
  const auto* list = std::get_if<render::PluginDisplayList>(&published.body);
  Expect(list != nullptr && list->ops.size() == 2, "the display list body has both ops");
  Expect(list != nullptr && list->content_hash != 0, "the display list got a content hash");

  host.ExecuteCommand("surface.test.bad", {});
  Expect(publish_count == 1, "a two-body spec must not publish");
}

void RegisterContributionRegistryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ContributionRegistry/PluginBoolSettingDefaults", TestPluginBoolSettingDefaults);
  AddTest(tests, "KeybindingRegistry/BuiltinsNonEmpty",
          TestKeybindingRegistryBuiltinsNonEmpty);
  AddTest(tests, "KeybindingRegistry/FindById", TestKeybindingRegistryFindById);
  AddTest(tests, "KeybindingRegistry/FindUnknown", TestKeybindingRegistryFindUnknown);
  AddTest(tests, "KeybindingRegistry/ParseKeyChordSingleKey",
          TestParseKeyChordSingleKey);
  AddTest(tests, "ContributionRegistry/ParseKeyChordNamesTheKeysADriverSends", TestParseKeyChordNamesTheKeysADriverSends);
  AddTest(tests, "KeybindingRegistry/ContextsOverlapFollowsDispatch",
          TestKeybindingContextsOverlapFollowsDispatch);
  AddTest(tests, "KeybindingRegistry/BuiltinKeybindingsDoNotShadowEachOther",
          TestBuiltinKeybindingsDoNotShadowEachOther);
  AddTest(tests, "KeybindingRegistry/ParseKeyChordWithModifiers",
          TestParseKeyChordWithModifiers);
  AddTest(tests, "KeybindingRegistry/ParseKeyChordResolvesKeycodesByName",
          TestParseKeyChordResolvesKeycodesByName);
  AddTest(tests, "KeybindingRegistry/ParseKeyChordMultipleModifiers",
          TestParseKeyChordMultipleModifiers);
  AddTest(tests, "KeybindingRegistry/ParseKeyChordInvalid",
          TestParseKeyChordInvalid);
  AddTest(tests, "KeybindingRegistry/FormatKeyChordRoundTrip",
          TestFormatKeyChordRoundTrip);
  AddTest(tests, "KeybindingRegistry/FindByKey", TestFindBuiltinKeybindingByKey);
  AddTest(tests, "KeybindingRegistry/FindByLeftCtrlKey",
          TestFindBuiltinKeybindingByLeftCtrlKey);
  AddTest(tests, "KeybindingRegistry/ResolveEmpty", TestResolveKeybindingsEmpty);
  AddTest(tests, "KeybindingRegistry/ResolveDisabled", TestResolveKeybindingsDisabled);
  AddTest(tests, "KeybindingRegistry/ResolveLeftCtrlMatch",
          TestResolveKeybindingsFindLeftCtrlMatch);
  AddTest(tests, "ContributionRegistry/PluginMenuEntriesNameTheMenuBar", TestPluginMenuEntriesNameTheMenuBar);
  AddTest(tests, "ContributionRegistry/PluginMenuNamesAreTheBarsMenus", TestPluginMenuNamesAreTheBarsMenus);
  AddTest(tests, "ContributionRegistry/FindKeybindingTerminalOwnsGlobalChordsUnlessSkipped",
          TestFindKeybindingTerminalOwnsGlobalChordsUnlessSkipped);
  AddTest(tests, "KeybindingRegistry/BuiltinsActiveInATerminalAreReservedChords",
          TestBuiltinsActiveInATerminalAreReservedChords);
  AddTest(tests, "ContributionRegistry/ResolveKeybindingsSkipShellOverrides",
          TestResolveKeybindingsSkipShellOverrides);
  AddTest(tests, "SettingsRegistry/BuiltinsNonEmpty", TestSettingsRegistryBuiltinsNonEmpty);
  AddTest(tests, "SettingsRegistry/FindById", TestSettingsRegistryFindById);
  AddTest(tests, "SettingsRegistry/WrapSpecAndEnumValues",
          TestSettingsRegistryWrapSpecAndEnumValues);
  AddTest(tests, "SettingsRegistry/FindUnknown", TestSettingsRegistryFindUnknown);
  AddTest(tests, "SettingsRegistry/ParseBool", TestParseSettingValueBool);
  AddTest(tests, "SettingsRegistry/ParseInt", TestParseSettingValueInt);
  AddTest(tests, "SettingsRegistry/ParseFloat", TestParseSettingValueFloat);
  AddTest(tests, "SettingsRegistry/ParseInvalid", TestParseSettingValueInvalid);
  AddTest(tests, "SettingsRegistry/ParseWrapEnum", TestParseSettingValueWrapEnum);
  AddTest(tests, "SettingsRegistry/SerializeRoundTrip", TestSerializeSettingValueRoundTrip);
  AddTest(tests, "SettingsRegistry/DefaultValue", TestDefaultSettingValue);
  AddTest(tests, "SettingsRegistry/PluginDeclare", TestPluginContributedSettingsDeclare);
  AddTest(tests, "MenuRegistry/PluginContributions", TestPluginContributedMenuEntries);
  AddTest(tests, "MenuRegistry/RenameAndDeleteRowsShowTheirViewKeys", TestRenameAndDeleteRowsShowTheirViewKeys);
  AddTest(tests, "MenuRegistry/CutCopyPasteRowsShowTheirViewKeys", TestCutCopyPasteRowsShowTheirViewKeys);
  AddTest(tests, "KeybindingRegistry/PluginContributions",
          TestPluginContributedKeybindings);
  AddTest(tests, "KeybindingRegistry/ResolveSkipsBuiltinCollision",
          TestResolveKeybindingsSkipsBuiltinCollision);
  AddTest(tests, "KeybindingRegistry/ResolveSkipsSecondPluginSameChord",
          TestResolveKeybindingsSkipsSecondPluginSameChord);
  AddTest(tests, "StatusRegistry/PluginContributions", TestPluginContributedStatusItems);
  AddTest(tests, "StatusRegistry/StatusItemUpdateIndexCache", TestStatusItemUpdateIndexCache);
  AddTest(tests, "StatusRegistry/EqualPriorityKeepsRegistrationOrder",
          TestPluginStatusItemsEqualPriorityKeepRegistrationOrder);
  AddTest(tests, "StatusRegistry/Update", TestPluginStatusItemUpdate);
  AddTest(tests, "StatusRegistry/CacheInvalidatesOnRevisionBump",
          TestStatusItemCacheInvalidatesOnRevisionBump);
  AddTest(tests, "StatusRegistry/Enrichment", TestPluginStatusItemEnrichment);
  AddTest(tests, "FileIconRegistry/PluginContributions", TestPluginFileIconTheme);
  AddTest(tests, "SidebarRegistry/OrderedViewsListEveryPlace", TestSidebarOrderedViewsListEveryPlace);
  AddTest(tests, "SidebarRegistry/RailLeavesOffAHiddenPlaceUnlessItIsShown",
          TestSidebarRailLeavesOffAHiddenPlaceUnlessItIsShown);
  AddTest(tests, "SidebarRegistry/HiddenRailPlacesComeFromTheirSettings",
          TestSidebarHiddenRailPlacesComeFromTheirSettings);
  AddTest(tests, "SettingsRegistry/GetCallback", TestPluginSettingsGetCallback);
  AddTest(tests, "SettingsRegistry/SnapshotCacheInvalidation",
          TestPluginSettingsSnapshotCacheInvalidation);
  AddTest(tests, "SidebarRegistry/PluginTreeToggle", TestPluginTreeSidebarToggle);
  AddTest(tests, "LanguageProviders/ASilentSignatureProviderLeavesNoIndexBehind",
          TestASilentSignatureProviderLeavesNoIndexBehind);
  AddTest(tests, "LanguageProviders/PluginQueries", TestPluginLanguageProviders);
  AddTest(tests, "LanguageProviders/DocumentSymbolsBoundedAgainstAdversarialArray",
          TestPluginDocumentSymbolsBoundedAgainstAdversarialArray);
  AddTest(tests, "SurfaceRegistry/PluginPublish", TestPluginSurfacePublish);
}

}
