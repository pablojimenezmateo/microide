#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

#include "project/CommitWorkflowTypes.h"
#include "util/InvokeIfSet.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/ListSelection.h"
#include "workspace/services/LayoutModeService.h"
#include "workspace/services/SidebarService.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"

namespace microide::workspace {

namespace {

bool IsReturn(SDL_Keycode key) { return key == SDLK_RETURN || key == SDLK_KP_ENTER; }

bool OpensRow(SDL_Keycode key) { return IsReturn(key) || key == SDLK_RIGHT; }

template <typename Move>
bool MoveSelectionByKey(SDL_Keycode key, std::size_t row_count, Move move) {
  const auto delta = ListNavigationKeyDelta(key, row_count);
  if (delta.has_value()) {
    move(*delta);
  }
  return delta.has_value();
}

std::string_view WithoutLeadingSpaces(std::string_view text) {
  return text.substr(std::min(text.find_first_not_of(' '), text.size()));
}

ProjectSearchEditField FieldBeside(const ProjectSearchState& search, bool backwards) {
  static constexpr std::array kFields{ProjectSearchEditField::Query, ProjectSearchEditField::Replace,
                                      ProjectSearchEditField::Include, ProjectSearchEditField::Exclude};
  const std::size_t shown = search.scope_expanded ? kFields.size() : 2;
  const auto shown_end = kFields.begin() + static_cast<std::ptrdiff_t>(shown);
  const auto current = std::find(kFields.begin(), shown_end, search.edit_field);
  const std::size_t at = current == shown_end ? 0 : static_cast<std::size_t>(current - kFields.begin());
  return kFields[(at + (backwards ? shown - 1 : 1)) % shown];
}

class SidebarKeys {
 public:
  using KeyHandler = std::function<bool(const SDL_KeyboardEvent&, SDL_Keymod)>;

  SidebarKeys(ProjectWorkspaceState& state, const KeyInputCoordinator::Services& services,
              const KeyInputCoordinator::Operations& operations, KeyHandler commit_body_key)
      : state_(state), services_(services), operations_(operations), commit_body_key_(std::move(commit_body_key)) {}

  bool Handle(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);

 private:
  bool LeaveSidebar();
  std::optional<char> TypedToFind(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) const;
  bool OpenFirstListedNote();
  bool SetNotesFilterEditing(bool editing);
  bool NotesFilterKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  bool ToggleProjectSearchOption(SDL_Keycode key);
  bool ProjectSearchFieldKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  void OpenSelectedSearchResult();
  bool ProjectSearchKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  void FocusOtherCommitField(bool backwards);
  bool CommitWorkflowKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  bool GitListKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  bool ProblemsKey(const SDL_KeyboardEvent& event);
  bool TestsKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);
  bool ItemListKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers, SidebarMode mode);
  bool RunSidebarAction(ActionId id);
  static std::optional<ActionId> TreeActionOfKey(SDL_Keycode key, SDL_Keymod modifiers);
  void FindTypedTreeRow(char typed, std::uint64_t timestamp);
  bool TreeKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers);

  ProjectWorkspaceState& state_;
  const KeyInputCoordinator::Services& services_;
  const KeyInputCoordinator::Operations& operations_;
  KeyHandler commit_body_key_;
};

bool SidebarKeys::Handle(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  const SidebarMode mode = operations_.active_sidebar_mode();
  const bool editing_search = mode == SidebarMode::Search && state_.overlay.workflow.project_search.editing;
  const bool editing_commit = mode == SidebarMode::Git && state_.sidebar.git.commit_workflow.open;
  const bool editing_notes_filter = mode == SidebarMode::Notes && state_.sidebar.notes_filter.editing;
  const bool field_active = editing_search || editing_commit || editing_notes_filter;
  const bool context_menu_key = event.key == SDLK_APPLICATION || event.key == SDLK_MENU ||
                                (event.key == SDLK_F10 && NormalizedKeyModifiers(modifiers) == SDL_KMOD_SHIFT);
  if (context_menu_key && !field_active && operations_.open_sidebar_selection_context_menu) {
    return operations_.open_sidebar_selection_context_menu();
  }
  if (editing_notes_filter) {
    return NotesFilterKey(event, modifiers);
  }
  if (event.key == SDLK_ESCAPE && !field_active) {
    return LeaveSidebar();
  }
  if (mode == SidebarMode::Search) {
    return ProjectSearchKey(event, modifiers);
  }
  if (editing_commit) {
    return CommitWorkflowKey(event, modifiers);
  }
  if (mode == SidebarMode::Git) {
    return GitListKey(event, modifiers);
  }
  if (mode == SidebarMode::Problems) {
    return ProblemsKey(event);
  }
  if (mode == SidebarMode::Tests) {
    return TestsKey(event, modifiers);
  }
  if (UsesPluginItemSurface(mode)) {
    return ItemListKey(event, modifiers, mode);
  }
  return TreeKey(event, modifiers);
}

bool SidebarKeys::LeaveSidebar() {
  if (state_.sidebar.temporary) {
    services_.sidebar.Close();
    return true;
  }
  if (services_.layout_mode.CurrentMode() != LayoutMode::Compact) {
    return false;
  }
  state_.surface.focus = FocusAfterSidePaneCloses(state_);
  return true;
}

std::optional<char> SidebarKeys::TypedToFind(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) const {
  if ((modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
    return std::nullopt;
  }
  const char typed = operations_.keycode_to_ascii(event.key, modifiers);
  return typed > ' ' && typed < 127 ? std::optional(typed) : std::nullopt;
}

bool SidebarKeys::OpenFirstListedNote() {
  PluginSidebarState& list = state_.sidebar.plugin;
  const auto note = std::ranges::find_if(list.items, [](const plugin::PluginHost::SidebarItem& row) {
    return !row.collapsible && !row.empty_state && !row.path.empty();
  });
  if (note == list.items.end()) {
    return true;
  }
  list.selected_index = static_cast<std::size_t>(note - list.items.begin());
  state_.sidebar.notes_filter.editing = false;
  operations_.open_selected_plugin_sidebar_item();
  operations_.request_frame();
  return true;
}

bool SidebarKeys::SetNotesFilterEditing(bool editing) {
  state_.sidebar.notes_filter.editing = editing;
  operations_.request_frame();
  return true;
}

bool SidebarKeys::NotesFilterKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if (event.key == SDLK_ESCAPE) {
    return services_.text_input.ClearActiveSingleLineText() || SetNotesFilterEditing(false);
  }
  if (IsReturn(event.key) && !state_.sidebar.notes_filter.query.text().empty()) {
    return OpenFirstListedNote();
  }
  if (IsReturn(event.key) || event.key == SDLK_DOWN) {
    return SetNotesFilterEditing(false);
  }
  return services_.text_input.HandleSingleLineKeyDown(event, modifiers);
}

bool SidebarKeys::ToggleProjectSearchOption(SDL_Keycode key) {
  const std::function<void()>* toggle = key == SDLK_R   ? &operations_.toggle_project_search_pattern_mode
                                        : key == SDLK_C ? &operations_.cycle_project_search_case_mode
                                        : key == SDLK_H ? &operations_.toggle_project_search_hidden_files
                                                        : nullptr;
  if (toggle == nullptr || *toggle == nullptr) {
    return false;
  }
  (*toggle)();
  return true;
}

bool SidebarKeys::ProjectSearchFieldKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  const auto& search = state_.overlay.workflow.project_search;
  if (event.key == SDLK_ESCAPE) {
    operations_.cancel_project_search_edit();
    return true;
  }
  if (IsReturn(event.key)) {
    const bool replaces_all = search.edit_field == ProjectSearchEditField::Replace &&
                              (modifiers & SDL_KMOD_CTRL) != 0 && (modifiers & SDL_KMOD_ALT) != 0;
    if (replaces_all) {
      operations_.replace_all_project_search_matches();
    } else {
      operations_.commit_project_search_edit();
    }
    return true;
  }
  if (event.key == SDLK_TAB) {
    const ProjectSearchEditField next = FieldBeside(search, (modifiers & SDL_KMOD_SHIFT) != 0);
    operations_.commit_project_search_edit();
    operations_.begin_project_search_edit(next);
    return true;
  }
  return services_.text_input.HandleSingleLineKeyDown(event, modifiers);
}

void SidebarKeys::OpenSelectedSearchResult() {
  const auto& search = state_.overlay.workflow.project_search;
  if (search.selected_index >= search.results.size()) {
    return;
  }
  const auto& result = search.results[search.selected_index];
  operations_.open_file(state_.root / result.relative_path);
  if (editor::TextViewport* viewport = operations_.active_editor_viewport(); viewport != nullptr) {
    viewport->JumpCursorTo(result.line, result.column);
  }
  if (state_.sidebar.temporary) {
    services_.sidebar.RestorePrevious();
  }
  state_.surface.focus = FocusTarget::Editor;
  operations_.seed_buffer_search_from_project_search();
}

bool SidebarKeys::ProjectSearchKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  auto& search = state_.overlay.workflow.project_search;
  if ((modifiers & SDL_KMOD_ALT) != 0 && ToggleProjectSearchOption(event.key)) {
    return true;
  }
  if (search.editing) {
    return ProjectSearchFieldKey(event, modifiers);
  }
  if (MoveSelectionByKey(event.key, search.results.size(), [this](int delta) { operations_.move_project_search_selection(delta); })) {
    return true;
  }
  if (OpensRow(event.key)) {
    OpenSelectedSearchResult();
    return true;
  }
  const std::optional<char> typed = TypedToFind(event, modifiers);
  if (!typed.has_value()) {
    return false;
  }
  const auto index =
      TypeNavigate(search.type_navigation, *typed, event.timestamp, search.selected_index, search.results.size(),
                   [&search](std::size_t i) { return WithoutLeadingSpaces(search.results[i].preview); });
  if (index.has_value()) {
    operations_.move_project_search_selection(static_cast<int>(*index) - static_cast<int>(search.selected_index));
  }
  return true;
}

void SidebarKeys::FocusOtherCommitField(bool backwards) {
  if (operations_.set_commit_workflow_focus_field == nullptr) {
    return;
  }
  const bool to_body =
      !backwards && state_.sidebar.git.commit_workflow.focus_field == CommitWorkflowFocusField::Subject;
  operations_.set_commit_workflow_focus_field(to_body ? CommitWorkflowFocusField::Body
                                                      : CommitWorkflowFocusField::Subject);
}

bool SidebarKeys::CommitWorkflowKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if (IsReturn(event.key) && (modifiers & SDL_KMOD_CTRL) != 0 &&
      operations_.request_commit_workflow_commit != nullptr) {
    return operations_.request_commit_workflow_commit();
  }
  if (event.key == SDLK_ESCAPE) {
    util::InvokeIfSet(operations_.close_commit_workflow);
    return true;
  }
  if (event.key == SDLK_TAB) {
    FocusOtherCommitField((modifiers & SDL_KMOD_SHIFT) != 0);
    return true;
  }
  return state_.sidebar.git.commit_workflow.focus_field == CommitWorkflowFocusField::Body
             ? commit_body_key_(event, modifiers)
             : services_.text_input.HandleSingleLineKeyDown(event, modifiers);
}

bool SidebarKeys::GitListKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if (MoveSelectionByKey(event.key, state_.sidebar.git.entries.size(),
                         [this](int delta) { services_.sidebar.MoveGitSelection(delta); })) {
    return true;
  }
  if (IsReturn(event.key)) {
    return operations_.dispatch_git_sidebar_action(GitSidebarActionId::DefaultView,
                                                   state_.sidebar.git.selected_index);
  }
  const std::optional<char> typed = TypedToFind(event, modifiers);
  if (typed.has_value()) {
    (void)services_.sidebar.TypeNavigateGit(*typed, event.timestamp);
  }
  return typed.has_value();
}

bool SidebarKeys::ProblemsKey(const SDL_KeyboardEvent& event) {
  if (MoveSelectionByKey(event.key, state_.sidebar.problems.entries.size(),
                         [this](int delta) { services_.sidebar.MoveProblemsSelection(delta); })) {
    return true;
  }
  if (OpensRow(event.key)) {
    return services_.sidebar.OpenProblemItem();
  }
  return event.key == SDLK_R && operations_.refresh_problems_sidebar();
}

bool SidebarKeys::TestsKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if (MoveSelectionByKey(event.key, state_.sidebar.tests.entries.size(),
                         [this](int delta) { services_.sidebar.MoveTestsSelection(delta); })) {
    return true;
  }
  if (OpensRow(event.key)) {
    return services_.sidebar.OpenTestItem();
  }
  if (event.key != SDLK_R) {
    return false;
  }
  return operations_.keycode_to_ascii(event.key, modifiers) == 'r' ? services_.sidebar.RunTestItem()
                                                                   : services_.sidebar.RefreshTests();
}

bool SidebarKeys::ItemListKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers,
                                                SidebarMode mode) {
  const PluginSidebarState& list = state_.sidebar.plugin;
  if (event.key == SDLK_UP && NormalizedKeyModifiers(modifiers) == SDL_KMOD_NONE && list.selected_index == 0 &&
      NotesFilterShown(mode, !state_.root.empty())) {
    return SetNotesFilterEditing(true);
  }
  if (MoveSelectionByKey(event.key, list.items.size(),
                         [this](int delta) { services_.sidebar.MovePluginSelection(delta); })) {
    return true;
  }
  const bool collapsible = list.selected_index < list.items.size() && list.items[list.selected_index].collapsible;
  const bool collapsed = collapsible && list.items[list.selected_index].collapsed;
  switch (event.key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
      return operations_.open_selected_plugin_sidebar_item();
    case SDLK_RIGHT:
      return collapsed ? operations_.toggle_plugin_sidebar_item() : operations_.open_selected_plugin_sidebar_item();
    case SDLK_LEFT:
      return collapsible && !collapsed && operations_.toggle_plugin_sidebar_item();
    case SDLK_SPACE:
      return collapsible && operations_.toggle_plugin_sidebar_item();
    case SDLK_R:
      return services_.sidebar.RefreshPlugin();
    case SDLK_F2:
      return mode == SidebarMode::Notes && RunSidebarAction(ActionId::RenameNote);
    case SDLK_DELETE:
      return mode == SidebarMode::Notes ? RunSidebarAction(ActionId::DeleteNote) : services_.sidebar.EndPluginItem();
    default:
      return false;
  }
}

bool SidebarKeys::RunSidebarAction(ActionId id) {
  return operations_.execute_action(id, {}, ActionSource::Shortcut);
}

std::optional<ActionId> SidebarKeys::TreeActionOfKey(SDL_Keycode key, SDL_Keymod modifiers) {
  if (NormalizedKeyModifiers(modifiers) == SDL_KMOD_CTRL) {
    switch (key) {
      case SDLK_X:
        return ActionId::TreeCut;
      case SDLK_C:
        return ActionId::TreeCopy;
      case SDLK_V:
        return ActionId::TreePaste;
      default:
        break;
    }
  }
  return key == SDLK_F2       ? std::optional(ActionId::RenamePath)
         : key == SDLK_DELETE ? std::optional(ActionId::DeletePath)
                              : std::nullopt;
}

void SidebarKeys::FindTypedTreeRow(char typed, std::uint64_t timestamp) {
  const auto& entries = state_.directory_tree.entries();
  const auto index = TypeNavigate(state_.sidebar.tree_type_navigation, typed, timestamp,
                                  state_.directory_tree.selected_index(), entries.size(),
                                  [&entries](std::size_t i) { return std::string_view(entries[i].label); });
  if (index.has_value()) {
    state_.directory_tree.SetSelectedIndex(*index);
    services_.sidebar.RevealSelectedTreeLine();
  }
}

bool SidebarKeys::TreeKey(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  project::DirectoryTree& tree = state_.directory_tree;
  if (MoveSelectionByKey(event.key, tree.entries().size(), [&tree](int delta) { tree.MoveSelection(delta); })) {
    services_.sidebar.RevealSelectedTreeLine();
    return true;
  }
  if (const std::optional<ActionId> action = TreeActionOfKey(event.key, modifiers)) {
    (void)RunSidebarAction(*action);
    return true;
  }
  if (IsReturn(event.key)) {
    services_.sidebar.ActivateTreeSelection(KeyboardAfterOpen::MovesToTheEditor);
    return true;
  }
  if (event.key == SDLK_LEFT || event.key == SDLK_RIGHT) {
    if (event.key == SDLK_LEFT) {
      tree.CollapseSelection();
    } else {
      tree.ExpandSelection();
    }
    services_.sidebar.RevealSelectedTreeLine();
    return true;
  }
  const std::optional<char> typed = TypedToFind(event, modifiers);
  if (typed.has_value()) {
    FindTypedTreeRow(*typed, event.timestamp);
  }
  return typed.has_value();
}

}

bool KeyInputCoordinator::HandleSidebarKeyDown(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  return SidebarKeys(state_, services_, operations_, [this](const SDL_KeyboardEvent& key, SDL_Keymod held) {
           return HandleCommitBodyKeyDown(key, held);
         }).Handle(event, modifiers);
}

}
