#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "compare/CompareReviewTypes.h"
#include "editor/DiagnosticsStore.h"
#include "editor/SingleLineEditor.h"
#include "workspace/TypeNavigation.h"
#include "plugin/PluginHost.h"
#include "project/GitStatusService.h"
#include "util/TextFileIO.h"
#include "workspace/git/CommitWorkflowState.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

struct OutgoingBaseChoice {
  enum class Kind {
    Auto,
    PreviousCommit,
    SpecificRef,
  };

  Kind kind = Kind::Auto;
  std::string custom_ref;
};

enum class KeyboardAfterOpen : std::uint8_t { MovesToTheEditor, StaysInPlace };

enum class SidebarMode {
  None,
  Tree,
  Search,
  Problems,
  Git,
  Tests,
  Plugin,
  Outline,
  HostChanges,
  Host,
  Conflicts,
  Agents,
  Notes,
};

inline constexpr std::string_view kDefaultSidebarViewId = "tree";

constexpr bool IsRetiredSidebarViewId(std::string_view id) {
  return id == "agents" || id == "host" || id == "host-changes" || id == "conflicts";
}

constexpr bool UsesPluginItemSurface(SidebarMode mode) {
  return mode == SidebarMode::Plugin || mode == SidebarMode::Outline ||
         mode == SidebarMode::HostChanges || mode == SidebarMode::Host ||
         mode == SidebarMode::Conflicts || mode == SidebarMode::Notes;
}

constexpr bool IsHostOwnedItemView(SidebarMode mode) {
  return mode == SidebarMode::HostChanges || mode == SidebarMode::Host ||
         mode == SidebarMode::Conflicts || mode == SidebarMode::Notes;
}

enum class GitSidebarRefreshScope {
  StatusOnly,
  TreeBadges,
  Full,
};

struct GitSidebarEntry {
  enum class Section {
    Conflicts,
    Staged,
    Changed,
    Untracked,
    Outgoing,
    HostConflicts,
    HostChanged,
  };

  Section section = Section::Changed;
  std::string path;
  std::string relative_path;
  project::GitFileStatus status = project::GitFileStatus::Clean;
  bool conflicted = false;
  bool staged = false;
  bool is_staged_rename = false;
  std::string provider_id;
  std::string provider_label;
  bool supports_stage = true;
  bool supports_discard = true;
  std::string host_label;
  std::string host_detail;
};

constexpr bool IsHostSection(GitSidebarEntry::Section section) {
  return section == GitSidebarEntry::Section::HostConflicts || section == GitSidebarEntry::Section::HostChanged;
}

struct GitSidebarLine {
  enum class Kind {
    Header,
    Directory,
    Entry,
    Empty,
  };

  Kind kind = Kind::Empty;
  GitSidebarEntry::Section section = GitSidebarEntry::Section::Changed;
  std::string label;
  std::string display_label;
  std::string tree_node_key;
  std::string count;
  std::string detail;
  bool expanded = false;
  int depth = 0;
  int entry_index = -1;
  bool offers_init = false;
  bool reviewed = false;
};

struct GitSidebarLineKey {
  GitSidebarLine::Kind kind = GitSidebarLine::Kind::Empty;
  GitSidebarEntry::Section section = GitSidebarEntry::Section::Changed;
  std::string key;
};

struct ParkedSidebarPlace {
  std::string view_id;
  int scroll_row = 0;
  std::optional<GitSidebarLineKey> git_top_line;
};

struct ProblemsSidebarEntry {
  enum class Kind : std::uint8_t { File, Diagnostic };
  Kind kind = Kind::Diagnostic;
  editor::PublishedDiagnostic diagnostic;
  std::string primary_label;
  std::string detail_label;
  std::size_t count = 0;

  bool operator==(const ProblemsSidebarEntry&) const = default;
};

struct FollowedReviewTab {
  std::filesystem::path path;
  std::string left_ref;
  std::string right_ref;
};

struct GitSidebarState {
  TypeNavigationState type_navigation;
  struct RefreshSnapshotEntry {
    GitSidebarEntry::Section section = GitSidebarEntry::Section::Changed;
    std::string relative_path;
    project::GitFileStatus status = project::GitFileStatus::Clean;
    bool conflicted = false;
    bool staged = false;
    bool is_staged_rename = false;
  };

  struct RefreshSnapshot {
    std::vector<RefreshSnapshotEntry> entries;
    project::SharedGitTreeStatusMap tree_git_statuses;
    bool includes_tree_git_statuses = false;
    bool repo_available = false;
    std::string branch_label;
    std::string base_ref;
    std::string base_label;
    std::string upstream_label;
    int ahead = 0;
    int behind = 0;
    std::size_t worktree_count = 0;
    bool snapshot_stale = false;
    std::string refresh_error;
    std::uint64_t generation = 0;
  };

  std::vector<GitSidebarEntry> entries;
  std::size_t conflict_count = 0;
  std::uint64_t host_generation = 0;
  std::string branch_label;
  std::string upstream_label;
  int ahead = 0;
  int behind = 0;
  std::size_t worktree_count = 0;
  std::string base_ref;
  std::string base_label;
  OutgoingBaseChoice outgoing_base_choice;
  bool repo_available = false;
  bool refreshing = false;
  bool snapshot_stale = false;
  std::string refresh_error;
  bool tree_git_badges_materialized = false;
  bool supports_mutations = true;
  std::string error;
  std::size_t selected_index = 0;
  FollowedReviewTab followed_review_tab;
  std::optional<compare::BranchReviewTargetIdentity> review_marks_target;
  std::uint64_t snapshot_generation = 0;
  std::uint64_t repository_marker_generation = 0;
  std::unordered_set<std::string> collapsed_directory_keys;
  CommitWorkflowState commit_workflow;
};

struct ProblemsSidebarState {
  std::vector<ProblemsSidebarEntry> entries;
  std::size_t selected_index = 0;
  std::uint64_t revision = 0;
  std::uint64_t wrap_inputs = 0;
  std::shared_ptr<const ScrollableListWrap> wrap;
};

struct TestsSidebarEntry {
  std::string id;
  std::string label;
  std::filesystem::path file;
  int line = 0;
  std::string parent_id;
  std::string status;
  std::string detail_label;
};

struct TestsSidebarState {
  std::vector<TestsSidebarEntry> entries;
  std::size_t selected_index = 0;
  bool running = false;
  std::string provider_id;
  std::string error;
};

struct PluginSidebarState {
  std::vector<plugin::PluginHost::SidebarItem> items;
  std::string error;
  std::size_t selected_index = 0;
  std::string placeholder;
  std::size_t followed_caret_line = 0;
  std::filesystem::path outline_file;
  util::FileSignature outline_file_on_disk;
  std::string followed_note;
  std::string followed_filter;
  std::uint64_t wrap_inputs = 0;
  std::shared_ptr<const ScrollableListWrap> wrap;
};

struct NotesSectionsState {
  bool project_collapsed = false;
  bool general_collapsed = false;
};

constexpr std::uint8_t NotesCollapsedSectionBits(const NotesSectionsState& sections) {
  return static_cast<std::uint8_t>((sections.project_collapsed ? 1u : 0u) | (sections.general_collapsed ? 2u : 0u));
}

constexpr NotesSectionsState NotesSectionsFromBits(std::uint8_t bits) {
  return NotesSectionsState{.project_collapsed = (bits & 1u) != 0, .general_collapsed = (bits & 2u) != 0};
}

struct NotesFilterState {
  editor::SingleLineEditor query;
  bool editing = false;
};

inline bool NotesFilterShown(SidebarMode mode, bool has_project) { return mode == SidebarMode::Notes && has_project; }

struct SidebarState;
bool HostViewShown(const SidebarState& sidebar);

struct SidebarState {
  bool visible = true;
  std::string view_id{kDefaultSidebarViewId};
  std::string prev_view_id;
  std::string last_place;
  bool temporary = false;
  float width = kWorkspaceDefaultSidebarWidth;
  int scroll_row = 0;
  std::vector<ParkedSidebarPlace> parked_places;
  bool dock_expanded = false;
  float dock_share = kSidebarDockDefaultShare;
  std::string dock_selected;
  GitSidebarState git;
  ProblemsSidebarState problems;
  TestsSidebarState tests;
  PluginSidebarState plugin;
  NotesSectionsState notes;
  NotesFilterState notes_filter;
  TypeNavigationState tree_type_navigation;
  struct TreeClipboard {
    std::filesystem::path path;
    bool cut = false;
  };
  std::optional<TreeClipboard> tree_clipboard;
};

inline void ForgetParkedPlace(SidebarState& sidebar, std::string_view view_id) {
  std::erase_if(sidebar.parked_places, [view_id](const ParkedSidebarPlace& place) { return place.view_id == view_id; });
}

inline bool SidebarShowsDetail(const SidebarState& sidebar) {
  return sidebar.visible && IsRetiredSidebarViewId(sidebar.view_id);
}

inline bool HostViewShown(const SidebarState& sidebar) {
  return sidebar.visible && sidebar.view_id == "host";
}

}
