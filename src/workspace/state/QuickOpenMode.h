#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

enum class QuickOpenMode : std::uint8_t {
  Files,
  Commands,
  DocumentSymbol,
  WorkspaceSymbol,
  Line,
  Note,
};

inline constexpr char QuickOpenPrefix(QuickOpenMode mode) {
  switch (mode) {
    case QuickOpenMode::Commands:
      return '>';
    case QuickOpenMode::DocumentSymbol:
      return '@';
    case QuickOpenMode::WorkspaceSymbol:
      return '#';
    case QuickOpenMode::Line:
      return ':';
    case QuickOpenMode::Note:
      return '!';
    case QuickOpenMode::Files:
      break;
  }
  return '\0';
}

inline constexpr QuickOpenMode QuickOpenModeOfQuery(std::string_view query) {
  if (query.empty()) {
    return QuickOpenMode::Files;
  }
  for (const QuickOpenMode mode : {QuickOpenMode::Commands, QuickOpenMode::DocumentSymbol,
                                   QuickOpenMode::WorkspaceSymbol, QuickOpenMode::Line, QuickOpenMode::Note}) {
    if (query.front() == QuickOpenPrefix(mode)) {
      return mode;
    }
  }
  return QuickOpenMode::Files;
}

inline constexpr std::string_view QueryAfterQuickOpenPrefix(std::string_view query, QuickOpenMode mode) {
  const char prefix = QuickOpenPrefix(mode);
  if (prefix != '\0' && query.starts_with(prefix)) {
    query.remove_prefix(1);
  }
  return query;
}

inline std::string WithQuickOpenPrefix(QuickOpenMode mode, std::string_view rest) {
  std::string query;
  if (const char prefix = QuickOpenPrefix(mode); prefix != '\0') {
    query.push_back(prefix);
  }
  query.append(QueryAfterQuickOpenPrefix(rest, mode));
  return query;
}

inline constexpr std::optional<QuickOpenMode> QuickOpenModeOfKind(QuickPickKind kind) {
  switch (kind) {
    case QuickPickKind::DocumentSymbol:
      return QuickOpenMode::DocumentSymbol;
    case QuickPickKind::WorkspaceSymbol:
      return QuickOpenMode::WorkspaceSymbol;
    case QuickPickKind::GoToLine:
      return QuickOpenMode::Line;
    case QuickPickKind::Note:
      return QuickOpenMode::Note;
    case QuickPickKind::LaunchConfig:
    case QuickPickKind::ColorTheme:
    case QuickPickKind::LanguageMode:
    case QuickPickKind::RecentEditor:
    case QuickPickKind::RunCommand:
      break;
  }
  return std::nullopt;
}

inline std::optional<QuickOpenMode> ShownQuickOpenMode(const OverlayState& overlay) {
  if (!overlay.visible) {
    return std::nullopt;
  }
  switch (overlay.mode) {
    case OverlayMode::FileFinder:
      return overlay.workflow.file_finder_compare_title.empty() ? std::optional(QuickOpenMode::Files)
                                                                : std::nullopt;
    case OverlayMode::CommandPalette:
      return QuickOpenMode::Commands;
    case OverlayMode::QuickPick:
      return QuickOpenModeOfKind(overlay.workflow.quick_pick.kind);
    case OverlayMode::BufferSearch:
    case OverlayMode::BufferReplace:
    case OverlayMode::CommitPicker:
    case OverlayMode::Completion:
    case OverlayMode::CodeActions:
      break;
  }
  return std::nullopt;
}

inline std::string_view QuickPickFilterText(const QuickPickState& picker) {
  const std::optional<QuickOpenMode> mode = QuickOpenModeOfKind(picker.kind);
  return mode.has_value() ? QueryAfterQuickOpenPrefix(picker.query.text(), *mode) : picker.query.text();
}

inline std::string_view CommandPaletteQueryText(const CommandPaletteState& palette) {
  std::string_view text = QueryAfterQuickOpenPrefix(palette.query.text(), QuickOpenMode::Commands);
  while (!text.empty() && text.front() == ' ') {
    text.remove_prefix(1);
  }
  return text;
}

}
