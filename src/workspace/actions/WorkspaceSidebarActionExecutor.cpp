#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "project/GlobMatch.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/services/TerminalPanelService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

std::filesystem::path NamedPath(const ActionCall& call) {
  return NormalizeCommandPath(call.context.ProjectRoot(), JoinCommandArguments(call.args, 0));
}

std::filesystem::path FolderOfTheProject(const ActionCall& call) {
  std::filesystem::path folder = call.args.empty() ? call.context.TreeMutationBasePath(call.source) : NamedPath(call);
  return PathEqualsOrWithin(folder, call.context.ProjectRoot()) ? folder : std::filesystem::path();
}

Outcome FindInFolder(const ActionCall& call) {
  const std::filesystem::path folder = FolderOfTheProject(call);
  if (folder.empty()) {
    return Outcome::Rejected("find-in-folder: pick a folder of the project");
  }
  const std::filesystem::path relative = folder.lexically_relative(call.context.ProjectRoot());
  call.context.ScopeProjectSearchTo(relative.empty() || relative == "."
                                        ? std::string()
                                        : project::EscapeGlobLiteral(relative.generic_string()) + "/**");
  call.context.ShowProjectSearchSidebar({});
  call.context.BeginProjectSearchEdit(ProjectSearchEditField::Query);
  return Outcome::Handled();
}

Outcome OpenTerminalHere(const ActionCall& call) {
  std::filesystem::path folder = FolderOfTheProject(call);
  if (folder.empty()) {
    return Outcome::Rejected("terminal-here: pick a folder of the project");
  }
  call.context.terminal_panel().OpenTerminal({}, true, false, std::move(folder));
  return Outcome::Handled();
}

Outcome ViewShown(bool shown, const SidebarViewInfo& view) {
  if (!shown && view.mode == SidebarMode::Plugin) {
    return Outcome::Rejected("Failed to show plugin sidebar: " + std::string(view.id));
  }
  return Outcome::HandledIf(shown || view.mode != SidebarMode::Agents, "No terminal program reports its status");
}

Outcome ToggleSidebar(const ActionCall& call) {
  const SidebarViewRequest request = call.context.ParseSidebarViewRequest(call.args);
  if (!request.view.has_value()) {
    call.context.ToggleSidebar();
    return Outcome::Handled();
  }
  return ViewShown(call.context.ToggleSidebarView(*request.view, request.root, request.query), *request.view);
}

Outcome ShowSidebar(const ActionCall& call) {
  const SidebarViewRequest request = call.context.ParseSidebarViewRequest(call.args);
  if (!request.view.has_value()) {
    call.context.ShowSidebarSurface();
    return Outcome::Handled();
  }
  return ViewShown(call.context.ShowSidebarView(*request.view, request.root, request.query), *request.view);
}

Outcome GoBack(const ActionCall& call) {
  const std::optional<std::string> place = call.context.SidebarBackPlace();
  const SidebarViewRequest request =
      place.has_value() ? call.context.ParseSidebarViewRequest({*place}) : SidebarViewRequest{};
  return Outcome::HandledIf(
      request.view.has_value() && call.context.ShowSidebarView(*request.view, request.root, request.query),
      "No panel to go back to");
}

Outcome SetWidth(const ActionCall& call) {
  const std::optional<SidebarWidthRequest> request = BuildSidebarWidthRequest(call.args);
  if (!request.has_value()) {
    return Outcome::Rejected("sidebar-width requires a numeric width");
  }
  call.context.SetSidebarWidth(request->width);
  return Outcome::Handled();
}

Outcome ToggleDock(const ActionCall& call) {
  return Outcome::HandledIf(call.context.ToggleLiveDock(), "Nothing to show in the live dock");
}

Outcome ShowTree(const ActionCall& call) {
  const TreeRootRequest request = BuildTreeRootRequest(call.args);
  if (request.root.empty() && !call.context.HasProjectRoot()) {
    return Outcome::Rejected("No active project");
  }
  call.context.ShowSidebarView(SidebarViewInfo{.id = "tree", .label = "Tree", .mode = SidebarMode::Tree},
                               request.root, {});
  return Outcome::Handled();
}

Outcome CollapseTree(const ActionCall& call) {
  return Outcome::HandledIf(call.context.CollapseTree(), "No open folders to collapse");
}

Outcome RefreshTree(const ActionCall& call) {
  call.context.RefreshProjectFiles();
  call.context.ReloadCleanOpenBuffersFromDisk();
  if (call.id == Id::GitRefresh) {
    call.context.RequestGitRefresh();
  }
  return Outcome::Handled();
}

Outcome Create(const ActionCall& call) {
  const std::filesystem::path base = call.context.TreeMutationBasePath(call.source);
  if (base.empty()) {
    return Outcome::Rejected("No target directory selected");
  }
  call.context.OpenCreatePathPrompt(call.id == Id::CreateDirectory, base);
  return Outcome::Handled();
}

template <void (WorkspaceActionContext::*open_prompt)(const std::filesystem::path&)>
Outcome PromptAboutTheRow(const ActionCall& call) {
  const std::filesystem::path path = call.context.ResolveTreeActionPath(call.source);
  if (path.empty()) {
    return Outcome::Rejected("No path selected");
  }
  (call.context.*open_prompt)(path);
  return Outcome::Handled();
}

Outcome TakeToClipboard(const ActionCall& call) {
  return Outcome::HandledIf(
      call.context.SetTreeClipboard(call.context.ResolveTreeActionPath(call.source), call.id == Id::TreeCut),
      "No file or folder selected");
}

Outcome Paste(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.PasteTreeClipboard(call.context.TreeMutationBasePath(call.source)));
}

Outcome RevealInFileManager(const ActionCall& call) {
  if (call.context.IsRemoteProject()) {
    return Outcome::Rejected("the files are on the host");
  }
  std::filesystem::path path = call.args.empty() ? call.context.ResolveTreeActionPath(call.source) : NamedPath(call);
  if (path.empty()) {
    path = call.context.ActiveTabPath();
  }
  if (path.empty()) {
    return Outcome::Rejected("reveal-in-file-manager: no file or folder here");
  }
  const std::filesystem::path containing = path.parent_path();
  return Outcome::HandledIf(call.context.RevealPathInFileManager(containing.empty() ? path : containing),
                            "Unable to open the file manager");
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
  table.Assign(InProject<FindInFolder>, {Id::FindInFolder});
  table.Assign(InProject<OpenTerminalHere>, {Id::OpenTerminalHere});
  table.Assign(ToggleSidebar, {Id::SidebarToggle});
  table.Assign(ShowSidebar, {Id::SidebarShow});
  table.Assign(Do<&Context::CloseSidebar>, {Id::SidebarHide, Id::SidebarClose});
  table.Assign(GoBack, {Id::SidebarBack});
  table.Assign(SetWidth, {Id::SidebarWidth});
  table.Assign(ToggleDock, {Id::DockToggle});
  table.Assign(ShowTree, {Id::Tree});
  table.Assign(CollapseTree, {Id::TreeCollapseAll});
  table.Assign(InProject<RefreshTree>, {Id::TreeRefresh, Id::GitRefresh});
  table.Assign(InProject<Create>, {Id::CreateFile, Id::CreateDirectory});
  table.Assign(InProject<PromptAboutTheRow<&Context::OpenRenamePathPrompt>>, {Id::RenamePath});
  table.Assign(InProject<PromptAboutTheRow<&Context::OpenDeletePathPrompt>>, {Id::DeletePath});
  table.Assign(InProject<TakeToClipboard>, {Id::TreeCut, Id::TreeCopy});
  table.Assign(InProject<Paste>, {Id::TreePaste});
  table.Assign(InProject<RevealInFileManager>, {Id::RevealInFileManager});
  return table;
}();

}

ActionHandler SidebarActionHandler(ActionId id) { return kHandlers[id]; }

}
