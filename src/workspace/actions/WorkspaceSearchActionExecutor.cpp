#include "workspace/actions/WorkspaceActionCoordinator.h"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/Parse.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/WorkspaceTabStripChrome.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/services/TerminalPanelService.h"

namespace microide::workspace {

ActionCoordinator::DispatchResult ActionCoordinator::ExecuteSearch(
    ActionId id,
    const std::vector<std::string>& args,
    ActionSource source,
    std::string* rejection_feedback) {
  const auto reject = RejectInto(rejection_feedback);

  switch (id) {
    case ActionId::Term:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.terminal_panel().OpenTerminal(JoinShellCommandArguments(args, 0));
      return DispatchResult::Handled;
    case ActionId::TermClose:
      if (!context_.terminal_panel().CloseActivePane()) {
        return reject("No terminal to close");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalSplit:
      if (!context_.terminal_panel().SplitActivePane()) {
        return reject("No terminal to split");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalFocusPaneLeft:
    case ActionId::TerminalFocusPaneRight:
      if (!context_.terminal_panel().FocusPaneInDirection(
              id == ActionId::TerminalFocusPaneLeft ? -1 : 1)) {
        if (source == ActionSource::Shortcut) {
          return reject("");
        }
        return reject(id == ActionId::TerminalFocusPaneLeft ? "No terminal pane to the left"
                                                            : "No terminal pane to the right");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalNext:
    case ActionId::TerminalPrev:
      if (!context_.terminal_panel().CycleTerminalTab(id == ActionId::TerminalNext ? 1 : -1)) {
        return reject("No other terminal");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalNextAlert: {
      const std::optional<TerminalAlertTarget> target = context_.NextTerminalAlert();
      if (!target.has_value()) {
        return reject("No terminal is waiting for you");
      }
      if (target->project != context_.ActiveProjectIndex() &&
          (!context_.SwitchProject(target->project, false) ||
           context_.ActiveProjectIndex() != target->project)) {
        return reject("The project with the waiting terminal could not be brought forward");
      }
      return context_.terminal_panel().ActivateTerminalTab(target->tab) ? DispatchResult::Handled
                                                                         : reject("No terminal");
    }
    case ActionId::AgentsFocus: {
      std::optional<std::uint64_t> serial;
      std::string roster_row;
      if (!args.empty()) {
        roster_row = AgentStatusService::RowOfTarget(args[0]);
        serial = AgentStatusService::RowSerial(roster_row);
        if (!serial.has_value()) {
          return reject("usage: agents-focus [terminal-serial]");
        }
      }
      const std::optional<AgentPaneLocation> target = context_.LocateAgentPane(serial);
      if (!target.has_value()) {
        return reject(serial.has_value() ? "That terminal is gone" : "No agent needs you");
      }
      const bool follow = context_.LiveDockShown();
      const float roster_width = context_.SidebarWidth();
      const bool other_project = target->project != context_.ActiveProjectIndex();
      if (other_project &&
          (!context_.SwitchProject(target->project, false) || context_.ActiveProjectIndex() != target->project)) {
        return reject("The project with that terminal could not be brought forward");
      }
      if (follow) {
        (void)context_.RevealAgentInDock(*target, std::move(roster_row));
        if (other_project) {
          context_.SetSidebarWidth(roster_width);
        }
      }
      if (!context_.terminal_panel().FocusPane(target->tab, target->pane)) {
        return reject("That terminal is gone");
      }
      return DispatchResult::Handled;
    }
    case ActionId::TerminalSelectAll:
      if (!context_.terminal_panel().SelectAll()) {
        return reject(context_.HasActiveTerminalPane() ? "The terminal shows nothing to select"
                                                       : "No terminal");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalRelaunch:
      if (!context_.terminal_panel().RelaunchActivePane()) {
        return reject(context_.HasActiveTerminalPane() ? "The terminal is still running"
                                                       : "No terminal to relaunch");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalToggle:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.terminal_panel().ToggleTerminal();
      return DispatchResult::Handled;
    case ActionId::PanelToggle:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.terminal_panel().TogglePanel();
      return DispatchResult::Handled;
    case ActionId::PanelToggleMaximized:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.terminal_panel().TogglePanelMaximized();
      return DispatchResult::Handled;
    case ActionId::PanelTabSelect: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::optional<int> number = util::ParseInt(args.empty() ? std::string_view{} : std::string_view(args[0]));
      if (!number.has_value() || *number < 1 ||
          !context_.tab_strips().ActivateBottomPanelTab(static_cast<std::size_t>(*number - 1))) {
        return reject("usage: panel-tab <n>, a tab of the panel strip");
      }
      return DispatchResult::Handled;
    }
    case ActionId::TerminalFind:
      if (!context_.OpenTerminalFind(JoinCommandArguments(args, 0))) {
        return reject("No terminal to search");
      }
      return DispatchResult::Handled;
    case ActionId::TerminalRename:
      if (!context_.terminal_panel().RenameActiveTerminalTab(JoinCommandArguments(args, 0))) {
        return reject("No terminal to rename");
      }
      return DispatchResult::Handled;
    case ActionId::Files: {
      if (source == ActionSource::Shortcut && context_.OverlayVisible()) {
        context_.DismissOverlay();
        return DispatchResult::Handled;
      }
      if (source != ActionSource::Shortcut && !context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::string query = JoinCommandArguments(args, 0);
      if (query.empty()) {
        context_.ShowFileFinder();
      } else {
        context_.ShowFileFinderWithQuery(std::move(query));
      }
      return DispatchResult::Handled;
    }
    case ActionId::ProjectSearch: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::string query = JoinCommandArguments(args, 0);
      const bool focus_query = query.empty();
      if (query.empty()) {
        query = context_.SingleLineSelectionText();
      }
      context_.ShowProjectSearchSidebar(std::move(query));
      if (focus_query) {
        context_.BeginProjectSearchEdit(ProjectSearchEditField::Query);
      }
      return DispatchResult::Handled;
    }
    case ActionId::ProjectReplace: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      std::string query = JoinCommandArguments(args, 0);
      if (query.empty()) {
        query = context_.SingleLineSelectionText();
      }
      context_.ShowProjectReplace(std::move(query));
      return DispatchResult::Handled;
    }
    case ActionId::ProjectSearchRefresh:
    case ActionId::ProjectSearchToggleCountAll:
    case ActionId::ProjectSearchToggleDetails:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.ApplyProjectSearchViewCommand(id);
      return DispatchResult::Handled;
    case ActionId::Search:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      if (context_.ActiveTabIsCompare() || context_.ActiveTabIsMerge()) {
        return reject("search is unavailable in compare and merge tabs");
      }
      context_.OpenBufferSearch(JoinCommandArguments(args, 0));
      return DispatchResult::Handled;
    case ActionId::ReplaceInBuffer:
      context_.OpenBufferReplace();
      return DispatchResult::Handled;
    case ActionId::FindNext:
    case ActionId::FindPrevious:
      if (context_.ActiveTabIsCompare() || context_.ActiveTabIsMerge()) {
        return reject(std::string(id == ActionId::FindNext ? "find-next" : "find-previous") +
                      " is unavailable in compare and merge tabs");
      }
      context_.StepBufferSearch(id == ActionId::FindNext ? 1 : -1);
      return DispatchResult::Handled;
    case ActionId::Compare: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const CompareRequest request = BuildCompareRequest(args, context_.ProjectRoot());
      const std::filesystem::path path = context_.ResolveComparePath(request.path, source);

      if (path.empty()) {
        return reject("No file selected for compare");
      }
      std::error_code compare_exists_error;
      if (!std::filesystem::exists(path, compare_exists_error) || compare_exists_error) {
        return reject("Compare path does not exist: " + path.string());
      }

      context_.OpenComparePickerForPath(path, request.commit_spec);
      return DispatchResult::Handled;
    }
    case ActionId::CompareHead: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::filesystem::path path = context_.ResolveTreeActionPath(source);
      if (path.empty()) {
        return reject("No file selected for compare-head");
      }
      std::error_code head_exists_error;
      if (!std::filesystem::exists(path, head_exists_error) || head_exists_error) {
        return reject("Compare path does not exist: " + path.string());
      }
      context_.OpenHeadComparison(path);
      return DispatchResult::Handled;
    }
    case ActionId::CompareFiles: {
      const std::optional<CompareFilesRequest> request = BuildCompareFilesRequest(
          args, context_.HasProjectRoot() ? context_.ProjectRoot() : std::filesystem::path{});
      if (!request.has_value()) {
        return reject("compare-files requires exactly two paths: <left> <right>");
      }
      if (const std::string error =
              context_.CompareFiles(request->left_path, request->right_path);
          !error.empty()) {
        return reject(error);
      }
      return DispatchResult::Handled;
    }
    case ActionId::SelectForCompare: {
      if (const std::string error = context_.SelectForCompare(source); !error.empty()) {
        return reject(error);
      }
      return DispatchResult::Handled;
    }
    case ActionId::CompareWithSelected: {
      if (const std::string error = context_.CompareWithSelected(source); !error.empty()) {
        return reject(error);
      }
      return DispatchResult::Handled;
    }
    case ActionId::CompareWithClipboard: {
      if (const std::string error = context_.CompareWithClipboard(source); !error.empty()) {
        return reject(error);
      }
      return DispatchResult::Handled;
    }
    case ActionId::Merge: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const std::optional<MergeRequest> request = BuildMergeRequest(args, context_.ProjectRoot());
      if (!request.has_value()) {
        return reject("merge requires base, incoming, current, and optional output paths");
      }
      std::error_code merge_exists_error;
      if (!std::filesystem::exists(request->base_path, merge_exists_error) ||
          merge_exists_error ||
          !std::filesystem::exists(request->incoming_path, merge_exists_error) ||
          merge_exists_error ||
          !std::filesystem::exists(request->current_path, merge_exists_error) ||
          merge_exists_error) {
        return reject("merge requires existing base, incoming, and current files");
      }
      context_.OpenMergeEditor(request->base_path, request->incoming_path, request->current_path,
                               request->output_path);
      return DispatchResult::Handled;
    }
    case ActionId::ReviewConflicts: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const ReviewOpenOutcome outcome = context_.ReviewConflicts();
      if (!outcome.ok) {
        return reject(outcome.message);
      }
      return DispatchResult::Handled;
    }
    case ActionId::ReviewBranch: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const ReviewOpenOutcome outcome =
          context_.ReviewBranch(args.empty() ? std::string{} : args.front());
      if (!outcome.ok) {
        return reject(outcome.message);
      }
      return DispatchResult::Handled;
    }
    case ActionId::ReviewCommit: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const ReviewOpenOutcome outcome =
          context_.ReviewCommit(args.empty() ? std::string{} : args.front());
      if (!outcome.ok) {
        return reject(outcome.message);
      }
      return DispatchResult::Handled;
    }
    case ActionId::ReviewCheckpoint:
    case ActionId::ReviewCheckpointMark: {
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      const ReviewOpenOutcome outcome =
          id == ActionId::ReviewCheckpoint ? context_.ReviewCheckpoint() : context_.MarkReviewCheckpoint();
      if (!outcome.ok) {
        return reject(outcome.message);
      }
      return DispatchResult::Handled;
    }
    default:
      return DispatchResult::Unhandled;
  }
}

}
