#include "workspace/actions/WorkspaceActionCoordinator.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/WorkspaceUiText.h"
#include "project/GlobMatch.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/TerminalPanelService.h"

namespace microide::workspace {

ActionCoordinator::DispatchResult ActionCoordinator::ExecuteSidebar(ActionId id,
                                                                    const std::vector<std::string>& args,
                                                                    ActionSource source,
                                                                    std::string* rejection_feedback) {
  const auto reject = RejectInto(rejection_feedback);
  const auto folder_argument = [&]() -> std::filesystem::path {
    if (!args.empty()) {
      return NormalizeCommandPath(context_.ProjectRoot(), JoinCommandArguments(args, 0));
    }
    return context_.TreeMutationBasePath(source);
  };

  switch (id) {
    case ActionId::FindInFolder: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path folder = folder_argument();
      if (folder.empty() || !PathEqualsOrWithin(folder, context_.ProjectRoot())) {
        return reject("find-in-folder: pick a folder of the project");
      }
      const std::filesystem::path relative = folder.lexically_relative(context_.ProjectRoot());
      context_.ScopeProjectSearchTo(relative.empty() || relative == "."
                                        ? std::string()
                                        : project::EscapeGlobLiteral(relative.generic_string()) + "/**");
      context_.ShowProjectSearchSidebar({});
      context_.BeginProjectSearchEdit(ProjectSearchEditField::Query);
      return DispatchResult::Handled;
    }
    case ActionId::OpenTerminalHere: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::filesystem::path folder = folder_argument();
      if (folder.empty() || !PathEqualsOrWithin(folder, context_.ProjectRoot())) {
        return reject("terminal-here: pick a folder of the project");
      }
      context_.terminal_panel().OpenTerminal({}, true, false, std::move(folder));
      return DispatchResult::Handled;
    }
    case ActionId::SidebarToggle: {
      const SidebarViewRequest request = context_.ParseSidebarViewRequest(args);
      if (request.view.has_value()) {
        if (!context_.ToggleSidebarView(*request.view, request.root, request.query)) {
          if (request.view->mode == SidebarMode::Plugin) {
            return reject("Failed to show plugin sidebar: " + std::string(request.view->id));
          }
          if (request.view->mode == SidebarMode::Agents) {
            return reject("No terminal program reports its status");
          }
          return DispatchResult::Handled;
        }
        return DispatchResult::Handled;
      }
      context_.ToggleSidebar();
      return DispatchResult::Handled;
    }
    case ActionId::QuickNote: {
      if (!context_.HasProjectRoot()) {
        return reject(std::string(kNotesNeedAProject));
      }
      context_.notes().OpenQuickNote();
      return DispatchResult::Handled;
    }
    case ActionId::NewNote:
    case ActionId::NewNoteFolder: {
      if (!context_.HasProjectRoot()) {
        return reject(std::string(kNotesNeedAProject));
      }
      const std::string folder = NotesFolderForNew(context_.NotesTarget());
      context_.OpenNoteNamePrompt(id == ActionId::NewNote ? PromptSurfaceState::Action::NewNote
                                                          : PromptSurfaceState::Action::NewNoteFolder,
                                  project::notes::FolderPath(NotesService::Root(), folder), {});
      return DispatchResult::Handled;
    }
    case ActionId::GoToNote:
      if (!context_.OpenNotePicker(JoinCommandArguments(args, 0))) {
        return reject(std::string(kNotesNeedAProject));
      }
      return DispatchResult::Handled;
    case ActionId::RenameNote: {
      const NotesRowTarget target = context_.NotesTarget();
      if (!IsMovableNotesTarget(target)) {
        return reject("Select a note or folder first");
      }
      const std::string name = target.kind == TreeContextTargetKind::NoteRow ? target.path.stem().string()
                                                                              : target.path.filename().string();
      context_.OpenNoteNamePrompt(PromptSurfaceState::Action::RenameNote, target.path, name);
      return DispatchResult::Handled;
    }
    case ActionId::DeleteNote: {
      if (!args.empty()) {
        const std::string folder = JoinCommandArguments(args, 0);
        if (!project::notes::IsNotesFolderPath(folder)) {
          return reject("There is no notes folder " + folder);
        }
        context_.notes().DeleteFolder(project::notes::FolderPath(NotesService::Root(), folder), true);
        return DispatchResult::Handled;
      }
      const NotesRowTarget target = context_.NotesTarget();
      if (!IsMovableNotesTarget(target)) {
        return reject("Select a note or folder first");
      }
      if (target.kind == TreeContextTargetKind::NoteRow) {
        context_.notes().DeleteNote(target.path);
      } else {
        context_.notes().DeleteFolder(target.path, false);
      }
      return DispatchResult::Handled;
    }
    case ActionId::MoveNote: {
      if (!context_.HasProjectRoot()) {
        return reject(std::string(kNotesNeedAProject));
      }
      std::filesystem::path moving;
      if (args.size() >= 2) {
        moving = NotesService::Root() / args[1];
        if (!project::notes::IsNote(moving) &&
            project::notes::NotesFolderOf(moving).value_or(std::string()).empty()) {
          return reject("There is no note or notes folder " + args[1]);
        }
      } else if (const NotesRowTarget target = context_.NotesTarget(); IsMovableNotesTarget(target)) {
        moving = target.path;
      } else if (project::notes::IsNote(context_.ActiveTabPath())) {
        moving = context_.ActiveTabPath();
      } else {
        return reject("Select a note or folder first");
      }
      if (args.empty()) {
        context_.OpenNoteFolderPicker(moving);
        return DispatchResult::Handled;
      }
      context_.notes().Move(moving, args[0] == NotesService::kRootFolderArgument ? std::string() : args[0]);
      return DispatchResult::Handled;
    }
    case ActionId::RemindAboutNote: {
      const std::optional<std::filesystem::path> note = context_.NoteReminderTarget();
      if (!note.has_value()) {
        return reject("Select a note first");
      }
      if (args.empty()) {
        context_.OpenNoteNamePrompt(PromptSurfaceState::Action::NoteReminder, *note, {});
        return DispatchResult::Handled;
      }
      std::string refusal = context_.note_reminders().Remind(*note, JoinCommandArguments(args, 0));
      if (!refusal.empty()) {
        return reject(std::move(refusal));
      }
      return DispatchResult::Handled;
    }
    case ActionId::NoteHistory: {
      if (!args.empty()) {
        std::string refusal = context_.OpenNoteVersion(std::filesystem::path(args.front()));
        if (!refusal.empty()) {
          return reject(std::move(refusal));
        }
        return DispatchResult::Handled;
      }
      const std::optional<std::filesystem::path> note = context_.NoteReminderTarget();
      if (!note.has_value()) {
        return reject("Select a note first");
      }
      context_.OpenNoteHistoryPicker(*note);
      return DispatchResult::Handled;
    }
    case ActionId::RestoreNoteVersion:
    case ActionId::ReplaceNoteWithVersion: {
      const std::optional<std::filesystem::path> version =
          args.empty() ? context_.ActiveNoteVersion() : std::optional<std::filesystem::path>(args.front());
      if (!version.has_value() || !NoteVersions::NoteOf(*version).has_value()) {
        return reject("Open a version from Note History first");
      }
      context_.notes().Versions().RestoreFrom(
          *version, id == ActionId::RestoreNoteVersion ? NoteVersions::Restore::AsCopy : NoteVersions::Restore::Replace);
      return DispatchResult::Handled;
    }
    case ActionId::RemoveNoteReminder: {
      const std::optional<std::filesystem::path> note = context_.NoteReminderTarget();
      if (!note.has_value()) {
        return reject("Select a note first");
      }
      if (!context_.note_reminders().Remove(*note)) {
        return reject("This note has no reminder");
      }
      return DispatchResult::Handled;
    }
    case ActionId::OpenNote:
    case ActionId::SnoozeNoteReminder:
    case ActionId::AcknowledgeNoteReminder: {
      if (args.size() != 1) {
        return reject("A note reminder action needs the note's path");
      }
      const std::filesystem::path note(args.front());
      if (id == ActionId::OpenNote) {
        context_.notes().OpenNote(note, KeyboardAfterOpen::MovesToTheEditor);
      } else if (id == ActionId::SnoozeNoteReminder) {
        (void)context_.note_reminders().Snooze(note);
      } else {
        (void)context_.note_reminders().MarkSeen(note);
      }
      return DispatchResult::Handled;
    }
    case ActionId::SyncNotes:
      if (!context_.notes_sync().On()) {
        return reject("Notes sync is off: set notes.sync_host to the hub");
      }
      context_.notes_sync().SyncNow();
      return DispatchResult::Handled;
    case ActionId::ShowWaitingNotes:
      if (!context_.notes_sync().Linked()) {
        return reject("Notes sync is off: set notes.sync_host to the hub");
      }
      context_.OpenWaitingNotesPicker();
      return DispatchResult::Handled;
    case ActionId::ApproveHeldNotes:
      context_.notes_sync().ApproveHeldDeletes();
      return DispatchResult::Handled;
    case ActionId::KeepHeldNotes:
      context_.notes_sync().KeepHeldDeletes();
      return DispatchResult::Handled;
    case ActionId::SidebarShow: {
      const SidebarViewRequest request = context_.ParseSidebarViewRequest(args);
      if (request.view.has_value()) {
        if (!context_.ShowSidebarView(*request.view, request.root, request.query)) {
          if (request.view->mode == SidebarMode::Plugin) {
            return reject("Failed to show plugin sidebar: " + std::string(request.view->id));
          }
          if (request.view->mode == SidebarMode::Agents) {
            return reject("No terminal program reports its status");
          }
          return DispatchResult::Handled;
        }
        return DispatchResult::Handled;
      }
      context_.ShowSidebarSurface();
      return DispatchResult::Handled;
    }
    case ActionId::SidebarHide:
    case ActionId::SidebarClose:
      context_.CloseSidebar();
      return DispatchResult::Handled;
    case ActionId::SidebarWidth: {
      const std::optional<SidebarWidthRequest> request = BuildSidebarWidthRequest(args);
      if (!request.has_value()) {
        return reject("sidebar-width requires a numeric width");
      }
      context_.SetSidebarWidth(request->width);
      return DispatchResult::Handled;
    }
    case ActionId::GitCommit: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::string refusal = context_.OpenGitCommitWorkflow();
      if (!refusal.empty()) {
        return reject(std::move(refusal));
      }
      return DispatchResult::Handled;
    }
    case ActionId::SidebarBack: {
      const std::optional<std::string> place = context_.SidebarBackPlace();
      if (!place.has_value()) {
        return reject("No panel to go back to");
      }
      const SidebarViewRequest request = context_.ParseSidebarViewRequest({*place});
      if (!request.view.has_value() || !context_.ShowSidebarView(*request.view, request.root, request.query)) {
        return reject("No panel to go back to");
      }
      return DispatchResult::Handled;
    }
    case ActionId::DockToggle:
      if (!context_.ToggleLiveDock()) {
        return reject("Nothing to show in the live dock");
      }
      return DispatchResult::Handled;
    case ActionId::GitStageAll:
      if (!context_.StageAllGitChanges()) {
        return reject("No changes to stage");
      }
      return DispatchResult::Handled;
    case ActionId::GitDiscardAll:
      if (!context_.DiscardAllGitChanges()) {
        return reject("No changes to discard");
      }
      return DispatchResult::Handled;
    case ActionId::TreeCollapseAll:
      if (!context_.CollapseTree()) {
        return reject("No open folders to collapse");
      }
      return DispatchResult::Handled;
    case ActionId::TreeRefresh:
    case ActionId::GitRefresh:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.RefreshProjectFiles();
      context_.ReloadCleanOpenBuffersFromDisk();
      if (id == ActionId::GitRefresh) {
        context_.RequestGitRefresh();
      }
      return DispatchResult::Handled;
    case ActionId::GitWorktrees:
      if (!context_.OpenWorktreePick()) {
        return reject("No active project");
      }
      return DispatchResult::Handled;
    case ActionId::GitCommits:
      if (!context_.OpenCommitPick()) {
        return reject("No active project");
      }
      return DispatchResult::Handled;
    case ActionId::GitSwitchBranch:
    case ActionId::GitCreateBranch:
    case ActionId::GitFetch:
    case ActionId::GitPull:
    case ActionId::GitPush:
    case ActionId::GitPublishBranch:
    case ActionId::GitAddRemote:
    case ActionId::GitSync:
    case ActionId::GitStash:
    case ActionId::GitStashPop:
    case ActionId::GitInit: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      if (id == ActionId::GitAddRemote && args.empty()) {
        context_.OpenCommandArgumentsPrompt(FindWorkspaceActionSpec(id)->command_name);
        return DispatchResult::Handled;
      }
      std::string rejection = context_.DispatchGitOperation(id, args);
      if (!rejection.empty()) {
        return reject(std::move(rejection));
      }
      return DispatchResult::Handled;
    }
    case ActionId::GitAcceptCurrent:
    case ActionId::GitAcceptIncoming: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::vector<std::string> target = args;
      if (target.empty() && source == ActionSource::ContextMenu) {
        std::string selected = context_.SelectedConflictedGitEntryPath();
        if (selected.empty()) {
          return reject("The selected entry is not conflicted");
        }
        target.push_back(std::move(selected));
      }
      std::string rejection = context_.DispatchGitOperation(id, target);
      if (!rejection.empty()) {
        return reject(std::move(rejection));
      }
      return DispatchResult::Handled;
    }
    case ActionId::GitOpenChanges:
    case ActionId::GitOpenFileEntry:
    case ActionId::GitStageToggleEntry:
    case ActionId::GitDiscardEntry: {
      if (source != ActionSource::ContextMenu) {
        return DispatchResult::Unhandled;
      }
      if (id == ActionId::GitStageToggleEntry && context_.HasSelectedGitEntry()) {
        return context_.ToggleStageSelectedGitEntry() ? DispatchResult::Handled : reject({});
      }
      const bool handled =
          id == ActionId::GitStageToggleEntry
              ? context_.ToggleStageSelectedGitEntry()
              : context_.DispatchSelectedGitSidebarAction(
                    id == ActionId::GitOpenChanges     ? GitSidebarActionId::DefaultView
                    : id == ActionId::GitOpenFileEntry ? GitSidebarActionId::OpenFile
                                                       : GitSidebarActionId::Discard);
      if (!handled) {
        return reject("Git action is unavailable for this entry");
      }
      return DispatchResult::Handled;
    }
    case ActionId::CreateFile:
    case ActionId::CreateDirectory: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path base_path = context_.TreeMutationBasePath(source);
      if (base_path.empty()) {
        return reject("No target directory selected");
      }
      context_.OpenCreatePathPrompt(id == ActionId::CreateDirectory, base_path);
      return DispatchResult::Handled;
    }
    case ActionId::RenamePath: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path path = context_.ResolveTreeActionPath(source);
      if (path.empty()) {
        return reject("No path selected");
      }
      context_.OpenRenamePathPrompt(path);
      return DispatchResult::Handled;
    }
    case ActionId::TreeCut:
    case ActionId::TreeCopy: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      if (!context_.SetTreeClipboard(context_.ResolveTreeActionPath(source), id == ActionId::TreeCut)) {
        return reject("No file or folder selected");
      }
      return DispatchResult::Handled;
    }
    case ActionId::TreePaste: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::string refusal = context_.PasteTreeClipboard(context_.TreeMutationBasePath(source));
      if (!refusal.empty()) {
        return reject(std::move(refusal));
      }
      return DispatchResult::Handled;
    }
    case ActionId::DeletePath: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path path = context_.ResolveTreeActionPath(source);
      if (path.empty()) {
        return reject("No path selected");
      }
      context_.OpenDeletePathPrompt(path);
      return DispatchResult::Handled;
    }
    case ActionId::CopyRelativePath:
    case ActionId::CopyAbsolutePath: {
      if (source != ActionSource::ContextMenu) {
        return DispatchResult::Unhandled;
      }
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path path = context_.ResolveTreeActionPath(source);
      if (path.empty()) {
        return DispatchResult::Unhandled;
      }

      std::string clipboard_text;
      if (id == ActionId::CopyRelativePath) {
        clipboard_text = RelativePathLabel(context_.ProjectRoot(), path);
        if (clipboard_text.empty() ||
            clipboard_text == path.lexically_normal().generic_string()) {
          return reject("Unable to resolve a relative path for the selection");
        }
      } else {
        clipboard_text = path.lexically_normal().string();
      }

      context_.WriteClipboardText(clipboard_text);
      return DispatchResult::Handled;
    }
    case ActionId::RevealInFileManager: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      if (context_.IsRemoteProject()) {
        return reject("the files are on the host");
      }
      std::filesystem::path path = !args.empty() ? NormalizeCommandPath(context_.ProjectRoot(),
                                                                         JoinCommandArguments(args, 0))
                                                 : context_.ResolveTreeActionPath(source);
      if (path.empty()) {
        path = context_.ActiveTabPath();
      }
      if (path.empty()) {
        return reject("reveal-in-file-manager: no file or folder here");
      }
      std::filesystem::path containing = path.parent_path();
      if (containing.empty()) {
        containing = path;
      }
      if (!context_.RevealPathInFileManager(containing)) {
        return reject("Unable to open the file manager");
      }
      return DispatchResult::Handled;
    }
    case ActionId::Tree: {
      const TreeRootRequest request = BuildTreeRootRequest(args);
      if (request.root.empty() && !context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.ShowSidebarView(SidebarViewInfo{
                                   .id = "tree",
                                   .label = "Tree",
                                   .mode = SidebarMode::Tree,
                               },
                               request.root, {});
      return DispatchResult::Handled;
    }
    default:
      return DispatchResult::Unhandled;
  }
}

}
