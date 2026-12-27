#include "workspace/registries/WorkspaceKeybindingRegistry.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <unordered_map>

#include "plugin/PluginHost.h"
#include "util/StringUtil.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

SDL_Keymod NormalizedKeyModifiers(SDL_Keymod modifiers) {
  SDL_Keymod normalized = SDL_KMOD_NONE;
  if ((modifiers & SDL_KMOD_CTRL) != 0) {
    normalized = static_cast<SDL_Keymod>(normalized | SDL_KMOD_CTRL);
  }
  if ((modifiers & SDL_KMOD_SHIFT) != 0) {
    normalized = static_cast<SDL_Keymod>(normalized | SDL_KMOD_SHIFT);
  }
  if ((modifiers & SDL_KMOD_ALT) != 0) {
    normalized = static_cast<SDL_Keymod>(normalized | SDL_KMOD_ALT);
  }
  if ((modifiers & SDL_KMOD_GUI) != 0) {
    normalized = static_cast<SDL_Keymod>(normalized | SDL_KMOD_GUI);
  }
  return normalized;
}

namespace {

template <typename Binding>
bool BindingActiveIn(const Binding& binding, KeybindingContext context) {
  if (binding.context == KeybindingContext::Global) {
    return context != KeybindingContext::Terminal || binding.skips_terminal;
  }
  return binding.context == context;
}

template <typename Binding>
bool BindingMatches(const Binding& binding,
                    SDL_Keycode key,
                    SDL_Keymod modifiers,
                    KeybindingContext context) {
  if (binding.leader_key != SDLK_UNKNOWN || binding.key != key || binding.modifiers != modifiers) {
    return false;
  }
  return BindingActiveIn(binding, context);
}

template <typename Binding>
std::string FormatBindingKeysOf(const Binding& binding) {
  std::string keys;
  if (binding.leader_key != SDLK_UNKNOWN) {
    keys = FormatKeyChord(binding.leader_key, binding.leader_modifiers);
    keys.push_back(' ');
  }
  keys += FormatKeyChord(binding.key, binding.modifiers);
  return keys;
}

}

bool IsTerminalReservedChord(SDL_Keycode key, SDL_Keymod modifiers) {
  const SDL_Keymod normalized = NormalizedKeyModifiers(modifiers);
  if (normalized == static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT)) {
    return true;
  }
  return normalized == SDL_KMOD_CTRL && (key == SDLK_GRAVE || key == SDLK_PAGEUP ||
                                         key == SDLK_PAGEDOWN || key == SDLK_TAB);
}

bool KeybindingContextsOverlap(KeybindingContext a,
                               bool a_skips_terminal,
                               KeybindingContext b,
                               bool b_skips_terminal) {
  const auto active_in = [](KeybindingContext binding, bool skips, KeybindingContext where) {
    if (binding == KeybindingContext::Global) {
      return where != KeybindingContext::Terminal || skips;
    }
    return binding == where;
  };
  for (const KeybindingContext where :
       {KeybindingContext::Global, KeybindingContext::Editor, KeybindingContext::Sidebar,
        KeybindingContext::Terminal}) {
    if (active_in(a, a_skips_terminal, where) && active_in(b, b_skips_terminal, where)) {
      return true;
    }
  }
  return false;
}

std::span<const KeybindingSpec> BuiltinKeybindingSpecs() {
  static const auto kSpecs = std::to_array<KeybindingSpec>({
      KeybindingSpec{
          .id = "new-tab",
          .action = ActionId::Tab,
          .key = SDLK_N,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "save",
          .action = ActionId::Save,
          .key = SDLK_S,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "settings",
          .action = ActionId::OpenSettings,
          .key = SDLK_COMMA,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "zoom-reset",
          .action = ActionId::UiScale,
          .key = SDLK_0,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"reset", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "zoom-out",
          .action = ActionId::UiScale,
          .key = SDLK_MINUS,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"down", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "zoom-in",
          .action = ActionId::UiScale,
          .key = SDLK_EQUALS,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"up", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "sidebar-toggle",
          .action = ActionId::SidebarToggle,
          .key = SDLK_B,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "open-file",
          .action = ActionId::Open,
          .key = SDLK_O,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "workspace-symbol",
          .action = ActionId::WorkspaceSymbol,
          .key = SDLK_T,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "goto-symbol",
          .action = ActionId::GoToSymbolInEditor,
          .key = SDLK_O,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "sidebar-outline",
          .action = ActionId::SidebarShow,
          .key = SDLK_O,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Global,
          .args = {"outline", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "sidebar-notes",
          .action = ActionId::SidebarShow,
          .key = SDLK_N,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Global,
          .args = {"notes", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "file-finder",
          .action = ActionId::Files,
          .key = SDLK_P,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "focus-group-1",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_1,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"1", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-2",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_2,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"2", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-3",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_3,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"3", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-4",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_4,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"4", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-5",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_5,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"5", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-6",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_6,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"6", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-7",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_7,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"7", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "focus-group-8",
          .action = ActionId::FocusEditorGroup,
          .key = SDLK_8,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"8", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "navigate-back",
          .action = ActionId::NavigateBack,
          .key = SDLK_LEFT,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "navigate-forward",
          .action = ActionId::NavigateForward,
          .key = SDLK_RIGHT,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = false,
      },
      KeybindingSpec{
          .id = "save-as",
          .action = ActionId::SaveAs,
          .key = SDLK_S,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "quit",
          .action = ActionId::Quit,
          .key = SDLK_Q,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "quick-note",
          .action = ActionId::QuickNote,
          .key = SDLK_B,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "reopen-closed-editor",
          .action = ActionId::ReopenClosedEditor,
          .key = SDLK_T,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "command-palette",
          .action = ActionId::OpenCommandPalette,
          .key = SDLK_P,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "command-palette-f1",
          .action = ActionId::OpenCommandPalette,
          .key = SDLK_F1,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "next-problem",
          .action = ActionId::GoToNextProblemInFiles,
          .key = SDLK_F8,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "previous-problem",
          .action = ActionId::GoToPreviousProblemInFiles,
          .key = SDLK_F8,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-pause",
          .action = ActionId::DebugPause,
          .key = SDLK_F6,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "focus-next-part",
          .action = ActionId::FocusNextPart,
          .key = SDLK_F6,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .shares_chord = true,
      },
      KeybindingSpec{
          .id = "focus-previous-part",
          .action = ActionId::FocusPreviousPart,
          .key = SDLK_F6,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-start-or-continue",
          .action = ActionId::DebugStartOrContinue,
          .key = SDLK_F5,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-stop",
          .action = ActionId::StopDebugging,
          .key = SDLK_F5,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-step-over",
          .action = ActionId::DebugStepOver,
          .key = SDLK_F10,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-step-in",
          .action = ActionId::DebugStepIn,
          .key = SDLK_F11,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-step-out",
          .action = ActionId::DebugStepOut,
          .key = SDLK_F11,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "debug-restart",
          .action = ActionId::DebugRestart,
          .key = SDLK_F5,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-pane-toggle",
          .action = ActionId::DebugPaneToggle,
          .key = SDLK_D,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-pane-callstack",
          .action = ActionId::DebugPaneShowCallStack,
          .key = SDLK_1,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-pane-variables",
          .action = ActionId::DebugPaneShowVariables,
          .key = SDLK_2,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-pane-watch",
          .action = ActionId::DebugPaneShowWatch,
          .key = SDLK_3,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-pane-breakpoints",
          .action = ActionId::DebugPaneShowBreakpoints,
          .key = SDLK_4,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "debug-show-output",
          .action = ActionId::DebugShowOutput,
          .key = SDLK_5,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "undo",
          .action = ActionId::Undo,
          .key = SDLK_Z,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "redo-y",
          .action = ActionId::Redo,
          .key = SDLK_Y,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "redo-z",
          .action = ActionId::Redo,
          .key = SDLK_Z,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "copy",
          .action = ActionId::CopySelection,
          .key = SDLK_C,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "cut",
          .action = ActionId::CutSelection,
          .key = SDLK_X,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "paste",
          .action = ActionId::PasteClipboard,
          .key = SDLK_V,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "select-all",
          .action = ActionId::SelectAll,
          .key = SDLK_A,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "next-tab",
          .action = ActionId::TabSwitch,
          .key = SDLK_PAGEDOWN,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"+1", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "previous-tab",
          .action = ActionId::TabSwitch,
          .key = SDLK_PAGEUP,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {"-1", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "move-tab-right",
          .action = ActionId::TabMove,
          .key = SDLK_PAGEDOWN,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {"+1", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "move-tab-left",
          .action = ActionId::TabMove,
          .key = SDLK_PAGEUP,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {"-1", {}},
          .arg_count = 1,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "close-tab",
          .action = ActionId::CloseActiveTab,
          .key = SDLK_W,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "find",
          .action = ActionId::Search,
          .key = SDLK_F,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-find",
          .action = ActionId::TerminalFind,
          .key = SDLK_F,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "browse-folder",
          .action = ActionId::BrowseFolder,
          .key = SDLK_PERIOD,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "project-replace",
          .action = ActionId::ProjectReplace,
          .key = SDLK_H,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "replace",
          .action = ActionId::ReplaceInBuffer,
          .key = SDLK_H,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "find-next",
          .action = ActionId::FindNext,
          .key = SDLK_F3,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "find-previous",
          .action = ActionId::FindPrevious,
          .key = SDLK_F3,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "project-search",
          .action = ActionId::ProjectSearch,
          .key = SDLK_F,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "completion",
          .action = ActionId::Completion,
          .key = SDLK_SPACE,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "term-insert-reference",
          .action = ActionId::TerminalInsertReference,
          .key = SDLK_K,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "insert-snippet",
          .action = ActionId::InsertSnippet,
          .key = SDLK_J,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "code-actions",
          .action = ActionId::CodeActions,
          .key = SDLK_PERIOD,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "format-document",
          .action = ActionId::FormatDocument,
          .key = SDLK_I,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "rename-symbol",
          .action = ActionId::RenameSymbol,
          .key = SDLK_F2,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "goto-definition",
          .action = ActionId::GoToDefinition,
          .key = SDLK_F12,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "goto-implementation",
          .action = ActionId::GoToImplementation,
          .key = SDLK_F12,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "find-references",
          .action = ActionId::FindReferences,
          .key = SDLK_F12,
          .modifiers = SDL_KMOD_SHIFT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "signature-help",
          .action = ActionId::SignatureHelp,
          .key = SDLK_SPACE,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "jump-to-matching-bracket",
          .action = ActionId::JumpToMatchingBracket,
          .key = SDLK_BACKSLASH,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "toggle-task",
          .action = ActionId::ToggleTask,
          .key = SDLK_X,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "toggle-line-comment",
          .action = ActionId::ToggleLineComment,
          .key = SDLK_SLASH,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "toggle-block-comment",
          .action = ActionId::ToggleBlockComment,
          .key = SDLK_A,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "column-select-up",
          .action = ActionId::ColumnSelectUp,
          .key = SDLK_UP,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "column-select-down",
          .action = ActionId::ColumnSelectDown,
          .key = SDLK_DOWN,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "column-select-left",
          .action = ActionId::ColumnSelectLeft,
          .key = SDLK_LEFT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "column-select-right",
          .action = ActionId::ColumnSelectRight,
          .key = SDLK_RIGHT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "move-line-up",
          .action = ActionId::MoveLineUp,
          .key = SDLK_UP,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "move-line-down",
          .action = ActionId::MoveLineDown,
          .key = SDLK_DOWN,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "duplicate-line",
          .action = ActionId::DuplicateLine,
          .key = SDLK_DOWN,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "copy-line-up",
          .action = ActionId::CopyLineUp,
          .key = SDLK_UP,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "insert-line-below",
          .action = ActionId::InsertLineBelow,
          .key = SDLK_RETURN,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "insert-line-above",
          .action = ActionId::InsertLineAbove,
          .key = SDLK_RETURN,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "delete-line",
          .action = ActionId::DeleteLine,
          .key = SDLK_K,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "expand-selection",
          .action = ActionId::ExpandSelection,
          .key = SDLK_RIGHT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "shrink-selection",
          .action = ActionId::ShrinkSelection,
          .key = SDLK_LEFT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-cursor-above",
          .action = ActionId::AddCursorAbove,
          .key = SDLK_UP,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-cursor-below",
          .action = ActionId::AddCursorBelow,
          .key = SDLK_DOWN,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-cursors-to-line-ends",
          .action = ActionId::AddCursorsToLineEnds,
          .key = SDLK_I,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-cursor-next-match",
          .action = ActionId::AddCursorAtNextMatch,
          .key = SDLK_D,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-cursor-all-matches",
          .action = ActionId::AddCursorAtAllMatches,
          .key = SDLK_L,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "goto-line",
          .action = ActionId::Goto,
          .key = SDLK_G,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "open-folder",
          .action = ActionId::ProjectOpen,
          .key = SDLK_O,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "save-all",
          .action = ActionId::SaveAll,
          .key = SDLK_S,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "color-theme",
          .action = ActionId::Colorscheme,
          .key = SDLK_T,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "markdown-view-toggle",
          .action = ActionId::ToggleMarkdownView,
          .key = SDLK_V,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "language-mode",
          .action = ActionId::LanguageMode,
          .key = SDLK_M,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "fold-all",
          .action = ActionId::FoldAll,
          .key = SDLK_0,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "unfold-all",
          .action = ActionId::UnfoldAll,
          .key = SDLK_J,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "show-hover",
          .action = ActionId::ShowHover,
          .key = SDLK_I,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "git-stage-selected-ranges",
          .action = ActionId::GitStageSelectedRanges,
          .key = SDLK_S,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "git-unstage-selected-ranges",
          .action = ActionId::GitUnstageSelectedRanges,
          .key = SDLK_N,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "git-revert-selected-ranges",
          .action = ActionId::GitRevertSelectedRanges,
          .key = SDLK_R,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "focus-editor-group-left",
          .action = ActionId::FocusEditorGroupLeft,
          .key = SDLK_LEFT,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "focus-editor-group-right",
          .action = ActionId::FocusEditorGroupRight,
          .key = SDLK_RIGHT,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "focus-editor-group-up",
          .action = ActionId::FocusEditorGroupUp,
          .key = SDLK_UP,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "focus-editor-group-down",
          .action = ActionId::FocusEditorGroupDown,
          .key = SDLK_DOWN,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "move-editor-group-left",
          .action = ActionId::MoveEditorGroupLeft,
          .key = SDLK_LEFT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "move-editor-group-right",
          .action = ActionId::MoveEditorGroupRight,
          .key = SDLK_RIGHT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "move-editor-group-up",
          .action = ActionId::MoveEditorGroupUp,
          .key = SDLK_UP,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "move-editor-group-down",
          .action = ActionId::MoveEditorGroupDown,
          .key = SDLK_DOWN,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "breakpoint-toggle",
          .action = ActionId::BreakpointToggle,
          .key = SDLK_F9,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "wrap-toggle",
          .action = ActionId::Wrap,
          .key = SDLK_Z,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "indent-lines",
          .action = ActionId::IndentLines,
          .key = SDLK_RIGHTBRACKET,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "outdent-lines",
          .action = ActionId::OutdentLines,
          .key = SDLK_LEFTBRACKET,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "split-right",
          .action = ActionId::SplitEditorRight,
          .key = SDLK_BACKSLASH,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "sidebar-explorer",
          .action = ActionId::SidebarShow,
          .key = SDLK_E,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {"tree", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "sidebar-git",
          .action = ActionId::SidebarShow,
          .key = SDLK_G,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {"git", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "sidebar-problems",
          .action = ActionId::SidebarShow,
          .key = SDLK_M,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {"problems", {}},
          .arg_count = 1,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "next-diagnostic",
          .action = ActionId::GoToNextDiagnostic,
          .key = SDLK_F8,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "previous-diagnostic",
          .action = ActionId::GoToPreviousDiagnostic,
          .key = SDLK_F8,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_SHIFT | SDL_KMOD_ALT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "diff-previous-change",
          .action = ActionId::ComparePreviousChange,
          .key = SDLK_LEFTBRACKET,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "diff-next-change",
          .action = ActionId::CompareNextChange,
          .key = SDLK_RIGHTBRACKET,
          .modifiers = SDL_KMOD_ALT,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "diff-previous-file",
          .action = ActionId::ComparePreviousReviewFile,
          .key = SDLK_LEFTBRACKET,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_ALT | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "add-review-comment",
          .action = ActionId::AddReviewComment,
          .key = SDLK_C,
          .modifiers = SDL_KMOD_NONE,
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .leader_key = SDLK_K,
          .leader_modifiers = SDL_KMOD_CTRL,
      },
      KeybindingSpec{
          .id = "diff-next-file",
          .action = ActionId::CompareNextReviewFile,
          .key = SDLK_RIGHTBRACKET,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_ALT | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "fold",
          .action = ActionId::Fold,
          .key = SDLK_LEFTBRACKET,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "unfold",
          .action = ActionId::Unfold,
          .key = SDLK_RIGHTBRACKET,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Editor,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-toggle",
          .action = ActionId::TerminalToggle,
          .key = SDLK_GRAVE,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "terminal-new",
          .action = ActionId::Term,
          .key = SDLK_GRAVE,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "panel-toggle",
          .action = ActionId::PanelToggle,
          .key = SDLK_J,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "panel-maximize",
          .action = ActionId::PanelToggleMaximized,
          .key = SDLK_J,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "terminal-select-all",
          .action = ActionId::TerminalSelectAll,
          .key = SDLK_A,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-split",
          .action = ActionId::TerminalSplit,
          .key = SDLK_BACKSLASH,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-pane-left",
          .action = ActionId::TerminalFocusPaneLeft,
          .key = SDLK_LEFT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-pane-right",
          .action = ActionId::TerminalFocusPaneRight,
          .key = SDLK_RIGHT,
          .modifiers = static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT),
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-next-alert",
          .action = ActionId::TerminalNextAlert,
          .key = SDLK_N,
          .modifiers = SDL_KMOD_CTRL | SDL_KMOD_SHIFT,
          .context = KeybindingContext::Global,
          .args = {},
          .arg_count = 0,
          .command_name = {},
          .skips_terminal = true,
      },
      KeybindingSpec{
          .id = "terminal-next",
          .action = ActionId::TerminalNext,
          .key = SDLK_PAGEDOWN,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
      KeybindingSpec{
          .id = "terminal-prev",
          .action = ActionId::TerminalPrev,
          .key = SDLK_PAGEUP,
          .modifiers = SDL_KMOD_CTRL,
          .context = KeybindingContext::Terminal,
          .args = {},
          .arg_count = 0,
          .command_name = {},
      },
  });
  return kSpecs;
}

const KeybindingSpec* FindBuiltinKeybinding(std::string_view id) {
  const auto specs = BuiltinKeybindingSpecs();
  const auto it = std::find_if(specs.begin(), specs.end(),
                               [id](const KeybindingSpec& spec) { return spec.id == id; });
  return it == specs.end() ? nullptr : &(*it);
}

const KeybindingSpec* FindBuiltinKeybindingByKey(SDL_Keycode key,
                                                  SDL_Keymod modifiers,
                                                  KeybindingContext context) {
  const SDL_Keymod relevant = NormalizedKeyModifiers(modifiers);
  for (const KeybindingSpec& spec : BuiltinKeybindingSpecs()) {
    if (BindingMatches(spec, key, relevant, context)) {
      return &spec;
    }
  }
  return nullptr;
}

std::vector<ResolvedKeybinding> ResolveKeybindings(
    const plugin::PluginHost& plugin_host,
    const std::vector<std::string>& disabled_ids,
    const std::vector<std::string>& skip_shell) {
  return ResolveKeybindings(plugin_host.ContributedKeybindings(), disabled_ids, skip_shell);
}

namespace {

std::vector<ResolvedKeybinding> ResolveKeybindingsReporting(
    const std::vector<plugin::PluginHost::ContributedKeybinding>& contributed,
    const std::vector<std::string>& disabled_ids,
    const std::vector<std::string>& skip_shell,
    std::vector<RefusedKeybinding>* refused) {
  std::vector<ResolvedKeybinding> result;
  const auto builtin_specs = BuiltinKeybindingSpecs();
  result.reserve(builtin_specs.size() + contributed.size());

  const auto is_disabled = [&](std::string_view id) {
    return std::find(disabled_ids.begin(), disabled_ids.end(), id) != disabled_ids.end();
  };
  const auto skips_terminal = [&](std::string_view id, bool skips) {
    for (const std::string& entry : skip_shell) {
      const bool removes = entry.starts_with('-');
      if (std::string_view(entry).substr(removes ? 1 : 0) == id) {
        skips = !removes;
      }
    }
    return skips;
  };

  for (const KeybindingSpec& spec : builtin_specs) {
    if (is_disabled(spec.id)) {
      continue;
    }
    ResolvedKeybinding rb;
    rb.id = std::string(spec.id);
    rb.action = spec.action;
    rb.key = spec.key;
    rb.modifiers = spec.modifiers;
    rb.context = spec.context;
    for (std::size_t i = 0; i < spec.arg_count; ++i) {
      rb.args.emplace_back(spec.args[i]);
    }
    rb.command_name = spec.command_name;
    rb.from_plugin = false;
    rb.skips_terminal = skips_terminal(spec.id, spec.skips_terminal);
    rb.shares_chord = spec.shares_chord;
    rb.leader_key = spec.leader_key;
    rb.leader_modifiers = spec.leader_modifiers;
    result.push_back(std::move(rb));
  }

  const auto chord_key = [](SDL_Keycode key, SDL_Keymod normalized_mods) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(key)) << 16) |
           static_cast<std::uint16_t>(normalized_mods);
  };
  struct TakenChord {
    std::uint64_t chord = 0;
    KeybindingContext context = KeybindingContext::Global;
    bool skips_terminal = false;
    std::size_t owner = 0;
  };
  std::vector<TakenChord> taken;
  taken.reserve(result.size() + contributed.size());
  for (const ResolvedKeybinding& existing : result) {
    const SDL_Keycode held_key = existing.leader_key != SDLK_UNKNOWN ? existing.leader_key : existing.key;
    const SDL_Keymod held_mods =
        existing.leader_key != SDLK_UNKNOWN ? existing.leader_modifiers : existing.modifiers;
    taken.push_back(TakenChord{chord_key(held_key, NormalizedKeyModifiers(held_mods)), existing.context,
                               existing.skips_terminal, static_cast<std::size_t>(&existing - result.data())});
  }
  const auto by_chord = [](const TakenChord& a, const TakenChord& b) { return a.chord < b.chord; };
  std::stable_sort(taken.begin(), taken.end(), by_chord);
  const auto holder_of = [&](SDL_Keycode key, SDL_Keymod mods, KeybindingContext context,
                             bool skips) -> const TakenChord* {
    const TakenChord probe{chord_key(key, NormalizedKeyModifiers(mods))};
    const auto [first, last] = std::equal_range(taken.begin(), taken.end(), probe, by_chord);
    const auto holder = std::find_if(first, last, [&](const TakenChord& entry) {
      return KeybindingContextsOverlap(entry.context, entry.skips_terminal, context, skips);
    });
    return holder == last ? nullptr : &*holder;
  };

  for (const auto& contrib : contributed) {
    if (is_disabled(contrib.id)) {
      continue;
    }
    SDL_Keycode key = SDLK_UNKNOWN;
    SDL_Keymod mods = SDL_KMOD_NONE;
    if (!ParseKeyChord(contrib.key_chord, &key, &mods)) {
      if (refused != nullptr) {
        refused->push_back(RefusedKeybinding{
            .id = contrib.id, .chord = contrib.key_chord, .why = "it names no key"});
      }
      continue;
    }
    KeybindingContext context = KeybindingContext::Global;
    if (contrib.context == "editor") {
      context = KeybindingContext::Editor;
    } else if (contrib.context == "sidebar") {
      context = KeybindingContext::Sidebar;
    } else if (contrib.context == "terminal") {
      context = KeybindingContext::Terminal;
    }
    const bool skips = context == KeybindingContext::Global &&
                       skips_terminal(contrib.id, contrib.skips_terminal);
    if (const TakenChord* holder = holder_of(key, mods, context, skips); holder != nullptr) {
      if (refused != nullptr) {
        refused->push_back(RefusedKeybinding{.id = contrib.id,
                                             .chord = FormatKeyChord(key, mods),
                                             .why = result[holder->owner].id + " already uses it"});
      }
      continue;
    }
    const ActionSpec* spec = FindWorkspaceActionByCommand(contrib.action);
    ResolvedKeybinding rb;
    rb.id = contrib.id;
    if (spec != nullptr) {
      rb.action = spec->id;
    } else {
      rb.command_name = contrib.action;
    }
    rb.key = key;
    rb.modifiers = mods;
    rb.context = context;
    rb.from_plugin = true;
    rb.skips_terminal = skips;
    const TakenChord accepted{chord_key(key, NormalizedKeyModifiers(mods)), context, skips, result.size()};
    taken.insert(std::upper_bound(taken.begin(), taken.end(), accepted, by_chord), accepted);
    result.push_back(std::move(rb));
  }

  return result;
}

}

std::vector<ResolvedKeybinding> ResolveKeybindings(
    const std::vector<plugin::PluginHost::ContributedKeybinding>& contributed,
    const std::vector<std::string>& disabled_ids,
    const std::vector<std::string>& skip_shell) {
  return ResolveKeybindingsReporting(contributed, disabled_ids, skip_shell, nullptr);
}

std::vector<RefusedKeybinding> RefusedContributedKeybindings(
    const std::vector<plugin::PluginHost::ContributedKeybinding>& contributed,
    const std::vector<std::string>& disabled_ids,
    const std::vector<std::string>& skip_shell) {
  std::vector<RefusedKeybinding> refused;
  (void)ResolveKeybindingsReporting(contributed, disabled_ids, skip_shell, &refused);
  return refused;
}

const ResolvedKeybinding* FindKeybinding(const std::vector<ResolvedKeybinding>& bindings,
                                          SDL_Keycode key,
                                          SDL_Keymod modifiers,
                                          KeybindingContext context,
                                          const std::function<bool(ActionId)>& action_enabled) {
  const SDL_Keymod relevant = NormalizedKeyModifiers(modifiers);
  const ResolvedKeybinding* first = nullptr;
  for (const ResolvedKeybinding& rb : bindings) {
    if (!BindingMatches(rb, key, relevant, context)) {
      continue;
    }
    if (!action_enabled) {
      return &rb;
    }
    if (first == nullptr) {
      first = &rb;
    }
    if (!rb.command_name.empty() || action_enabled(rb.action)) {
      return &rb;
    }
  }
  return first;
}

const ResolvedKeybinding* FindChordKeybinding(const std::vector<ResolvedKeybinding>& bindings,
                                               SDL_Keycode leader_key,
                                               SDL_Keymod leader_modifiers,
                                               SDL_Keycode key,
                                               SDL_Keymod modifiers,
                                               KeybindingContext context,
                                               const std::function<bool(ActionId)>& action_enabled) {
  const SDL_Keymod relevant_leader = NormalizedKeyModifiers(leader_modifiers);
  const SDL_Keymod relevant = NormalizedKeyModifiers(modifiers);
  if (key >= SDLK_KP_1 && key <= SDLK_KP_9) {
    key = static_cast<SDL_Keycode>(SDLK_1 + (key - SDLK_KP_1));
  } else if (key == SDLK_KP_0) {
    key = SDLK_0;
  }
  const ResolvedKeybinding* first = nullptr;
  for (const ResolvedKeybinding& rb : bindings) {
    if (rb.leader_key == SDLK_UNKNOWN || rb.leader_key != leader_key ||
        rb.leader_modifiers != relevant_leader || rb.key != key || rb.modifiers != relevant ||
        !BindingActiveIn(rb, context)) {
      continue;
    }
    if (!action_enabled || !rb.command_name.empty() || action_enabled(rb.action)) {
      return &rb;
    }
    if (first == nullptr) {
      first = &rb;
    }
  }
  return first;
}

bool IsChordLeader(const std::vector<ResolvedKeybinding>& bindings,
                   SDL_Keycode key,
                   SDL_Keymod modifiers,
                   KeybindingContext context) {
  const SDL_Keymod relevant = NormalizedKeyModifiers(modifiers);
  return std::any_of(bindings.begin(), bindings.end(), [&](const ResolvedKeybinding& rb) {
    return rb.leader_key != SDLK_UNKNOWN && rb.leader_key == key && rb.leader_modifiers == relevant &&
           BindingActiveIn(rb, context);
  });
}

std::string FormatBindingKeys(const KeybindingSpec& binding) { return FormatBindingKeysOf(binding); }
std::string FormatBindingKeys(const ResolvedKeybinding& binding) { return FormatBindingKeysOf(binding); }

bool ParseKeyChord(std::string_view chord, SDL_Keycode* key_out, SDL_Keymod* mods_out) {
  if (key_out == nullptr || mods_out == nullptr) {
    return false;
  }

  SDL_Keymod mods = SDL_KMOD_NONE;
  std::string remaining(chord);

  while (true) {
    std::string lower = util::ToLowerAscii(remaining);
    if (lower.starts_with("ctrl+")) {
      mods = static_cast<SDL_Keymod>(mods | SDL_KMOD_CTRL);
      remaining = remaining.substr(5);
    } else if (lower.starts_with("shift+")) {
      mods = static_cast<SDL_Keymod>(mods | SDL_KMOD_SHIFT);
      remaining = remaining.substr(6);
    } else if (lower.starts_with("alt+")) {
      mods = static_cast<SDL_Keymod>(mods | SDL_KMOD_ALT);
      remaining = remaining.substr(4);
    } else if (lower.starts_with("meta+") || lower.starts_with("super+") ||
               lower.starts_with("cmd+")) {
      mods = static_cast<SDL_Keymod>(mods | SDL_KMOD_GUI);
      const std::size_t plus = remaining.find('+');
      remaining = remaining.substr(plus + 1);
    } else {
      break;
    }
  }

  const std::string lower_key = util::ToLowerAscii(remaining);
  if (lower_key.size() == 1 && lower_key[0] > ' ' && lower_key[0] < 0x7F) {
    *key_out = static_cast<SDL_Keycode>(static_cast<unsigned char>(lower_key[0]));
    *mods_out = mods;
    return true;
  }

  if (lower_key.size() >= 2 && lower_key.size() <= 3 && lower_key[0] == 'f') {
    bool all_digits = true;
    for (std::size_t i = 1; i < lower_key.size(); ++i) {
      if (!util::IsAsciiDigit(static_cast<unsigned char>(lower_key[i]))) {
        all_digits = false;
        break;
      }
    }
    if (all_digits) {
      std::string sdl_name = lower_key;
      sdl_name[0] = 'F';
      const SDL_Keycode key = SDL_GetKeyFromName(sdl_name.c_str());
      if (key != SDLK_UNKNOWN) {
        *key_out = key;
        *mods_out = mods;
        return true;
      }
    }
  }

  static const std::pair<std::string_view, SDL_Keycode> kNamedKeys[] = {
      {"escape", SDLK_ESCAPE},   {"esc", SDLK_ESCAPE},        {"enter", SDLK_RETURN},
      {"return", SDLK_RETURN},   {"tab", SDLK_TAB},           {"space", SDLK_SPACE},
      {"backspace", SDLK_BACKSPACE}, {"delete", SDLK_DELETE}, {"insert", SDLK_INSERT},
      {"home", SDLK_HOME},       {"end", SDLK_END},           {"pageup", SDLK_PAGEUP},
      {"pagedown", SDLK_PAGEDOWN}, {"up", SDLK_UP},           {"down", SDLK_DOWN},
      {"left", SDLK_LEFT},       {"right", SDLK_RIGHT},       {"menu", SDLK_APPLICATION},
      {"kp_add", SDLK_KP_PLUS},  {"kp_subtract", SDLK_KP_MINUS},
  };
  for (const auto& [name, key] : kNamedKeys) {
    if (lower_key == name) {
      *key_out = key;
      *mods_out = mods;
      return true;
    }
  }

  return false;
}

std::string FormatKeyChord(SDL_Keycode key, SDL_Keymod modifiers) {
  std::string result;
  if (modifiers & SDL_KMOD_CTRL) {
    result += "Ctrl+";
  }
  if (modifiers & SDL_KMOD_SHIFT) {
    result += "Shift+";
  }
  if (modifiers & SDL_KMOD_ALT) {
    result += "Alt+";
  }
  if (modifiers & SDL_KMOD_GUI) {
    result += "Super+";
  }
  if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
    result += "Enter";
    return result;
  }
  const char* name = SDL_GetKeyName(key);
  if (name != nullptr && name[0] != '\0') {
    result += name;
  }
  return result;
}

}
