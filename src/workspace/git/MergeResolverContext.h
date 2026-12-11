#pragma once

#include <filesystem>
#include <span>
#include <string>

#include "compare/MergeConflictKind.h"
#include "compare/MergeModel.h"
#include "project/GitRepositoryState.h"
#include "workspace/git/MergeResultValidation.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

struct MergeResolverLabels {
  std::string incoming_label;
  std::string current_label;
  std::string result_label;
  std::string base_label;
};

struct MergeResolverStatus {
  std::size_t selected_conflict_index = 0;
  std::size_t total_conflicts = 0;
  std::size_t remaining_conflicts = 0;
  std::size_t remaining_files = 0;
  MergeResultState result_state = MergeResultState::Saved;
  std::string_view progress_label;
};

MergeResolverLabels BuildMergeResolverLabels(const std::filesystem::path& project_root,
                                             const std::filesystem::path& output_path,
                                             const project::GitRepositoryState& repository_state);
MergeResolverStatus BuildMergeResolverStatus(std::string& label_buffer,
                                             const MergeTabState& merge_tab,
                                             std::size_t remaining_conflicted_files);
std::optional<project::GitRepositoryEntry> FindConflictRepositoryEntry(
    const project::GitRepositoryState& repository_state,
    const std::filesystem::path& relative_path);
std::optional<project::GitRepositoryEntry> FindConflictEntryForFile(
    const project::GitRepositoryState& repository_state, const std::filesystem::path& project_root,
    const std::filesystem::path& file);
std::optional<MergeIndexConflict> IndexConflictOf(const project::GitRepositoryState& repository_state,
                                                  const std::filesystem::path& project_root,
                                                  const std::filesystem::path& file);

std::span<const std::string> EnsureMergePreviewLines(MergeTabState& merge_tab,
                                                     std::size_t conflict_index,
                                                     compare::MergeChoice choice);

}
