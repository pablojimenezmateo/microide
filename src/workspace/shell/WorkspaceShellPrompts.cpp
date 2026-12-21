#include <memory>

#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/AboutInfo.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"

#include "editor/BreakpointStore.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/coordinators/WorkspaceDirtyPromptCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/render/TextInputVisual.h"
#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/actions/WorkspaceActionRequests.h"

namespace microide::workspace {

PromptSurfaceService& WorkspaceShell::MakePromptSurfaceService() {
  if (glue_->prompt_surface_service != nullptr) {
    return *glue_->prompt_surface_service;
  }
  glue_->prompt_surface_service = std::make_unique<PromptSurfaceService>(
      context_.current_project_state,
      context_.prompts,
      PromptSurfaceService::Operations{
          .request_frame = [this]() { RequestPreparedFrame(); },
      });
  return *glue_->prompt_surface_service;
}

void WorkspaceShell::ShowDirtyPromptForProject(std::size_t index) {
  if (index >= context_.project_catalog.entries.size()) {
    return;
  }

  const std::size_t dirty_count = DirtyEditorGroupTabsForProject(index).size();
  if (dirty_count == 0) {
    CloseProject(index);
    return;
  }

  const std::vector<std::size_t> dirty_tabs = DirtyEditorTabIndicesForProject(index);
  MakePromptSurfaceService().ShowDirtyPromptForProject(index, dirty_tabs, dirty_count);
}

void WorkspaceShell::ShowDirtyPromptForQuit() {
  std::size_t dirty_count = DirtyEditorGroupTabs().size();
  for (std::size_t i = 0; i < context_.project_catalog.entries.size(); ++i) {
    if (HasActiveProjectCatalogEntry() && i == context_.project_catalog.active_index) {
      continue;
    }
    dirty_count += DirtyEditorGroupTabsForProject(i).size();
  }

  MakePromptSurfaceService().ShowDirtyPromptForQuit(context_.current_project_state.focused_group().active_tab_index,
                                                    context_.project_catalog.active_index,
                                                    DirtyEditorTabIndices(),
                                                    dirty_count);
}

void WorkspaceShell::DismissDirtyPrompt(bool restore_focus) {
  MakePromptSurfaceService().DismissDirtyPrompt(restore_focus);
}

void WorkspaceShell::ConfirmDirtyPrompt() {
  EditorTabService& editor_tabs = MakeEditorTabService();
  PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
  MakeDirtyPromptCoordinator(editor_tabs, prompt_surfaces).Confirm();
}

std::array<std::string_view, 3> WorkspaceShell::DirtyPromptActionLabels() const {
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::Quit ||
      context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseTabs ||
      context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseProject ||
      context_.prompts.dirty.kind == DirtyPromptState::Kind::RenamePath ||
      context_.prompts.dirty.kind == DirtyPromptState::Kind::DeletePath) {
    return {
        context_.prompts.dirty.dirty_count > 1 ? "Save all" : "Save",
        context_.prompts.dirty.dirty_count > 1 ? "Discard all" : "Discard",
        "Cancel",
    };
  }

  return {"Save", "Discard", "Cancel"};
}

std::string_view WorkspaceShell::DirtyPromptTitle() const {
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::Quit) {
    return "Unsaved changes before quit";
  }
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseTabs) {
    return "Unsaved changes before closing tabs";
  }
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseProject) {
    return "Unsaved changes before closing project";
  }
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::RenamePath) {
    return "Unsaved changes before rename";
  }
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::DeletePath) {
    return "Unsaved changes before delete";
  }
  return "Unsaved changes";
}

std::string WorkspaceShell::DirtyPromptMessage() const {
  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::Quit) {
    const std::size_t dirty_count = context_.prompts.dirty.dirty_count;
    return dirty_count == 1 ? "Save the dirty tab before quitting microide?"
                            : "Save the " + std::to_string(dirty_count) +
                                  " dirty tabs before quitting microide?";
  }

  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseProject) {
    const std::string label = context_.ProjectCatalogId(context_.prompts.dirty.project_index).Label();
    return context_.prompts.dirty.dirty_count == 1
               ? "Save the dirty tab before closing " + label + "?"
               : "Save the " + std::to_string(context_.prompts.dirty.dirty_count) +
                     " dirty tabs before closing " + label + "?";
  }

  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::CloseTabs) {
    return context_.prompts.dirty.dirty_count == 1
               ? "Save the dirty tab before closing the selected tabs?"
               : "Save the " + std::to_string(context_.prompts.dirty.dirty_count) +
                     " dirty tabs before closing the selected tabs?";
  }

  if (context_.prompts.dirty.kind == DirtyPromptState::Kind::RenamePath ||
      context_.prompts.dirty.kind == DirtyPromptState::Kind::DeletePath) {
    const std::filesystem::path path =
        context_.prompts.dirty.path.empty() ? context_.prompts.surface.path : context_.prompts.dirty.path;
    const std::string label =
        path == context_.current_project_state.root ? ProjectLabel() : RelativePathLabel(context_.current_project_state.root, path);
    const std::string action =
        context_.prompts.dirty.kind == DirtyPromptState::Kind::RenamePath ? "renaming " : "deleting ";
    return context_.prompts.dirty.dirty_count == 1
               ? "Save the affected dirty editor before " + action + label + "?"
               : "Save the " + std::to_string(context_.prompts.dirty.dirty_count) +
                     " affected dirty editors before " + action + label + "?";
  }

  std::string label = "this tab";
  const std::uint64_t tab_id = context_.prompts.dirty.tab_id;
  if (tab_id != 0) {
    for (const EditorGroup& group : context_.current_project_state.editor_groups) {
      for (const auto& tab : group.open_tabs) {
        if (tab.stable_id == tab_id) {
          label = tab.title;
        }
      }
    }
  } else if (const auto& close_tabs = context_.current_project_state.focused_group().open_tabs;
             context_.prompts.dirty.tab_index < close_tabs.size()) {
    label = close_tabs[context_.prompts.dirty.tab_index].title;
  }
  return "Save changes to " + label + " before closing it?";
}

void WorkspaceShell::OpenPromptSurface(PromptSurfaceState::Action action,
                                       PromptSurfaceState::Kind kind,
                                       const std::filesystem::path& path,
                                       std::string input) {
  MakePromptSurfaceService().OpenPromptSurface(action, kind, path, std::move(input));
  if (action == PromptSurfaceState::Action::RemoteFolder) {
    context_.prompts.surface.completions = MakeRemoteHostService().KnownHosts();
  }
}

void WorkspaceShell::DismissPromptSurface(bool restore_focus) {
  MakePromptSurfaceService().DismissPromptSurface(restore_focus);
}

namespace {

std::string_view PromptCommandTitle(std::string_view command_line) {
  const ActionSpec* spec = FindWorkspaceActionByCommand(command_line.substr(0, command_line.find(' ')));
  if (spec == nullptr || spec->label.empty()) {
    return "Run Command";
  }
  std::string_view label = spec->label;
  if (label.ends_with("…")) {
    label.remove_suffix(std::string_view("…").size());
  }
  if (label.starts_with("Remote: ")) {
    label.remove_prefix(std::string_view("Remote: ").size());
  }
  return label;
}

}

std::string_view WorkspaceShell::PromptSurfaceTitle() const {
  switch (context_.prompts.surface.action) {
    case PromptSurfaceState::Action::SaveAs:
      return "Save As";
    case PromptSurfaceState::Action::CreateFile:
      return "New File";
    case PromptSurfaceState::Action::CreateDirectory:
      return "New Folder";
    case PromptSurfaceState::Action::RenamePath:
      return "Rename";
    case PromptSurfaceState::Action::DeletePath:
      return "Delete";
    case PromptSurfaceState::Action::DiscardGitChanges:
      return "Discard All Changes";
    case PromptSurfaceState::Action::DiscardGitEntry:
      return "Discard Git Changes";
    case PromptSurfaceState::Action::DiscardPatchPreview:
      return "Discard Patch";
    case PromptSurfaceState::Action::SetGitOutgoingBaseRef:
      return "Outgoing Base Ref";
    case PromptSurfaceState::Action::OpenExternalUrl:
      return "Open External Link";
    case PromptSurfaceState::Action::ConfirmCommitAmend:
      return "Amend Commit";
    case PromptSurfaceState::Action::ConfirmCommitNoVerify:
      return "Commit Without Hooks";
    case PromptSurfaceState::Action::ConfirmCommitWarnings:
      return "Commit With Warnings";
    case PromptSurfaceState::Action::SetBreakpointCondition:
      return "Breakpoint Condition";
    case PromptSurfaceState::Action::SetBreakpointHitCondition:
      return "Breakpoint Hit Count";
    case PromptSurfaceState::Action::SetBreakpointLogMessage:
      return "Breakpoint Log Message";
    case PromptSurfaceState::Action::AddWatchExpression:
      return "Add Watch";
    case PromptSurfaceState::Action::EditWatchExpression:
      return "Edit Watch";
    case PromptSurfaceState::Action::EvaluateReplInput:
      return "Debug Console";
    case PromptSurfaceState::Action::RemoteFolder:
      return "Open Folder on Host";
    case PromptSurfaceState::Action::RenameSymbol:
      return "Rename Symbol";
    case PromptSurfaceState::Action::ConfirmRenameSave:
      return "Rename Across Files";
    case PromptSurfaceState::Action::ConfirmProjectReplaceAll:
      return "Replace All";
    case PromptSurfaceState::Action::CommandArguments:
    case PromptSurfaceState::Action::ConfirmCommand:
      return PromptCommandTitle(context_.prompts.surface.command_name);
    case PromptSurfaceState::Action::ConfirmStopServer:
      return context_.prompts.surface.server_stop_title;
    case PromptSurfaceState::Action::ReviewComment:
      return context_.prompts.surface.review_title.empty() ? std::string_view("Review Comment")
                                                           : std::string_view(context_.prompts.surface.review_title);
    case PromptSurfaceState::Action::About:
      return "About microide";
    case PromptSurfaceState::Action::NewNote:
      return "New Note";
    case PromptSurfaceState::Action::RenameNote:
      return "Rename Note";
    case PromptSurfaceState::Action::NoteReminder:
      return "Remind Me";
  }
  return "Prompt";
}

std::string WorkspaceShell::PromptSurfaceMessage() const {
  const std::string label =
      context_.prompts.surface.path == context_.current_project_state.root
          ? ProjectLabel()
          : RelativePathLabel(context_.current_project_state.root, context_.prompts.surface.path);
  switch (context_.prompts.surface.action) {
    case PromptSurfaceState::Action::SaveAs:
      return "Path to save as, relative to " + ProjectLabel() + " or absolute.";
    case PromptSurfaceState::Action::CreateFile:
      return "Create inside " + (label.empty() ? ProjectLabel() : label) + ".";
    case PromptSurfaceState::Action::CreateDirectory:
      return "Create inside " + (label.empty() ? ProjectLabel() : label) + ".";
    case PromptSurfaceState::Action::RenamePath:
      return "Enter a new path for " + label + ".";
    case PromptSurfaceState::Action::DeletePath:
      return "Move " + label + " to trash?";
    case PromptSurfaceState::Action::DiscardGitChanges:
      return "Discard all tracked, untracked, and conflicted changes in " + ProjectLabel() + "?";
    case PromptSurfaceState::Action::DiscardGitEntry:
      return context_.prompts.surface.detail.empty()
                 ? "Discard changes for the selected Git sidebar row?"
                 : context_.prompts.surface.detail;
    case PromptSurfaceState::Action::DiscardPatchPreview:
      return context_.prompts.surface.detail.empty()
                 ? "Discard the selected changes from the working tree?"
                 : context_.prompts.surface.detail;
    case PromptSurfaceState::Action::SetGitOutgoingBaseRef:
      return "Compare outgoing files against this ref.";
    case PromptSurfaceState::Action::OpenExternalUrl:
      return "Open " + context_.prompts.surface.detail + " in your browser?";
    case PromptSurfaceState::Action::ConfirmCommitAmend:
    case PromptSurfaceState::Action::ConfirmCommitNoVerify:
    case PromptSurfaceState::Action::ConfirmCommitWarnings:
      return context_.prompts.surface.detail;
    case PromptSurfaceState::Action::SetBreakpointCondition:
      return "Stop only when this expression is true (empty clears).";
    case PromptSurfaceState::Action::SetBreakpointHitCondition:
      return "Stop after this many hits, e.g. 5 or >10 (empty clears).";
    case PromptSurfaceState::Action::SetBreakpointLogMessage:
      return "Log this message instead of stopping; {expr} interpolates (empty clears).";
    case PromptSurfaceState::Action::AddWatchExpression:
      return "Evaluate this expression on every stop.";
    case PromptSurfaceState::Action::EditWatchExpression:
      return "Edit this watch expression (empty removes it).";
    case PromptSurfaceState::Action::EvaluateReplInput:
      return "Evaluate in the active session; the result prints to the console.";
    case PromptSurfaceState::Action::RemoteFolder:
      return context_.prompts.surface.completions.empty()
                 ? "Enter [user@]host[:port]:/path — the folder opens from a local mirror."
                 : "Enter [user@]host[:port]:/path — Tab completes the host; the folder opens from a local mirror.";
    case PromptSurfaceState::Action::RenameSymbol:
      return "Enter a new name for the symbol under the cursor.";
    case PromptSurfaceState::Action::ConfirmRenameSave:
    case PromptSurfaceState::Action::ConfirmProjectReplaceAll:
    case PromptSurfaceState::Action::ConfirmCommand:
    case PromptSurfaceState::Action::ConfirmStopServer:
    case PromptSurfaceState::Action::ReviewComment:
    case PromptSurfaceState::Action::About:
      return context_.prompts.surface.detail;
    case PromptSurfaceState::Action::CommandArguments: {
      const ActionSpec* spec = FindWorkspaceActionByCommand(context_.prompts.surface.command_name);
      std::string_view usage = spec != nullptr ? spec->command_usage : std::string_view{};
      if (const std::size_t space = usage.find(' '); space != std::string_view::npos) {
        usage.remove_prefix(space + 1);
      }
      return "Enter " + std::string(usage);
    }
    case PromptSurfaceState::Action::NewNote:
      return "Create in " +
             (context_.prompts.surface.path == NotesService::FolderOf(NotesService::Scope{}) ? std::string("General")
                                                                                            : ProjectLabel()) +
             ".";
    case PromptSurfaceState::Action::RenameNote:
      return "Enter a new name for " + context_.prompts.surface.path.stem().string() + ".";
    case PromptSurfaceState::Action::NoteReminder:
      return NoteReminderService::PromptPreview(context_.prompts.surface.path, context_.prompts.surface.input.text(),
                                                glue_->note_reminders->Now());
  }
  return {};
}

std::string_view WorkspaceShell::PromptSurfaceDetail() const {
  switch (context_.prompts.surface.action) {
    case PromptSurfaceState::Action::SetGitOutgoingBaseRef:
    case PromptSurfaceState::Action::OpenExternalUrl:
    case PromptSurfaceState::Action::RenameSymbol:
    case PromptSurfaceState::Action::NewNote:
    case PromptSurfaceState::Action::RenameNote:
      return context_.prompts.surface.detail;
    default:
      return {};
  }
}

PromptSurfaceGeometry WorkspaceShell::PromptGeometry(const WorkspaceLayout& layout) const {
  const PromptSurfaceState& surface = context_.prompts.surface;
  if (surface.in_place_anchor.has_value()) {
    const editor::TextViewport* viewport = ActiveEditableViewport();
    const std::optional<SDL_FRect> caret = ActiveEditorCaretRect(layout);
    const SDL_FRect pane = ActiveTabSurface(layout);
    if (viewport != nullptr && caret.has_value() && caret->y >= pane.y && caret->y + caret->h <= pane.y + pane.h) {
      const float char_width = editor_text_renderer_.CharWidth();
      const SDL_FRect start = CaretRectAt(*caret, *viewport, surface.in_place_anchor->start, char_width);
      const SDL_FRect end = CaretRectAt(*caret, *viewport, surface.in_place_anchor->end, char_width);
      const SDL_FRect symbol = MakeRect(start.x, caret->y, std::max(0.0f, end.x - start.x), caret->h);
      return InPlacePromptGeometry(symbol, text_renderer_.LineHeight(), text_renderer_.MeasureWidth(surface.input.text()),
                                   surface.detail.empty() ? 0.0f : text_renderer_.MeasureWidth(surface.detail),
                                   pane);
    }
  }
  if (surface.action == PromptSurfaceState::Action::ReviewComment && surface.review_rows.has_value()) {
    if (const CompareTabState* compare_tab = ActiveCompareTab(); compare_tab != nullptr) {
      const std::size_t first =
          compare::ComparePresentationRowForModelRow(compare_tab->presentation, surface.review_rows->first);
      const std::size_t last =
          compare::ComparePresentationRowForModelRow(compare_tab->presentation, surface.review_rows->last);
      if (const std::optional<SDL_FRect> rows = CurrentCompareRowRangeRect(first, last + 1); rows.has_value()) {
        return PromptGeometryClearOf(layout.full, surface.button_count, *rows);
      }
    }
  }
  return CenteredPromptGeometry(layout.full, surface.button_count);
}

void WorkspaceShell::OpenAboutPrompt() {
  OpenPromptSurface(PromptSurfaceState::Action::About, PromptSurfaceState::Kind::Confirm, {});
  context_.prompts.surface.detail = AboutSummary(CurrentAboutFacts(ui_scale_, startup_options_));
}

std::array<std::string_view, 2> WorkspaceShell::PromptSurfaceActionLabels() const {
  switch (context_.prompts.surface.action) {
    case PromptSurfaceState::Action::SaveAs:
      return {"Save", "Cancel"};
    case PromptSurfaceState::Action::CreateFile:
      return {"Create File", "Cancel"};
    case PromptSurfaceState::Action::CreateDirectory:
      return {"Create Folder", "Cancel"};
    case PromptSurfaceState::Action::RenamePath:
      return {"Rename", "Cancel"};
    case PromptSurfaceState::Action::DeletePath:
      return {"Delete", "Cancel"};
    case PromptSurfaceState::Action::DiscardGitChanges:
      return {"Discard All", "Cancel"};
    case PromptSurfaceState::Action::DiscardGitEntry:
      return {"Discard", "Cancel"};
    case PromptSurfaceState::Action::DiscardPatchPreview:
      return {"Discard", "Cancel"};
    case PromptSurfaceState::Action::SetGitOutgoingBaseRef:
      return {"Use Ref", "Cancel"};
    case PromptSurfaceState::Action::OpenExternalUrl:
      return {"Open Link", "Cancel"};
    case PromptSurfaceState::Action::ConfirmCommitAmend:
      return {"Amend", "Cancel"};
    case PromptSurfaceState::Action::ConfirmCommitNoVerify:
      return {"Commit", "Cancel"};
    case PromptSurfaceState::Action::ConfirmCommitWarnings:
      return {"Commit Anyway", "Cancel"};
    case PromptSurfaceState::Action::SetBreakpointCondition:
    case PromptSurfaceState::Action::SetBreakpointHitCondition:
    case PromptSurfaceState::Action::SetBreakpointLogMessage:
      return {"Set", "Cancel"};
    case PromptSurfaceState::Action::AddWatchExpression:
      return {"Add", "Cancel"};
    case PromptSurfaceState::Action::EditWatchExpression:
      return {"Save", "Cancel"};
    case PromptSurfaceState::Action::EvaluateReplInput:
      return {"Evaluate", "Close"};
    case PromptSurfaceState::Action::RemoteFolder:
      return {"Open", "Cancel"};
    case PromptSurfaceState::Action::RenameSymbol:
      return {"Rename", "Cancel"};
    case PromptSurfaceState::Action::ConfirmRenameSave:
      return {"Rename & Save", "Cancel"};
    case PromptSurfaceState::Action::ConfirmProjectReplaceAll:
      return {"Replace All", "Cancel"};
    case PromptSurfaceState::Action::CommandArguments:
      return {"Run", "Cancel"};
    case PromptSurfaceState::Action::ReviewComment:
      return {"Save", "Cancel"};
    case PromptSurfaceState::Action::About:
      return {"Copy version info", "Close"};
    case PromptSurfaceState::Action::NewNote:
      return {"Create Note", "Cancel"};
    case PromptSurfaceState::Action::RenameNote:
      return {"Rename", "Cancel"};
    case PromptSurfaceState::Action::NoteReminder:
      return {"Remind", "Cancel"};
    case PromptSurfaceState::Action::ConfirmCommand: {
      const std::string_view title = PromptCommandTitle(context_.prompts.surface.command_name);
      return {title.substr(0, title.find(' ')), "Cancel"};
    }
    case PromptSurfaceState::Action::ConfirmStopServer: {
      const std::optional<ServerStopRequest>& stop = context_.prompts.surface.server_stop;
      return {ServerStopActionLabel(stop.has_value() && stop->restart), "Cancel"};
    }
  }
  return {"OK", "Cancel"};
}

std::filesystem::path WorkspaceShell::TreeMutationBasePath(ActionSource source) const {
  if (context_.current_project_state.root.empty()) {
    return {};
  }
  if (source == ActionSource::ContextMenu && context_.menu_state.tree_context_menu.open &&
      context_.menu_state.tree_context_menu.target == TreeContextTargetKind::Background) {
    return context_.current_project_state.root;
  }

  std::filesystem::path path = ResolveTreeActionPath(source);
  if (path.empty()) {
    return context_.current_project_state.root;
  }

  std::error_code error;
  if (std::filesystem::is_directory(path, error) && !error) {
    return path.lexically_normal();
  }
  return path.parent_path().lexically_normal();
}

bool WorkspaceShell::HasDirtyEditorTabsForPath(const std::filesystem::path& path,
                                               std::string* blocking_label) const {
  auto* shell = const_cast<WorkspaceShell*>(this);
  EditorTabService editor_tabs = shell->MakeEditorTabService();
  PromptSurfaceService prompt_surfaces = shell->MakePromptSurfaceService();
  return shell->MakePathMutationCoordinator(editor_tabs, prompt_surfaces)
      .HasDirtyEditorTabsForPath(path, blocking_label);
}

void WorkspaceShell::CloseOpenTabsForPath(const std::filesystem::path& path) {
  EditorTabService& editor_tabs = MakeEditorTabService();
  PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
  MakePathMutationCoordinator(editor_tabs, prompt_surfaces).CloseOpenTabsForPath(path);
}

void WorkspaceShell::ConfirmPromptSurface(DirtyPathResolution resolution) {
  if (context_.prompts.surface_visible && context_.prompts.surface.selected_button == 1) {
    using Action = PromptSurfaceState::Action;
    switch (context_.prompts.surface.action) {
      case Action::OpenExternalUrl:
      case Action::SetGitOutgoingBaseRef:
      case Action::SetBreakpointCondition:
      case Action::SetBreakpointHitCondition:
      case Action::SetBreakpointLogMessage:
      case Action::AddWatchExpression:
      case Action::EditWatchExpression:
      case Action::EvaluateReplInput:
      case Action::RenameSymbol:
      case Action::SaveAs:
      case Action::ConfirmProjectReplaceAll:
      case Action::CommandArguments:
      case Action::ConfirmCommand:
      case Action::ConfirmStopServer:
      case Action::ReviewComment:
      case Action::About:
      case Action::NewNote:
      case Action::RenameNote:
      case Action::NoteReminder:
        MakePromptSurfaceService().DismissPromptSurface(true);
        return;
      case Action::ConfirmRenameSave:
        workspace_edit_service_.DiscardPendingRename();
        MakePromptSurfaceService().DismissPromptSurface(true);
        return;
      case Action::ConfirmCommitAmend:
      case Action::ConfirmCommitNoVerify:
        InitializeCommitWorkflowService();
        commit_workflow_service_.CancelPendingConfirmation(
            context_.current_project_state.sidebar.git.commit_workflow);
        MakePromptSurfaceService().DismissPromptSurface(false);
        context_.current_project_state.surface.focus =
        FocusBackTo(context_.current_project_state, FocusTarget::Sidebar);
        return;
      default:
        break;
    }
  }
  if (context_.prompts.surface_visible && context_.prompts.surface.action == PromptSurfaceState::Action::About) {
    (void)WriteClipboardText(VersionInfoText(CurrentAboutFacts(ui_scale_, startup_options_)));
    MakePromptSurfaceService().DismissPromptSurface(true);
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::OpenExternalUrl) {
    const std::string url = context_.prompts.surface.detail;
    const bool opened = !url.empty() && OpenExternalUrl(url);
    (void)opened;
    MakePromptSurfaceService().DismissPromptSurface(true);
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmProjectReplaceAll) {
    MakePromptSurfaceService().DismissPromptSurface(true);
    if (resolution != DirtyPathResolution::Discard) {
      ReplaceAllProjectSearchMatches();
    }
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmRenameSave) {
    const bool confirmed = resolution != DirtyPathResolution::Discard;
    MakePromptSurfaceService().DismissPromptSurface(true);
    if (confirmed) {
      workspace_edit_service_.CommitPendingRename();
    } else {
      workspace_edit_service_.DiscardPendingRename();
    }
    return;
  }
  if (context_.prompts.surface_visible &&
      (context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmCommitAmend ||
       context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmCommitNoVerify ||
       context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmCommitWarnings)) {
    InitializeCommitWorkflowService();
    auto& workflow = context_.current_project_state.sidebar.git.commit_workflow;
    if (resolution != DirtyPathResolution::Discard) {
      commit_workflow_service_.ConfirmPendingOperation(workflow);
    } else {
      commit_workflow_service_.CancelPendingConfirmation(workflow);
    }
    MakePromptSurfaceService().DismissPromptSurface(false);
    context_.current_project_state.surface.focus =
        FocusBackTo(context_.current_project_state, FocusTarget::Sidebar);
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::SetGitOutgoingBaseRef) {
    const std::string ref = context_.prompts.surface.input.text();
    if (ref.empty()) {
      MakePromptSurfaceService().RefuseInput("Type a branch, tag or commit");
      return;
    }
    MakePromptSurfaceService().DismissPromptSurface(false);
    SetGitOutgoingBaseChoice(OutgoingBaseChoice{
        .kind = OutgoingBaseChoice::Kind::SpecificRef,
        .custom_ref = ref,
    });
    context_.current_project_state.surface.focus =
        FocusBackTo(context_.current_project_state, FocusTarget::Sidebar);
    return;
  }
  if (context_.prompts.surface_visible &&
      (context_.prompts.surface.action == PromptSurfaceState::Action::SetBreakpointCondition ||
       context_.prompts.surface.action == PromptSurfaceState::Action::SetBreakpointHitCondition ||
       context_.prompts.surface.action == PromptSurfaceState::Action::SetBreakpointLogMessage)) {
    CommitBreakpointModifierPrompt();
    return;
  }
  if (context_.prompts.surface_visible &&
      (context_.prompts.surface.action == PromptSurfaceState::Action::AddWatchExpression ||
       context_.prompts.surface.action == PromptSurfaceState::Action::EditWatchExpression)) {
    CommitWatchExpressionPrompt();
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::EvaluateReplInput) {
    CommitDebugReplPrompt();
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::SaveAs) {
    const std::string typed = context_.prompts.surface.input.text();
    if (typed.empty()) {
      MakePromptSurfaceService().RefuseInput("Type a file name");
      return;
    }
    WorkspaceActionContext& actions = MakeActionContext();
    if (!actions.HasProjectRoot()) {
      MakePromptSurfaceService().RefuseInput("No active project");
      return;
    }
    std::string refusal;
    if (!actions.SaveTabAs(actions.ActiveTabIndex(), NormalizeCommandPath(actions.ProjectRoot(), typed), &refusal)) {
      MakePromptSurfaceService().RefuseInput(refusal.empty() ? "Save failed" : std::move(refusal));
      return;
    }
    MakePromptSurfaceService().DismissPromptSurface(true);
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::RemoteFolder) {
    const std::string input = context_.prompts.surface.input.text();
    MakePromptSurfaceService().DismissPromptSurface(true);
    if (!input.empty()) {
      ActionCoordinator(MakeActionContext()).Execute(ActionId::RemoteOpenFolder, {input}, ActionSource::Shortcut);
    }
    return;
  }
  if (context_.prompts.surface_visible &&
      (context_.prompts.surface.action == PromptSurfaceState::Action::CommandArguments ||
       context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmCommand)) {
    const bool confirmed = context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmCommand;
    if (confirmed && resolution == DirtyPathResolution::Discard) {
      MakePromptSurfaceService().DismissPromptSurface(true);
      return;
    }
    const std::string command_line =
        confirmed ? context_.prompts.surface.command_name
                  : context_.prompts.surface.command_name + " " + context_.prompts.surface.input.text();
    MakePromptSurfaceService().DismissPromptSurface(true);
    const bool ok = MakeCommandLineCoordinator().ExecuteCommandLine(command_line);
    if (const std::string& feedback = context_.current_project_state.panel.feedback.text;
        !feedback.empty()) {
      Notify(ok ? NotificationService::Tone::Info : NotificationService::Tone::Error, feedback);
    }
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::ConfirmStopServer) {
    const std::string host = context_.prompts.surface.server_stop.has_value()
                                 ? context_.prompts.surface.server_stop->host
                                 : std::string();
    const bool restart =
        context_.prompts.surface.server_stop.has_value() && context_.prompts.surface.server_stop->restart;
    MakePromptSurfaceService().DismissPromptSurface(true);
    if (RemoteHostService* hosts = glue_->remote_host_service.get(); hosts != nullptr && !host.empty()) {
      (void)hosts->StopServer(host, restart);
    }
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::ReviewComment) {
    MakeCompareReviewService().CommitCommentPrompt();
    MakePromptSurfaceService().DismissPromptSurface(true);
    return;
  }
  if (context_.prompts.surface_visible && (context_.prompts.surface.action == PromptSurfaceState::Action::NewNote ||
                                           context_.prompts.surface.action == PromptSurfaceState::Action::RenameNote)) {
    PromptSurfaceState& surface = context_.prompts.surface;
    NotesService& notes = MakeNotesService();
    const std::string name = surface.input.text();
    const NotesService::NameRefusal refusal = surface.action == PromptSurfaceState::Action::NewNote
                                                  ? notes.CreateNote(notes.ScopeFor(surface.path), name)
                                                  : notes.RenameNote(surface.path, name);
    if (refusal == NotesService::NameRefusal::None) {
      MakePromptSurfaceService().DismissPromptSurface(true);
      return;
    }
    MakePromptSurfaceService().RefuseInput(NotesService::DescribeRefusal(refusal, name));
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::NoteReminder) {
    const std::string when = context_.prompts.surface.input.text();
    std::string refusal = glue_->note_reminders->Remind(context_.prompts.surface.path, when);
    if (refusal.empty()) {
      MakePromptSurfaceService().DismissPromptSurface(true);
      return;
    }
    MakePromptSurfaceService().RefuseInput(std::move(refusal));
    return;
  }
  if (context_.prompts.surface_visible &&
      context_.prompts.surface.action == PromptSurfaceState::Action::RenameSymbol) {
    const std::string new_name = context_.prompts.surface.input.text();
    MakePromptSurfaceService().DismissPromptSurface(true);
    if (!new_name.empty()) {
      (void)assist_service_.refactor().RenameSymbol(new_name, nullptr);
    }
    return;
  }
  EditorTabService& editor_tabs = MakeEditorTabService();
  PromptSurfaceService& prompt_surfaces = MakePromptSurfaceService();
  MakePathMutationCoordinator(editor_tabs, prompt_surfaces).ConfirmPromptSurface(resolution);
}

void WorkspaceShell::OpenBreakpointContextMenu(const std::filesystem::path& path, std::size_t line,
                                               const SDL_FRect& anchor_rect) {
  const editor::Breakpoint* existing =
      context_.current_project_state.breakpoint_store.FindAt(path, line);
  if (existing == nullptr) {
    return;
  }
  MakeMenuCoordinator().OpenTreeContextMenu(TreeContextTargetKind::BreakpointLine, path,
                                            anchor_rect, line);
  context_.menu_state.tree_context_menu.breakpoint_enabled = existing->enabled;
}

void WorkspaceShell::EditBreakpointModifierFromMenu(ActionId id) {
  const std::filesystem::path path = context_.menu_state.tree_context_menu.path;
  const std::size_t line = context_.menu_state.tree_context_menu.line;
  if (path.empty()) {
    return;
  }
  const editor::Breakpoint* existing =
      context_.current_project_state.breakpoint_store.FindAt(path, line);
  PromptSurfaceState::Action action = PromptSurfaceState::Action::SetBreakpointCondition;
  std::optional<std::string> current;
  switch (id) {
    case ActionId::DebugBreakpointEditCondition:
      action = PromptSurfaceState::Action::SetBreakpointCondition;
      current = existing != nullptr ? existing->condition : std::nullopt;
      break;
    case ActionId::DebugBreakpointEditHitCondition:
      action = PromptSurfaceState::Action::SetBreakpointHitCondition;
      current = existing != nullptr ? existing->hit_condition : std::nullopt;
      break;
    case ActionId::DebugBreakpointEditLogMessage:
      action = PromptSurfaceState::Action::SetBreakpointLogMessage;
      current = existing != nullptr ? existing->log_message : std::nullopt;
      break;
    default:
      return;
  }
  MakePromptSurfaceService().OpenPromptSurface(action, PromptSurfaceState::Kind::TextInput, path,
                                               current.value_or(std::string{}));
  context_.prompts.surface.target_line = line;
}

void WorkspaceShell::CommitBreakpointModifierPrompt() {
  const std::filesystem::path path = context_.prompts.surface.path;
  const std::size_t line = context_.prompts.surface.target_line;
  const std::string text = context_.prompts.surface.input.text();
  std::optional<std::string> value;
  if (!text.empty()) {
    value = text;
  }
  editor::BreakpointStore& store = context_.current_project_state.breakpoint_store;
  switch (context_.prompts.surface.action) {
    case PromptSurfaceState::Action::SetBreakpointCondition:
      store.SetCondition(path, line, std::move(value));
      break;
    case PromptSurfaceState::Action::SetBreakpointHitCondition:
      store.SetHitCondition(path, line, std::move(value));
      break;
    case PromptSurfaceState::Action::SetBreakpointLogMessage:
      store.SetLogMessage(path, line, std::move(value));
      break;
    default:
      break;
  }
  MakePromptSurfaceService().DismissPromptSurface(true);
  debug_service_.ResendBreakpointsForFile(path);
  RequestPreparedFrame();
}

void WorkspaceShell::RemoveBreakpointFromMenu() {
  const std::filesystem::path path = context_.menu_state.tree_context_menu.path;
  const std::size_t line = context_.menu_state.tree_context_menu.line;
  if (path.empty()) {
    return;
  }
  context_.current_project_state.breakpoint_store.Remove(path, line);
  debug_service_.ResendBreakpointsForFile(path);
  RequestPreparedFrame();
}

void WorkspaceShell::BreakpointQuickActionFromMenu(ActionId id) {
  const std::filesystem::path path = context_.menu_state.tree_context_menu.path;
  const std::size_t line = context_.menu_state.tree_context_menu.line;
  if (path.empty()) {
    return;
  }
  editor::BreakpointStore& store = context_.current_project_state.breakpoint_store;
  switch (id) {
    case ActionId::DebugBreakpointToggleEnabled:
      store.ToggleEnabled(path, line);
      break;
    case ActionId::DebugBreakpointClearCondition:
      store.SetCondition(path, line, std::nullopt);
      break;
    default:
      return;
  }
  debug_service_.ResendBreakpointsForFile(path);
  RequestPreparedFrame();
}

void WorkspaceShell::OpenWatchExpressionPrompt(std::optional<std::size_t> index) {
  const std::vector<std::string>& expressions =
      context_.current_project_state.debug_watch.Expressions();
  std::string seed;
  PromptSurfaceState::Action action = PromptSurfaceState::Action::AddWatchExpression;
  if (index.has_value() && *index < expressions.size()) {
    action = PromptSurfaceState::Action::EditWatchExpression;
    seed = expressions[*index];
  }
  MakePromptSurfaceService().OpenPromptSurface(action, PromptSurfaceState::Kind::TextInput,
                                               context_.current_project_state.root, std::move(seed));
  context_.prompts.surface.target_line = index.value_or(0);
}

void WorkspaceShell::CommitWatchExpressionPrompt() {
  const std::string text = context_.prompts.surface.input.text();
  const bool editing =
      context_.prompts.surface.action == PromptSurfaceState::Action::EditWatchExpression;
  const std::size_t index = context_.prompts.surface.target_line;
  MakePromptSurfaceService().DismissPromptSurface(true);
  if (editing) {
    debug_service_.EditWatch(index, text);
  } else if (!text.empty()) {
    debug_service_.AddWatch(text);
  }
  RequestPreparedFrame();
}

void WorkspaceShell::OpenDebugReplPrompt() {
  MakePromptSurfaceService().OpenPromptSurface(PromptSurfaceState::Action::EvaluateReplInput,
                                               PromptSurfaceState::Kind::TextInput,
                                               context_.current_project_state.root, std::string{});
}

void WorkspaceShell::CommitDebugReplPrompt() {
  const std::string text = context_.prompts.surface.input.text();
  MakePromptSurfaceService().DismissPromptSurface(true);
  if (text.empty()) {
    return;
  }
  debug_service_.EvaluateRepl(text);
  OpenDebugReplPrompt();
}

}
