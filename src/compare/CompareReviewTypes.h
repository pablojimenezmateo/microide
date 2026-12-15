#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::compare {

enum class CompareReviewMode {
  WorkingTree,
  Commit,
  Branch,
  Conflict,
  Plain,
};

enum class ReviewKind {
  None,
  Branch,
  Commit,
  Checkpoint,
};

enum class WorkingTreeStagingView {
  Combined,
  Unstaged,
  Staged,
};

enum class CompareSemanticFileKind {
  Text,
  Binary,
  Submodule,
};

struct CompareSemanticFileMetadata {
  CompareSemanticFileKind file_kind = CompareSemanticFileKind::Text;
  bool renamed = false;
  std::filesystem::path old_path;
  std::filesystem::path new_path;
  bool mode_changed = false;
  bool old_executable = false;
  bool new_executable = false;
  bool line_ending_only = false;
  bool submodule_pointer_changed = false;
  std::string old_submodule_oid;
  std::string new_submodule_oid;

  bool operator==(const CompareSemanticFileMetadata&) const = default;
};

struct BranchReviewTargetIdentity {
  std::filesystem::path repository_root;
  std::string base_commit;
  std::string head_commit;
  std::string merge_base_commit;
  std::uint64_t snapshot_generation = 0;

  bool operator==(const BranchReviewTargetIdentity& other) const;
  bool operator!=(const BranchReviewTargetIdentity& other) const {
    return !(*this == other);
  }
};

struct DiffSyntax;

struct CompareBuildOptions {
  bool ignore_whitespace = false;
  bool refine_hunks = true;
  std::size_t shortest_script_comparisons = 16'000'000;
  std::shared_ptr<const DiffSyntax> syntax;
  std::optional<bool> left_exists;
  std::optional<bool> right_exists;
};

std::string CompareReviewModeLabel(CompareReviewMode mode);
std::string WorkingTreeStagingViewLabel(WorkingTreeStagingView view);
CompareReviewMode ParseCompareReviewMode(std::string_view label);
std::string_view ReviewKindLabel(ReviewKind kind);
ReviewKind ParseReviewKind(std::string_view label);
WorkingTreeStagingView ParseWorkingTreeStagingView(std::string_view label);
CompareReviewMode InferCompareReviewMode(std::string_view left_ref,
                                         std::string_view right_ref,
                                         bool opened_from_commit_picker);
WorkingTreeStagingView InferWorkingTreeStagingView(std::string_view left_ref,
                                                   std::string_view right_ref);
BranchReviewTargetIdentity MakeBranchReviewTargetIdentity(
    std::filesystem::path repository_root,
    std::string_view base_commit,
    std::string_view head_commit,
    std::string_view merge_base_commit,
    std::uint64_t snapshot_generation);

}
