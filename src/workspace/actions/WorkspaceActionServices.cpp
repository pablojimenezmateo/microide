#include "compare/CompareModel.h"
#include "workspace/services/ThemeService.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/services/PromptSurfaceService.h"

#include "workspace/git/GitRepositoryService.h"
#include "workspace/services/AssistService.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/WorkspaceUiText.h"
#include "project/NotesLibrary.h"

#include <chrono>
#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "editor/TextViewport.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "workspace/SettingFlags.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/git/CompareTabReview.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "workspace/SystemClipboard.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/QuickPickService.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "project/remote/ServerStatusText.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/git/CommitPick.h"
#include "workspace/git/WorktreePick.h"
#include "util/ErrorOut.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

ClipboardExportResult ClampClipboardExport(std::string_view text, std::size_t budget) {
  if (text.size() <= budget) {
    return {std::string(text), false};
  }
  const std::size_t fit = util::Utf8ByteBudgetPrefixLength(text, budget);
  ClipboardExportResult result;
  result.text.reserve(fit + 24);
  result.text.assign(text.substr(0, fit));
  result.text += "\n…[clipboard truncated]";
  result.truncated = true;
  return result;
}

WorkspaceActionContext::WorkspaceActionContext(ProjectCatalogState& project_catalog,
                                               ProjectWorkspaceState& current_project_state,
                                               float& ui_scale,
                                               Services services,
                                               Operations operations)
    : project_catalog_(project_catalog),
      state_(current_project_state),
      ui_scale_(ui_scale),
      services_(services),
      operations_(std::move(operations)) {}

void WorkspaceActionContext::PrepareForAction(ActionSource source) {
  if (source != ActionSource::ContextMenu) {
    services_.menus.CloseTreeContextMenu();
  }
}

bool WorkspaceActionContext::RejectAction(ActionSource source, std::string feedback) {
  return operations_.reject_action(source, std::move(feedback));
}

SidebarViewRequest WorkspaceActionContext::ParseSidebarViewRequest(
    const std::vector<std::string>& args) const {
  return workspace::ParseSidebarViewRequest(args, services_.plugins.Host());
}

bool WorkspaceActionContext::HasProjectRoot() const {
  return !state_.root.empty();
}

bool WorkspaceActionContext::IsRemoteProject() const { return state_.id.IsRemote(); }

bool WorkspaceActionContext::HasActiveProject() const {
  return !project_catalog_.entries.empty() && HasProjectRoot();
}

std::size_t WorkspaceActionContext::ProjectCount() const {
  return project_catalog_.entries.size();
}

std::size_t WorkspaceActionContext::ActiveProjectIndex() const {
  return project_catalog_.active_index;
}

std::optional<TerminalAlertTarget> WorkspaceActionContext::NextTerminalAlert() const {
  std::vector<const ProjectWorkspaceState*> projects;
  projects.reserve(project_catalog_.entries.size());
  for (std::size_t i = 0; i < project_catalog_.entries.size(); ++i) {
    projects.push_back(i == project_catalog_.active_index ? &state_ : project_catalog_.entries[i].get());
  }
  return TerminalPanelService::NextAlert(projects, project_catalog_.active_index);
}

std::optional<AgentPaneLocation> WorkspaceActionContext::LocateAgentPane(std::optional<std::uint64_t> serial) const {
  const AgentProjects projects{.catalog = project_catalog_, .current = state_};
  return serial.has_value() ? AgentStatusService::Locate(projects, *serial) : AgentStatusService::MostUrgent(projects);
}

bool WorkspaceActionContext::RevealAgentInDock(const AgentPaneLocation& pane, std::string row) {
  const TerminalTabState* tab = pane.tab < state_.terminal_tabs.size() ? state_.terminal_tabs[pane.tab].get() : nullptr;
  if (row.empty() && tab != nullptr && pane.pane < tab->panes.size() && tab->panes[pane.pane] != nullptr) {
    row = AgentStatusService::RowOfPane(*tab->panes[pane.pane]);
  }
  return FocusLiveDock(std::move(row));
}

bool WorkspaceActionContext::LiveDockShown() const {
  return state_.sidebar.visible && state_.sidebar.dock_expanded;
}

bool WorkspaceActionContext::FocusLiveDock(std::string row) {
  if (!state_.sidebar.visible) {
    services_.sidebar.Toggle();
  }
  return operations_.focus_live_dock && operations_.focus_live_dock(std::move(row));
}

std::filesystem::path WorkspaceActionContext::ProjectRoot() const {
  return state_.root;
}

bool WorkspaceActionContext::OpenProject(const std::filesystem::path& project_root,
                                         bool restore_persistence,
                                         bool log_feedback) {
  return operations_.open_project(project_root, restore_persistence, log_feedback);
}

void WorkspaceActionContext::RequestCloseProject(std::size_t index) {
  operations_.request_close_project(index);
}

bool WorkspaceActionContext::SwitchProject(std::size_t index, bool log_feedback) {
  return operations_.switch_project(index, log_feedback);
}

ProjectOpenPickerResult WorkspaceActionContext::OpenNativeProjectPicker() {
  return operations_.open_native_project_picker();
}

ProjectOpenPickerResult WorkspaceActionContext::OpenNativeFilePicker() {
  return operations_.open_native_file_picker();
}

SidebarMode WorkspaceActionContext::ActiveSidebarMode() const {
  return SidebarModeForViewId(state_.sidebar.view_id, services_.plugins.Host());
}

void WorkspaceActionContext::ShowSidebarSurface() {
  if (!state_.sidebar.visible) {
    services_.sidebar.Toggle();
    return;
  }
  if (state_.surface.focus != FocusTarget::Sidebar) {
    state_.surface.focus = FocusTarget::Sidebar;
    util::InvokeIfSet(operations_.request_frame);
  }
}

void WorkspaceActionContext::ToggleSidebar() {
  services_.sidebar.Toggle();
}

void WorkspaceActionContext::CloseSidebar() {
  services_.sidebar.Close();
}

bool WorkspaceActionContext::ShowSidebarView(const SidebarViewInfo& view,
                                             const std::filesystem::path& root,
                                             const std::string& query) {
  switch (view.mode) {
    case SidebarMode::Tree:
      services_.sidebar.ShowTree(root);
      return true;
    case SidebarMode::Search:
      services_.sidebar.ShowSearch(query, false);
      return true;
    case SidebarMode::Problems:
      services_.sidebar.ShowProblems();
      return true;
    case SidebarMode::Git:
      services_.sidebar.ShowGit();
      return true;
    case SidebarMode::Tests:
      services_.sidebar.ShowTests();
      return true;
    case SidebarMode::Outline:
      services_.sidebar.ShowOutline();
      return true;
    case SidebarMode::HostChanges:
      services_.sidebar.ShowGitSection(GitSidebarEntry::Section::HostChanged);
      return true;
    case SidebarMode::Conflicts:
      services_.sidebar.ShowGitSection(GitSidebarEntry::Section::HostConflicts);
      return true;
    case SidebarMode::Host:
    case SidebarMode::Notes:
      services_.sidebar.ShowHostView(view.mode);
      return true;
    case SidebarMode::Agents:
      return FocusLiveDock({});
    case SidebarMode::Plugin:
      return services_.sidebar.ShowPlugin(view.id, false);
    case SidebarMode::None:
      return false;
  }
  return false;
}

bool WorkspaceActionContext::ToggleSidebarView(const SidebarViewInfo& view,
                                               const std::filesystem::path& root,
                                               const std::string& query) {
  const bool same_view = state_.sidebar.visible && state_.sidebar.view_id == view.id;
  switch (view.mode) {
    case SidebarMode::Tree:
    case SidebarMode::Problems:
    case SidebarMode::Git:
    case SidebarMode::Tests:
    case SidebarMode::Outline:
    case SidebarMode::HostChanges:
    case SidebarMode::Host:
    case SidebarMode::Conflicts:
    case SidebarMode::Notes:
    case SidebarMode::Plugin:
      if (same_view) {
        services_.sidebar.Close();
        return true;
      }
      return ShowSidebarView(view, root, query);
    case SidebarMode::Search:
      if (same_view && !state_.sidebar.temporary) {
        services_.sidebar.Close();
        return true;
      }
      return ShowSidebarView(view, root, query);
    case SidebarMode::Agents:
      return LiveDockShown() ? ToggleLiveDock() : FocusLiveDock({});
    case SidebarMode::None:
      return false;
  }
  return false;
}

float WorkspaceActionContext::CurrentWindowWidth() const {
  if (const std::optional<SDL_FRect> rect = operations_.current_window_rect(); rect.has_value()) {
    return rect->w;
  }
  return 1.0f;
}

float WorkspaceActionContext::SidebarWidth() const {
  return state_.sidebar.width;
}

void WorkspaceActionContext::SetSidebarWidth(float width) {
  state_.sidebar.width = ClampSidebarWidth(width, std::max(1.0f, CurrentWindowWidth()),
                                           EditorAreaMinimumSize(state_.editor_split).width);
}

void WorkspaceActionContext::RefreshProjectFiles() {
  services_.sidebar.RefreshProjectFiles();
}

bool WorkspaceActionContext::CollapseTree() {
  project::DirectoryTree& tree = state_.directory_tree;
  if (!tree.CanCollapseAll()) {
    return false;
  }
  tree.CollapseAll();
  services_.sidebar.RevealSelectedTreeLine();
  util::InvokeIfSet(operations_.request_frame);
  return true;
}

std::optional<std::string> WorkspaceActionContext::SidebarBackPlace() const {
  if (!SidebarShowsDetail(state_.sidebar)) {
    return std::nullopt;
  }
  return state_.sidebar.last_place.empty() ? std::string(kDefaultSidebarViewId) : state_.sidebar.last_place;
}

bool WorkspaceActionContext::ToggleLiveDock() {
  return operations_.toggle_live_dock && operations_.toggle_live_dock();
}

bool WorkspaceActionContext::StageAllGitChanges() {
  return services_.sidebar.StageAllGitEntries();
}

bool WorkspaceActionContext::DiscardAllGitChanges() {
  if (!CanDiscardAllGitEntries(state_.sidebar.git)) {
    return false;
  }
  services_.sidebar.OpenDiscardAllGitPrompt();
  return true;
}

void WorkspaceActionContext::ReloadCleanOpenBuffersFromDisk() {
  operations_.reload_clean_open_buffers_from_disk();
}

void WorkspaceActionContext::RequestGitRefresh() {
  util::InvokeIfSet(operations_.request_git_refresh);
}

std::string WorkspaceActionContext::DispatchGitOperation(const ActionId id,
                                                         const std::vector<std::string>& args) {
  if (operations_.dispatch_git_operation == nullptr) {
    return "Git operations are unavailable";
  }
  return operations_.dispatch_git_operation(id, args);
}

std::filesystem::path WorkspaceActionContext::TreeMutationBasePath(ActionSource source) const {
  return operations_.tree_mutation_base_path(source);
}

std::filesystem::path WorkspaceActionContext::ResolveTreeActionPath(ActionSource source) const {
  return operations_.resolve_tree_action_path(source);
}

std::filesystem::path WorkspaceActionContext::RowContextMenuPath() const {
  const TreeContextMenuState& menu = services_.menus.tree_context_menu();
  return menu.open ? menu.path.lexically_normal() : std::filesystem::path{};
}

std::filesystem::path WorkspaceActionContext::ActiveTabPath() const {
  return operations_.active_tab_path();
}

void WorkspaceActionContext::OpenCreatePathPrompt(bool directory,
                                                  const std::filesystem::path& base_path) {
  operations_.open_prompt_surface(directory ? PromptSurfaceState::Action::CreateDirectory
                                            : PromptSurfaceState::Action::CreateFile,
                                  PromptSurfaceState::Kind::TextInput, base_path, {});
}

NotesRowTarget WorkspaceActionContext::NotesTarget() const {
  return NotesTargetOf(state_.sidebar, services_.menus.tree_context_menu());
}

void WorkspaceActionContext::OpenNoteFolderPicker(const std::filesystem::path& moving) {
  const std::filesystem::path relative = moving.lexically_normal().lexically_relative(NotesService::Root());
  services_.notes.ListMoveDestinations(
      moving, [picker = &services_.quick_pick, source = relative.generic_string()](
                  std::vector<NotesService::FolderPick> picks) {
        std::vector<QuickPickItem> items;
        for (NotesService::FolderPick& pick : picks) {
          const std::string folder =
              pick.folder.empty() ? std::string(NotesService::kRootFolderArgument) : pick.folder;
          items.push_back(QuickPickItem{.index = items.size(),
                                        .value = "notes-move " + QuoteCommandArg(folder) + " " + QuoteCommandArg(source),
                                        .primary_label = std::move(pick.label)});
        }
        picker->Open(QuickPickService::CommandChoices("Move to Folder", "folders", std::move(items)));
      });
}

void WorkspaceActionContext::OpenNoteHistoryPicker(const std::filesystem::path& note) {
  services_.notes.Versions().List(
      note, [picker = &services_.quick_pick, notify = operations_.notify,
             name = note.stem().string()](std::vector<NoteVersions::Pick> picks) {
        if (picks.empty()) {
          util::InvokeIfSet(notify, NotificationService::Tone::Info,
                            "No earlier version of " + name + ": a version is kept when sync replaces the note");
          return;
        }
        std::vector<QuickPickItem> items;
        for (NoteVersions::Pick& pick : picks) {
          items.push_back(QuickPickItem{.index = items.size(),
                                        .value = "notes-history " + QuoteCommandArg(pick.version.string()),
                                        .primary_label = std::move(pick.label)});
        }
        picker->Open(QuickPickService::CommandChoices("Note History", "versions", std::move(items)));
      });
}

void WorkspaceActionContext::OpenWaitingNotesPicker() {
  using Change = NotesSyncService::Link::Unpushed;
  const std::vector<Change> changes = services_.notes_sync.WaitingChanges();
  if (changes.empty()) {
    util::InvokeIfSet(operations_.notify, NotificationService::Tone::Info, std::string("Nothing is waiting to sync"));
    return;
  }
  const std::filesystem::path& notes = services_.notes_sync.notes();
  const auto place = [](const std::filesystem::path& relative) {
    const std::filesystem::path folder = relative.parent_path();
    return folder.empty() ? std::string("Notes") : folder.generic_string();
  };
  std::vector<QuickPickItem> items;
  items.reserve(changes.size());
  for (const Change& change : changes) {
    const std::filesystem::path relative(change.kind == Change::Kind::Rename ? change.new_path : change.path);
    std::string detail = place(relative);
    std::string open = "open " + QuoteCommandArg((notes / relative).string());
    switch (change.kind) {
      case Change::Kind::Save:
        detail.append(kFactSeparator).append("saved");
        break;
      case Change::Kind::CreateFolder:
        detail.append(kFactSeparator).append("new folder");
        open.clear();
        break;
      case Change::Kind::Rename:
        detail.append(kFactSeparator).append("was ").append(std::filesystem::path(change.path).filename().string());
        if (relative.extension() != project::notes::kNoteExtension) {
          open.clear();
        }
        break;
      case Change::Kind::Delete:
        detail.append(kFactSeparator).append("deleted");
        open.clear();
        break;
    }
    items.push_back(QuickPickItem{.index = items.size(),
                                  .value = std::move(open),
                                  .primary_label = relative.filename().string(),
                                  .secondary_label = std::move(detail)});
  }
  services_.quick_pick.Open(QuickPickService::CommandChoices("Waiting to Sync", "changes", std::move(items)));
}

std::string WorkspaceActionContext::OpenNoteVersion(const std::filesystem::path& version) {
  if (!NoteVersions::NoteOf(version).has_value()) {
    return "There is no kept version " + version.string();
  }
  services_.notes.Versions().Read(version, [diff_tabs = &services_.compare_merge.diff_tabs(), notify = operations_.notify](
                                           std::optional<NoteVersions::Texts> texts) {
    if (!texts.has_value() || !diff_tabs->OpenPlainComparison(std::move(texts->replaced), std::move(texts->current))) {
      util::InvokeIfSet(notify, NotificationService::Tone::Warning, std::string("Cannot open that version of the note"));
    }
  });
  return {};
}

std::optional<std::filesystem::path> WorkspaceActionContext::ActiveNoteVersion() const {
  const CompareTabState* compare = state_.focused_group().active_compare();
  if (compare == nullptr || !compare->note_version) {
    return std::nullopt;
  }
  return compare->left_path;
}

std::optional<std::filesystem::path> WorkspaceActionContext::NoteTarget() const {
  return NoteCommandTarget(state_, services_.menus.tree_context_menu(), ActiveTabPath());
}

std::optional<std::filesystem::path> WorkspaceActionContext::NoteOrFolderTarget() const {
  return NoteOrFolderCommandTarget(state_, services_.menus.tree_context_menu(), ActiveTabPath());
}

void WorkspaceActionContext::OpenNoteNamePrompt(PromptSurfaceState::Action action, const std::filesystem::path& path,
                                                std::string name) {
  operations_.open_prompt_surface(action, PromptSurfaceState::Kind::TextInput, path, std::move(name));
}

void WorkspaceActionContext::OpenRenamePathPrompt(const std::filesystem::path& path) {
  operations_.open_prompt_surface(PromptSurfaceState::Action::RenamePath,
                                  PromptSurfaceState::Kind::TextInput, path,
                                  path.filename().string());
}

bool WorkspaceActionContext::SetTreeClipboard(const std::filesystem::path& path, bool cut) {
  if (path.empty() || path.lexically_normal() == state_.root.lexically_normal()) {
    return false;
  }
  state_.sidebar.tree_clipboard = SidebarState::TreeClipboard{.path = path.lexically_normal(), .cut = cut};
  return true;
}

std::string WorkspaceActionContext::PasteTreeClipboard(const std::filesystem::path& directory) {
  if (!state_.sidebar.tree_clipboard.has_value()) {
    return "Nothing to paste: cut or copy a file in the tree first";
  }
  const SidebarState::TreeClipboard clipboard = *state_.sidebar.tree_clipboard;
  const bool copied_folder_is_selected = !clipboard.cut && directory.lexically_normal() == clipboard.path;
  const std::filesystem::path into = copied_folder_is_selected ? clipboard.path.parent_path() : directory;
  std::string refusal = operations_.paste_tree_path ? operations_.paste_tree_path(clipboard.path, clipboard.cut, into)
                                                    : std::string("Paste is unavailable");
  if (refusal.empty() && clipboard.cut) {
    state_.sidebar.tree_clipboard.reset();
  }
  return refusal;
}

void WorkspaceActionContext::OpenDeletePathPrompt(const std::filesystem::path& path) {
  operations_.open_prompt_surface(PromptSurfaceState::Action::DeletePath,
                                  PromptSurfaceState::Kind::Confirm, path, {});
}

void WorkspaceActionContext::OpenServerStopPrompt(ServerStopRequest request, std::string body) {
  services_.prompt_surfaces.OpenServerStopPrompt(std::move(request), std::move(body));
}

bool WorkspaceActionContext::OpenExternalUrl(std::string_view url) const {
  return operations_.open_external_url && operations_.open_external_url(url);
}

bool WorkspaceActionContext::WriteClipboardText(std::string_view text) const {
  if (text.size() <= kMaxClipboardExportBytes) {
    return !text.empty() && services_.clipboard.Write(text);
  }
  const ClipboardExportResult clamped = ClampClipboardExport(text);
  if (operations_.notify) {
    operations_.notify(NotificationService::Tone::Warning,
                       "Copied text truncated (too large for clipboard)");
  }
  return !clamped.text.empty() && services_.clipboard.Write(clamped.text);
}

bool WorkspaceActionContext::WritePrimarySelectionText(std::string_view text) const {
  if (text.size() <= kMaxClipboardExportBytes) {
    return operations_.write_primary_selection_text(text);
  }
  const ClipboardExportResult clamped = ClampClipboardExport(text);
  return operations_.write_primary_selection_text(clamped.text);
}

bool WorkspaceActionContext::RevealPathInFileManager(
    const std::filesystem::path& directory) const {
  return operations_.reveal_path_in_file_manager(directory);
}

bool WorkspaceActionContext::RevealPathInTree(const std::filesystem::path& path) const {
  return operations_.reveal_path_in_tree(path);
}

bool WorkspaceActionContext::HasActiveTerminalPane() const {
  return state_.active_terminal_pane() != nullptr;
}

bool WorkspaceActionContext::OpenTerminalFind(std::string query) {
  return operations_.open_terminal_find(std::move(query));
}

void WorkspaceActionContext::ShowFileFinderWithQuery(std::string query) {
  state_.file_finder.SetIndex(&state_.file_index);
  state_.file_finder.SetQuery(std::move(query));
  operations_.show_overlay(OverlayMode::FileFinder);
  state_.overlay.workflow.file_finder_compare_left.clear();
  state_.overlay.workflow.file_finder_compare_title.clear();
}

void WorkspaceActionContext::ShowFileFinder() {
  operations_.show_overlay(OverlayMode::FileFinder);
  state_.file_finder.SetIndex(&state_.file_index);
  state_.file_finder.SetQuery("");
  state_.overlay.workflow.file_finder_compare_left.clear();
  state_.overlay.workflow.file_finder_compare_title.clear();
}

std::string WorkspaceActionContext::OpenFolderPick(const std::filesystem::path& folder_arg) {
  if (!HasProjectRoot()) {
    return "No active project";
  }
  std::filesystem::path folder = folder_arg;
  if (folder.empty()) {
    const editor::TextViewport* viewport =
        services_.editor_tabs.ActiveEditorViewport();
    folder = viewport != nullptr && !viewport->path().empty() ? viewport->path().parent_path() : state_.root;
  }
  folder = (folder.is_absolute() ? folder : state_.root / folder).lexically_normal();
  if (!PathEqualsOrWithin(folder, state_.root)) {
    return "Browse only folders in the project";
  }
  std::error_code error;
  if (!std::filesystem::is_directory(folder, error)) {
    return folder.filename().string() + " is not a folder";
  }
  std::vector<std::filesystem::path> folders;
  std::vector<std::filesystem::path> files;
  constexpr std::size_t kMaxEntries = 2000;
  for (auto it = std::filesystem::directory_iterator(folder, error);
       !error && it != std::filesystem::directory_iterator() && folders.size() + files.size() < kMaxEntries;
       it.increment(error)) {
    const std::string name = it->path().filename().string();
    if (name == ".git") {
      continue;
    }
    (it->is_directory(error) ? folders : files).push_back(it->path());
  }
  std::sort(folders.begin(), folders.end());
  std::sort(files.begin(), files.end());
  std::vector<QuickPickItem> items;
  if (folder != state_.root.lexically_normal()) {
    items.push_back(QuickPickItem{.value = "browse-folder " + QuoteCommandArg(folder.parent_path().string()),
                                  .primary_label = "..",
                                  .secondary_label = "parent folder"});
  }
  for (const std::filesystem::path& sub : folders) {
    items.push_back(QuickPickItem{.value = "browse-folder " + QuoteCommandArg(sub.string()),
                                  .primary_label = sub.filename().string() + "/",
                                  .secondary_label = "folder"});
  }
  for (const std::filesystem::path& file : files) {
    items.push_back(QuickPickItem{.value = "open " + QuoteCommandArg(file.string()),
                                  .primary_label = file.filename().string()});
  }
  const std::string relative = RelativePathLabel(state_.root, folder);
  services_.quick_pick.Open(QuickPickService::CommandChoices(
      relative.empty() ? state_.root.filename().string() : relative, "entries", std::move(items)));
  return {};
}

bool WorkspaceActionContext::OpenLineEndingPick() {
  const editor::TextViewport* viewport =
      operations_.active_editable_viewport ? operations_.active_editable_viewport() : nullptr;
  if (viewport == nullptr) {
    return false;
  }
  const auto current = [&](util::LineEnding ending) {
    return viewport->line_ending() == ending && !viewport->has_mixed_line_endings() ? std::string("current")
                                                                                     : std::string{};
  };
  std::vector<QuickPickItem> items = {
      QuickPickItem{.value = "line-ending lf", .primary_label = "LF", .secondary_label = current(util::LineEnding::LF)},
      QuickPickItem{.value = "line-ending crlf",
                    .primary_label = "CRLF",
                    .secondary_label = current(util::LineEnding::CRLF)},
  };
  services_.quick_pick.Open(
      QuickPickService::CommandChoices("Change End of Line Sequence", "line endings", std::move(items)));
  return true;
}

bool WorkspaceActionContext::SetActiveLineEnding(util::LineEnding ending) {
  editor::TextViewport* viewport =
      operations_.active_editable_viewport ? operations_.active_editable_viewport() : nullptr;
  if (viewport == nullptr) {
    return false;
  }
  if (viewport->SetLineEnding(ending)) {
    operations_.request_frame();
  }
  return true;
}

bool WorkspaceActionContext::OpenIndentationPick() {
  const editor::TextViewport* viewport =
      operations_.active_editable_viewport ? operations_.active_editable_viewport() : nullptr;
  if (viewport == nullptr) {
    return false;
  }
  std::vector<QuickPickItem> items = {
      QuickPickItem{.value = "soft-tabs on",
                    .primary_label = "Indent Using Spaces",
                    .secondary_label = viewport->soft_tabs() ? "current" : ""},
      QuickPickItem{.value = "soft-tabs off",
                    .primary_label = "Indent Using Tabs",
                    .secondary_label = viewport->soft_tabs() ? "" : "current"},
  };
  for (const std::size_t size : {2, 4, 8}) {
    items.push_back(QuickPickItem{.value = "tab-size " + std::to_string(size),
                                  .primary_label = "Tab Size: " + std::to_string(size),
                                  .secondary_label = viewport->tab_size() == size ? "current" : ""});
  }
  services_.quick_pick.Open(QuickPickService::CommandChoices("Indentation", "options", std::move(items)));
  return true;
}

bool WorkspaceActionContext::OpenArgumentPicker(ActionId id) {
  switch (id) {
    case ActionId::RemoteUnforwardPort: {
      RemoteHostService* hosts = RemoteHosts();
      if (hosts == nullptr) {
        return false;
      }
      std::vector<QuickPickItem> items;
      for (const RemoteHostService::ForwardedPort& port : hosts->ForwardedPorts()) {
        items.push_back(QuickPickItem{
            .value = "remote-unforward-port " + std::to_string(port.host_port) + " " + QuoteCommandArg(port.host),
            .primary_label = std::to_string(port.host_port) + " \u2192 localhost:" + std::to_string(port.local_port),
            .secondary_label = port.host});
      }
      services_.quick_pick.Open(
          QuickPickService::CommandChoices("Stop Forwarding a Port", "forwarded ports", std::move(items)));
      return true;
    }
    case ActionId::RemoteRemoveMirror: {
      RemoteHostService* hosts = RemoteHosts();
      if (hosts == nullptr) {
        return false;
      }
      std::vector<QuickPickItem> items;
      for (const project::ProjectId& mirror : hosts->RemovableMirrors()) {
        items.push_back(QuickPickItem{.value = "remote-remove-mirror " + QuoteCommandArg(mirror.IoRoot().string()),
                                      .primary_label = mirror.Label(),
                                      .secondary_label = mirror.Location()});
      }
      services_.quick_pick.Open(
          QuickPickService::CommandChoices("Remove Mirror", "mirrors", std::move(items)));
      return true;
    }
    case ActionId::ShowOutput: {
      std::vector<QuickPickItem> items;
      for (const WorkspaceOutputChannels::ChannelInfo& channel : services_.output_channels.Channels()) {
        items.push_back(QuickPickItem{.value = "show-output " + QuoteCommandArg(channel.id),
                                      .primary_label = channel.label,
                                      .secondary_label = channel.id});
      }
      services_.quick_pick.Open(QuickPickService::CommandChoices("Show Output Channel", "channels", std::move(items)));
      return true;
    }
    case ActionId::TabToGroup: {
      if (state_.editor_groups.size() < 2) {
        return false;
      }
      std::vector<QuickPickItem> items;
      for (std::size_t g = 0; g < state_.editor_groups.size(); ++g) {
        if (g == state_.focused_group_index) {
          continue;
        }
        const EditorGroup& group = state_.editor_groups[g];
        items.push_back(QuickPickItem{
            .value = "tab-to-group " + std::to_string(g + 1),
            .primary_label = "Group " + std::to_string(g + 1),
            .secondary_label = group.has_active_tab() ? group.active_tab().title : std::string("empty"),
        });
      }
      services_.quick_pick.Open(QuickPickService::CommandChoices("Move Tab to Group", "groups", std::move(items)));
      return true;
    }
    case ActionId::CompareFiles: {
      const editor::TextViewport* viewport =
          services_.editor_tabs.ActiveEditorViewport();
      if (viewport == nullptr || viewport->path().empty() || !HasProjectRoot()) {
        return false;
      }
      ShowFileFinder();
      state_.overlay.workflow.file_finder_compare_left = viewport->path();
      state_.overlay.workflow.file_finder_compare_title =
          "Compare " + viewport->path().filename().string() + " With\u2026";
      return true;
    }
    case ActionId::BreakpointSet:
    case ActionId::BreakpointRemove:
    case ActionId::BreakpointEnable:
    case ActionId::BreakpointDisable:
    case ActionId::BreakpointCondition:
    case ActionId::BreakpointHitCondition:
    case ActionId::BreakpointLogMessage: {
      const editor::TextViewport* viewport =
          services_.editor_tabs.ActiveEditorViewport();
      const ActionSpec* spec = FindWorkspaceActionSpec(id);
      if (viewport == nullptr || viewport->path().empty() || spec == nullptr) {
        return false;
      }
      std::string prefill = QuoteCommandArg(viewport->path().string()) + " " +
                            std::to_string(viewport->cursor_line() + 1);
      if (id != ActionId::BreakpointRemove && id != ActionId::BreakpointEnable && id != ActionId::BreakpointDisable) {
        prefill += " ";
      }
      OpenCommandArgumentsPrompt(spec->command_name, std::move(prefill));
      return true;
    }
    default:
      return false;
  }
}

bool WorkspaceActionContext::OpenOptionalArgumentPicker(ActionId id) {
  switch (id) {
    case ActionId::RemoteShowLog:
    case ActionId::RemoteShowStatus:
    case ActionId::RemoteStopServer:
    case ActionId::RemoteRestartServer:
    case ActionId::RemoteReconnect:
    case ActionId::RemoteDisconnect: {
      const ActionSpec* spec = FindWorkspaceActionSpec(id);
      if (spec == nullptr) {
        return false;
      }
      std::string_view title = spec->label;
      if (title.starts_with("Remote: ")) {
        title.remove_prefix(8);
      }
      return OpenHostPick(title, spec->command_name);
    }
    case ActionId::RemoteOpenFolder:
      return OpenRecentRemoteFolderPick();
    default:
      return false;
  }
}

bool WorkspaceActionContext::OpenFileHistoryPick(
    const std::vector<project::remote::FileVersionHistory::Version>& versions, std::string_view file_name) {
  if (versions.empty()) {
    return false;
  }
  const std::uint64_t now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
          .count());
  std::vector<QuickPickItem> items;
  items.reserve(versions.size());
  for (const project::remote::FileVersionHistory::Version& version : versions) {
    const std::uint64_t age = now > version.replaced_at ? now - version.replaced_at : 0;
    items.push_back(QuickPickItem{
        .value = "remote-file-history " + version.hash.Hex().substr(0, 12),
        .primary_label = project::remote::FormatLocalTime(version.replaced_at),
        .secondary_label = "replaced " + project::remote::FormatAge(std::chrono::seconds(age)) + " ago"});
  }
  services_.quick_pick.Open(QuickPickService::CommandChoices("File History: " + std::string(file_name), "versions",
                                                             std::move(items)));
  return true;
}

bool WorkspaceActionContext::OpenWorktreePick() {
  if (state_.root.empty() || !operations_.run_off_shell_thread) {
    return false;
  }
  QuickPickState pick = QuickPickService::CommandChoices("Switch Worktree", "worktrees", {});
  pick.loading = true;
  services_.quick_pick.Open(std::move(pick));
  std::string open_command = "project-open";
  std::string target_prefix;
  std::string current_root = state_.root.string();
  if (RemoteHostService* hosts = RemoteHosts(); hosts != nullptr) {
    if (const std::optional<RemoteHostService::ProjectSnapshot> remote = hosts->SnapshotOf(state_.root)) {
      open_command = "remote-open";
      target_prefix = remote->host + ":";
      current_root = remote->host_root;
    }
  }
  auto worktrees = std::make_shared<std::vector<project::GitWorktree>>();
  operations_.run_off_shell_thread(
      [root = state_.root, launcher = state_.shared_launcher(), worktrees](const util::CancellationToken& cancel) {
        *worktrees = project::ListGitWorktreesWithState(root, *launcher, cancel);
      },
      [this, opened = services_.quick_pick.open_count(), worktrees, open_command = std::move(open_command),
       target_prefix = std::move(target_prefix), current_root = std::move(current_root)]() {
        if (services_.quick_pick.open_count() != opened) {
          return;
        }
        if (worktrees->empty()) {
          services_.quick_pick.Fail(QuickPickKind::RunCommand, "No working trees: not a git repository");
          return;
        }
        (void)services_.quick_pick.DeliverItems(
            QuickPickKind::RunCommand,
            BuildWorktreePickItems(*worktrees, current_root, open_command, target_prefix));
      },
      std::source_location::current());
  return true;
}

bool WorkspaceActionContext::OpenCommitPick() {
  if (state_.root.empty() || !operations_.run_off_shell_thread) {
    return false;
  }
  QuickPickState pick = QuickPickService::CommandChoices("Review Commit", "commits", {});
  pick.loading = true;
  services_.quick_pick.Open(std::move(pick));
  auto commits = std::make_shared<std::vector<project::GitCommitEntry>>();
  operations_.run_off_shell_thread(
      [root = state_.root, launcher = state_.shared_launcher(), commits](const util::CancellationToken&) {
        *commits = project::CollectGitRecentCommits(root, *launcher, 100);
      },
      [this, opened = services_.quick_pick.open_count(), commits]() {
        if (services_.quick_pick.open_count() != opened) {
          return;
        }
        if (commits->empty()) {
          services_.quick_pick.Fail(QuickPickKind::RunCommand, "No commits: not a git repository, or no commit yet");
          return;
        }
        (void)services_.quick_pick.DeliverItems(
            QuickPickKind::RunCommand, BuildCommitPickItems(*commits));
      },
      std::source_location::current());
  return true;
}

bool WorkspaceActionContext::OpenHostPick(std::string_view title, std::string_view command_line) {
  RemoteHostService* hosts = RemoteHosts();
  if (hosts == nullptr) {
    return false;
  }
  std::vector<std::string> open = hosts->OpenHosts();
  if (open.size() < 2) {
    return false;
  }
  std::vector<QuickPickItem> items;
  for (std::string& host : open) {
    items.push_back(QuickPickItem{.value = std::string(command_line) + " " + QuoteCommandArg(host),
                                  .primary_label = std::move(host)});
  }
  services_.quick_pick.Open(QuickPickService::CommandChoices(std::string(title), "hosts", std::move(items)));
  return true;
}

bool WorkspaceActionContext::OpenRecentRemoteFolderPick() {
  RemoteHostService* hosts = RemoteHosts();
  if (hosts == nullptr) {
    return false;
  }
  const std::vector<project::ProjectId> recent = hosts->RecentFolders();
  if (recent.empty()) {
    return false;
  }
  std::vector<QuickPickItem> items;
  items.reserve(recent.size() + 1);
  for (const project::ProjectId& id : recent) {
    items.push_back(QuickPickItem{.value = "remote-open " + QuoteCommandArg(id.Location()),
                                  .primary_label = id.Label(),
                                  .secondary_label = id.Location()});
  }
  items.push_back(QuickPickItem{.value = "remote-open",
                                .primary_label = "Enter a host and folder\u2026",
                                .secondary_label = "[user@]host[:port]:/path"});
  services_.quick_pick.Open(QuickPickService::CommandChoices("Open Folder on Host", "folders", std::move(items)));
  return true;
}

bool WorkspaceActionContext::OverlayVisible() const {
  return state_.overlay.visible;
}

void WorkspaceActionContext::DismissOverlay() {
  operations_.dismiss_overlay();
}

void WorkspaceActionContext::OpenToolTab(TabEntry::Kind kind) {
  operations_.open_tool_tab(kind);
}

void WorkspaceActionContext::OpenAbout() {
  operations_.open_about();
}

void WorkspaceActionContext::ToggleStatusBar() {
  operations_.toggle_status_bar();
}

void WorkspaceActionContext::ToggleLayoutMode() {
  operations_.toggle_layout_mode();
}

void WorkspaceActionContext::ShowProjectSearchSidebar(std::string query) {
  services_.sidebar.ShowSearch(std::move(query), true);
}

void WorkspaceActionContext::ScopeProjectSearchTo(std::string include_globs) {
  ProjectSearchState& search = state_.overlay.workflow.project_search;
  search.include_globs.SetText(std::move(include_globs));
  search.scope_expanded = true;
}

void WorkspaceActionContext::ShowProjectReplace(std::string query) {
  services_.sidebar.ShowSearch(std::move(query), true);
  BeginProjectSearchEdit(ProjectSearchEditField::Replace);
}

void WorkspaceActionContext::BeginProjectSearchEdit(ProjectSearchEditField field) {
  util::InvokeIfSet(operations_.begin_project_search_edit, field);
}

void WorkspaceActionContext::ApplyProjectSearchViewCommand(ActionId id) {
  if (ActiveSidebarMode() != SidebarMode::Search) {
    services_.sidebar.ShowSearch({}, false);
  }
  auto& search = state_.overlay.workflow.project_search;
  switch (id) {
    case ActionId::ProjectSearchToggleCountAll:
      search.options.count_all_matches = !search.options.count_all_matches;
      break;
    case ActionId::ProjectSearchToggleDetails:
      search.scope_expanded = !search.scope_expanded;
      operations_.request_frame();
      return;
    default:
      break;
  }
  util::InvokeIfSet(operations_.refresh_project_search);
}

std::string WorkspaceActionContext::OpenGitCommitWorkflow() {
  if (!operations_.can_open_git_commit || !operations_.can_open_git_commit()) {
    return std::string(kCommitNeedsStagedChanges);
  }
  return operations_.open_git_commit_workflow && operations_.open_git_commit_workflow()
             ? std::string{}
             : "Commit is unavailable";
}

std::string WorkspaceActionContext::RequestGitCommit(project::CommitOperationKind operation) {
  return operations_.request_git_commit ? operations_.request_git_commit(operation) : "Commit is unavailable";
}

project::GitRepositoryState WorkspaceActionContext::GitState() const {
  return services_.git_repository.CurrentState();
}

bool WorkspaceActionContext::FindLspReferences(std::string* error_message) {
  return services_.assist.navigation().FindReferences(error_message);
}

void WorkspaceActionContext::OpenWorkspaceSymbolPicker(std::string query) {
  services_.quick_pick.Open(QuickPickService::WorkspaceSymbols(query));
}

bool WorkspaceActionContext::OpenNotePicker(std::string query) {
  if (!HasProjectRoot()) {
    return false;
  }
  services_.quick_pick.Open(QuickPickService::Notes(query));
  return true;
}

bool WorkspaceActionContext::ShowCallHierarchy(bool incoming, std::string* error_message) {
  return operations_.show_call_hierarchy(incoming, error_message);
}

bool WorkspaceActionContext::DiscoverTestsForActiveBuffer(std::string* error_message) {
  return operations_.discover_tests_for_active_buffer(error_message);
}

bool WorkspaceActionContext::RunTests(const std::vector<std::string>& test_ids,
                                      std::string* error_message) {
  return operations_.run_tests(test_ids, error_message);
}

bool WorkspaceActionContext::RunAllDiscoveredTests(std::string* error_message) {
  return operations_.run_all_discovered_tests(error_message);
}

bool WorkspaceActionContext::ActiveTabIsCompare() const {
  return state_.focused_group().active_compare() != nullptr;
}

bool WorkspaceActionContext::ActiveTabIsBranchReview() const {
  const CompareTabState* tab =
      operations_.active_compare_tab != nullptr ? operations_.active_compare_tab() : nullptr;
  return tab != nullptr && CompareTabTakesReviewMarks(*tab);
}

std::string WorkspaceActionContext::SendReviewComments(const std::filesystem::path& scope, ReviewCommentsTo to) {
  return services_.compare_review.SendComments(
      scope, CompareReviewService::SendOperations{
                 .run_off_shell_thread = operations_.run_off_shell_thread,
                 .diff_syntax_of_path = operations_.diff_syntax_of_path,
                 .deliver =
                     [this, to](std::string text) -> std::string {
                       if (to == ReviewCommentsTo::Clipboard) {
                         return WriteClipboardText(text) ? std::string() : "Could not copy the review comments";
                       }
                       return TypeIntoActiveTerminal(std::move(text)) ? std::string()
                                                                      : "No terminal is running to take the notes";
                     },
                 .report =
                     [this](std::string refusal) {
                       if (operations_.notify) {
                         operations_.notify(NotificationService::Tone::Warning, std::move(refusal));
                       }
                     },
             });
}

std::filesystem::path WorkspaceActionContext::ReviewCommentMenuScope() const {
  return workspace::ReviewCommentMenuScope(services_.menus.tree_context_menu());
}

bool WorkspaceActionContext::ActiveTabIsMerge() const {
  return state_.focused_group().active_merge() != nullptr;
}

bool WorkspaceActionContext::StepDiagnostic(int delta, std::string* error_message) {
  editor::TextViewport* viewport = operations_.active_navigable_viewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return util::Fail(error_message, "No active file");
  }
  const std::vector<editor::PublishedDiagnostic>* diagnostics =
      state_.diagnostics_store.FindByPath(viewport->path());
  if (diagnostics == nullptr || diagnostics->empty()) {
    return util::Fail(error_message, "No problems in this file");
  }
  const editor::TextPosition caret{viewport->cursor_line(), viewport->cursor_column()};
  const auto before = [](const editor::TextPosition& a, const editor::TextPosition& b) {
    return a.line < b.line || (a.line == b.line && a.column < b.column);
  };
  const editor::PublishedDiagnostic* target = nullptr;
  const editor::PublishedDiagnostic* wrap = nullptr;
  for (const editor::PublishedDiagnostic& diagnostic : *diagnostics) {
    const editor::TextPosition& start = diagnostic.range.start;
    if (delta > 0) {
      if (before(caret, start) && (target == nullptr || before(start, target->range.start))) {
        target = &diagnostic;
      }
      if (wrap == nullptr || before(start, wrap->range.start)) wrap = &diagnostic;
    } else {
      if (before(start, caret) && (target == nullptr || before(target->range.start, start))) {
        target = &diagnostic;
      }
      if (wrap == nullptr || before(wrap->range.start, start)) wrap = &diagnostic;
    }
  }
  if (target == nullptr) target = wrap;
  viewport->JumpCursorTo(target->range.start.line, target->range.start.column);
  NotifyEditorCaretMoved();
  NotifyDiagnostic(*target);
  return true;
}

std::string WorkspaceActionContext::SingleLineSelectionText() {
  const editor::TextViewport* viewport = operations_.active_navigable_viewport();
  if (viewport == nullptr) {
    return {};
  }
  const auto selection = viewport->selection_range();
  if (!selection.has_value() || selection->start.line != selection->end.line) {
    return {};
  }
  return viewport->SelectedText();
}

void WorkspaceActionContext::NotifyDiagnostic(const editor::PublishedDiagnostic& diagnostic) {
  const NotificationService::Tone tone =
      diagnostic.severity == editor::DiagnosticSeverity::Error     ? NotificationService::Tone::Error
      : diagnostic.severity == editor::DiagnosticSeverity::Warning ? NotificationService::Tone::Warning
                                                                    : NotificationService::Tone::Info;
  Notify(tone, diagnostic.message);
}

std::optional<editor::PublishedDiagnostic> WorkspaceActionContext::ProblemInFiles(int delta) {
  std::vector<editor::PublishedDiagnostic> all = state_.diagnostics_store.SnapshotAll();
  if (all.empty()) {
    return std::nullopt;
  }
  const editor::TextViewport* viewport = operations_.active_navigable_viewport();
  std::filesystem::path here_path;
  editor::TextPosition here{};
  if (viewport != nullptr && !viewport->path().empty()) {
    const auto* in_file = state_.diagnostics_store.FindByPath(viewport->path());
    here_path = in_file != nullptr && !in_file->empty() ? in_file->front().path : viewport->path();
    here = {viewport->cursor_line(), viewport->cursor_column()};
  }
  const auto after_here = [&](const editor::PublishedDiagnostic& d) {
    if (d.path.native() != here_path.native()) {
      return here_path.native() < d.path.native();
    }
    return here.line < d.range.start.line ||
           (here.line == d.range.start.line && here.column < d.range.start.column);
  };
  const auto before_here = [&](const editor::PublishedDiagnostic& d) {
    if (d.path.native() != here_path.native()) {
      return d.path.native() < here_path.native();
    }
    return d.range.start.line < here.line ||
           (d.range.start.line == here.line && d.range.start.column < here.column);
  };
  if (delta > 0) {
    const auto next = std::find_if(all.begin(), all.end(), after_here);
    return next != all.end() ? *next : all.front();
  }
  const auto previous = std::find_if(all.rbegin(), all.rend(), before_here);
  return previous != all.rend() ? *previous : all.back();
}

void WorkspaceActionContext::StepBufferSearch(int delta) {
  auto& buffer_search = state_.overlay.workflow.buffer_search;
  if (buffer_search.query.text().empty()) {
    operations_.open_buffer_search();
    return;
  }
  const bool widget_open = state_.overlay.visible &&
                           (state_.overlay.mode == OverlayMode::BufferSearch ||
                            state_.overlay.mode == OverlayMode::BufferReplace);
  if (!widget_open) {
    const editor::TextViewport* viewport = services_.editor_tabs.ActiveEditorViewport();
    std::optional<editor::TextPosition> caret_before;
    if (viewport != nullptr) {
      caret_before = viewport->selection_range().has_value()
                         ? viewport->selection_range()->start
                         : editor::TextPosition{viewport->cursor_line(), viewport->cursor_column()};
    }
    operations_.refresh_buffer_search();
    if (buffer_search.matches.empty()) {
      return;
    }
    const editor::SelectionRange& current = buffer_search.matches[buffer_search.selected_index];
    const bool on_current = caret_before.has_value() && caret_before->line == current.start.line &&
                            caret_before->column == current.start.column;
    if (!on_current && delta > 0) {
      operations_.reveal_buffer_search_match(current);
      return;
    }
  }
  operations_.move_buffer_search_selection(delta);
}

void WorkspaceActionContext::OpenBufferSearch(std::string query) {
  operations_.open_buffer_search();
  if (!query.empty()) {
    state_.overlay.workflow.buffer_search.query.SetText(std::move(query));
    operations_.refresh_buffer_search();
  }
}

void WorkspaceActionContext::OpenBufferReplace() {
  operations_.open_buffer_replace();
}

std::filesystem::path WorkspaceActionContext::ResolveComparePath(
    const std::filesystem::path& requested_path,
    ActionSource source) const {
  if (!requested_path.empty()) {
    return requested_path;
  }
  if (source == ActionSource::ContextMenu) {
    return operations_.resolve_tree_action_path(source);
  }
  if (const editor::TextViewport* viewport = services_.editor_tabs.ActiveEditorViewport();
      viewport != nullptr && !viewport->path().empty()) {
    return viewport->path().lexically_normal();
  }
  if (const CompareTabState* compare = operations_.active_compare_tab(); compare != nullptr && !compare->path.empty()) {
    return compare->path.lexically_normal();
  }
  if (state_.sidebar.visible && ActiveSidebarMode() == SidebarMode::Tree) {
    const auto& entries = state_.directory_tree.entries();
    if (state_.directory_tree.selected_index() < entries.size() &&
        !entries[state_.directory_tree.selected_index()].is_directory) {
      return entries[state_.directory_tree.selected_index()].path.lexically_normal();
    }
  }
  return {};
}

void WorkspaceActionContext::OpenComparePickerForPath(const std::filesystem::path& path,
                                                      const std::string& commit_spec) {
  services_.compare_merge.interactions().OpenPickerForPath(path, commit_spec);
}

void WorkspaceActionContext::OpenHeadComparison(const std::filesystem::path& path) {
  state_.overlay.workflow.compare_picker.path = path.lexically_normal();
  services_.compare_merge.diff_tabs().OpenComparison(project::GitCommitEntry{
      .hash = "HEAD",
      .short_hash = "HEAD",
      .subject = "HEAD",
      .author = {},
      .relative_date = {},
  });
}

std::optional<CompareInput> WorkspaceActionContext::ResolveCurrentCompareInput(
    ActionSource source, bool* from_file, std::string* error) const {
  const auto fail = [&](std::string message) -> std::optional<CompareInput> {
    util::SetError(error, std::move(message));
    return std::nullopt;
  };
  const auto read_file = [&](const std::filesystem::path& path) -> std::optional<CompareInput> {
    if (from_file != nullptr) {
      *from_file = true;
    }
    auto input = ReadFileCompareInput(path, true);
    if (!input.has_value()) {
      return fail("Cannot compare (unreadable or binary file): " + path.string());
    }
    return input;
  };

  if (source == ActionSource::ContextMenu) {
    const std::filesystem::path path =
        operations_.resolve_tree_action_path ? operations_.resolve_tree_action_path(source)
                                              : std::filesystem::path{};
    if (path.empty()) {
      return fail("No file selected to compare");
    }
    return read_file(path);
  }

  {
    const TabEntry::EditorTabState* editor_tab = services_.editor_tabs.ActiveEditorTab();
    const bool stands_in_for_unread_content = editor_tab != nullptr && editor_tab->content_pending();
    if (editor::TextViewport* viewport = services_.editor_tabs.ActiveEditorViewport();
        viewport != nullptr && !viewport->is_placeholder() && !stands_in_for_unread_content) {
      const std::filesystem::path path = viewport->path().lexically_normal();
      CompareInput input;
      input.content = compare::MakeCompareText(viewport->SerializeDocumentText());
      input.path = path;
      input.label = path.empty() ? std::string("Untitled") : path.filename().string();
      input.editable = !path.empty();
      if (from_file != nullptr) {
        *from_file = false;
      }
      return input;
    }
  }

  const std::filesystem::path path = ResolveComparePath({}, source);
  if (!path.empty()) {
    return read_file(path);
  }
  return fail("No file or buffer selected to compare");
}

std::string WorkspaceActionContext::CompareFiles(const std::filesystem::path& left_path,
                                                 const std::filesystem::path& right_path) {
  auto left = ReadFileCompareInput(left_path, false);
  if (!left.has_value()) {
    return "Cannot read left file: " + left_path.string();
  }
  auto right = ReadFileCompareInput(right_path, true);
  if (!right.has_value()) {
    return "Cannot read right file: " + right_path.string();
  }
  if (!services_.compare_merge.diff_tabs().OpenPlainComparison(std::move(*left), std::move(*right))) {
    return "Failed to open comparison";
  }
  return {};
}

std::string WorkspaceActionContext::SelectForCompare(ActionSource source) {
  bool from_file = false;
  std::string error;
  auto input = ResolveCurrentCompareInput(source, &from_file, &error);
  if (!input.has_value()) {
    return error;
  }
  const std::string label = input->label;
  state_.compare_selection = std::move(*input);
  state_.compare_selection_from_file = from_file;
  if (operations_.notify) {
    operations_.notify(NotificationService::Tone::Info, "Selected '" + label + "' for compare");
  }
  return {};
}

std::string WorkspaceActionContext::CompareWithSelected(ActionSource source) {
  if (!state_.compare_selection.has_value()) {
    return "Nothing selected — use 'Select for Compare' first";
  }
  CompareInput stashed = *state_.compare_selection;
  if (state_.compare_selection_from_file && !stashed.path.empty()) {
    if (auto fresh = ReadFileCompareInput(stashed.path, stashed.editable); fresh.has_value()) {
      fresh->label = stashed.label;
      stashed = std::move(*fresh);
    }
  }
  bool from_file = false;
  std::string error;
  auto current = ResolveCurrentCompareInput(source, &from_file, &error);
  if (!current.has_value()) {
    return error;
  }
  if (!services_.compare_merge.diff_tabs().OpenPlainComparison(std::move(stashed), std::move(*current))) {
    return "Failed to open comparison";
  }
  return {};
}

std::string WorkspaceActionContext::CompareWithClipboard(ActionSource source) {
  bool from_file = false;
  std::string error;
  auto current = ResolveCurrentCompareInput(source, &from_file, &error);
  if (!current.has_value()) {
    return error;
  }
  std::optional<std::string> clip =
      services_.clipboard.Read();
  if (!clip.has_value() || clip->empty()) {
    return "Clipboard is empty";
  }
  CompareInput clipboard_input{
      .content = compare::MakeCompareText(std::move(*clip)),
      .label = "Clipboard",
      .path = {},
      .editable = false,
  };
  if (!services_.compare_merge.diff_tabs().OpenPlainComparison(std::move(clipboard_input), std::move(*current))) {
    return "Failed to open comparison";
  }
  return {};
}

void WorkspaceActionContext::MarkBranchFileReviewed() {
  services_.compare_review.SetActiveFileReviewed(true);
}

void WorkspaceActionContext::UnmarkBranchFileReviewed() {
  services_.compare_review.SetActiveFileReviewed(false);
}

void WorkspaceActionContext::MarkBranchHunkReviewed() {
  services_.compare_review.SetSelectedHunkReviewed(true);
}

void WorkspaceActionContext::UnmarkBranchHunkReviewed() {
  services_.compare_review.SetSelectedHunkReviewed(false);
}

bool WorkspaceActionContext::ClearBranchReviewState() {
  return services_.compare_review.ClearReview();
}

void WorkspaceActionContext::EditBranchReviewNote(std::string note_text) {
  services_.compare_review.EditSelectedNote(note_text);
}

void WorkspaceActionContext::AddReviewComment() {
  services_.compare_review.OpenLineCommentPrompt();
}

bool WorkspaceActionContext::ApplyGitSelectedRanges(GitRangeVerb verb) {
  return operations_.apply_git_selected_ranges != nullptr &&
         operations_.apply_git_selected_ranges(verb);
}

void WorkspaceActionContext::OpenMergeEditor(const std::filesystem::path& base_path,
                                             const std::filesystem::path& incoming_path,
                                             const std::filesystem::path& current_path,
                                             const std::filesystem::path& output_path) {
  services_.compare_merge.diff_tabs().OpenMergeEditor(base_path, incoming_path, current_path, output_path);
}

namespace {

ReviewOpenOutcome FinishReviewOutcome(ProjectWorkspaceState& state,
                                      const WorkspaceActionContext::Operations& operations,
                                      ReviewOpenOutcome outcome) {
  if (outcome.pending) {
    return outcome;
  }
  state.panel.feedback.text = outcome.message;
  if (operations.notify && !outcome.message.empty()) {
    operations.notify(outcome.ok ? NotificationService::Tone::Info
                                 : NotificationService::Tone::Warning,
                      outcome.message);
  }
  return outcome;
}

}

ReviewOpenOutcome WorkspaceActionContext::ReviewConflicts() {
  if (!operations_.open_conflict_review) {
    return {false, "review-conflicts: unavailable"};
  }
  return FinishReviewOutcome(state_, operations_, operations_.open_conflict_review());
}

ReviewOpenOutcome WorkspaceActionContext::ReviewBranch(const std::string& ref) {
  if (!operations_.open_branch_review) {
    return {false, "review-branch: unavailable"};
  }
  return FinishReviewOutcome(state_, operations_, operations_.open_branch_review(ref));
}

ReviewOpenOutcome WorkspaceActionContext::ReviewCheckpoint() {
  if (!operations_.open_checkpoint_review) {
    return {false, "review-checkpoint: unavailable"};
  }
  return FinishReviewOutcome(state_, operations_, operations_.open_checkpoint_review());
}

ReviewOpenOutcome WorkspaceActionContext::MarkReviewCheckpoint() {
  if (!operations_.mark_review_checkpoint) {
    return {false, "review-checkpoint-mark: unavailable"};
  }
  return FinishReviewOutcome(state_, operations_, operations_.mark_review_checkpoint());
}

ReviewOpenOutcome WorkspaceActionContext::ReviewCommit(const std::string& ref) {
  if (!operations_.open_commit_review) {
    return {false, "review-commit: unavailable"};
  }
  return FinishReviewOutcome(state_, operations_, operations_.open_commit_review(ref));
}

bool WorkspaceActionContext::OpenPath(const std::filesystem::path& path,
                                      std::string* error_message) {
  if (!operations_.open_file_in_new_tab) {
    operations_.open_file(path);
    return true;
  }
  if (operations_.open_file_in_new_tab(path)) {
    return true;
  }
  if (error_message != nullptr) {
    *error_message =
        OpenTabCount() >= kMaxOpenTabsPerGroup
            ? "Cannot open " + path.string() + ": this editor group already holds " +
                  std::to_string(kMaxOpenTabsPerGroup) + " tabs"
            : "Cannot open " + path.string();
  }
  return false;
}

bool WorkspaceActionContext::OpenPathInNewTab(const std::filesystem::path& path) {
  return operations_.open_file_in_new_tab(path);
}

bool WorkspaceActionContext::OpenUntitledTab() {
  return services_.editor_tabs.OpenUntitled();
}

std::optional<std::size_t> WorkspaceActionContext::FindTabIndexBySpecifier(
    std::string_view specifier,
    std::string* error_message) const {
  return services_.editor_tabs.FindIndexBySpecifier(specifier, error_message);
}

void WorkspaceActionContext::ActivateTab(std::size_t index) {
  operations_.activate_tab(index);
}

bool WorkspaceActionContext::HasOpenTabs() const {
  return !state_.focused_group().open_tabs.empty();
}

std::size_t WorkspaceActionContext::OpenTabCount() const {
  return state_.focused_group().open_tabs.size();
}

std::size_t WorkspaceActionContext::ActiveTabIndex() const {
  return state_.focused_group().active_tab_index;
}

void WorkspaceActionContext::MoveActiveTabTo(std::size_t index) {
  operations_.move_active_tab_to(index);
}

std::optional<DeferredTabHandle> WorkspaceActionContext::TakeRecentlyClosedEditor() {
  auto& closed = state_.recently_closed_editors;
  while (!closed.empty()) {
    DeferredTabHandle entry = std::move(closed.back());
    closed.pop_back();
    std::error_code error;
    if (std::filesystem::is_regular_file(entry.path, error) && !error) {
      return entry;
    }
  }
  return std::nullopt;
}

bool WorkspaceActionContext::ReopenActiveTab() {
  return services_.editor_tabs.ReopenActive();
}

bool WorkspaceActionContext::SaveTabDeferred(std::size_t index) {
  return operations_.save_tab_deferred ? operations_.save_tab_deferred(index)
                                       : operations_.save_tab(index);
}

SaveAllOutcome WorkspaceActionContext::SaveAllDirtyTabs() {
  return operations_.save_all_dirty_tabs ? operations_.save_all_dirty_tabs() : SaveAllOutcome{};
}

bool WorkspaceActionContext::RevertActiveFile() {
  return operations_.revert_active_file && operations_.revert_active_file();
}

bool WorkspaceActionContext::SaveTabAs(std::size_t index, const std::filesystem::path& path,
                                       std::string* error) {
  if (!operations_.save_tab_as) {
    return util::Fail(error, "Save As is unavailable");
  }
  return operations_.save_tab_as(index, path, error);
}

void WorkspaceActionContext::OpenSaveAsPrompt(std::string initial) {
  if (operations_.open_prompt_surface) {
    operations_.open_prompt_surface(PromptSurfaceState::Action::SaveAs,
                                    PromptSurfaceState::Kind::TextInput, ProjectRoot(),
                                    std::move(initial));
  }
}

void WorkspaceActionContext::ResetCaretBlink() {
  operations_.reset_caret_blink();
}

bool WorkspaceActionContext::SplitEditorGroup(EditorSplitOrientation orientation,
                                              const std::filesystem::path& path,
                                              std::string* error_message) {
  const char* refusal = ActiveTabIsCompare() || ActiveTabIsMerge()
                            ? "A diff or merge tab cannot be split: split from an editor tab"
                        : state_.editor_split.full() ? "No room for another editor group"
                                                     : nullptr;
  if (refusal != nullptr) {
    return util::Fail(error_message, refusal);
  }
  const bool open_path = !path.empty();
  editor::TextViewport opened_view;
  if (open_path && !services_.editor_tabs.OpenEditorViewForPath(path, opened_view)) {
    return util::Fail(error_message, "Failed to open file: " + path.string());
  }
  if (!services_.editor_tabs.SplitEditorGroup(orientation)) {
    return util::Fail(error_message, "No room for another editor group");
  }
  if (open_path && !operations_.replace_active_editor_view(opened_view)) {
    return util::Fail(error_message, "Failed to open in the split: " + path.string());
  }
  return true;
}

bool WorkspaceActionContext::ToggleMarkdownView(std::string* error_message) {
  switch (services_.editor_tabs.ToggleMarkdownView()) {
    case TabCoordinator::MarkdownViewToggle::Opened:
    case TabCoordinator::MarkdownViewToggle::Closed:
      return true;
    case TabCoordinator::MarkdownViewToggle::NotMarkdown:
      return util::Fail(error_message, "The reading view is for Markdown documents");
    case TabCoordinator::MarkdownViewToggle::Unsaved:
      return util::Fail(error_message, "Save the document to open its reading view");
    case TabCoordinator::MarkdownViewToggle::NoRoom:
      return util::Fail(error_message, "No room for the reading view beside this document");
  }
  return false;
}

bool WorkspaceActionContext::FocusOtherGroup() {
  return services_.editor_tabs.FocusOtherGroup();
}

bool WorkspaceActionContext::CloseEditorGroup() {
  return operations_.close_editor_group();
}

void WorkspaceActionContext::RequestCloseTab(std::size_t index) {
  operations_.request_close_tab(index);
}

void WorkspaceActionContext::RequestCloseTabs(std::vector<std::size_t> indices) {
  operations_.request_close_tabs(std::move(indices));
}

void WorkspaceActionContext::CloseAllTabs() {
  operations_.close_all_tabs();
}

bool WorkspaceActionContext::ExecuteLineNavigation(const LineNavigationRequest& request,
                                                   bool relative) {
  editor::TextViewport* viewport = operations_.active_navigable_viewport();
  if (viewport == nullptr) {
    return false;
  }

  const auto line_count = static_cast<long long>(std::max<std::size_t>(1, viewport->line_count()));
  const long long asked = std::clamp(request.requested_line, -line_count, line_count);
  const long long target = relative ? static_cast<long long>(viewport->cursor_line()) + asked : asked - 1;
  const auto line = static_cast<std::size_t>(std::clamp(target, 0LL, line_count - 1));
  std::size_t byte_column = 0;
  if (request.column > 0 && line < viewport->line_count()) {
    byte_column = util::Utf8ByteOffsetForCodepointCount(viewport->lines().LineView(line),
                                                        static_cast<std::size_t>(request.column - 1));
  }
  viewport->JumpCursorTo(line, byte_column);
  state_.surface.focus = FocusTarget::Editor;
  operations_.request_frame();
  return true;
}

bool WorkspaceActionContext::RevealPath(const std::filesystem::path& path, const CaretReveal& reveal,
                                        std::string* error_message) {
  if (!OpenPath(path, error_message)) {
    return false;
  }
  if (!services_.editor_tabs.RevealInActiveEditor(reveal)) {
    return util::Fail(error_message, "Cannot place the caret in " + path.string());
  }
  state_.surface.focus = FocusTarget::Editor;
  return true;
}

bool WorkspaceActionContext::MoveActiveTabToGroup(std::size_t to_group,
                                                  std::optional<std::size_t> to_slot) {
  const std::size_t from_group = state_.clamped_focused_group_index();
  if (to_group >= state_.editor_groups.size() || to_group == from_group ||
      !operations_.move_tab_to_group) {
    return false;
  }
  const EditorGroup& source = state_.editor_groups[from_group];
  if (source.active_tab_index >= source.open_tabs.size()) {
    return false;
  }
  const std::size_t slot =
      std::min(to_slot.value_or(state_.editor_groups[to_group].open_tabs.size()),
               state_.editor_groups[to_group].open_tabs.size());
  return operations_.move_tab_to_group(from_group, source.active_tab_index, to_group, slot);
}

void WorkspaceActionContext::SelectAll() {
  if (services_.text_input.SelectAllAtActiveSingleLineSurface()) {
    operations_.reset_caret_blink();
    return;
  }
  if (services_.text_input.HasActiveSingleLineTextSurface()) {
    return;
  }
  if (auto* viewport = operations_.active_navigable_viewport(); viewport != nullptr) {
    viewport->SelectAll();
    operations_.reset_caret_blink();
    operations_.request_frame();
    state_.surface.focus = FocusTarget::Editor;
    return;
  }
}

void WorkspaceActionContext::ApplyUndoRedo(bool redo) {
  util::PerformanceTrace::Scope perf_scope(redo ? "WorkspaceActionContext::Redo"
                                                : "WorkspaceActionContext::Undo");
  auto* viewport = operations_.active_editable_viewport();
  if (viewport == nullptr) {
    return;
  }

  auto* merge_tab = operations_.active_merge_tab();
  const bool viewport_is_merge_result =
      merge_tab != nullptr && viewport == &merge_tab->result_viewport;

  bool changed = false;
  {
    util::PerformanceTrace::Scope scope(redo ? "WorkspaceActionContext::Redo::ViewportRedo"
                                             : "WorkspaceActionContext::Undo::ViewportUndo");
    changed = redo ? viewport->Redo() : viewport->Undo();
  }
  if (changed) {
    assist().snippets().ClearAfterUndo();
  }
  if (!changed) {
    return;
  }

  if (auto* editor_tab = ActiveEditorTab(); editor_tab != nullptr) {
    editor_tab->folding_model->MarkDirty();
  }
  RefreshActiveCompareAfterViewportEdit();
  if (viewport_is_merge_result) {
    util::PerformanceTrace::Scope scope("WorkspaceActionContext::UndoRedo::UpdateMergeTracking");
    operations_.update_merge_tracking_after_viewport_edit(*merge_tab);
  }
  operations_.reset_caret_blink();
  operations_.note_active_editable_edit();
}

void WorkspaceActionContext::Undo() { ApplyUndoRedo(false); }

void WorkspaceActionContext::Redo() { ApplyUndoRedo(true); }

std::string WorkspaceActionContext::CopySelectionText(bool* whole_line) const {
  if (whole_line != nullptr) {
    *whole_line = false;
  }
  if (services_.text_input.HasActiveSingleLineTextSurface()) {
    return services_.text_input.SelectedTextAtActiveSingleLineSurface();
  }
  if (state_.surface.focus == FocusTarget::Panel && TerminalPanelService::HasSelection(state_)) {
    return TerminalPanelService::SelectedText(state_);
  }
  if (const auto* viewport = operations_.active_navigable_viewport(); viewport != nullptr) {
    if (viewport->has_multiple_carets()) {
      if (std::optional<std::string> multi = viewport->MultiCaretSelectedText();
          multi.has_value()) {
        return *multi;
      }
    }
    if (viewport->has_selection()) {
      return viewport->SelectedText();
    }
    if (whole_line != nullptr) {
      *whole_line = true;
    }
    if (std::optional<std::string> lines = viewport->MultiCaretLineTextForClipboard();
        lines.has_value()) {
      return *std::move(lines);
    }
    return viewport->CurrentLineTextForClipboard();
  }
  return {};
}

void WorkspaceActionContext::RememberLineClipboardCopy(std::string_view text, bool whole_line) {
  if (whole_line) {
    project_catalog_.line_clipboard_text.assign(text);
  } else {
    project_catalog_.line_clipboard_text.clear();
  }
}

std::optional<std::string> WorkspaceActionContext::LastTerminalCommandText() const {
  return TerminalPanelService::LastCommandText(state_);
}

std::optional<std::string> WorkspaceActionContext::SelectionTextWithContext() {
  return operations_.selection_text_with_context();
}

std::optional<std::string> WorkspaceActionContext::ActiveEditorReference(bool for_terminal) {
  editor::TextViewport* viewport = ActiveNavigableViewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return std::nullopt;
  }
  std::size_t first_line = viewport->cursor_line();
  std::size_t last_line = first_line;
  if (const std::optional<editor::SelectionRange> range = viewport->selection_range();
      range.has_value() && viewport->has_selection()) {
    first_line = range->start.line;
    last_line = range->end.line;
    if (range->end.column == 0 && last_line > first_line) {
      --last_line;
    }
  }
  const std::filesystem::path path = viewport->path().lexically_normal();
  std::string label = PathEqualsOrWithin(path, state_.root) ? RelativePathLabel(state_.root, path) : std::string();
  if (label.empty()) {
    label = for_terminal ? state_.launcher().ResolveWorkingDirectory(path).string() : path.string();
  }
  return PathLineReference(label, first_line, last_line);
}

bool WorkspaceActionContext::TypeIntoActiveTerminal(std::string text) {
  const TerminalPaneState* pane = state_.active_terminal_pane();
  if (pane == nullptr || !pane->session.running()) {
    return false;
  }
  return services_.terminal_panel.RevealTerminal() && services_.text_input.PasteTextIntoTerminal(std::move(text));
}

void WorkspaceActionContext::CutSelection() {
  if (services_.text_input.CutSelectionAtActiveSingleLineSurface()) {
    operations_.reset_caret_blink();
    return;
  }
  if (services_.text_input.HasActiveSingleLineTextSurface()) {
    return;
  }
  if (auto* viewport = operations_.active_editable_viewport(); viewport != nullptr) {
    const std::optional<std::string> multi_text =
        viewport->has_multiple_carets() ? viewport->MultiCaretSelectedText() : std::nullopt;
    const bool has_selection = viewport->has_selection();
    const std::optional<std::string> multi_line_text =
        (!multi_text.has_value() && !has_selection) ? viewport->MultiCaretLineTextForClipboard()
                                                    : std::nullopt;
    const std::string text =
        multi_text.has_value()
            ? *multi_text
            : (has_selection ? viewport->SelectedText()
                             : (multi_line_text.has_value()
                                    ? *multi_line_text
                                    : viewport->CurrentLineTextForClipboard()));
    if (text.size() > kMaxClipboardExportBytes) {
      if (operations_.notify) {
        operations_.notify(NotificationService::Tone::Warning,
                           "Selection too large to cut");
      }
      return;
    }
    if (!text.empty() && services_.clipboard.Write(text)) {
      operations_.write_primary_selection_text(text);
      RememberLineClipboardCopy(text, !multi_text.has_value() && !has_selection);
      if (multi_text.has_value()) {
        viewport->DeleteMultiCaretSelections();
      } else if (has_selection) {
        viewport->DeleteSelectedText();
      } else {
        viewport->DeleteCurrentLine();
      }
      FinishClipboardEdit();
    }
  }
}

void WorkspaceActionContext::PasteClipboard() {
  std::optional<std::string> clipboard_text = services_.clipboard.Read();
  if ((!clipboard_text.has_value() || clipboard_text->empty()) && PasteClipboardImageIntoNote()) {
    return;
  }
  if (!clipboard_text.has_value()) {
    return;
  }
  const bool line_paste =
      !project_catalog_.line_clipboard_text.empty() &&
      *clipboard_text == project_catalog_.line_clipboard_text &&
      clipboard_text->back() == '\n' &&
      !(state_.surface.focus == FocusTarget::Panel &&
        state_.active_terminal_pane() != nullptr) &&
      !services_.text_input.HasActiveSingleLineTextSurface();
  editor::TextViewport* line_target = nullptr;
  std::size_t line_target_column = 0;
  if (line_paste) {
    if (auto* viewport = operations_.active_editable_viewport();
        viewport != nullptr && !viewport->has_selection() && !viewport->has_multiple_carets()) {
      line_target = viewport;
      line_target_column = viewport->cursor_column();
      viewport->MoveCursorTo(viewport->cursor_line(), 0);
    }
  }
  InsertTextIntoActiveSurface(std::move(*clipboard_text), true);
  if (line_target != nullptr && line_target == operations_.active_editable_viewport() &&
      !line_target->has_multiple_carets()) {
    line_target->MoveCursorTo(line_target->cursor_line(), line_target_column);
  }
}

bool WorkspaceActionContext::PasteClipboardImageIntoNote() {
  if ((state_.surface.focus == FocusTarget::Panel && state_.active_terminal_pane() != nullptr) ||
      services_.text_input.HasActiveSingleLineTextSurface()) {
    return false;
  }
  const editor::TextViewport* viewport = operations_.active_editable_viewport();
  if (viewport == nullptr || !project::notes::IsNote(viewport->path())) {
    return false;
  }
  std::optional<std::string> png = services_.clipboard.ReadPng();
  return png.has_value() && services_.notes.AttachPasted(viewport->path(), std::move(*png));
}

void WorkspaceActionContext::PressKey(SDL_Keycode key, SDL_Keymod modifiers) {
  util::InvokeIfSet(operations_.press_key, key, modifiers);
}

void WorkspaceActionContext::InjectInputEvent(const SDL_Event& event, SDL_Keymod modifiers) {
  util::InvokeIfSet(operations_.inject_input_event, event, modifiers);
}

bool WorkspaceActionContext::CompositionInFlight() const {
  return operations_.composition_in_flight && operations_.composition_in_flight();
}

bool WorkspaceActionContext::ShowHoverAtCaret() {
  return operations_.show_hover_at_caret && operations_.show_hover_at_caret();
}

void WorkspaceActionContext::InsertText(std::string text) {
  InsertTextIntoActiveSurface(std::move(text));
}

void WorkspaceActionContext::InsertTextIntoActiveSurface(std::string text,
                                                         bool distribute_across_carets) {
  constexpr std::size_t kMaxInsertBytes = 64u << 20;
  if (text.size() > kMaxInsertBytes) {
    text.resize(util::PreviousUtf8Boundary(text, kMaxInsertBytes));
  }
  if (state_.surface.focus == FocusTarget::Panel && state_.active_terminal_pane() != nullptr) {
    services_.text_input.PasteTextIntoTerminal(std::move(text));
    return;
  }
  if (services_.text_input.InsertTextAtActiveSurface(text, distribute_across_carets)) {
    return;
  }
  if (auto* viewport = operations_.active_editable_viewport(); viewport != nullptr) {
    if (distribute_across_carets) {
      viewport->PasteText(text);
    } else {
      viewport->InsertText(text);
    }
    FinishClipboardEdit();
  }
}

void WorkspaceActionContext::ReportColorschemeNames() {
  std::string message = "Themes:";
  const std::vector<std::string>& ids = services_.themes.Ids();
  const std::vector<std::string>& names = services_.themes.DisplayNames();
  for (std::size_t i = 0; i < ids.size(); ++i) {
    message += (i == 0 ? " " : ", ") + names[i] + " (" + ids[i] + ")";
  }
  state_.panel.feedback.text = message;
  Notify(NotificationService::Tone::Info, std::move(message));
}

void WorkspaceActionContext::RequestLiveConfigRedraw() {
  util::InvokeIfSet(operations_.note_layout_inputs_changed);
  util::InvokeIfSet(operations_.request_frame);
}

bool WorkspaceActionContext::FocusNotifications() {
  if (!services_.notifications.Focus()) {
    return false;
  }
  operations_.request_frame();
  return true;
}

bool WorkspaceActionContext::CancelSaveWait(std::uint64_t id) {
  return operations_.cancel_save_wait && operations_.cancel_save_wait(id);
}

RemoteHostService* WorkspaceActionContext::RemoteHosts() {
  return operations_.remote_hosts ? &operations_.remote_hosts() : nullptr;
}

bool WorkspaceActionContext::ShowOutputChannel(std::string_view channel_id) {
  return operations_.show_output_channel && operations_.show_output_channel(channel_id);
}

std::optional<NotificationAction> WorkspaceActionContext::TakeNotificationAction(
    std::string_view row, std::string_view action, std::string* error) {
  const std::optional<std::size_t> row_index = services_.notifications.FindRow(row);
  if (!row_index.has_value()) {
    *error = "no notification \"" + std::string(row) + "\"";
    return std::nullopt;
  }
  const std::optional<std::size_t> action_index =
      services_.notifications.FindAction(*row_index, action);
  if (!action_index.has_value()) {
    *error = "notification \"" + std::string(row) + "\" has no action \"" +
             std::string(action) + "\"";
    return std::nullopt;
  }
  operations_.request_frame();
  return services_.notifications.TakeAction(*row_index, *action_index);
}

bool WorkspaceActionContext::ActivateEditorBanner(std::string_view label, std::string* error) {
  if (!operations_.activate_editor_banner) {
    *error = "editor banners are not available";
    return false;
  }
  return operations_.activate_editor_banner(label, error);
}

void WorkspaceActionContext::ToggleWindowFullscreen() {
  util::InvokeIfSet(operations_.request_toggle_fullscreen);
}

bool WorkspaceActionContext::ApplyColorscheme(std::string_view name) {
  if (!services_.persistence.ApplyColorscheme(name, true)) {
    return false;
  }
  RequestLiveConfigRedraw();
  return true;
}

void WorkspaceActionContext::ToggleColorTheme() {
  const std::string target(services_.themes.ToggleTarget());
  (void)ApplyColorscheme(target);
}

void WorkspaceActionContext::ReloadThemes() {
  services_.persistence.ReloadThemes();
  RequestLiveConfigRedraw();
}

void WorkspaceActionContext::SetActiveBufferOwnIndent(std::optional<bool> soft_tabs,
                                                      std::optional<std::size_t> width) {
  editor::TextViewport* viewport = ActiveEditableViewport();
  if (viewport == nullptr) {
    return;
  }
  editor::IndentDetection own = viewport->own_indent();
  if (soft_tabs.has_value()) {
    own.soft_tabs = soft_tabs;
  }
  if (width.has_value()) {
    own.indent_width = width;
  }
  viewport->SetOwnIndent(own);
}

void WorkspaceActionContext::SetTabSize(std::size_t value) {
  SetActiveBufferOwnIndent(std::nullopt, value);
  if (operations_.set_setting_value) {
    operations_.set_setting_value("editor.tab_size", std::to_string(value));
    return;
  }
  settings_layer::Upsert(state_.settings, "editor.tab_size", std::to_string(value));
  state_.editor_preferences.tab_size = value;
  operations_.apply_editor_preferences_to_all_tabs();
  services_.persistence.SaveConfigState();
}

void WorkspaceActionContext::SetIndentWidth(std::size_t value) {
  SetActiveBufferOwnIndent(std::nullopt, value);
  if (operations_.set_setting_value) {
    operations_.set_setting_value("editor.indent_width", std::to_string(value));
    return;
  }
  settings_layer::Upsert(state_.settings, "editor.indent_width", std::to_string(value));
  state_.editor_preferences.indent_width = value;
  operations_.apply_editor_preferences_to_all_tabs();
  services_.persistence.SaveConfigState();
}

float WorkspaceActionContext::UiScale() const {
  return ui_scale_;
}

void WorkspaceActionContext::ApplyUiScale(float scale) {
  services_.persistence.ApplyUiScale(scale, true, true);
  RequestLiveConfigRedraw();
}

bool WorkspaceActionContext::SoftTabsEnabled() const {
  return state_.editor_preferences.soft_tabs;
}

void WorkspaceActionContext::SetSoftTabs(bool enabled) {
  SetActiveBufferOwnIndent(enabled, std::nullopt);
  if (operations_.set_setting_value) {
    operations_.set_setting_value("editor.soft_tabs", enabled ? "true" : "false");
    return;
  }
  settings_layer::Upsert(state_.settings, "editor.soft_tabs", enabled ? "true" : "false");
  state_.editor_preferences.soft_tabs = enabled;
  operations_.apply_editor_preferences_to_all_tabs();
  services_.persistence.SaveConfigState();
}

bool WorkspaceActionContext::SoftWrapEnabled() const {
  const editor::TextViewport* viewport = services_.editor_tabs.ActiveEditorViewport();
  return viewport != nullptr && WrapIsTheTabsOwn(*viewport) ? viewport->soft_wrap()
                                                           : state_.editor_preferences.soft_wrap;
}

void WorkspaceActionContext::SetSoftWrap(bool enabled) {
  if (editor::TextViewport* viewport = services_.editor_tabs.ActiveEditorViewport();
      viewport != nullptr && WrapIsTheTabsOwn(*viewport)) {
    viewport->SetOwnSoftWrap(enabled);
    viewport->SetSoftWrap(enabled);
    operations_.request_frame();
    return;
  }
  if (operations_.set_setting_value) {
    operations_.set_setting_value("editor.wrap", enabled ? "word" : "off");
  } else {
    settings_layer::Upsert(state_.settings, "editor.wrap", enabled ? "word" : "off");
    state_.editor_preferences.soft_wrap = enabled;
    operations_.apply_editor_preferences_to_all_tabs();
    services_.persistence.SaveConfigState();
  }
  operations_.request_frame();
}

editor::TextViewport* WorkspaceActionContext::ActiveEditableViewport() {
  return operations_.active_editable_viewport();
}

editor::TextViewport* WorkspaceActionContext::ActiveNavigableViewport() {
  return operations_.active_navigable_viewport();
}

TabEntry::EditorTabState* WorkspaceActionContext::ActiveEditorTab() {
  return services_.editor_tabs.ActiveEditorTab();
}

editor::FoldingModel* WorkspaceActionContext::EnsureActiveFoldingModelFresh() {
  return operations_.ensure_active_folding_model_fresh
             ? operations_.ensure_active_folding_model_fresh()
             : nullptr;
}

void WorkspaceActionContext::RefreshActiveCompareAfterViewportEdit() {
  auto* compare_tab = operations_.active_compare_tab();
  if (compare_tab == nullptr || !operations_.refresh_compare_tab_derived_state ||
      !operations_.sync_compare_selection_from_viewport) {
    return;
  }
  util::PerformanceTrace::Scope scope("WorkspaceActionContext::RefreshActiveCompareAfterViewportEdit");
  operations_.refresh_compare_tab_derived_state(*compare_tab);
  operations_.sync_compare_selection_from_viewport(*compare_tab, true);
}

void WorkspaceActionContext::FinishClipboardEdit() {
  RefreshActiveCompareAfterViewportEdit();
  RetrackActiveMergeAfterViewportEdit();
  operations_.reset_caret_blink();
  operations_.note_active_editable_edit();
}

void WorkspaceActionContext::RetrackActiveMergeAfterViewportEdit() {
  if (!operations_.active_merge_tab || !operations_.update_merge_tracking_after_viewport_edit) {
    return;
  }
  auto* merge_tab = operations_.active_merge_tab();
  if (merge_tab == nullptr || ActiveEditableViewport() != &merge_tab->result_viewport) {
    return;
  }
  operations_.update_merge_tracking_after_viewport_edit(*merge_tab);
}

void WorkspaceActionContext::NotifyEditorViewportChanged(bool last_change) {
  if (last_change) {
    if (auto* editor_tab = ActiveEditorTab(); editor_tab != nullptr) {
      editor_tab->folding_model->MarkDirty();
    }
    RefreshActiveCompareAfterViewportEdit();
    RetrackActiveMergeAfterViewportEdit();
  }
  operations_.reset_caret_blink();
  operations_.request_frame();
  if (last_change) {
    operations_.note_active_editable_edit();
  }
}

void WorkspaceActionContext::NotifyEditorCaretMoved() {
  assist().snippets().NotifyCaretMoved();
  operations_.reset_caret_blink();
  operations_.request_frame();
  operations_.request_frame();
}

std::optional<std::string> WorkspaceActionContext::GetSettingValue(std::string_view id) const {
  if (!operations_.get_setting_value) {
    return std::nullopt;
  }
  return operations_.get_setting_value(id);
}

bool WorkspaceActionContext::SetSettingValue(std::string_view id, std::string value) {
  if (!operations_.set_setting_value) {
    return false;
  }
  return operations_.set_setting_value(id, std::move(value));
}

void WorkspaceActionContext::Notify(NotificationService::Tone tone, std::string message) {
  util::InvokeIfSet(operations_.notify, tone, std::move(message));
}

void WorkspaceActionContext::ToggleEditorEssentialsCapability(ActionId id) {
  const char* key = EditorEssentialsCapabilitySettingKey(id);
  if (key == nullptr) {
    return;
  }
  if (!operations_.set_setting_value || !operations_.get_setting_value) {
    return;
  }

  const bool currently_enabled =
      SettingFlagEnabled(operations_.get_setting_value(key), true);
  const bool next_enabled = !currently_enabled;
  if (!operations_.set_setting_value(key, next_enabled ? "true" : "false")) {
    return;
  }
  operations_.request_frame();
}

bool WorkspaceActionContext::Focus(FocusRequestTarget target) {
  switch (target) {
    case FocusRequestTarget::Sidebar:
      if (state_.sidebar.visible) {
        state_.surface.focus = FocusTarget::Sidebar;
        return true;
      }
      return false;
    case FocusRequestTarget::Editor:
      state_.surface.focus = FocusTarget::Editor;
      return true;
    case FocusRequestTarget::Panel:
      if (state_.active_terminal_pane() != nullptr) {
        state_.surface.focus = FocusTarget::Panel;
        return true;
      }
      return false;
    case FocusRequestTarget::Unknown:
      return false;
  }
  return false;
}

}
