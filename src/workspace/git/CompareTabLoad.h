#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compare/CompareModel.h"
#include "compare/CompareReviewTypes.h"
#include "editor/TextViewport.h"
#include "platform/ProcessLauncher.h"
#include "workspace/state/ReviewFileList.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

struct CompareTabLoadRequest {
  std::filesystem::path path;
  std::filesystem::path root;
  const platform::ProcessLauncher* launcher = &platform::LocalProcessLauncher();
  std::filesystem::path left_path;
  std::string left_ref;
  std::filesystem::path right_path;
  std::string right_ref = "WORKTREE";
  bool right_held = false;
  compare::CompareBuildOptions build_options;
  std::optional<compare::CompareReviewMode> collect_review_files;
  compare::ReviewKind collect_review_kind = compare::ReviewKind::None;

  [[nodiscard]] bool right_is_working_tree() const {
    return right_ref.empty() || right_ref == "WORKTREE";
  }
};

struct CompareTabLoadResult {
  bool left_ok = false;
  bool right_read = false;
  bool right_ok = false;
  compare::CompareTextBuffer left = compare::EmptyCompareText();
  editor::TextViewport right;
  compare::CompareModel model;
  compare::CompareBuildOptions built_options;
  std::size_t left_line_count = 0;
  std::optional<ReviewFileList> review_files;
};

TabEntry MakeCompareStandIn(CompareTabState state);

struct ReviewFilesCollection {
  std::vector<std::filesystem::path> files;
  std::string error;
};

ReviewFilesCollection CollectReviewFiles(const std::filesystem::path& root,
                                         const platform::ProcessLauncher& launcher,
                                         compare::ReviewKind kind,
                                         std::string_view ref);

void RunCompareTabLoad(const CompareTabLoadRequest& request, CompareTabLoadResult& result);

struct CompareTabRefreshRequest {
  std::filesystem::path path;
  std::filesystem::path root;
  const platform::ProcessLauncher* launcher = &platform::LocalProcessLauncher();
  std::filesystem::path left_path;
  std::string left_ref;
  bool left_held = false;
  std::filesystem::path right_path;
  std::string right_ref;
};

CompareRevisionSides ReadCompareRevisionSides(const CompareTabRefreshRequest& request);

std::size_t CountCompareTextLines(std::string_view text);

struct CompareModelBuild {
  compare::CompareTextBuffer left = compare::EmptyCompareText();
  std::string right;
  std::uint64_t right_content_revision = 0;
  util::LineEnding right_line_ending = util::LineEnding::LF;
  compare::CompareBuildOptions options;
  compare::CompareModel model;
  std::size_t left_line_count = 0;
};

void RunCompareModelBuild(CompareModelBuild& build);

void MarkCompareModelBuilt(CompareTabState& compare_tab, const compare::CompareBuildOptions& built,
                           std::size_t left_line_count);

}
