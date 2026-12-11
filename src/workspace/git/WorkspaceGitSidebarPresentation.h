#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "compare/BranchReviewStateService.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct GitSidebarEntryTextModel {
  std::string primary_label;
  std::string secondary_label;
};

std::vector<GitSidebarLine> BuildGitSidebarLines(
    const GitSidebarViewModel& view_model,
    const std::unordered_set<std::string>* collapsed_directory_keys = nullptr);
std::string_view GitSidebarDirectoryPath(const GitSidebarLine& line);

std::optional<std::size_t> GitSectionActionLine(const std::vector<GitSidebarLine>& lines);
bool GitSectionActionsShown(const GitSidebarState& git, bool header_hovered);

std::optional<std::size_t> FindSelectedGitSidebarLineIndex(
    const std::vector<GitSidebarLine>& lines,
    std::size_t selected_entry_index);
GitSidebarEntryTextModel BuildGitSidebarEntryTextModel(std::string_view relative_path,
                                                       bool staged);

struct GitSidebarPresentation {
  GitSidebarViewModel view_model;
  std::vector<GitSidebarLine> lines;
};

const GitSidebarPresentation& CachedGitSidebarPresentation(
    const GitSidebarState& git,
    const std::filesystem::path& root,
    const compare::BranchReviewStateService& branch_review);

std::shared_ptr<const GitSidebarPresentation> SharedGitSidebarPresentation(
    const GitSidebarState& git,
    const std::filesystem::path& root,
    const compare::BranchReviewStateService& branch_review);

void ResetGitSidebarPresentationCacheForTesting();
std::uint64_t GitSidebarPresentationCacheHitsForTesting();
std::uint64_t GitSidebarPresentationCacheMissesForTesting();

}
