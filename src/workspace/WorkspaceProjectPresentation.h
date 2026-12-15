#pragma once

#include <SDL3/SDL.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "workspace/BreadcrumbLayout.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "render/Theme.h"

namespace microide::workspace {

class PersistenceService;

struct WorkspaceTabTextModel {
  std::string display_title;
  std::string tooltip_label;
};

std::string ProjectStateDirectoryName(const std::filesystem::path& project_root);
std::filesystem::path ProjectStateDirectory(const std::filesystem::path& project_root);
std::filesystem::path ProjectConfigStatePath(const std::filesystem::path& project_root);
std::string RemoteStatusSummary(const editor::WelcomeRemoteStatus& status);
std::string BuildWorkspaceTabDisplayTitle(const std::filesystem::path& path, std::string_view fallback_title);
std::string BuildWorkspaceTabTooltipLabel(const std::filesystem::path& project_root,
                                          const std::filesystem::path& path,
                                          std::string_view fallback_title);
WorkspaceTabTextModel BuildWorkspaceTabTextModel(const std::filesystem::path& project_root,
                                                 const std::filesystem::path& path,
                                                 std::string_view fallback_title);
std::string BuildEditorBreadcrumbLabel(const std::filesystem::path& project_root,
                                       const std::filesystem::path& path,
                                       bool placeholder);
BreadcrumbText BuildCompareBreadcrumb(const std::filesystem::path& project_root,
                                     const std::filesystem::path& path,
                                     std::string_view left_label,
                                     std::string_view right_label);
BreadcrumbText BuildMergeBreadcrumb(const std::filesystem::path& project_root,
                                   const std::filesystem::path& output_path,
                                   std::string_view incoming_label,
                                   std::string_view current_label);
std::size_t ProjectColorIndex(const std::filesystem::path& project_root);
void ApplyProjectAccent(render::Theme& theme, SDL_Color accent);

}
