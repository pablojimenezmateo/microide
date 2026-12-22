#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

struct DebugPaneSectionContent {
  std::size_t rows = 0;
  bool collapsed = false;
};

struct DebugPaneSectionLayout {
  SDL_FRect header{};
  SDL_FRect body{};
  bool collapsed = false;
};

struct DebugPaneSectionsLayout {
  std::array<DebugPaneSectionLayout, kDebugPaneSectionCount> sections{};

  const DebugPaneSectionLayout& Of(DebugPaneMode section) const { return sections[DebugPaneSectionIndex(section)]; }
  std::optional<DebugPaneMode> HeaderAt(float x, float y) const;
  std::optional<DebugPaneMode> BodyAt(float x, float y) const;
};

inline constexpr float kDebugPaneBoundedSectionShare = 0.30f;
inline constexpr std::size_t kDebugPaneEmptySectionRows = 2;
inline constexpr std::size_t kDebugPaneFillSectionReservedRows = 3;

std::optional<DebugPaneMode> DebugPaneFillSection(
    const std::array<DebugPaneSectionContent, kDebugPaneSectionCount>& content);

DebugPaneSectionsLayout ComputeDebugPaneSections(
    const SDL_FRect& area, float line_height,
    const std::array<DebugPaneSectionContent, kDebugPaneSectionCount>& content);

std::size_t DebugPaneSectionRowCount(const ProjectWorkspaceState& state, DebugPaneMode section);
std::size_t DebugPaneSectionItemCount(const ProjectWorkspaceState& state, DebugPaneMode section);
std::array<DebugPaneSectionContent, kDebugPaneSectionCount> DebugPaneSectionContents(
    const ProjectWorkspaceState& state);
bool DebugPaneRowIsActionable(const ProjectWorkspaceState& state, DebugPaneMode section, std::size_t row);
const DebugValueTreePane* EditedDebugValue(const ProjectWorkspaceState& state);
DebugValueTreePane* EditedDebugValue(ProjectWorkspaceState& state);
int DebugPaneSelectedRow(const ProjectWorkspaceState& state, DebugPaneMode section);
std::string_view DebugPaneSectionDetail(const DebugExecutionView& execution, DebugPaneMode section);

struct DebugPaneStatusText {
  std::string_view state;
  std::string_view reason;
  std::string_view location;
};

DebugPaneStatusText DebugPaneStatus(const DebugExecutionView& execution, bool session_stopped);

}
