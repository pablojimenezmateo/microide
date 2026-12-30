#include "workspace/coordinators/WorkspaceSidebarCoordinator.h"
#include "workspace/ProblemsGrouping.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

#include "editor/TextViewport.h"
#include "util/PathMatch.h"
#include <span>
#include <array>
#include "util/PerformanceCounters.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/ProjectSearchLiveHits.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/services/NotesService.h"
#include "workspace/WorkspaceTextSearch.h"
#include "workspace/WorkspaceUiText.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

void ClampSelectionToItemCount(std::size_t item_count, std::size_t* selected_index) {
  if (selected_index == nullptr) {
    return;
  }
  *selected_index = item_count == 0 ? 0 : std::min(*selected_index, item_count - 1);
}

void FlattenDocumentSymbols(const std::vector<plugin::PluginHost::DocumentSymbolNode>& nodes,
                            const std::filesystem::path& path,
                            int depth,
                            std::vector<plugin::PluginHost::SidebarItem>* out) {
  constexpr int kMaxDocumentSymbolDepth = 256;
  if (depth > kMaxDocumentSymbolDepth) {
    return;
  }
  for (const auto& node : nodes) {
    out->push_back(plugin::PluginHost::SidebarItem{
        .label = node.name,
        .detail = node.detail,
        .path = path,
        .line = node.line,
        .column = node.column,
        .id = node.name,
        .depth = depth,
        .kind = node.kind,
        .end_line = node.end_line,
    });
    FlattenDocumentSymbols(node.children, path, depth + 1, out);
  }
}

bool CountsAsConflict(const GitSidebarEntry& entry) {
  return entry.conflicted ||
         (entry.section == GitSidebarEntry::Section::HostConflicts && entry.status == project::GitFileStatus::Conflicted);
}

std::string_view SelectionKeyOf(const GitSidebarEntry& entry) {
  return IsHostSection(entry.section) ? std::string_view(entry.relative_path) : std::string_view(entry.path);
}

void RecountConflicts(GitSidebarState& git_state) {
  git_state.conflict_count = static_cast<std::size_t>(
      std::count_if(git_state.entries.begin(), git_state.entries.end(), CountsAsConflict));
  util::AddPerformanceCounter(util::PerfCounterId::SidebarBadgeCountsKept);
}

std::vector<GitSidebarEntry> TakeHostEntries(GitSidebarState& git_state) {
  std::vector<GitSidebarEntry> host;
  for (GitSidebarEntry& entry : git_state.entries) {
    if (IsHostSection(entry.section)) {
      host.push_back(std::move(entry));
    }
  }
  std::erase_if(git_state.entries, [](const GitSidebarEntry& entry) { return IsHostSection(entry.section); });
  return host;
}

std::string_view LineKeyOf(const GitSidebarLine& line) {
  return line.tree_node_key.empty() ? std::string_view(line.label) : std::string_view(line.tree_node_key);
}

bool SameHostRows(const std::vector<GitSidebarEntry>& lhs, const std::vector<GitSidebarEntry>& rhs) {
  return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), [](const GitSidebarEntry& a, const GitSidebarEntry& b) {
    return a.section == b.section && a.relative_path == b.relative_path && a.path == b.path && a.status == b.status &&
           a.host_label == b.host_label && a.host_detail == b.host_detail;
  });
}

project::GitFileStatus HostChangeStatus(std::string_view detail) {
  return detail.starts_with("added")     ? project::GitFileStatus::Added
         : detail.starts_with("deleted") ? project::GitFileStatus::Deleted
                                         : project::GitFileStatus::Modified;
}

void ApplyGitRefreshSnapshot(GitSidebarState& git_state,
                             GitSidebarState::RefreshSnapshot&& snapshot,
                             const std::filesystem::path& project_root) {
  std::vector<GitSidebarEntry> host_entries = TakeHostEntries(git_state);
  git_state.entries.clear();
  git_state.entries.reserve(snapshot.entries.size() + host_entries.size());
  const std::filesystem::path normalized_root =
      util::PathTextNeedsNormalizing(project_root.native()) ? project_root.lexically_normal()
                                                            : project_root;
  std::string root = normalized_root.generic_string();
  while (root.size() > 1 && root.back() == '/') {
    root.pop_back();
  }
  for (auto& entry : snapshot.entries) {
    std::string absolute;
    absolute.reserve(root.size() + 1 + entry.relative_path.size());
    absolute += root;
    if (!absolute.empty() && absolute.back() != '/' && !entry.relative_path.empty()) {
      absolute += '/';
    }
    absolute += entry.relative_path;
    GitSidebarEntry git_entry{
        .section = entry.section,
        .path = std::move(absolute),
        .relative_path = std::move(entry.relative_path),
        .status = entry.conflicted ? project::GitFileStatus::Conflicted : entry.status,
        .conflicted = entry.conflicted,
        .staged = entry.staged,
        .is_staged_rename = entry.is_staged_rename,
        .provider_id = {},
        .provider_label = {},
        .supports_stage = false,
        .supports_discard = false,
    };
    const GitSidebarActionAvailability availability = GitSidebarActionAvailabilityForEntry(
        git_entry, snapshot.repo_available, git_state.supports_mutations);
    git_entry.supports_stage = availability.stage;
    git_entry.supports_discard = availability.discard;
    git_state.entries.push_back(std::move(git_entry));
  }
  std::move(host_entries.begin(), host_entries.end(), std::back_inserter(git_state.entries));
  RecountConflicts(git_state);
  git_state.repo_available = snapshot.repo_available;
  git_state.branch_label = snapshot.branch_label;
  git_state.upstream_label = snapshot.upstream_label;
  git_state.ahead = snapshot.ahead;
  git_state.behind = snapshot.behind;
  git_state.worktree_count = snapshot.worktree_count;
  git_state.merge_pending = snapshot.merge_pending;
  git_state.base_ref = snapshot.base_ref;
  git_state.base_label = snapshot.base_label;
  git_state.snapshot_stale = snapshot.snapshot_stale;
  git_state.refresh_error = snapshot.refresh_error;
  git_state.snapshot_generation = snapshot.generation;
}

}

void SidebarCoordinator::ApplyTreeGitStatuses(project::SharedGitTreeStatusMap statuses) {
  if (state_.directory_tree.ApplyGitStatuses(std::move(statuses)) && state_.sidebar.visible &&
      ActiveSidebarMode() == SidebarMode::Tree) {
    operations_.request_frame();
  }
}

SidebarCoordinator::GitSelectionKey SidebarCoordinator::CurrentGitSelection() const {
  const GitSidebarState& git = state_.sidebar.git;
  if (git.selected_index >= git.entries.size()) {
    return {};
  }
  const GitSidebarEntry& entry = git.entries[git.selected_index];
  return GitSelectionKey{.path = std::string(SelectionKeyOf(entry)), .section = entry.section};
}

void SidebarCoordinator::RefreshHostSections() {
  if (!operations_.host_view_rows) {
    return;
  }
  std::vector<GitSidebarEntry> rows;
  const auto add = [&](SidebarMode mode, GitSidebarEntry::Section section) {
    for (plugin::PluginHost::SidebarItem& item : operations_.host_view_rows(mode)) {
      const bool file = !item.path.empty();
      rows.push_back(GitSidebarEntry{
          .section = section,
          .path = item.path.generic_string(),
          .relative_path = std::move(item.id),
          .status = section == GitSidebarEntry::Section::HostChanged ? HostChangeStatus(item.detail)
                    : file                                           ? project::GitFileStatus::Conflicted
                                                                     : project::GitFileStatus::Clean,
          .supports_stage = false,
          .supports_discard = false,
          .host_label = std::move(item.label),
          .host_detail = std::move(item.detail),
      });
    }
  };
  add(SidebarMode::Conflicts, GitSidebarEntry::Section::HostConflicts);
  add(SidebarMode::HostChanges, GitSidebarEntry::Section::HostChanged);
  GitSidebarState& git = state_.sidebar.git;
  const GitSelectionKey previous = CurrentGitSelection();
  const GitListPlace place = CurrentGitListPlace();
  std::vector<GitSidebarEntry> shown = TakeHostEntries(git);
  if (SameHostRows(shown, rows)) {
    std::move(shown.begin(), shown.end(), std::back_inserter(git.entries));
    SelectGitEntry(previous);
    return;
  }
  std::move(rows.begin(), rows.end(), std::back_inserter(git.entries));
  RecountConflicts(git);
  ++git.host_generation;
  if (SelectGitEntry(previous)) {
    RestoreGitListPlace(place, true);
  } else {
    SelectFirstListedGitEntry();
    RestoreGitListPlace(place, false);
  }
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Git) {
    operations_.request_frame();
  }
}

bool SidebarCoordinator::SelectGitEntry(const GitSelectionKey& key) {
  GitSidebarState& git = state_.sidebar.git;
  for (std::size_t i = 0; i < git.entries.size(); ++i) {
    if (git.entries[i].section == key.section && SelectionKeyOf(git.entries[i]) == key.path) {
      git.selected_index = i;
      return true;
    }
  }
  return false;
}

void SidebarCoordinator::SelectFirstListedGitEntry() {
  GitSidebarState& git = state_.sidebar.git;
  git.selected_index = 0;
  for (const GitSidebarLine& line : operations_.build_git_sidebar_lines()) {
    if (line.kind == GitSidebarLine::Kind::Entry && line.entry_index >= 0 &&
        static_cast<std::size_t>(line.entry_index) < git.entries.size()) {
      git.selected_index = static_cast<std::size_t>(line.entry_index);
      return;
    }
  }
}

void SidebarCoordinator::HandSelectionOnFromGitEntry(std::size_t entry_index) {
  git_selection_handoff_.reset();
  const GitSidebarState& git = state_.sidebar.git;
  if (entry_index != git.selected_index || entry_index >= git.entries.size()) {
    return;
  }
  std::vector<std::size_t> rows;
  for (const GitSidebarLine& line : operations_.build_git_sidebar_lines()) {
    if (line.kind == GitSidebarLine::Kind::Entry && line.entry_index >= 0 &&
        static_cast<std::size_t>(line.entry_index) < git.entries.size()) {
      rows.push_back(static_cast<std::size_t>(line.entry_index));
    }
  }
  const auto at = std::find(rows.begin(), rows.end(), entry_index);
  if (at == rows.end()) {
    return;
  }
  const GitSidebarEntry::Section section = git.entries[entry_index].section;
  const auto in_section = [&](std::size_t row) { return git.entries[row].section == section; };
  auto successor = std::find_if(std::next(at), rows.end(), in_section);
  if (successor == rows.end()) {
    const auto before = std::find_if(std::make_reverse_iterator(at), rows.rend(), in_section);
    successor = before != rows.rend()     ? std::prev(before.base())
                : std::next(at) != rows.end() ? std::next(at)
                : at != rows.begin()          ? std::prev(at)
                                              : rows.end();
  }
  if (successor == rows.end()) {
    return;
  }
  const GitSidebarEntry& next = git.entries[*successor];
  git_selection_handoff_ = GitSelectionHandoff{
      .leaving = CurrentGitSelection(),
      .successor = GitSelectionKey{.path = std::string(SelectionKeyOf(next)), .section = next.section},
  };
}

bool SidebarCoordinator::SelectHandedOnGitEntry(const GitSelectionKey& previous) {
  if (!git_selection_handoff_.has_value()) {
    return false;
  }
  const GitSelectionHandoff handoff = *git_selection_handoff_;
  if (handoff.leaving.section != previous.section || handoff.leaving.path != previous.path) {
    git_selection_handoff_.reset();
    return false;
  }
  if (SelectGitEntry(previous)) {
    return false;
  }
  git_selection_handoff_.reset();
  return SelectGitEntry(handoff.successor);
}

bool SidebarCoordinator::ShowGitSection(GitSidebarEntry::Section section) {
  ShowGit();
  GitSidebarState& git = state_.sidebar.git;
  for (std::size_t i = 0; i < git.entries.size(); ++i) {
    if (git.entries[i].section == section) {
      git.selected_index = i;
      git.asked_section = section;
      ScrollGitSectionToTop(section);
      RevealSelectedGitLine();
      operations_.request_frame();
      return true;
    }
  }
  return false;
}

void SidebarCoordinator::ApplyGitSnapshotKeepingSelection(
    GitSidebarState::RefreshSnapshot snapshot, const GitSelectionKey& previous) {
  if (snapshot.includes_tree_git_statuses) {
    ApplyTreeGitStatuses(std::move(snapshot.tree_git_statuses));
  }
  const GitListPlace place = CurrentGitListPlace();
  GitSidebarState& git = state_.sidebar.git;
  git.selected_index = 0;
  ApplyGitRefreshSnapshot(git, std::move(snapshot), project_root_);
  git.refreshing = false;

  const bool git_view_shown = state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Git;
  if (SelectHandedOnGitEntry(previous)) {
    RestoreGitListPlace(place, false);
    operations_.request_frame();
    return;
  }
  if (SelectGitEntry(previous)) {
    RestoreGitListPlace(place, true);
    if (git_view_shown) {
      operations_.request_frame();
    }
    return;
  }

  SelectFirstListedGitEntry();
  RestoreGitListPlace(place, false);
  operations_.request_frame();
  if (git_view_shown) {
    operations_.request_frame();
  }
}

void SidebarCoordinator::RefreshGit() {
  if (state_.sidebar.git.refreshing &&
      operations_.consume_git_refresh_snapshot != nullptr) {
    GitSidebarState::RefreshSnapshot pending_snapshot;
    if (!operations_.consume_git_refresh_snapshot(&pending_snapshot)) {
      if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Git) {
        operations_.request_frame();
      }
      return;
    }
    ApplyGitSnapshotKeepingSelection(std::move(pending_snapshot), CurrentGitSelection());
    return;
  }

  const GitSelectionKey previous = CurrentGitSelection();
  if (project_root_.empty()) {
    state_.sidebar.git.selected_index = 0;
    state_.sidebar.git.entries.clear();
    state_.sidebar.git.conflict_count = 0;
    return;
  }

  GitSidebarState::RefreshSnapshot snapshot;
  const bool has_snapshot =
      operations_.consume_git_refresh_snapshot != nullptr &&
      operations_.consume_git_refresh_snapshot(&snapshot);
  if (!has_snapshot) {
    if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Git) {
      if (!state_.sidebar.git.refreshing && operations_.request_git_refresh != nullptr) {
        operations_.request_git_refresh();
      }
      operations_.request_frame();
    }
    return;
  }
  ApplyGitSnapshotKeepingSelection(std::move(snapshot), previous);
}

void SidebarCoordinator::CatchUpSearchResults(const editor::TextViewport& viewport) {
  if (!state_.sidebar.visible || ActiveSidebarMode() != SidebarMode::Search) {
    return;
  }
  if (std::optional<LiveHitsRequest> request =
          LiveHitsRequestIfStale(state_.overlay.workflow.project_search, state_.root, viewport)) {
    operations_.search_document(std::move(*request));
  }
}

bool SidebarCoordinator::RefreshProblems() {
  std::optional<editor::PublishedDiagnostic> previous_diagnostic;
  if (state_.sidebar.problems.selected_index < state_.sidebar.problems.entries.size()) {
    previous_diagnostic =
        state_.sidebar.problems.entries[state_.sidebar.problems.selected_index].diagnostic;
  }

  state_.sidebar.problems.entries = GroupProblemsByFile(state_.diagnostics_store.SnapshotAll(), project_root_);
  state_.sidebar.problems.selected_index = 0;
  ++state_.sidebar.problems.revision;

  if (previous_diagnostic.has_value()) {
    for (std::size_t i = 0; i < state_.sidebar.problems.entries.size(); ++i) {
      if (state_.sidebar.problems.entries[i].kind == ProblemsSidebarEntry::Kind::Diagnostic &&
          state_.sidebar.problems.entries[i].diagnostic == *previous_diagnostic) {
        state_.sidebar.problems.selected_index = i;
        break;
      }
    }
  }

  RevealSelectedProblemsLine();
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Problems) {
    operations_.request_frame();
  }
  return !state_.sidebar.problems.entries.empty();
}

bool SidebarCoordinator::RefreshTests() {
  const bool populated =
      operations_.refresh_tests_sidebar_state ? operations_.refresh_tests_sidebar_state() : false;
  ClampSelectionToItemCount(state_.sidebar.tests.entries.size(),
                            &state_.sidebar.tests.selected_index);
  RevealSelectedTestsLine();
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Tests) {
    operations_.request_frame();
  }
  return populated;
}

bool SidebarCoordinator::RefreshPlugin() {
  if (state_.sidebar.view_id == "outline") {
    return RefreshOutline();
  }
  if (IsHostOwnedItemView(ActiveSidebarMode())) {
    RefreshHostView();
    return true;
  }
  DropItemsOfAnotherView();
  if (state_.sidebar.view_id.empty() || FindBuiltinSidebarView(state_.sidebar.view_id) != nullptr) {
    return false;
  }
  if (plugin_runtime_.Host().FindSidebarProvider(state_.sidebar.view_id) == nullptr) {
    state_.sidebar.view_id = kDefaultSidebarViewId;
    DropItemsOfAnotherView();
    if (state_.sidebar.visible) {
      operations_.request_frame();
    }
    return false;
  }

  const std::string request_view_id = state_.sidebar.view_id;
  RecomputePluginSidebarPlaceholder();
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Plugin) {
    operations_.request_frame();
  }

  auto apply = operations_.apply_plugin_sidebar_result;
  plugin_runtime_.Host().SnapshotSidebarAsync(
      request_view_id,
      [apply = std::move(apply), request_view_id](
          bool ok, std::vector<plugin::PluginHost::SidebarItem> items,
          std::string error_message) {
        if (apply) {
          apply(request_view_id, ok, std::move(items), std::move(error_message));
        }
      });
  return true;
}

void SidebarCoordinator::ApplyPluginSidebarResult(
    const std::string& request_view_id, bool ok,
    std::vector<plugin::PluginHost::SidebarItem> items, std::string error_message) {
  if (state_.sidebar.view_id != request_view_id) {
    return;
  }
  state_.sidebar.plugin.error = ok ? std::string{} : std::move(error_message);
  ReplaceItemsKeepingTheSelectedRow(ok ? std::move(items) : std::vector<plugin::PluginHost::SidebarItem>{});
  RecomputePluginSidebarPlaceholder();
  if (ok) {
    RevealSelectedPluginLine();
  }
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Plugin) {
    operations_.request_frame();
  }
}

bool SidebarCoordinator::RefreshOutline() {
  state_.sidebar.plugin.followed_caret_line = 0;
  state_.sidebar.plugin.items_view_id = state_.sidebar.view_id;
  state_.sidebar.plugin.items.clear();
  state_.sidebar.plugin.error.clear();
  state_.sidebar.plugin.placeholder.clear();
  state_.sidebar.plugin.selected_index = 0;

  editor::TextViewport* viewport =
      operations_.active_editor_viewport ? operations_.active_editor_viewport() : nullptr;
  state_.sidebar.plugin.outline_file = viewport != nullptr ? viewport->path() : std::filesystem::path{};
  state_.sidebar.plugin.outline_file_on_disk = viewport != nullptr ? viewport->disk_signature() : util::FileSignature{};
  if (viewport == nullptr || viewport->path().empty()) {
    RecomputePluginSidebarPlaceholder();
    if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Outline) {
      operations_.request_frame();
    }
    return false;
  }

  RecomputePluginSidebarPlaceholder();
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Outline) {
    operations_.request_frame();
  }
  util::InvokeIfSet(operations_.query_outline_symbols, *viewport);
  return true;
}

namespace {

std::optional<std::size_t> RowWithId(const std::vector<plugin::PluginHost::SidebarItem>& items, std::string_view id) {
  const auto row = std::ranges::find(items, id, &plugin::PluginHost::SidebarItem::id);
  return id.empty() || row == items.end() ? std::nullopt
                                          : std::optional(static_cast<std::size_t>(row - items.begin()));
}

}

void SidebarCoordinator::DropItemsOfAnotherView() {
  PluginSidebarState& plugin = state_.sidebar.plugin;
  if (plugin.items_view_id == state_.sidebar.view_id) {
    return;
  }
  plugin.items_view_id = state_.sidebar.view_id;
  plugin.items.clear();
  plugin.error.clear();
  plugin.placeholder.clear();
  plugin.selected_index = 0;
}

void SidebarCoordinator::ReplaceItemsKeepingTheSelectedRow(std::vector<plugin::PluginHost::SidebarItem> items) {
  PluginSidebarState& plugin = state_.sidebar.plugin;
  const std::string kept_row =
      plugin.selected_index < plugin.items.size() ? std::move(plugin.items[plugin.selected_index].id) : std::string{};
  plugin.items = std::move(items);
  plugin.selected_index = RowWithId(plugin.items, kept_row).value_or(plugin.selected_index);
  ClampSelectionToItemCount(plugin.items.size(), &plugin.selected_index);
}

void SidebarCoordinator::RefreshHostView(std::string_view select_row) {
  const SidebarMode mode = ActiveSidebarMode();
  if (!IsHostOwnedItemView(mode)) {
    return;
  }
  PluginSidebarState& plugin = state_.sidebar.plugin;
  DropItemsOfAnotherView();
  ReplaceItemsKeepingTheSelectedRow(operations_.host_view_rows ? operations_.host_view_rows(mode)
                                                               : std::vector<plugin::PluginHost::SidebarItem>{});
  plugin.error.clear();
  if (const std::optional<std::size_t> asked_for = RowWithId(plugin.items, select_row)) {
    plugin.selected_index = *asked_for;
    RevealSelectedPluginLine();
  }
  RecomputePluginSidebarPlaceholder();
  if (state_.sidebar.visible) {
    operations_.request_frame();
  }
}

void SidebarCoordinator::ApplyOutlineResult(
    const std::filesystem::path& request_path, const std::string& error,
    const std::vector<plugin::PluginHost::DocumentSymbolNode>& symbols) {
  if (state_.sidebar.view_id != "outline") {
    return;
  }
  editor::TextViewport* current =
      operations_.active_editor_viewport ? operations_.active_editor_viewport() : nullptr;
  if (current == nullptr || current->path() != request_path) {
    return;
  }
  state_.sidebar.plugin.items.clear();
  state_.sidebar.plugin.error.clear();
  if (symbols.empty() && !error.empty()) {
    state_.sidebar.plugin.error = error;
  }
  FlattenDocumentSymbols(symbols, request_path, 0, &state_.sidebar.plugin.items);
  ClampSelectionToItemCount(state_.sidebar.plugin.items.size(),
                            &state_.sidebar.plugin.selected_index);
  RecomputePluginSidebarPlaceholder();
  state_.sidebar.plugin.followed_caret_line = 0;
  FollowOutlineCaret();
  RevealSelectedPluginLine();
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Outline) {
    operations_.request_frame();
  }
}

std::optional<std::size_t> OutlineItemContainingLine(const std::vector<plugin::PluginHost::SidebarItem>& items,
                                                     std::size_t line) {
  std::optional<std::size_t> innermost;
  for (std::size_t index = 0; index < items.size(); ++index) {
    const plugin::PluginHost::SidebarItem& item = items[index];
    if (item.line != 0 && item.line <= line && (item.end_line == 0 || line <= item.end_line)) {
      innermost = index;
    }
  }
  return innermost;
}

namespace {

bool SameDiskState(const util::FileSignature& lhs, const util::FileSignature& rhs) {
  return lhs.exists == rhs.exists && lhs.mtime_ticks == rhs.mtime_ticks && lhs.size == rhs.size;
}

bool OutlineListsTheFileAsShown(const PluginSidebarState& outline, const editor::TextViewport* viewport) {
  if (viewport == nullptr) {
    return outline.outline_file.empty();
  }
  return viewport->path() == outline.outline_file &&
         SameDiskState(viewport->disk_signature(), outline.outline_file_on_disk);
}

}

void SidebarCoordinator::FollowOutlineCaret() {
  PluginSidebarState& outline = state_.sidebar.plugin;
  if (!state_.sidebar.visible || ActiveSidebarMode() != SidebarMode::Outline) {
    return;
  }
  const editor::TextViewport* viewport =
      operations_.active_editor_viewport ? operations_.active_editor_viewport() : nullptr;
  if (!OutlineListsTheFileAsShown(outline, viewport)) {
    RefreshOutline();
    return;
  }
  if (outline.items.empty()) {
    return;
  }
  if (viewport == nullptr || viewport->path() != outline.items.front().path) {
    return;
  }
  const std::size_t caret_line = viewport->cursor_line() + 1;
  if (std::exchange(outline.followed_caret_line, caret_line) == caret_line) {
    return;
  }
  util::AddPerformanceCounter(util::PerfCounterId::OutlineCaretFollows);
  const std::optional<std::size_t> symbol = OutlineItemContainingLine(outline.items, caret_line);
  if (!symbol.has_value() || *symbol == outline.selected_index) {
    return;
  }
  outline.selected_index = *symbol;
  RevealSelectedPluginLine();
  operations_.request_frame();
}

namespace {

const CompareTabState* ActiveReviewTab(const ProjectWorkspaceState& state) {
  const EditorGroup& group = state.focused_group();
  if (group.active_tab_index >= group.open_tabs.size()) {
    return nullptr;
  }
  const TabEntry& tab = group.open_tabs[group.active_tab_index];
  if (tab.kind != TabEntry::Kind::Compare || !tab.compare.has_value() ||
      (tab.compare->review_kind == compare::ReviewKind::None && tab.compare->review_files.size() < 2)) {
    return nullptr;
  }
  return &*tab.compare;
}

std::span<const GitSidebarEntry::Section> ReviewSectionsInOrder(const CompareTabState& review) {
  using Section = GitSidebarEntry::Section;
  static constexpr std::array kCommittedFirst{Section::Outgoing, Section::Staged, Section::Changed, Section::Untracked,
                                              Section::Conflicts};
  static constexpr std::array kWorkingTreeFirst{Section::Staged, Section::Changed, Section::Untracked,
                                                Section::Conflicts, Section::Outgoing};
  return review.review_kind == compare::ReviewKind::Checkpoint ? std::span<const Section>(kWorkingTreeFirst)
                                                               : std::span<const Section>(kCommittedFirst);
}

}

void SidebarCoordinator::FollowActiveReviewFile() {
  FollowedReviewTab& followed = state_.sidebar.git.followed_review_tab;
  const CompareTabState* review = ActiveReviewTab(state_);
  if (review == nullptr) {
    followed = FollowedReviewTab{};
    return;
  }
  if (followed.path == review->path && followed.left_ref == review->commit_hash &&
      followed.right_ref == review->right_ref) {
    return;
  }
  followed = FollowedReviewTab{.path = review->path, .left_ref = review->commit_hash, .right_ref = review->right_ref};
  if (!ListShown(SidebarMode::Git)) {
    return;
  }
  const std::vector<std::size_t> listed = VisibleGitEntries();
  const GitSidebarState& git = state_.sidebar.git;
  for (const GitSidebarEntry::Section section : ReviewSectionsInOrder(*review)) {
    const auto row = std::ranges::find_if(listed, [&](std::size_t index) {
      return git.entries[index].section == section && git.entries[index].path == review->path;
    });
    if (row == listed.end()) {
      continue;
    }
    if (*row != git.selected_index) {
      state_.sidebar.git.selected_index = *row;
      RevealSelectedGitLine();
      operations_.request_frame();
    }
    return;
  }
}

void SidebarCoordinator::FollowActiveNote() {
  PluginSidebarState& list = state_.sidebar.plugin;
  const editor::TextViewport* viewport =
      state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Notes && operations_.active_editor_viewport
          ? operations_.active_editor_viewport()
          : nullptr;
  if (viewport == nullptr) {
    list.followed_note.clear();
    return;
  }
  const std::filesystem::path& active = viewport->path();
  const std::string& filter = state_.sidebar.notes_filter.query.text();
  if (!list.followed_note.empty() && active == list.followed_note && filter == list.followed_filter) {
    return;
  }
  const auto find_row = [&list, &active] {
    return std::ranges::find_if(list.items, [&active](const plugin::PluginHost::SidebarItem& item) {
      return !item.collapsible && !item.empty_state && item.path == active;
    });
  };
  auto row = find_row();
  if (row == list.items.end() && filter.empty() && services_.notes.RevealNote(active)) {
    RefreshHostView(active.string());
    operations_.request_frame();
    row = find_row();
  }
  if (row == list.items.end()) {
    list.followed_note.clear();
    return;
  }
  list.followed_note = active;
  list.followed_filter = filter;
  const auto index = static_cast<std::size_t>(row - list.items.begin());
  if (index == list.selected_index) {
    return;
  }
  list.selected_index = index;
  RevealSelectedPluginLine();
  operations_.request_frame();
}

namespace {

std::string NotesPlaceholder(const ProjectWorkspaceState& state) {
  return state.root.empty() ? std::string(kNotesNeedAProject) + "."
                            : NotesNoMatchSentence(state.sidebar.notes_filter.query.text());
}

}

void SidebarCoordinator::RecomputePluginSidebarPlaceholder() {
  PluginSidebarState& plugin = state_.sidebar.plugin;
  if (!plugin.error.empty()) {
    plugin.placeholder.assign("Error: ").append(plugin.error);
    return;
  }
  if (plugin.items.empty()) {
    const SidebarMode mode = ActiveSidebarMode();
    plugin.placeholder = mode == SidebarMode::HostChanges ? std::string("Nothing changed on the host since you connected.")
                         : mode == SidebarMode::Host  ? std::string("Not connected to a host.")
                         : mode == SidebarMode::Conflicts ? std::string("No conflicts: the host and the mirror agree.")
                         : mode == SidebarMode::Notes     ? NotesPlaceholder(state_)
                                                      : FormatEmptyState(mode == SidebarMode::Outline ? "symbols" : "items") + ".";
  } else {
    plugin.placeholder.clear();
  }
}

std::optional<ScrollableListLayout> SidebarCoordinator::SidebarListLayout(
    std::size_t count, const std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>& compute_layout) {
  const auto layout_state = operations_.current_workspace_layout();
  if (count == 0 || !layout_state.has_value() || layout_state->sidebar.h <= 0.0f) {
    return std::nullopt;
  }
  return compute_layout(layout_state->sidebar, count);
}

void SidebarCoordinator::RevealListSelection(
    std::size_t count, std::size_t selected_index,
    const std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>& compute_layout) {
  if (selected_index >= count) {
    return;
  }
  if (const auto list_layout = SidebarListLayout(count, compute_layout)) {
    state_.sidebar.scroll_row = RevealScrollableListIndex(*list_layout, static_cast<int>(selected_index));
  }
}

SidebarCoordinator::GitListPlace SidebarCoordinator::CurrentGitListPlace() {
  if (ActiveSidebarMode() != SidebarMode::Git) {
    return {};
  }
  const GitSidebarState& git = state_.sidebar.git;
  const bool on_the_asked_section = git.asked_section.has_value() && git.selected_index < git.entries.size() &&
                                    git.entries[git.selected_index].section == *git.asked_section;
  if (state_.sidebar.scroll_row == 0 && !on_the_asked_section) {
    return GitListPlace{.current_view = true, .at_top = true};
  }
  GitListPlace place{.current_view = true};
  const std::vector<GitSidebarLine>& lines = operations_.build_git_sidebar_lines();
  const auto list_layout = SidebarListLayout(lines.size(), operations_.compute_git_sidebar_list_layout);
  if (!list_layout.has_value() || list_layout->wrap != nullptr) {
    return place;
  }
  const auto line = operations_.selected_git_sidebar_line_index();
  const int row = line.has_value() ? static_cast<int>(*line) - list_layout->scroll_row : -1;
  if (state_.sidebar.visible && row >= 0 && row < list_layout->visible_rows) {
    place.selected_row = row;
  }
  if (const auto top = static_cast<std::size_t>(list_layout->scroll_row); top < lines.size()) {
    place.top_line =
        GitSidebarLineKey{.kind = lines[top].kind, .section = lines[top].section, .key = std::string(LineKeyOf(lines[top]))};
  }
  return place;
}

void SidebarCoordinator::RestoreGitListPlace(const GitListPlace& place, bool selection_kept) {
  if (!place.current_view || place.at_top) {
    return;
  }
  if (selection_kept && place.selected_row.has_value()) {
    KeepSelectedGitLineOnScreen(*place.selected_row);
  } else if (place.top_line.has_value()) {
    KeepGitLineAtTop(*place.top_line);
  } else if (selection_kept) {
    RevealSelectedGitLine();
  }
}

void SidebarCoordinator::KeepSelectedGitLineOnScreen(int row) {
  const auto line = operations_.selected_git_sidebar_line_index();
  const auto list_layout =
      SidebarListLayout(operations_.build_git_sidebar_lines().size(), operations_.compute_git_sidebar_list_layout);
  if (line.has_value() && list_layout.has_value()) {
    state_.sidebar.scroll_row = std::clamp(static_cast<int>(*line) - row, 0, list_layout->max_scroll);
  }
}

void SidebarCoordinator::KeepGitLineAtTop(const GitSidebarLineKey& top_line) {
  const std::vector<GitSidebarLine>& lines = operations_.build_git_sidebar_lines();
  const auto list_layout = SidebarListLayout(lines.size(), operations_.compute_git_sidebar_list_layout);
  if (!list_layout.has_value()) {
    return;
  }
  const auto same = std::ranges::find_if(lines, [&top_line](const GitSidebarLine& line) {
    return line.kind == top_line.kind && line.section == top_line.section && LineKeyOf(line) == top_line.key;
  });
  const int scroll_row =
      same == lines.end() ? state_.sidebar.scroll_row : static_cast<int>(std::distance(lines.begin(), same));
  state_.sidebar.scroll_row = std::clamp(scroll_row, 0, list_layout->max_scroll);
}

void SidebarCoordinator::ScrollGitSectionToTop(GitSidebarEntry::Section section) {
  const std::vector<GitSidebarLine>& lines = operations_.build_git_sidebar_lines();
  const auto header = std::ranges::find_if(lines, [section](const GitSidebarLine& line) {
    return line.kind == GitSidebarLine::Kind::Header && line.section == section;
  });
  if (header == lines.end()) {
    return;
  }
  if (const auto list_layout = SidebarListLayout(lines.size(), operations_.compute_git_sidebar_list_layout)) {
    state_.sidebar.scroll_row =
        ScrollableListIndexAtTop(*list_layout, static_cast<int>(std::distance(lines.begin(), header)));
  }
}

bool SidebarCoordinator::ListShown(SidebarMode mode) const {
  return state_.sidebar.visible && ActiveSidebarMode() == mode;
}

void SidebarCoordinator::RevealSelectedTreeLine() {
  if (!ListShown(SidebarMode::Tree)) {
    return;
  }
  RevealListSelection(state_.directory_tree.entries().size(),
                      state_.directory_tree.selected_index(),
                      operations_.compute_tree_sidebar_list_layout);
}

void SidebarCoordinator::RevealSelectedGitLine() {
  if (!ListShown(SidebarMode::Git)) {
    return;
  }
  const auto selected_line = operations_.selected_git_sidebar_line_index();
  if (!selected_line.has_value()) {
    return;
  }
  RevealListSelection(operations_.build_git_sidebar_lines().size(), *selected_line,
                      operations_.compute_git_sidebar_list_layout);
}

void SidebarCoordinator::RevealSelectedProblemsLine() {
  if (!ListShown(SidebarMode::Problems)) {
    return;
  }
  RevealListSelection(state_.sidebar.problems.entries.size(),
                      state_.sidebar.problems.selected_index,
                      operations_.compute_problems_sidebar_list_layout);
}

void SidebarCoordinator::RevealSelectedTestsLine() {
  if (!ListShown(SidebarMode::Tests)) {
    return;
  }
  RevealListSelection(state_.sidebar.tests.entries.size(), state_.sidebar.tests.selected_index,
                      operations_.compute_tests_sidebar_list_layout);
}

void SidebarCoordinator::RevealSelectedPluginLine() {
  if (!state_.sidebar.visible || !UsesPluginItemSurface(ActiveSidebarMode())) {
    return;
  }
  RevealListSelection(state_.sidebar.plugin.items.size(), state_.sidebar.plugin.selected_index,
                      operations_.compute_plugin_sidebar_list_layout);
}

}
