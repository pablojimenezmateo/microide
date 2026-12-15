#include "TestSupport.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "compare/CompareModel.h"
#include "workspace/state/ReviewFileList.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"

namespace microide::tests {
namespace {

using microide::project::GitFileStatus;
using microide::workspace::BuildGitDiscardPreviewSummary;
using microide::workspace::BuildGitSidebarViewModel;
using microide::workspace::ClassifyGitSidebarSection;
using microide::workspace::GitSidebarActionAvailabilityForEntry;
using microide::workspace::GitSidebarActionId;
using microide::workspace::GitSidebarDisabledActionMessage;
using microide::workspace::GitSidebarEntry;
using GitSidebarLineKind = microide::workspace::GitSidebarLine::Kind;
using microide::workspace::GitSidebarState;
using microide::workspace::GitSidebarViewModel;
using microide::compare::BranchReviewStateService;

void TestGitSidebarSectionClassification() {
  Expect(ClassifyGitSidebarSection(true, false, GitFileStatus::Modified) ==
             GitSidebarEntry::Section::Conflicts,
         "conflicted entries should land in Conflicts");
  Expect(ClassifyGitSidebarSection(false, true, GitFileStatus::Modified) ==
             GitSidebarEntry::Section::Staged,
         "staged entries should land in Staged");
  Expect(ClassifyGitSidebarSection(false, false, GitFileStatus::Untracked) ==
             GitSidebarEntry::Section::Untracked,
         "untracked entries should land in Untracked");
  Expect(ClassifyGitSidebarSection(false, false, GitFileStatus::Modified) ==
             GitSidebarEntry::Section::Changed,
         "modified unstaged entries should land in Changed");
}

void TestGitSidebarViewModelGrouping() {
  GitSidebarState git_state;
  git_state.repo_available = true;
  git_state.branch_label = "feature/sidebar";
  git_state.upstream_label = "origin/feature/sidebar";
  git_state.ahead = 2;
  git_state.behind = 1;
  git_state.entries = {
      GitSidebarEntry{.section = GitSidebarEntry::Section::Conflicts,
                      .path = "src/conflict.cpp",
                      .relative_path = "src/conflict.cpp",
                      .status = GitFileStatus::Conflicted,
                      .conflicted = true,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = true,
                      .supports_discard = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Staged,
                      .path = "src/staged.cpp",
                      .relative_path = "src/staged.cpp",
                      .status = GitFileStatus::Modified,
                      .staged = true,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = false,
                      .supports_discard = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Changed,
                      .path = "src/changed.cpp",
                      .relative_path = "src/changed.cpp",
                      .status = GitFileStatus::Modified,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = true,
                      .supports_discard = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Untracked,
                      .path = "notes.txt",
                      .relative_path = "notes.txt",
                      .status = GitFileStatus::Untracked,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = true,
                      .supports_discard = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Outgoing,
                      .path = "src/outgoing.cpp",
                      .relative_path = "src/outgoing.cpp",
                      .status = GitFileStatus::Modified,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = false,
                      .supports_discard = false},
  };

  const BranchReviewStateService branch_review;
  const GitSidebarViewModel view_model =
      BuildGitSidebarViewModel(git_state, branch_review);
  const auto row_actions = [&](const auto& row) {
    return GitSidebarActionAvailabilityForEntry(git_state.entries[row.entry_index],
                                                git_state.repo_available,
                                                git_state.supports_mutations);
  };
  Expect(view_model.sections.size() == 5,
         "grouped git sidebar should expose all workflow sections");
  Expect(view_model.sections[0].header_label == "Conflicts" && view_model.sections[0].header_count == "1",
         "a section header is its title, its count a number apart from it, without parentheses");
  Expect(view_model.sections[1].rows.size() == 1 &&
             row_actions(view_model.sections[1].rows[0]).unstage,
         "staged rows should expose unstage");
  Expect(view_model.sections[1].rows[0].primary_action_label == "diff review",
         "staged rows should advertise diff review as the default action");
  Expect(view_model.sections[2].header_label == "Unstaged" && view_model.sections[2].header_count == "1",
         "unstaged section header should use explicit unstaged wording");
  Expect(row_actions(view_model.sections[3].rows[0]).stage &&
             row_actions(view_model.sections[3].rows[0]).discard,
         "untracked rows should expose stage and discard");
  Expect(!row_actions(view_model.sections[4].rows[0]).discard,
         "outgoing rows should not expose discard");
  Expect(view_model.workflow_summary_line.find("1 conflict") != std::string::npos &&
             view_model.workflow_summary_line.find("1 staged") != std::string::npos,
         "workflow summary should surface the active git work buckets");
  Expect(view_model.commit_summary_line.find("blocked") != std::string::npos,
         "conflicts should block commit readiness messaging");
  Expect(view_model.selection_summary_line.find("merge resolver") != std::string::npos,
         "selected conflict row should advertise merge as the primary action");
  Expect(view_model.selection_action_line.find("Enter merge") != std::string::npos,
         "selected conflict row should surface merge action hints");

  const auto lines = BuildGitSidebarLines(view_model);
  Expect(lines.size() == 14,
         "line specs should include section headers plus tree directory and file rows");
  Expect(lines[0].kind == GitSidebarLineKind::Header,
         "first grouped line should be a section header");
  Expect(lines[1].kind == GitSidebarLineKind::Directory && lines[1].label == "src",
         "grouped line specs should include a directory row before nested file entries");
  Expect(lines[2].kind == GitSidebarLineKind::Entry && lines[2].depth == 1,
         "nested file entries should be indented under their directory");
}

namespace tree_reference {

std::vector<std::string> ParentPathSegments(const std::filesystem::path& relative_path) {
  std::vector<std::string> segments;
  const std::filesystem::path parent = relative_path.parent_path().lexically_normal();
  for (const auto& segment : parent) {
    const std::string label = segment.generic_string();
    if (label.empty() || label == "." || label == "/") {
      continue;
    }
    segments.push_back(label);
  }
  return segments;
}

std::string DirectoryNodeKey(int section, const std::filesystem::path& path) {
  return std::to_string(section) + "|" + path.lexically_normal().generic_string();
}

struct Line {
  int kind = 0;
  std::string label;
  std::string tree_node_key;
  int depth = 0;
  int entry_index = -1;
  bool operator==(const Line&) const = default;
};

struct Node {
  std::filesystem::path path;
  std::map<std::string, Node> directories;
  std::vector<const microide::workspace::GitSidebarRowViewModel*> files;
};

void Emit(const Node& node, int section, int depth, std::vector<Line>* out) {
  for (const auto& [label, child] : node.directories) {
    out->push_back(Line{.kind = static_cast<int>(microide::workspace::GitSidebarLine::Kind::Directory),
                        .label = label,
                        .tree_node_key = DirectoryNodeKey(section, child.path),
                        .depth = depth});
    Emit(child, section, depth + 1, out);
  }
  for (const auto* row : node.files) {
    std::string leaf = row->primary_label;
    if (leaf.empty()) {
      const std::filesystem::path normalized =
          std::filesystem::path(row->relative_path).lexically_normal();
      leaf = normalized.filename().string();
      if (leaf.empty()) {
        leaf = normalized.empty() ? "." : normalized.generic_string();
      }
    }
    out->push_back(Line{.kind = static_cast<int>(microide::workspace::GitSidebarLine::Kind::Entry),
                        .label = leaf,
                        .tree_node_key = {},
                        .depth = depth,
                        .entry_index = row->entry_index});
  }
}

std::vector<Line> Build(const microide::workspace::GitSidebarSectionViewModel& section) {
  std::vector<const microide::workspace::GitSidebarRowViewModel*> sorted;
  for (const auto& row : section.rows) sorted.push_back(&row);
  std::sort(sorted.begin(), sorted.end(),
            [](const microide::workspace::GitSidebarRowViewModel* lhs,
               const microide::workspace::GitSidebarRowViewModel* rhs) {
              const std::string l =
                  std::filesystem::path(lhs->relative_path).lexically_normal().generic_string();
              const std::string r =
                  std::filesystem::path(rhs->relative_path).lexically_normal().generic_string();
              if (l != r) return l < r;
              return lhs->entry_index < rhs->entry_index;
            });
  Node root;
  for (const auto* row : sorted) {
    Node* node = &root;
    int depth = 0;
    for (const std::string& segment :
         ParentPathSegments(std::filesystem::path(row->relative_path).lexically_normal())) {
      if (depth >= 64) break;
      Node& child = node->directories[segment];
      if (child.path.empty()) child.path = node->path / segment;
      node = &child;
      ++depth;
    }
    node->files.push_back(row);
  }
  std::vector<Line> out;
  Emit(root, static_cast<int>(section.section), 0, &out);
  return out;
}

}

void TestHostSectionsFollowTheGitSectionsInTheHostsOrder() {
  GitSidebarState git_state;
  git_state.repo_available = true;
  const auto host = [](GitSidebarEntry::Section section, std::string id, std::string label, std::string detail,
                       GitFileStatus status) {
    return GitSidebarEntry{.section = section,
                           .path = "/mirror/" + id,
                           .relative_path = id,
                           .status = status,
                           .supports_stage = false,
                           .supports_discard = false,
                           .host_label = std::move(label),
                           .host_detail = std::move(detail)};
  };
  using Section = GitSidebarEntry::Section;
  git_state.entries = {
      GitSidebarEntry{.section = Section::Changed, .path = "/mirror/src/a.cpp", .relative_path = "src/a.cpp",
                      .status = GitFileStatus::Modified},
      host(Section::HostConflicts, "z/conflict.txt", "[ ] z/conflict.txt", "changed on both sides",
           GitFileStatus::Conflicted),
      host(Section::HostChanged, "zeta.c", "zeta.c", "modified", GitFileStatus::Modified),
      host(Section::HostChanged, "alpha.c", "alpha.c", "added", GitFileStatus::Added),
      host(Section::HostChanged, "mid/beta.c", "mid/beta.c", "deleted", GitFileStatus::Deleted),
  };
  const BranchReviewStateService branch_review;
  const GitSidebarViewModel view_model =
      BuildGitSidebarViewModel(git_state, branch_review);
  std::vector<Section> order;
  for (const auto& section : view_model.sections) {
    order.push_back(section.section);
  }
  Expect(order == std::vector<Section>{Section::Changed, Section::Outgoing, Section::HostConflicts, Section::HostChanged},
         "the host sections come after the git sections");
  Expect(view_model.sections[2].header_label == "Host Conflicts" && view_model.sections[2].header_count == "1" &&
             view_model.sections[3].header_label == "Changed on Host" && view_model.sections[3].header_count == "3",
         "each host section is titled and counted");
  const auto lines = microide::workspace::BuildGitSidebarLines(view_model);
  std::vector<std::string> host_lines;
  for (const auto& line : lines) {
    if (microide::workspace::IsHostSection(line.section) && line.kind == GitSidebarLineKind::Entry) {
      host_lines.push_back(line.display_label);
    }
  }
  Expect(host_lines == std::vector<std::string>{"[ ] z/conflict.txt", "zeta.c", "alpha.c", "mid/beta.c"},
         "host rows keep the host's order and labels, with no folder tree");
  Expect(view_model.sections[3].rows[1].secondary_label == "added", "a host row's detail is its secondary text");
  const auto availability =
      GitSidebarActionAvailabilityForEntry(git_state.entries[2], false, false);
  Expect(availability.default_view && !availability.stage && !availability.discard && !availability.diff,
         "a host row opens, even off a git repository, and offers no git mutation");

  git_state.repo_available = false;
  git_state.entries.erase(git_state.entries.begin());
  const GitSidebarViewModel off_git =
      BuildGitSidebarViewModel(git_state, branch_review);
  Expect(off_git.sections.size() == 3 && off_git.sections[0].empty_label == "Not a git repository." &&
             off_git.sections[1].section == Section::HostConflicts,
         "a mirror that is not a git repository still lists its host sections");
}

void TestGitSidebarTreeGroupingMatchesPathAlgebra() {
  using microide::workspace::GitSidebarRowViewModel;
  using microide::workspace::GitSidebarSectionViewModel;

  std::string deep;
  for (int i = 0; i < 80; ++i) deep += "d" + std::to_string(i) + "/";
  deep += "leaf.cpp";
  const std::vector<std::string> paths = {
      "src/z.cpp",   "src/./a.cpp",  "src//b.cpp", "src/sub/../c.cpp", "/abs/d.cpp",
      "bare.cpp",    "src/sub/e.cpp", "dir/",      "src/z.cpp",        deep,
      "../up.cpp",   "./dot.cpp",
  };

  GitSidebarSectionViewModel section;
  section.section = GitSidebarEntry::Section::Changed;
  section.header_label = "Changed";
  for (std::size_t i = 0; i < paths.size(); ++i) {
    GitSidebarRowViewModel row;
    row.entry_index = static_cast<int>(i);
    row.relative_path = std::filesystem::path(paths[i]).lexically_normal().generic_string();
    section.rows.push_back(row);
  }
  GitSidebarViewModel view_model;
  view_model.sections = {section};
  view_model.sections[0].show_header = false;

  const auto produced = BuildGitSidebarLines(view_model);
  const auto expected = tree_reference::Build(view_model.sections[0]);
  Expect(produced.size() == expected.size(),
         "the tree emits the same number of lines as the path-algebra reference (" +
             std::to_string(produced.size()) + " vs " + std::to_string(expected.size()) + ")");
  const std::size_t common = std::min(produced.size(), expected.size());
  for (std::size_t i = 0; i < common; ++i) {
    const tree_reference::Line actual{.kind = static_cast<int>(produced[i].kind),
                                      .label = produced[i].label,
                                      .tree_node_key = produced[i].tree_node_key,
                                      .depth = produced[i].depth,
                                      .entry_index = produced[i].entry_index};
    Expect(actual == expected[i],
           "line " + std::to_string(i) + " matches the reference (got label='" + actual.label +
               "' key='" + actual.tree_node_key + "' depth=" + std::to_string(actual.depth) +
               " entry=" + std::to_string(actual.entry_index) + "; want label='" +
               expected[i].label + "' key='" + expected[i].tree_node_key +
               "' depth=" + std::to_string(expected[i].depth) + " entry=" +
               std::to_string(expected[i].entry_index) + ")");
  }
  Expect(expected.size() > 20, "the fixture must actually produce a tree, not one flat row");
}

void TestAReviewedFileIsCheckedInEverySectionItHasARow() {
  using Section = GitSidebarEntry::Section;
  GitSidebarState git_state;
  git_state.repo_available = true;
  git_state.entries = {
      GitSidebarEntry{.section = Section::Changed, .path = "/repo/src/a.cpp", .relative_path = "src/a.cpp",
                      .status = GitFileStatus::Modified},
      GitSidebarEntry{.section = Section::Changed, .path = "/repo/src/b.cpp", .relative_path = "src/b.cpp",
                      .status = GitFileStatus::Modified},
      GitSidebarEntry{.section = Section::Outgoing, .path = "/repo/src/a.cpp", .relative_path = "src/a.cpp",
                      .status = GitFileStatus::Modified},
  };
  const auto target = microide::compare::MakeBranchReviewTargetIdentity("/repo", "base", "head", 1);
  BranchReviewStateService branch_review;
  branch_review.SetFileReviewed(target, "src/a.cpp", microide::compare::BuildCompareModel("a\n", "b\n"), true);
  const auto checked_rows = [&] {
    std::string rows;
    for (const auto& line :
         microide::workspace::BuildGitSidebarLines(BuildGitSidebarViewModel(git_state, branch_review))) {
      if (line.kind == GitSidebarLineKind::Entry) {
        rows += std::to_string(static_cast<int>(line.section)) + ":" + line.display_label +
                (line.reviewed ? "+ " : "- ");
      }
    }
    return rows;
  };
  const std::string changed = std::to_string(static_cast<int>(Section::Changed));
  const std::string outgoing = std::to_string(static_cast<int>(Section::Outgoing));
  Expect(checked_rows() == changed + ":a.cpp- " + changed + ":b.cpp- " + outgoing + ":a.cpp- ",
         "with no review chosen no row is checked: " + checked_rows());
  git_state.review_marks_target = target;
  Expect(checked_rows() == changed + ":a.cpp+ " + changed + ":b.cpp- " + outgoing + ":a.cpp+ ",
         "the reviewed file is checked in every section it has a row in, and its label stays the plain name: " +
             checked_rows());
}

void TestConflictRowsDisableDirectStageUnstage() {
  GitSidebarEntry conflict_entry{
      .section = GitSidebarEntry::Section::Conflicts,
      .path = "src/conflict.cpp",
      .relative_path = "src/conflict.cpp",
      .status = GitFileStatus::Conflicted,
      .conflicted = true,
      .staged = true,
      .provider_id = {},
      .provider_label = {},
      .supports_stage = true,
      .supports_discard = true,
  };
  const auto availability =
      GitSidebarActionAvailabilityForEntry(conflict_entry, true, true);
  Expect(availability.default_view && availability.merge && availability.diff,
         "conflict rows should open review and merge workflows");
  Expect(!availability.stage && !availability.unstage,
         "unresolved conflict rows must not expose direct stage/unstage");
  Expect(availability.discard && availability.open_file,
         "conflict rows should still allow discard and open-file actions");
  Expect(GitSidebarDisabledActionMessage(GitSidebarActionId::Stage, conflict_entry, true, true) ==
             "Stage is unavailable for this row",
         "disabled stage should explain why");
  Expect(GitSidebarDisabledActionMessage(GitSidebarActionId::Unstage, conflict_entry, true, true) ==
             "Unstage is unavailable for this row",
         "disabled unstage should explain why");
}

void TestConflictDefaultViewRoutesToMerge() {
  GitSidebarEntry conflict_entry{
      .section = GitSidebarEntry::Section::Conflicts,
      .path = "src/conflict.cpp",
      .relative_path = "src/conflict.cpp",
      .conflicted = true,
      .provider_id = {},
      .provider_label = {},
  };
  const auto availability =
      GitSidebarActionAvailabilityForEntry(conflict_entry, true, true);
  Expect(availability.default_view && availability.merge,
         "primary conflict action should prefer the merge resolver");
}

void TestGitSidebarActionAvailabilityMessages() {
  GitSidebarEntry untracked_entry{
      .section = GitSidebarEntry::Section::Untracked,
      .path = "new.cpp",
      .relative_path = "new.cpp",
      .status = GitFileStatus::Untracked,
      .provider_id = {},
      .provider_label = {},
      .supports_stage = true,
      .supports_discard = true,
  };
  const auto availability =
      GitSidebarActionAvailabilityForEntry(untracked_entry, true, true);
  Expect(availability.stage && availability.discard && !availability.unstage,
         "untracked availability should allow stage and discard only");
  Expect(availability.open_file && !availability.diff,
         "untracked rows should open in the editor rather than a diff tab");
  Expect(GitSidebarDisabledActionMessage(GitSidebarActionId::Unstage, untracked_entry, true, true) ==
             "Unstage is unavailable for this row",
         "disabled unstage should explain why");

  GitSidebarEntry outgoing_entry{
      .section = GitSidebarEntry::Section::Outgoing,
      .path = "src/outgoing.cpp",
      .relative_path = "src/outgoing.cpp",
      .provider_id = {},
      .provider_label = {},
  };
  Expect(!GitSidebarActionAvailabilityForEntry(outgoing_entry, true, true).stage,
         "outgoing rows should not be stageable from the sidebar");
}

void TestGitDiscardPreviewSummaryMentionsUntrackedPolicy() {
  GitSidebarEntry entry{
      .section = GitSidebarEntry::Section::Untracked,
      .path = "scratch.txt",
      .relative_path = "scratch.txt",
      .provider_id = {},
      .provider_label = {},
  };
  const std::string summary = BuildGitDiscardPreviewSummary(entry, "fixture");
  Expect(summary.find("untracked") != std::string::npos,
         "discard preview should identify untracked removal");
  Expect(summary.find("trash") != std::string::npos,
         "discard preview should mention file-operation policy");
}

void TestCommitReadySummaryAppearsWithoutConflicts() {
  GitSidebarState git_state;
  git_state.repo_available = true;
  git_state.entries = {
      GitSidebarEntry{.section = GitSidebarEntry::Section::Staged,
                      .path = "src/staged.cpp",
                      .relative_path = "src/staged.cpp",
                      .status = GitFileStatus::Modified,
                      .staged = true,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = false,
                      .supports_discard = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Changed,
                      .path = "src/changed.cpp",
                      .relative_path = "src/changed.cpp",
                      .status = GitFileStatus::Modified,
                      .provider_id = {},
                      .provider_label = {},
                      .supports_stage = true,
                      .supports_discard = true},
  };
  git_state.selected_index = 1;

  const BranchReviewStateService branch_review;
  const GitSidebarViewModel view_model =
      BuildGitSidebarViewModel(git_state, branch_review);
  Expect(view_model.commit_summary_line == "Commit ready · Git: Commit…",
         "staged changes without conflicts should surface commit readiness");
  Expect(view_model.selection_action_line.find("Shift+F10 stage") != std::string::npos &&
             view_model.selection_action_line.find("Git: Commit…") != std::string::npos,
         "selected unstaged rows should expose both row actions and commit readiness");
}

void TestRefreshingDoesNotReplaceUnstagedEmptyLabel() {
  GitSidebarState git_state;
  git_state.repo_available = true;
  git_state.refreshing = true;
  git_state.snapshot_stale = true;

  const BranchReviewStateService branch_review;
  const GitSidebarViewModel view_model =
      BuildGitSidebarViewModel(git_state, branch_review);
  Expect(view_model.stale_banner.empty(),
         "refreshing should move snapshot activity off the summary banner");
  Expect(!view_model.sections.empty() && !view_model.sections[0].show_header &&
             view_model.sections[0].empty_label == "No changes.",
         "refreshing should not replace the clean-tree empty-state label");
}

using microide::compare::MakeBranchReviewTargetIdentity;
using microide::workspace::BuildGitSidebarLines;
using microide::workspace::CachedGitSidebarPresentation;
using microide::workspace::GitSidebarLine;
using microide::workspace::GitSidebarPresentation;
using microide::workspace::GitSidebarPresentationCacheHitsForTesting;
using microide::workspace::GitSidebarPresentationCacheMissesForTesting;
using microide::workspace::GitSidebarViewModel;
using microide::workspace::ResetGitSidebarPresentationCacheForTesting;

std::string DigestPresentation(const GitSidebarViewModel& vm,
                               const std::vector<GitSidebarLine>& lines) {
  std::string d;
  const auto add = [&](std::string_view label, std::string_view value) {
    d += label;
    d += '=';
    d += value;
    d += '|';
  };
  const auto addb = [&](std::string_view label, bool value) {
    add(label, value ? "1" : "0");
  };
  for (const std::string& s : vm.summary_lines) add("summary", s);
  add("workflow", vm.workflow_summary_line);
  add("commit_summary", vm.commit_summary_line);
  add("selection_summary", vm.selection_summary_line);
  add("selection_action", vm.selection_action_line);
  add("stale", vm.stale_banner);
  add("error", vm.error_banner);
  addb("commit_ready", vm.commit_ready);
  add("commit_blocked", vm.commit_blocked_reason);
  addb("refreshing", vm.refreshing);
  for (const auto& section : vm.sections) {
    add("sect", std::to_string(static_cast<int>(section.section)));
    add("header", section.header_label);
    add("header_count", section.header_count);
    add("header_detail", section.header_detail);
    addb("show_header", section.show_header);
    add("empty", section.empty_label);
    for (const auto& row : section.rows) {
      add("row_idx", std::to_string(row.entry_index));
      add("row_path", row.relative_path);
      add("row_primary", row.primary_label);
      add("row_secondary", row.secondary_label);
      add("row_reviewed", row.reviewed ? "1" : "0");
      add("row_action", row.primary_action_label);
      add("row_status", std::to_string(static_cast<int>(row.status)));
    }
  }
  for (const GitSidebarLine& line : lines) {
    add("line_kind", std::to_string(static_cast<int>(line.kind)));
    add("line_sect", std::to_string(static_cast<int>(line.section)));
    add("line_label", line.label);
    add("line_display_label", line.display_label);
    add("line_key", line.tree_node_key);
    addb("line_expanded", line.expanded);
    add("line_depth", std::to_string(line.depth));
    add("line_entry", std::to_string(line.entry_index));
    addb("line_reviewed", line.reviewed);
  }
  return d;
}

std::string DigestUncached(const GitSidebarState& git, const BranchReviewStateService& branch_review) {
  const GitSidebarViewModel vm = BuildGitSidebarViewModel(git, branch_review);
  const std::vector<GitSidebarLine> lines =
      BuildGitSidebarLines(vm, &git.collapsed_directory_keys);
  return DigestPresentation(vm, lines);
}

std::string DigestCached(const GitSidebarState& git, const std::filesystem::path& root,
                         const BranchReviewStateService& branch_review) {
  const GitSidebarPresentation& p = CachedGitSidebarPresentation(git, root, branch_review);
  return DigestPresentation(p.view_model, p.lines);
}

GitSidebarState MakePopulatedGitState() {
  GitSidebarState git;
  git.repo_available = true;
  git.supports_mutations = true;
  git.base_ref = "origin/main";
  git.base_label = "vs origin/main";
  git.branch_label = "feature/x";
  git.snapshot_generation = 1;
  git.entries = {
      GitSidebarEntry{.section = GitSidebarEntry::Section::Conflicts,
                      .path = "src/c.cpp", .relative_path = "src/c.cpp",
                      .status = GitFileStatus::Conflicted, .conflicted = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Staged,
                      .path = "src/s.cpp", .relative_path = "src/s.cpp",
                      .status = GitFileStatus::Modified, .staged = true},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Changed,
                      .path = "dir/a/changed.cpp", .relative_path = "dir/a/changed.cpp",
                      .status = GitFileStatus::Modified},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Untracked,
                      .path = "notes.txt", .relative_path = "notes.txt",
                      .status = GitFileStatus::Untracked},
      GitSidebarEntry{.section = GitSidebarEntry::Section::Outgoing,
                      .path = "src/out.cpp", .relative_path = "src/out.cpp",
                      .status = GitFileStatus::Modified},
  };
  return git;
}

struct CacheRng {
  std::uint64_t state;
  std::uint32_t Next() {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<std::uint32_t>(state >> 33);
  }
  std::size_t Below(std::size_t n) { return n == 0 ? 0 : Next() % n; }
};

void TestGitSidebarCacheMatchesUncachedAcrossMutations() {
  const std::filesystem::path root = "/tmp/project";
  for (std::uint64_t seed : {1ULL, 7ULL, 42ULL, 1337ULL, 0xBEEFULL}) {
    ResetGitSidebarPresentationCacheForTesting();
    CacheRng rng{seed};
    GitSidebarState git = MakePopulatedGitState();
    BranchReviewStateService branch_review;
    const auto review_target = [&]() {
      return MakeBranchReviewTargetIdentity(root, git.base_ref, "HEAD",
                                            git.snapshot_generation);
    };
    for (int step = 0; step < 300; ++step) {
      Expect(DigestCached(git, root, branch_review) == DigestUncached(git, branch_review),
             "cached presentation must equal a fresh build after every mutation");
      switch (rng.Below(16)) {
        case 0: git.refreshing = !git.refreshing; break;
        case 1: git.snapshot_stale = !git.snapshot_stale; break;
        case 2: git.repo_available = !git.repo_available; break;
        case 3: git.supports_mutations = !git.supports_mutations; break;
        case 4: git.commit_workflow.open = !git.commit_workflow.open; break;
        case 5: git.commit_workflow.operation_in_flight =
                    !git.commit_workflow.operation_in_flight; break;
        case 6: git.selected_index = rng.Below(git.entries.size() + 2); break;
        case 7: git.base_ref = rng.Below(2) ? "origin/main" : "origin/dev"; break;
        case 8: git.base_label = rng.Below(2) ? "vs origin/main" : "vs dev"; break;
        case 9: git.error = rng.Below(2) ? "" : "boom"; break;
        case 10: git.refresh_error = rng.Below(2) ? "" : "fetch failed"; break;
        case 11: {
          ++git.snapshot_generation;
          if (rng.Below(2) && !git.entries.empty()) {
            git.entries.pop_back();
          } else {
            git.entries.push_back(GitSidebarEntry{
                .section = GitSidebarEntry::Section::Changed,
                .path = "dir/b/f" + std::to_string(step) + ".cpp",
                .relative_path = "dir/b/f" + std::to_string(step) + ".cpp",
                .status = GitFileStatus::Modified});
          }
          break;
        }
        case 12: {
          const std::string key = "dir/a";
          if (git.collapsed_directory_keys.count(key)) {
            git.collapsed_directory_keys.erase(key);
          } else {
            git.collapsed_directory_keys.insert(key);
          }
          break;
        }
        case 13: {
          branch_review.MarkFileReviewed(review_target(), "src/out.cpp");
          break;
        }
        case 14: {
          branch_review.ClearTarget(review_target());
          break;
        }
        case 15:
          git.entries.clear();
          break;
      }
    }
  }
}

void TestGitSidebarCacheInvalidatesOnEveryInput() {
  const std::filesystem::path root = "/tmp/project";
  BranchReviewStateService shared_review;
  const auto baseline = [] { return MakePopulatedGitState(); };
  const auto missed_on = [&](const std::function<void(GitSidebarState&)>& mutate,
                             std::string_view what) {
    ResetGitSidebarPresentationCacheForTesting();
    GitSidebarState git = baseline();
    (void)CachedGitSidebarPresentation(git, root, shared_review);
    const std::uint64_t misses_before = GitSidebarPresentationCacheMissesForTesting();
    mutate(git);
    (void)CachedGitSidebarPresentation(git, root, shared_review);
    Expect(GitSidebarPresentationCacheMissesForTesting() == misses_before + 1,
           std::string("cache must rebuild after mutating ").append(what).c_str());
  };
  missed_on([](GitSidebarState& g) { g.refreshing = !g.refreshing; }, "refreshing");
  missed_on([](GitSidebarState& g) { g.snapshot_stale = !g.snapshot_stale; }, "snapshot_stale");
  missed_on([](GitSidebarState& g) { g.repo_available = !g.repo_available; }, "repo_available");
  missed_on([](GitSidebarState& g) { g.supports_mutations = !g.supports_mutations; },
            "supports_mutations");
  missed_on([](GitSidebarState& g) { g.commit_workflow.open = !g.commit_workflow.open; },
            "commit_workflow.open");
  missed_on([](GitSidebarState& g) { g.commit_workflow.operation_in_flight = true; },
            "commit_workflow.operation_in_flight");
  missed_on([](GitSidebarState& g) { g.selected_index = 3; }, "selected_index");
  missed_on([](GitSidebarState& g) { g.base_ref = "origin/other"; }, "base_ref");
  missed_on([](GitSidebarState& g) { g.base_label = "other"; }, "base_label");
  missed_on([](GitSidebarState& g) { g.error = "err"; }, "error");
  missed_on([](GitSidebarState& g) { g.refresh_error = "err"; }, "refresh_error");
  missed_on([](GitSidebarState& g) { ++g.snapshot_generation; }, "snapshot_generation");
  missed_on([](GitSidebarState& g) { g.entries.pop_back(); }, "entries.size");
  missed_on([](GitSidebarState& g) { g.collapsed_directory_keys.insert("dir/a"); },
            "collapsed_directory_keys");
}

void TestGitSidebarCacheHitsAndBranchReviewRevision() {
  const std::filesystem::path root = "/tmp/project";
  ResetGitSidebarPresentationCacheForTesting();
  GitSidebarState git = MakePopulatedGitState();
  BranchReviewStateService branch_review;

  (void)CachedGitSidebarPresentation(git, root, branch_review);
  for (int i = 0; i < 5; ++i) {
    (void)CachedGitSidebarPresentation(git, root, branch_review);
  }
  Expect(GitSidebarPresentationCacheMissesForTesting() == 1, "unchanged state should miss once");
  Expect(GitSidebarPresentationCacheHitsForTesting() == 5, "repeat calls should all hit");

  const auto target = MakeBranchReviewTargetIdentity(root, git.base_ref, "HEAD", git.snapshot_generation);
  git.review_marks_target = target;
  (void)CachedGitSidebarPresentation(git, root, branch_review);
  Expect(GitSidebarPresentationCacheMissesForTesting() == 2, "choosing the review whose marks show is a new key");
  const std::string before = DigestCached(git, root, branch_review);
  branch_review.MarkFileReviewed(target, "src/out.cpp");
  Expect(GitSidebarPresentationCacheMissesForTesting() == 2,
         "the mutation itself must not touch the cache");
  const std::string after = DigestCached(git, root, branch_review);
  Expect(GitSidebarPresentationCacheMissesForTesting() == 3,
         "a branch-review revision bump must invalidate the git sidebar cache");
  Expect(before != after,
         "reviewing the Outgoing file must change the rendered presentation");
  Expect(DigestCached(git, root, branch_review) == DigestUncached(git, branch_review),
         "post-review cached output must still match a fresh build");
}

}

void TestTheChangesTreeAndAReviewListFilesInOneOrder() {
  GitSidebarState git_state;
  git_state.repo_available = true;
  using Section = GitSidebarEntry::Section;
  const std::vector<std::string> paths = {"README.md", "src/main.cpp", "CMakeLists.txt", "src/x/y.cpp", "src/a.cpp",
                                          "docs/z.md", "Zeta.txt"};
  for (const std::string& path : paths) {
    git_state.entries.push_back(GitSidebarEntry{.section = Section::Outgoing,
                                                .path = "/repo/" + path,
                                                .relative_path = path,
                                                .status = GitFileStatus::Modified});
  }
  const BranchReviewStateService branch_review;
  const GitSidebarViewModel view_model = BuildGitSidebarViewModel(git_state, branch_review);
  std::vector<std::string> tree;
  for (const auto& line : microide::workspace::BuildGitSidebarLines(view_model)) {
    if (line.kind == GitSidebarLineKind::Entry) {
      tree.push_back(git_state.entries[line.entry_index].relative_path);
    }
  }
  const microide::workspace::ReviewFileList review(std::vector<std::filesystem::path>(paths.begin(), paths.end()));
  std::vector<std::string> listed;
  for (const std::filesystem::path& path : review) {
    listed.push_back(path.generic_string());
  }
  const std::vector<std::string> expected = {"docs/z.md", "src/x/y.cpp", "src/a.cpp", "src/main.cpp",
                                             "CMakeLists.txt", "README.md", "Zeta.txt"};
  std::string text;
  for (const std::string& path : listed) {
    text += path + " ";
  }
  Expect(tree == expected, "the Changes tree lists folders before files, each level in byte order");
  Expect(listed == tree, "a review lists its files in the order the Changes tree shows them: " + text);
}

void RegisterGitSidebarCommandCenterTests(std::vector<TestCase>& tests) {
  AddTest(tests, "GitSidebarCommandCenter/TheChangesTreeAndAReviewListFilesInOneOrder",
          TestTheChangesTreeAndAReviewListFilesInOneOrder);
  AddTest(tests, "GitSidebarCommandCenter/SectionClassification",
          TestGitSidebarSectionClassification);
  AddTest(tests, "GitSidebarCommandCenter/ViewModelGrouping", TestGitSidebarViewModelGrouping);
  AddTest(tests, "GitSidebarCommandCenter/HostSectionsFollowTheGitSectionsInTheHostsOrder",
          TestHostSectionsFollowTheGitSectionsInTheHostsOrder);
  AddTest(tests, "GitSidebarCommandCenter/TreeGroupingMatchesPathAlgebra",
          TestGitSidebarTreeGroupingMatchesPathAlgebra);
  AddTest(tests, "GitSidebarCommandCenter/AReviewedFileIsCheckedInEverySectionItHasARow",
          TestAReviewedFileIsCheckedInEverySectionItHasARow);
  AddTest(tests, "GitSidebarCommandCenter/ConflictRowsDisableStageUnstage",
          TestConflictRowsDisableDirectStageUnstage);
  AddTest(tests, "GitSidebarCommandCenter/ConflictDefaultViewRoutesToMerge",
          TestConflictDefaultViewRoutesToMerge);
  AddTest(tests, "GitSidebarCommandCenter/ActionAvailabilityMessages",
          TestGitSidebarActionAvailabilityMessages);
  AddTest(tests, "GitSidebarCommandCenter/DiscardPreviewSummary",
          TestGitDiscardPreviewSummaryMentionsUntrackedPolicy);
  AddTest(tests, "GitSidebarCommandCenter/CommitReadySummary",
          TestCommitReadySummaryAppearsWithoutConflicts);
  AddTest(tests, "GitSidebarCommandCenter/RefreshingKeepsUnstagedEmptyLabel",
          TestRefreshingDoesNotReplaceUnstagedEmptyLabel);
  AddTest(tests, "GitSidebarCommandCenter/CacheMatchesUncachedAcrossMutations",
          TestGitSidebarCacheMatchesUncachedAcrossMutations);
  AddTest(tests, "GitSidebarCommandCenter/CacheInvalidatesOnEveryInput",
          TestGitSidebarCacheInvalidatesOnEveryInput);
  AddTest(tests, "GitSidebarCommandCenter/CacheHitsAndBranchReviewRevision",
          TestGitSidebarCacheHitsAndBranchReviewRevision);
}

}
