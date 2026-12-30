#include "workspace/git/CompareTabLoad.h"

#include <algorithm>
#include <utility>

#include "project/GitCompareService.h"
#include "project/GitWorkingTreeSnapshot.h"
#include "util/TextFileIO.h"
#include "workspace/render/CompareVisibleLayoutCache.h"

namespace microide::workspace {

std::size_t CountCompareTextLines(const std::string_view text) {
  return text.empty() ? 0
                      : static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) + 1;
}

compare::CompareTextBuffer PooledCompareText(const editor::TextViewport::TextSnapshot& snapshot) {
  util::LargeVector<char> text;
  snapshot.AppendTo(text);
  return compare::MakeCompareText(std::move(text));
}

void RunCompareModelBuild(CompareModelBuild& build) {
  build.left_line_count = CountCompareTextLines(*build.left);
  compare::CompareTextBuffer right = PooledCompareText(build.right);
  build.right = {};
  compare::BuildCompareModelInto(build.model, build.left, std::move(right), build.options);
  build.census.Follow(build.left, build.model.right_source);
}

TabEntry MakeCompareStandIn(CompareTabState state) {
  CompareTabState& compare = state;
  compare.path = compare.path.lexically_normal();
  compare.left_path = (compare.left_path.empty() ? compare.path : compare.left_path).lexically_normal();
  compare.right_path = (compare.right_path.empty() ? compare.path : compare.right_path).lexically_normal();
  compare.title = "compare: " + compare.path.filename().string();
  compare.left_content = compare::EmptyCompareText();
  compare.right_editable = compare.right_ref == "WORKTREE";
  compare.right_view_active = compare.right_view_active || !compare.right_editable;
  if (!compare.right_editable || !compare.right_viewport.dirty()) {
    compare.right_viewport = editor::TextViewport();
    compare.right_viewport.LoadContent("", compare.right_path);
  }
  compare.right_viewport.SetReadOnly(true);
  compare.load_pending = true;
  compare.keep_view_on_load = true;
  TabEntry tab{
      .kind = TabEntry::Kind::Compare,
      .path = compare.path,
      .title = compare.title,
      .editor_state = std::nullopt,
      .deferred_handle = std::nullopt,
      .compare = std::move(state),
      .merge = std::nullopt,
  };
  return tab;
}

namespace {

ReviewFilesCollection ReviewFilesOf(const std::optional<std::vector<project::GitBranchFileEntry>>& entries,
                                    const std::string_view compared_with) {
  ReviewFilesCollection collection;
  if (!entries.has_value()) {
    collection.error = "Git could not compare with " + std::string(compared_with);
    return collection;
  }
  collection.files.reserve(entries->size());
  for (const project::GitBranchFileEntry& entry : *entries) {
    collection.files.push_back(entry.relative_path.lexically_normal());
  }
  return collection;
}

std::string LeftRevision(const CompareTabLoadRequest& request) {
  std::string branched_at;
  if (request.left_is_where_right_branched) {
    branched_at = project::GitMergeBase(request.root, *request.launcher, request.left_ref, request.right_ref);
  }
  return branched_at.empty() ? request.left_ref : branched_at;
}

std::optional<ReviewFilesCollection> CollectRequestedReviewFiles(const CompareTabLoadRequest& request) {
  const platform::ProcessLauncher& launcher = *request.launcher;
  if (const compare::ReviewKind kind = request.collect_review_kind; kind != compare::ReviewKind::None) {
    return CollectReviewFiles(request.root, launcher, kind,
                              kind == compare::ReviewKind::Commit ? request.right_ref : request.left_ref);
  }
  if (request.collect_review_files == compare::CompareReviewMode::Commit) {
    return CollectReviewFiles(request.root, launcher, compare::ReviewKind::Commit, request.left_ref);
  }
  if (request.collect_review_files == compare::CompareReviewMode::Branch) {
    return ReviewFilesOf(project::CollectGitBranchOutgoingFiles(request.root, launcher, request.left_ref),
                         request.left_ref);
  }
  return std::nullopt;
}

}

ReviewFilesCollection CollectReviewFiles(const std::filesystem::path& root,
                                         const platform::ProcessLauncher& launcher,
                                         const compare::ReviewKind kind,
                                         const std::string_view ref) {
  ReviewFilesCollection collection;
  switch (kind) {
    case compare::ReviewKind::None:
      break;
    case compare::ReviewKind::Branch:
      return ReviewFilesOf(project::CollectGitWorkingTreeDiffFiles(root, launcher, ref), ref);
    case compare::ReviewKind::Commit:
      if (std::optional<std::vector<std::filesystem::path>> changed =
              project::CollectGitCommitChangedFiles(root, launcher, ref)) {
        collection.files = std::move(*changed);
      } else {
        collection.error = "Git could not read the commit " + std::string(ref);
      }
      break;
    case compare::ReviewKind::Checkpoint: {
      const project::GitSnapshotResult now = project::SnapshotGitWorkingTree(root, launcher);
      if (!now.ok()) {
        collection.error = now.error;
        break;
      }
      return ReviewFilesOf(project::CollectGitTreeDiffFiles(root, launcher, ref, now.commit), "the checkpoint");
    }
  }
  return collection;
}

void RunCompareTabLoad(const CompareTabLoadRequest& request, CompareTabLoadResult& result) {
  result.built_options = request.build_options;
  if (std::optional<ReviewFilesCollection> collected = CollectRequestedReviewFiles(request)) {
    if (collected->error.empty()) {
      result.review_files = ReviewFileList(std::move(collected->files));
    }
    result.review_error = std::move(collected->error);
  }

  const std::filesystem::path& left_path = request.left_path.empty() ? request.path : request.left_path;
  const std::filesystem::path& right_path = request.right_path.empty() ? request.path : request.right_path;
  if (request.left_held != nullptr) {
    result.left = request.left_held;
  } else {
    const std::string left_ref = LeftRevision(request);
    std::optional<project::GitFileContentAtCommit> left =
        project::ReadGitFileAtCommit(request.root, *request.launcher, left_path, left_ref);
    if (left.has_value() && !left->exists) {
      if (const auto renamed_from = project::GitRenameSource(
              request.root, *request.launcher, left_path, left_ref,
              request.right_is_working_tree() ? std::nullopt : std::optional(request.right_ref))) {
        result.left_renamed_from = *renamed_from;
        left = project::ReadGitFileAtCommit(request.root, *request.launcher, *renamed_from, left_ref);
      }
    }
    if (!left.has_value() || left->truncated) {
      return;
    }
    result.built_options.left_exists = left->exists;
    result.left = compare::MakeCompareText(left->exists ? std::move(left->content) : std::string());
  }
  result.left_ok = true;
  result.left_line_count = CountCompareTextLines(*result.left);
  if (request.right_held) {
    result.right_read = true;
    result.right_ok = true;
    return;
  }

  bool right_exists = true;
  bool right_adopted = false;
  if (request.right_is_working_tree()) {
    const util::FileSignature before_the_read = util::StatFileSignature(right_path);
    util::PooledTextFileRead working = util::ReadTextFilePooled(right_path);
    if (working.is_error()) {
      return;
    }
    right_exists = working.status != util::TextFileReadStatus::Missing;
    result.right_read = true;
    right_adopted = result.right.AdoptFileContent(request.path, std::move(working.content));
    if (right_path == request.path) {
      result.right.RecordReadAs(before_the_read);
    }
  } else {
    std::optional<project::GitFileContentAtCommit> right =
        project::ReadGitFileAtCommit(request.root, *request.launcher, right_path, request.right_ref);
    if (!right.has_value() || right->truncated) {
      return;
    }
    right_exists = right->exists;
    result.right_read = true;
    right_adopted = result.right.AdoptFileContent(request.path, right->exists ? std::move(right->content) : std::string());
  }
  if (!right_adopted) {
    return;
  }
  result.right_ok = true;
  result.built_options.right_exists = right_exists;

  compare::BuildCompareModelInto(
      result.model, result.left,
      PooledCompareText(result.right.SnapshotDocumentText(result.right.line_ending())), result.built_options);
  result.census.Follow(result.left, result.model.right_source);
  result.model_built = true;
}

void MarkCompareModelBuilt(CompareTabState& compare_tab, const compare::CompareBuildOptions& built,
                           const std::size_t left_line_count) {
  ++compare_tab.model_revision;
  compare_tab.visible_layouts.model_revision = compare_tab.model_revision;
  ResetCompareVisibleLayoutCache(compare_tab);
  compare_tab.derived_right_content_revision = compare_tab.right_viewport.content_revision();
  compare_tab.derived_right_line_ending = compare_tab.right_viewport.line_ending();
  compare_tab.derived_left_content = compare_tab.left_content;
  compare_tab.derived_left_line_count = left_line_count;
  compare_tab.derived_ignore_whitespace = built.ignore_whitespace;
  compare_tab.derived_syntax = built.syntax;
  compare_tab.derived_fingerprint_valid = true;
  const auto index_side = [&](util::LargeVector<std::uint32_t>& line_rows, int compare::CompareRow::* line) {
    const util::LargeVector<compare::CompareRow>& rows = compare_tab.model.rows;
    std::size_t line_count = 0;
    for (std::size_t row = rows.size(); row-- > 0;) {
      if (rows[row].*line > 0) {
        line_count = static_cast<std::size_t>(rows[row].*line);
        break;
      }
    }
    line_rows.assign(line_count, 0);
    for (std::size_t row = 0; row < rows.size(); ++row) {
      const int number = rows[row].*line;
      if (number > 0 && static_cast<std::size_t>(number) <= line_count) {
        line_rows[static_cast<std::size_t>(number - 1)] = static_cast<std::uint32_t>(row);
      }
    }
  };
  index_side(compare_tab.left_line_rows, &compare::CompareRow::left_line);
  index_side(compare_tab.right_line_rows, &compare::CompareRow::right_line);
  compare_tab.token_windows_stale = true;
}

}
