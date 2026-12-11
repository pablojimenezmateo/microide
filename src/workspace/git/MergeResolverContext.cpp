#include "workspace/git/MergeResolverContext.h"

#include "project/GitCommandUtil.h"
#include "util/StringUtil.h"
#include "project/GitRepositoryState.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/WorkspaceUiText.h"

#include <optional>

namespace microide::workspace {
namespace {

std::string BranchLabel(const project::GitRepositoryState& state) {
  if (!state.repo_available) {
    return {};
  }
  switch (state.branch.head_kind) {
    case project::GitHeadKind::Detached:
      if (!state.branch.branch_name.empty()) {
        return state.branch.branch_name;
      }
      if (state.branch.head_oid.size() >= 7) {
        return "detached @ " + state.branch.head_oid.substr(0, 7);
      }
      return "detached";
    case project::GitHeadKind::Unborn:
      return "(unborn)";
    case project::GitHeadKind::Normal:
      if (!state.branch.branch_name.empty()) {
        return state.branch.branch_name;
      }
      break;
  }
  if (state.branch.head_oid.size() >= 7) {
    return state.branch.head_oid.substr(0, 7);
  }
  return "HEAD";
}

std::string IncomingRefLabel(const project::GitRepositoryState& repository_state) {
  if (!repository_state.pending_merge_head.empty()) {
    return repository_state.pending_merge_head.substr(0, 7);
  }
  if (repository_state.operation_state == project::GitOperationStateKind::Rebase ||
      repository_state.operation_state == project::GitOperationStateKind::CherryPick) {
    return "upstream";
  }
  return "incoming";
}

std::string PaneLabel(std::string_view role, std::string_view ref_context) {
  if (ref_context.empty()) {
    return std::string(role);
  }
  return std::string(role) + " (" + std::string(ref_context) + ")";
}

std::string_view ResultStateNote(MergeResultState state, const compare::MergeFileConflictMetadata& metadata) {
  if (state == MergeResultState::Invalid && metadata.text_hunks_available) {
    return "conflict markers remain";
  }
  return {};
}

}

MergeResolverLabels BuildMergeResolverLabels(const std::filesystem::path& project_root,
                                             const std::filesystem::path& output_path,
                                             const project::GitRepositoryState& repository_state) {
  const std::string current_ref = BranchLabel(repository_state);
  const std::string incoming_ref = IncomingRefLabel(repository_state);
  const std::string path_label = RelativePathLabel(project_root, output_path);
  return MergeResolverLabels{
      .incoming_label = PaneLabel("Remote", incoming_ref),
      .current_label = PaneLabel("Local", current_ref),
      .result_label = PaneLabel("Result", path_label),
      .base_label = "Base (common ancestor)",
  };
}

MergeResolverStatus BuildMergeResolverStatus(std::string& label_buffer,
                                             const MergeTabState& merge_tab,
                                             std::size_t remaining_conflicted_files) {
  MergeResolverStatus status;
  status.selected_conflict_index =
      merge_tab.conflicts.empty()
          ? 0
          : std::min(merge_tab.selected_hunk, merge_tab.conflicts.size() - 1) + 1;
  status.total_conflicts = merge_tab.conflicts.size();
  status.remaining_conflicts = CountRemainingMergeConflicts(merge_tab.conflicts);
  status.remaining_files = remaining_conflicted_files;
  status.result_state = ComputeMergeResultState(merge_tab, merge_tab.file_conflict);

  std::string& label = label_buffer;
  label.clear();
  if (status.total_conflicts == 0) {
    status.progress_label = "No merge conflicts";
    return status;
  }
  label += "Conflict ";
  util::AppendUnsigned(label, status.selected_conflict_index);
  label += " of ";
  util::AppendUnsigned(label, status.total_conflicts);
  label += kFactSeparator;
  util::AppendUnsigned(label, status.remaining_conflicts);
  label += " unresolved";
  if (remaining_conflicted_files > 0) {
    label += kFactSeparator;
    util::AppendUnsigned(label, remaining_conflicted_files);
    label += remaining_conflicted_files == 1 ? " file" : " files";
  }
  AppendHintSegment(label, ResultStateNote(status.result_state, merge_tab.file_conflict));
  status.progress_label = label;
  return status;
}

std::optional<project::GitRepositoryEntry> FindConflictRepositoryEntry(
    const project::GitRepositoryState& repository_state,
    const std::filesystem::path& relative_path) {
  const std::string key = relative_path.generic_string();
  for (const project::GitRepositoryEntry& entry : repository_state.entries) {
    if (entry.conflicted && entry.path.relative_path == key) {
      return entry;
    }
    if (entry.conflicted && entry.old_path.has_value() &&
        entry.old_path->relative_path == key) {
      return entry;
    }
  }
  return std::nullopt;
}

std::optional<project::GitRepositoryEntry> FindConflictEntryForFile(
    const project::GitRepositoryState& repository_state, const std::filesystem::path& project_root,
    const std::filesystem::path& file) {
  if (!file.is_absolute()) {
    return FindConflictRepositoryEntry(repository_state, file);
  }
  const std::filesystem::path& root =
      repository_state.repository_root.empty() ? project_root : repository_state.repository_root;
  return FindConflictRepositoryEntry(repository_state, file.lexically_normal().lexically_relative(root));
}

std::optional<MergeIndexConflict> IndexConflictOf(const project::GitRepositoryState& repository_state,
                                                  const std::filesystem::path& project_root,
                                                  const std::filesystem::path& file) {
  if (!repository_state.repo_available || repository_state.generation == 0) {
    return std::nullopt;
  }
  const std::optional<project::GitRepositoryEntry> entry =
      FindConflictEntryForFile(repository_state, project_root, file);
  return MergeIndexConflict{
      .conflicted = entry.has_value(),
      .kind = entry.has_value() ? entry->conflict_kind : project::GitConflictKind::None,
      .merge_head = entry.has_value() ? repository_state.pending_merge_head : std::string(),
  };
}

std::span<const std::string> EnsureMergePreviewLines(MergeTabState& merge_tab,
                                                     std::size_t conflict_index,
                                                     compare::MergeChoice choice) {
  if (conflict_index >= merge_tab.conflicts.size()) {
    return {};
  }
  const MergeTrackedConflict& conflict = merge_tab.conflicts[conflict_index];
  if (!conflict.valid || conflict.hunk_index >= merge_tab.model.hunks.size()) {
    return {};
  }
  if (merge_tab.preview_lines_cache_valid &&
      merge_tab.preview_lines_cache_conflict == conflict_index &&
      merge_tab.preview_lines_cache_choice == choice &&
      merge_tab.preview_lines_cache_revision == merge_tab.model_revision) {
    return merge_tab.preview_lines_cache;
  }
  merge_tab.preview_lines_cache =
      compare::MergeChoiceLines(merge_tab.model.hunks[conflict.hunk_index], choice);
  merge_tab.preview_lines_cache_valid = true;
  merge_tab.preview_lines_cache_conflict = conflict_index;
  merge_tab.preview_lines_cache_choice = choice;
  merge_tab.preview_lines_cache_revision = merge_tab.model_revision;
  return merge_tab.preview_lines_cache;
}

}
