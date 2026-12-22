#include "workspace/actions/ActionHandler.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/Parse.h"
#include "util/PathMatch.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/services/EditorTabService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

Outcome OpenWithoutAPath(const ActionCall& call) {
  if (call.source == ActionSource::Command) {
    return Outcome::Rejected("open requires a path");
  }
  if (call.context.OpenNativeFilePicker() == ProjectOpenPickerResult::Unavailable) {
    call.context.OpenCommandPalette("open ");
  }
  return Outcome::Handled();
}

Outcome Open(const ActionCall& call) {
  WorkspaceActionContext& context = call.context;
  const std::optional<OpenPathRequest> request =
      BuildOpenPathRequest(call.args, context.HasProjectRoot() ? context.ProjectRoot() : std::filesystem::path{});
  if (!request.has_value()) {
    return OpenWithoutAPath(call);
  }
  if (!context.HasProjectRoot()) {
    return Outcome::Rejected("No active project");
  }
  if (!PathExists(request->path)) {
    return Outcome::HandledIf(context.editor_tabs().OpenNewBufferInNewTab(request->path),
                              "Cannot open " + request->path.string());
  }
  std::string error;
  const bool opened = context.OpenPath(request->path, &error);
  return Outcome::HandledIf(opened, error);
}

Outcome Reveal(const ActionCall& call) {
  if (call.args.size() < 2) {
    return Outcome::Rejected("reveal requires <path> <line[:col]>");
  }
  const std::optional<OpenPathRequest> path = BuildOpenPathRequest({call.args[0]}, call.context.ProjectRoot());
  const std::optional<LineNavigationRequest> line = BuildLineNavigationRequest({call.args[1]}, false);
  if (!path.has_value() || !line.has_value() || line->requested_line <= 0) {
    return Outcome::Rejected("reveal requires <path> <line[:col]> with a positive line");
  }
  const CaretReveal reveal{.line = static_cast<std::size_t>(line->requested_line - 1),
                           .column = line->column > 0 ? line->column - 1 : 0,
                           .counts = lsp_encoding::PositionEncoding::Utf32};
  return Try([&](std::string* error) { return call.context.RevealPath(path->path, reveal, error); },
             "Cannot reveal " + call.args[0]);
}

Outcome TabToGroup(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::Rejected("tab-to-group requires <group> [slot]");
  }
  std::optional<std::size_t> slot;
  if (call.args.size() > 1) {
    slot = util::ParseSize(call.args[1]);
    if (!slot.has_value()) {
      return Outcome::Rejected("tab-to-group slot must be a non-negative integer");
    }
  }
  const std::optional<std::size_t> group = util::ParseSize(call.args[0]);
  if (!group.has_value() || *group == 0) {
    return Outcome::Rejected("tab-to-group expects a group number from 1");
  }
  return Outcome::HandledIf(call.context.MoveActiveTabToGroup(*group - 1, slot),
                            "No editor group " + call.args[0] + " to move the tab to");
}

Outcome OpenSelectedTreeItem(const ActionCall& call) {
  const std::filesystem::path path = call.context.ResolveTreeActionPath(call.source);
  if (path.empty()) {
    return Outcome::Rejected("No path selected");
  }
  if (call.id == Id::OpenSelectedTreeItemInNewTab) {
    return Outcome::HandledIf(call.context.OpenPathInNewTab(path),
                              "Failed to open file in a new tab: " + path.string());
  }
  std::string error;
  const bool opened = call.context.OpenPath(path, &error);
  return Outcome::HandledIf(opened, error);
}

Outcome OpenTabs(const ActionCall& call) {
  WorkspaceActionContext& context = call.context;
  const TabPathsRequest request = BuildTabPathsRequest(call.args, context.ProjectRoot());
  if (request.open_untitled) {
    return Outcome::HandledIf(context.OpenUntitledTab(), "Cannot open a new tab: this editor group already holds " +
                                                             std::to_string(kMaxOpenTabsPerGroup) + " tabs");
  }
  for (const std::filesystem::path& path : request.paths) {
    const bool opened = PathExists(path) ? context.OpenPathInNewTab(path)
                                                : context.editor_tabs().OpenNewBufferInNewTab(path);
    if (!opened) {
      return Outcome::Rejected("Failed to open file in a new tab: " + path.string());
    }
  }
  return Outcome::Handled();
}

Outcome SwitchTab(const ActionCall& call) {
  std::string error;
  const std::optional<std::size_t> index =
      call.context.FindTabIndexBySpecifier(BuildTabSwitchRequest(call.args).specifier, &error);
  if (index.has_value()) {
    call.context.ActivateTab(*index);
  }
  return Outcome::HandledIf(index.has_value(), error, "No matching tab");
}

Outcome MoveTab(const ActionCall& call) {
  WorkspaceActionContext& context = call.context;
  if (!context.HasOpenTabs()) {
    return Outcome::Rejected("No open tabs");
  }
  const std::optional<TabMoveRequest> request = BuildTabMoveRequest(call.args);
  if (!request.has_value()) {
    return Outcome::Rejected("tabmove requires a tab slot or relative offset");
  }
  const int count = static_cast<int>(context.OpenTabCount());
  const int asked = std::clamp(request->slot, -count, count);
  const int current_slot = static_cast<int>(context.ActiveTabIndex()) + 1;
  const int slot = std::clamp(request->relative ? current_slot + asked : asked, 1, count);
  context.MoveActiveTabTo(static_cast<std::size_t>(slot - 1));
  return Outcome::Handled();
}

Outcome ReopenClosed(const ActionCall& call) {
  std::optional<DeferredTabHandle> closed = call.context.TakeRecentlyClosedEditor();
  if (!closed.has_value()) {
    return Outcome::Rejected("No recently closed editor");
  }
  return Outcome::HandledIf(call.context.editor_tabs().ReopenEditor(std::move(*closed)), "");
}

Outcome Navigate(const ActionCall& call) {
  const bool back = call.id == Id::NavigateBack;
  const std::optional<EditorNavigationHistory::Location> target =
      call.context.editor_tabs().StepNavigation(back ? -1 : 1);
  if (!target.has_value()) {
    return Outcome::Rejected(back ? "Nothing to go back to" : "Nothing to go forward to");
  }
  return call.RevealAt(target->path, target->line, target->column);
}

std::string SuggestedSavePath(const std::filesystem::path& path, const std::filesystem::path& root) {
  if (path.empty()) {
    return {};
  }
  std::error_code error;
  const std::filesystem::path relative = std::filesystem::relative(path, root, error);
  return !error && !relative.empty() && !util::RelativePathClimbsOut(relative) ? relative.generic_string()
                                                                               : path.string();
}

Outcome SaveAs(const ActionCall& call) {
  if (!call.args.empty()) {
    return call.Run(Id::Save, call.args);
  }
  const editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  if (viewport == nullptr) {
    return Outcome::Rejected("No editable file");
  }
  call.context.OpenSaveAsPrompt(SuggestedSavePath(viewport->path(), call.context.ProjectRoot()));
  return Outcome::Handled();
}

Outcome RevertFile(const ActionCall& call) {
  const editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return Outcome::Rejected("Revert File needs a file on disk");
  }
  const std::string name = viewport->path().filename().string();
  if (!viewport->dirty()) {
    return Outcome::Rejected("Revert File: " + name + " has no unsaved changes");
  }
  if (!call.context.RevertActiveFile()) {
    return Outcome::Rejected("Revert File: could not read " + name);
  }
  call.context.NotifyEditorViewportChanged(true);
  return Outcome::Handled();
}

std::string DescribeUntitledLeft(const SaveAllOutcome& outcome) {
  return "Saved " + std::to_string(outcome.saved) + (outcome.saved == 1 ? " file" : " files") + "; " +
         std::to_string(outcome.untitled) +
         (outcome.untitled == 1 ? " untitled buffer needs" : " untitled buffers need") + " a name (Save As)";
}

Outcome SaveAll(const ActionCall& call) {
  const SaveAllOutcome outcome = call.context.SaveAllDirtyTabs();
  if (!outcome.failed.empty()) {
    std::string names;
    for (const std::string& name : outcome.failed) {
      names += (names.empty() ? "" : ", ") + name;
    }
    return Outcome::Rejected("Save All: not saved: " + names);
  }
  if (outcome.untitled > 0) {
    call.context.Notify(NotificationService::Tone::Info, DescribeUntitledLeft(outcome));
  }
  return Outcome::HandledIf(outcome.saved > 0 || outcome.untitled > 0, "Save All: nothing to save");
}

Outcome ReloadFromDisk(const ActionCall& call) {
  return Outcome::HandledIf(call.context.ReopenActiveTab(),
                            "Reload from Disk needs a saved file: the buffer has unsaved changes, "
                            "or is not a file on disk");
}

Outcome SaveToPath(const ActionCall& call) {
  WorkspaceActionContext& context = call.context;
  const std::filesystem::path target =
      NormalizeCommandPath(context.ProjectRoot(), std::filesystem::path(JoinCommandArguments(call.args, 0)));
  std::string error;
  const bool saved = context.SaveTabAs(context.ActiveTabIndex(), target, &error);
  return Outcome::HandledIf(saved, error, "Save failed");
}

Outcome SaveUntitled(const ActionCall& call) {
  if (call.source == ActionSource::Command) {
    return Outcome::Rejected("Untitled buffer: save <path> names the file");
  }
  call.context.OpenSaveAsPrompt();
  return Outcome::Handled();
}

Outcome Save(const ActionCall& call) {
  WorkspaceActionContext& context = call.context;
  if (!call.args.empty()) {
    return SaveToPath(call);
  }
  if (const editor::TextViewport* viewport = context.ActiveEditableViewport();
      viewport != nullptr && viewport->path().empty()) {
    return SaveUntitled(call);
  }
  if (context.SaveTabDeferred(context.ActiveTabIndex())) {
    if (call.source == ActionSource::Shortcut) {
      context.ResetCaretBlink();
    }
    return Outcome::Handled();
  }
  if (const editor::TextViewport* viewport = context.ActiveEditableViewport();
      viewport != nullptr && !viewport->path().empty() && viewport->SaveWouldOverwriteUnseenDisk()) {
    return Outcome::Rejected("Not saved: " + viewport->path().filename().string() +
                             " changed on disk since it was opened. Compare, Reload or Overwrite in "
                             "the banner above it");
  }
  return Outcome::Rejected("Save failed");
}

std::vector<std::filesystem::path> PathsToSplit(const ActionCall& call) {
  if (call.source == ActionSource::ContextMenu) {
    if (std::filesystem::path path = call.context.ResolveTreeActionPath(call.source); !path.empty()) {
      return {std::move(path)};
    }
  }
  TabPathsRequest request = BuildTabPathsRequest(call.args, call.context.ProjectRoot());
  if (request.open_untitled || request.paths.empty()) {
    return {std::filesystem::path{}};
  }
  return std::move(request.paths);
}

Outcome SplitEditor(const ActionCall& call) {
  const EditorSplitOrientation orientation =
      call.id == Id::SplitEditorDown ? EditorSplitOrientation::Horizontal : EditorSplitOrientation::Vertical;
  for (const std::filesystem::path& path : PathsToSplit(call)) {
    std::string error;
    if (!call.context.SplitEditorGroup(orientation, path, &error)) {
      return Outcome::Rejected(error);
    }
  }
  return Outcome::Handled();
}

Outcome FocusGroup(const ActionCall& call) {
  const std::optional<std::size_t> number = call.args.empty() ? std::nullopt : util::ParseSize(call.args[0]);
  if (!number.has_value() || *number == 0) {
    return Outcome::Rejected("focus-group expects a group number from 1");
  }
  const std::size_t index = *number - 1;
  const std::size_t count = call.context.EditorGroupCount();
  if (index < count) {
    call.context.editor_tabs().FocusEditorGroupAt(index);
    return Outcome::Handled();
  }
  if (index == count && call.context.HasProjectRoot()) {
    return call.Run(Id::SplitEditorRight, {});
  }
  return Outcome::Rejected("No editor group " + std::to_string(*number));
}

template <EditorGroupDirection direction>
Outcome FocusGroupTowards(const ActionCall& call) {
  call.context.editor_tabs().FocusEditorGroupInDirection(direction);
  return Outcome::Handled();
}

template <EditorGroupDirection direction>
Outcome MoveGroupTowards(const ActionCall& call) {
  call.context.editor_tabs().MoveEditorGroupInDirection(direction);
  return Outcome::Handled();
}

Outcome CloseActiveTab(const ActionCall& call) {
  if (call.context.HasOpenTabs()) {
    call.context.RequestCloseTab(call.context.ActiveTabIndex());
  }
  return Outcome::Handled();
}

Outcome CloseTabsAroundTheActiveOne(const ActionCall& call) {
  const std::size_t active = call.context.ActiveTabIndex();
  std::vector<std::size_t> closing;
  for (std::size_t i = 0; i < call.context.OpenTabCount(); ++i) {
    if ((i < active && call.id != Id::CloseTabsToRight) || (i > active && call.id != Id::CloseTabsToLeft)) {
      closing.push_back(i);
    }
  }
  call.context.RequestCloseTabs(std::move(closing));
  return Outcome::Handled();
}

Outcome CopyRowOrTabPath(const ActionCall& call) {
  const std::filesystem::path row =
      call.source == ActionSource::ContextMenu ? call.context.ResolveTreeActionPath(call.source) : std::filesystem::path();
  const std::filesystem::path path = row.empty() ? call.context.ActiveTabPath() : row;
  if (path.empty()) {
    return Outcome::Rejected("Active tab has no path");
  }
  std::string text = path.lexically_normal().string();
  if (call.id == Id::CopyRelativePath) {
    text = RelativePathLabel(call.context.ProjectRoot(), path);
    if (text.empty() || text == path.lexically_normal().generic_string()) {
      return Outcome::Rejected("Unable to resolve a relative path for " + path.string());
    }
  }
  call.context.WriteClipboardText(text);
  return Outcome::Handled();
}

Outcome RevealInFileTree(const ActionCall& call) {
  std::filesystem::path path = call.context.RowContextMenuPath();
  if (path.empty()) {
    path = call.context.ActiveTabPath();
  }
  if (path.empty()) {
    return Outcome::Rejected("Nothing to reveal");
  }
  call.context.ShowSidebarView(SidebarViewInfo{.id = "tree", .label = "Tree", .mode = SidebarMode::Tree},
                               call.context.ProjectRoot(), {});
  return Outcome::HandledIf(call.context.RevealPathInTree(path), "File is not in the project tree");
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Direction = EditorGroupDirection;
  ActionTable<ActionHandler> table;
  table.Assign(Open, {Id::Open});
  table.Assign(InProject<Reveal>, {Id::Reveal});
  table.Assign(TabToGroup, {Id::TabToGroup});
  table.Assign(InProject<OpenSelectedTreeItem>, {Id::OpenSelectedTreeItem, Id::OpenSelectedTreeItemInNewTab});
  table.Assign(InProject<OpenTabs>, {Id::Tab});
  table.Assign(InProject<SwitchTab>, {Id::TabSwitch});
  table.Assign(InProject<MoveTab>, {Id::TabMove});
  table.Assign(InProject<ReopenClosed>, {Id::ReopenClosedEditor});
  table.Assign(InProject<Navigate>, {Id::NavigateBack, Id::NavigateForward});
  table.Assign(SaveAs, {Id::SaveAs});
  table.Assign(RevertFile, {Id::RevertFile});
  table.Assign(InProject<SaveAll>, {Id::SaveAll});
  table.Assign(InProject<ReloadFromDisk>, {Id::Reopen});
  table.Assign(InProject<Save>, {Id::Save});
  table.Assign(InProject<SplitEditor>, {Id::SplitEditorRight, Id::SplitEditorDown});
  table.Assign(Do<&WorkspaceActionContext::FocusOtherGroup>, {Id::FocusOtherGroup});
  table.Assign(FocusGroup, {Id::FocusEditorGroup});
  table.Assign(FocusGroupTowards<Direction::Left>, {Id::FocusEditorGroupLeft});
  table.Assign(FocusGroupTowards<Direction::Right>, {Id::FocusEditorGroupRight});
  table.Assign(FocusGroupTowards<Direction::Up>, {Id::FocusEditorGroupUp});
  table.Assign(FocusGroupTowards<Direction::Down>, {Id::FocusEditorGroupDown});
  table.Assign(MoveGroupTowards<Direction::Left>, {Id::MoveEditorGroupLeft});
  table.Assign(MoveGroupTowards<Direction::Right>, {Id::MoveEditorGroupRight});
  table.Assign(MoveGroupTowards<Direction::Up>, {Id::MoveEditorGroupUp});
  table.Assign(MoveGroupTowards<Direction::Down>, {Id::MoveEditorGroupDown});
  table.Assign(Do<&WorkspaceActionContext::CloseEditorGroup>, {Id::CloseGroup});
  table.Assign(CloseActiveTab, {Id::CloseActiveTab});
  table.Assign(Do<&WorkspaceActionContext::CloseAllTabs>, {Id::CloseAllTabs});
  table.Assign(CloseTabsAroundTheActiveOne, {Id::CloseOtherTabs, Id::CloseTabsToRight, Id::CloseTabsToLeft});
  table.Assign(InProject<CopyRowOrTabPath>, {Id::CopyRelativePath, Id::CopyAbsolutePath});
  table.Assign(InProject<RevealInFileTree>, {Id::RevealInFileTree});
  return table;
}();

}

ActionHandler TabActionHandler(ActionId id) { return kHandlers[id]; }

}
