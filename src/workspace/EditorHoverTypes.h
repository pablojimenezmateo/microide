#pragma once

#include <filesystem>
#include <cstdint>
#include <SDL3/SDL.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

#include "editor/DiagnosticsStore.h"
#include "plugin/PluginHost.h"
#include "workspace/PopupFrame.h"

namespace microide::workspace {

struct HoverPresentation;

struct HoverAnswer {
  plugin::PluginHost::HoverResult text;
  std::shared_ptr<const HoverPresentation> markdown;
};

struct PluginHoverCache {
  enum class State { Empty, Kickoff, Pending, Resolved, Failed };
  std::filesystem::path path;
  std::size_t line = 0;
  std::size_t column = 0;
  std::uint64_t generation = 0;
  State state = State::Empty;
  Uint64 failed_at_ms = 0;
  bool server_ended = false;
  HoverAnswer result;
  bool Matches(const std::filesystem::path& other_path, std::size_t other_line,
               std::size_t other_column) const {
    return state != State::Empty && line == other_line && column == other_column &&
           path == other_path;
  }
  bool Answered() const { return state == State::Resolved || state == State::Failed; }
  void Forget() {
    state = State::Empty;
    ++generation;
  }
};

struct DebugHoverValue {
  std::string value;
  std::string type;
  bool operator==(const DebugHoverValue&) const = default;
};

struct HoveredText {
  const editor::TextViewport* viewport = nullptr;
  std::uint64_t content_revision = 0;
  std::size_t line = 0;

  bool operator==(const HoveredText&) const = default;
};

struct EditorHoverTarget {
  enum class Kind {
    Blame,
    Diagnostic,
    Plugin,
    DebugValue,
  };

  Kind kind = Kind::Blame;
  SDL_FRect anchor_rect{};
  std::size_t blame_line_index = 0;
  std::optional<editor::PublishedDiagnostic> diagnostic;
  std::optional<plugin::PluginHost::HoverResult> plugin_hover;
  std::optional<DebugHoverValue> debug_value;
  std::shared_ptr<const HoverPresentation> markdown;
  HoveredText text{};

  bool operator==(const EditorHoverTarget& other) const {
    return kind == other.kind && anchor_rect.x == other.anchor_rect.x &&
           anchor_rect.y == other.anchor_rect.y && anchor_rect.w == other.anchor_rect.w &&
           anchor_rect.h == other.anchor_rect.h &&
           blame_line_index == other.blame_line_index && diagnostic == other.diagnostic &&
           plugin_hover == other.plugin_hover && debug_value == other.debug_value && markdown == other.markdown;
  }
};

struct EditorHoverPopupLayout {
  EditorHoverTarget::Kind kind = EditorHoverTarget::Kind::Blame;
  SDL_FRect anchor_rect{};
  SDL_FRect rect{};
  std::size_t blame_line_index = 0;
  std::optional<editor::PublishedDiagnostic> diagnostic;
  std::optional<plugin::PluginHost::HoverResult> plugin_hover;
  std::optional<DebugHoverValue> debug_value;
  std::optional<SDL_FRect> primary_action_rect;
  std::shared_ptr<const HoverPresentation> markdown;
};

}
