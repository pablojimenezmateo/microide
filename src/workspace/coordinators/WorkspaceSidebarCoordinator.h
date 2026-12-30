#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "workspace/WorkspaceLayout.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "workspace/services/NotificationService.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/state/WorkspacePromptState.h"
#include "workspace/git/GitOperationService.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/state/WorkspaceSidebarState.h"
#include "workspace/ProjectSearchLiveHits.h"

namespace microide::workspace {

class CompareMergeService;
class NotesService;

std::optional<std::size_t> OutlineItemContainingLine(const std::vector<plugin::PluginHost::SidebarItem>& items,
                                                     std::size_t line);

class SidebarCoordinator {
 public:
  struct Services {
    CompareMergeService& compare_merge;
    NotesService& notes;
    GitOperationService& git_operations;
  };

  struct Operations {
    std::function<void()> close_tree_context_menu;
    std::function<bool(const std::filesystem::path&, bool, bool)> open_project_tab;
    std::function<void()> stop_project_search;
    std::function<void()> request_frame;
    std::function<void()> note_layout_inputs_changed;
    std::function<void()> request_git_refresh;
    std::function<bool(GitSidebarState::RefreshSnapshot*)> consume_git_refresh_snapshot;
    std::function<void()> refresh_project_search;
    std::function<void(LiveHitsRequest)> search_document;
    std::function<void()> request_file_index_refresh;
    std::function<void(const std::filesystem::path&)> open_file;
    std::function<bool(const std::filesystem::path&, const CaretReveal&)> open_file_at;
    std::function<editor::TextViewport*()> active_editor_viewport;
    std::function<void(const editor::TextViewport&)> query_outline_symbols;
    std::function<void(std::string request_view_id, bool ok,
                       std::vector<plugin::PluginHost::SidebarItem> items,
                       std::string error_message)>
        apply_plugin_sidebar_result;
    std::function<bool(const std::filesystem::path&)> open_git_conflict_merge;
    std::function<bool(const std::filesystem::path&, const std::string&, const std::string&)>
        open_working_tree_comparison;
    std::function<bool(const std::filesystem::path&,
                       const std::string&,
                       const std::string&,
                       const std::string&,
                       const std::string&)>
        open_branch_head_comparison;
    std::function<void(PromptSurfaceState::Action,
                       PromptSurfaceState::Kind,
                       const std::filesystem::path&,
                       std::string,
                       std::string)>
        open_prompt_surface;
    std::function<bool(const std::filesystem::path&, std::string*)> has_dirty_editor_tabs_for_path;
    std::function<void(const std::filesystem::path&)> invalidate_editor_blame_path;
    std::function<void(const std::filesystem::path&)> reload_clean_editor_tabs_for_path;
    std::function<void(const std::filesystem::path&)> close_open_tabs_for_path;
    std::function<std::optional<WorkspaceLayout>()> current_workspace_layout;
    std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)> compute_tree_sidebar_list_layout;
    std::function<std::optional<std::size_t>()> selected_git_sidebar_line_index;
    std::function<const std::vector<GitSidebarLine>&()> build_git_sidebar_lines;
    std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)> compute_git_sidebar_list_layout;
    std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>
        compute_problems_sidebar_list_layout;
    std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)> compute_tests_sidebar_list_layout;
    std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)> compute_plugin_sidebar_list_layout;
    std::function<bool()> refresh_tests_sidebar_state;
    std::function<bool(const std::vector<std::string>&)> run_tests;
    std::function<void(std::string)> set_command_feedback;
    std::function<void(NotificationService::Tone, std::string)> notify;
    std::function<bool(ActionId, const std::vector<std::string>&, ActionSource)> execute_action;
    std::function<bool()> open_commit_workflow;
    std::function<std::vector<plugin::PluginHost::SidebarItem>(SidebarMode mode)> host_view_rows;
    std::function<bool(SidebarMode mode, const plugin::PluginHost::SidebarItem&, KeyboardAfterOpen keyboard)>
        open_host_view_row;
    std::function<bool(SidebarMode mode, const plugin::PluginHost::SidebarItem&)> end_host_view_row;
    std::function<bool(SidebarMode mode, const plugin::PluginHost::SidebarItem&)> toggle_host_view_row;
  };

  SidebarCoordinator(ProjectWorkspaceState& state,
                     PromptState& prompts,
                     MenuSurfaceState& menu_state,
                     std::filesystem::path& project_root,
                     WorkspacePluginRuntime& plugin_runtime,
                     Services services,
                     Operations operations);

  bool ShowMode(SidebarMode mode, bool temporary = false);
  void ShowTree(const std::filesystem::path& root = {});
  void ShowSearch(std::string query = {}, bool temporary = false);
  void ShowProblems();
  void ShowGit();
  void ShowTests();
  void ShowOutline();
  void ShowHostView(SidebarMode mode);
  bool ShowPlugin(std::string_view id, bool temporary = false);
  void Close();
  void Toggle();
  void RestorePrevious();
  void RefreshProjectFiles();
  void RefreshGit();
  bool RefreshProblems();
  void CatchUpSearchResults(const editor::TextViewport& viewport);
  bool RefreshTests();
  bool RefreshPlugin();
  bool RefreshOutline();
  void FollowOutlineCaret();
  void FollowActiveNote();
  void FollowActiveReviewFile();
  void RefreshHostView(std::string_view select_row = {});
  void RefreshHostSections();
  bool ShowGitSection(GitSidebarEntry::Section section);
  void ApplyOutlineResult(const std::filesystem::path& request_path, const std::string& error,
                          const std::vector<plugin::PluginHost::DocumentSymbolNode>& symbols);
  void ApplyPluginSidebarResult(const std::string& request_view_id, bool ok,
                                std::vector<plugin::PluginHost::SidebarItem> items,
                                std::string error_message);
  void RevealSelectedTreeLine();
  void ActivateTreeSelection(KeyboardAfterOpen keyboard);
  void RevealSelectedGitLine();
  void RevealSelectedProblemsLine();
  void RevealSelectedTestsLine();
  void RevealSelectedPluginLine();
  void MoveGitSelection(int delta);
  bool TypeNavigateGit(char typed, std::uint64_t now_ns);
  void MoveProblemsSelection(int delta);
  void MoveTestsSelection(int delta);
  void MovePluginSelection(int delta);
  bool OpenProblemItem();
  bool OpenTestItem();
  bool RunTestItem();
  bool OpenPluginItem(KeyboardAfterOpen keyboard);
  [[nodiscard]] bool SidebarFloats() const;
  [[nodiscard]] FocusTarget FocusAfterOpening(KeyboardAfterOpen keyboard) const;
  bool TogglePluginItem();
  void RunPluginItemAction(plugin::PluginHost::SidebarAction action, const plugin::PluginHost::SidebarItem& item,
                           std::function<void()> done);
  bool EndPluginItem();
  bool StageAllGitEntries();
  void OpenDiscardAllGitPrompt();
  bool DiscardAllGitEntries();
  bool StageGitEntry(std::size_t entry_index);
  bool UnstageGitEntry(std::size_t entry_index);
  bool DiscardGitEntry(std::size_t entry_index,
                       const std::optional<std::filesystem::path>& expected_path = {});
  void OpenDiscardGitEntryPrompt(std::size_t entry_index);
  bool DispatchGitSidebarAction(GitSidebarActionId action, std::size_t entry_index);
  void ReconcileOpenTabsAfterPathDiscard(const std::filesystem::path& path);

 private:
  std::vector<std::size_t> VisibleGitEntries() const;
  void ApplyTreeGitStatuses(project::SharedGitTreeStatusMap statuses);
  struct GitSelectionKey {
    std::string path;
    GitSidebarEntry::Section section = GitSidebarEntry::Section::Changed;
  };
  struct GitSelectionHandoff {
    GitSelectionKey leaving;
    GitSelectionKey successor;
  };
  GitSelectionKey CurrentGitSelection() const;
  bool SelectGitEntry(const GitSelectionKey& key);
  void HandSelectionOnFromGitEntry(std::size_t entry_index);
  void SelectFirstListedGitEntry();
  bool SelectHandedOnGitEntry(const GitSelectionKey& previous);
  void ApplyGitSnapshotKeepingSelection(GitSidebarState::RefreshSnapshot snapshot,
                                        const GitSelectionKey& previous);
  const GitSidebarEntry* GitEntry(std::size_t entry_index) const;
  void ReportDisabledGitAction(GitSidebarActionId action, std::size_t entry_index) const;
  static std::string_view GitEntryLabel(const GitSidebarEntry& entry);
  static std::string GitOperationFailure(std::string_view verb, const GitSidebarEntry& entry);
  using FinishChange = void (SidebarCoordinator::*)(const std::vector<std::filesystem::path>& paths);
  GitOperationService::EntryChange ChangeInFront(std::string failure, std::function<void()> changed);
  GitOperationService::EntryChange EntryChangeInFront(std::string_view verb, const GitSidebarEntry& entry,
                                                      FinishChange finish);
  void HandSelectionOnFrom(const std::filesystem::path& path, GitSidebarEntry::Section section);
  void FinishDiscard(const std::vector<std::filesystem::path>& paths);
  void FinishIndexChange(const std::vector<std::filesystem::path>& paths);
  void ReportMessage(NotificationService::Tone tone, std::string message) const;
  SidebarMode ActiveSidebarMode() const;
  void RecomputePluginSidebarPlaceholder();
  void ReplaceItemsKeepingTheSelectedRow(std::vector<plugin::PluginHost::SidebarItem> items);
  void DropItemsOfAnotherView();
  void ScrollGitSectionToTop(GitSidebarEntry::Section section);
  struct GitListPlace {
    bool current_view = false;
    bool at_top = false;
    std::optional<int> selected_row;
    std::optional<GitSidebarLineKey> top_line;
  };
  GitListPlace CurrentGitListPlace();
  void RestoreGitListPlace(const GitListPlace& place, bool selection_kept);
  void KeepSelectedGitLineOnScreen(int row);
  void KeepGitLineAtTop(const GitSidebarLineKey& top_line);
  void ParkShownPlace();
  bool ResumeParkedPlace();
  std::optional<ScrollableListLayout> SidebarListLayout(
      std::size_t count, const std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>& compute_layout);
  bool ListShown(SidebarMode mode) const;
  void RevealListSelection(
      std::size_t count, std::size_t selected_index,
      const std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>& compute_layout);
  void MoveSimpleListSelection(
      std::size_t count, std::size_t* selected_index,
      const std::function<ScrollableListLayout(const SDL_FRect&, std::size_t)>& compute_layout,
      int delta);
  bool OpenEditorFileFromSidebar(const std::filesystem::path& path, const std::optional<CaretReveal>& reveal);

  ProjectWorkspaceState& state_;
  PromptState& prompts_;
  MenuSurfaceState& menu_state_;
  std::filesystem::path& project_root_;
  WorkspacePluginRuntime& plugin_runtime_;
  Services services_;
  Operations operations_;
  std::optional<GitSelectionHandoff> git_selection_handoff_;
};

}
