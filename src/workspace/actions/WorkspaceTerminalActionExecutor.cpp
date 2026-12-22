#include "workspace/actions/ActionHandler.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "util/Parse.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceTabStripChrome.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/services/AgentStatusService.h"
#include "workspace/services/TerminalPanelService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

template <auto step>
Outcome InPanel(const ActionCall& call) {
  (void)(call.context.terminal_panel().*step)();
  return Outcome::Handled();
}

Outcome OpenTerminal(const ActionCall& call) {
  call.context.terminal_panel().OpenTerminal(JoinShellCommandArguments(call.args, 0));
  return Outcome::Handled();
}

Outcome ClosePane(const ActionCall& call) {
  return Outcome::HandledIf(call.context.terminal_panel().CloseActivePane(), "No terminal to close");
}

Outcome SplitPane(const ActionCall& call) {
  return Outcome::HandledIf(call.context.terminal_panel().SplitActivePane(), "No terminal to split");
}

Outcome FocusPaneBeside(const ActionCall& call) {
  const bool left = call.id == Id::TerminalFocusPaneLeft;
  const std::string_view why = call.source == ActionSource::Shortcut ? ""
                               : left                                ? "No terminal pane to the left"
                                                                     : "No terminal pane to the right";
  return Outcome::HandledIf(call.context.terminal_panel().FocusPaneInDirection(left ? -1 : 1), why);
}

Outcome CycleTab(const ActionCall& call) {
  return Outcome::HandledIf(call.context.terminal_panel().CycleTerminalTab(call.id == Id::TerminalNext ? 1 : -1),
                            "No other terminal");
}

bool BringForward(WorkspaceActionContext& context, std::size_t project) {
  return project == context.ActiveProjectIndex() ||
         (context.SwitchProject(project, false) && context.ActiveProjectIndex() == project);
}

Outcome FocusNextAlert(const ActionCall& call) {
  const std::optional<TerminalAlertTarget> target = call.context.NextTerminalAlert();
  if (!target.has_value()) {
    return Outcome::Rejected("No terminal is waiting for you");
  }
  if (!BringForward(call.context, target->project)) {
    return Outcome::Rejected("The project with the waiting terminal could not be brought forward");
  }
  return Outcome::HandledIf(call.context.terminal_panel().ActivateTerminalTab(target->tab), "No terminal");
}

Outcome FocusAgentPane(const ActionCall& call, const AgentPaneLocation& target, std::string roster_row) {
  WorkspaceActionContext& context = call.context;
  const bool follow = context.LiveDockShown();
  const float roster_width = context.SidebarWidth();
  const bool other_project = target.project != context.ActiveProjectIndex();
  if (!BringForward(context, target.project)) {
    return Outcome::Rejected("The project with that terminal could not be brought forward");
  }
  if (follow) {
    (void)context.RevealAgentInDock(target, std::move(roster_row));
    if (other_project) {
      context.SetSidebarWidth(roster_width);
    }
  }
  return Outcome::HandledIf(context.terminal_panel().FocusPane(target.tab, target.pane), "That terminal is gone");
}

Outcome FocusAgent(const ActionCall& call) {
  std::string roster_row = call.args.empty() ? std::string() : AgentStatusService::RowOfTarget(call.args[0]);
  const std::optional<std::uint64_t> serial =
      call.args.empty() ? std::nullopt : AgentStatusService::RowSerial(roster_row);
  if (!call.args.empty() && !serial.has_value()) {
    return Outcome::Rejected("usage: agents-focus [terminal-serial]");
  }
  const std::optional<AgentPaneLocation> target = call.context.LocateAgentPane(serial);
  if (!target.has_value()) {
    return Outcome::Rejected(serial.has_value() ? "That terminal is gone" : "No agent needs you");
  }
  return FocusAgentPane(call, *target, std::move(roster_row));
}

Outcome SelectAll(const ActionCall& call) {
  return Outcome::HandledIf(call.context.terminal_panel().SelectAll(), call.context.HasActiveTerminalPane()
                                                                           ? "The terminal shows nothing to select"
                                                                           : "No terminal");
}

Outcome Relaunch(const ActionCall& call) {
  const bool relaunched = call.context.terminal_panel().RelaunchActivePane();
  return Outcome::HandledIf(relaunched, call.context.HasActiveTerminalPane() ? "The terminal is still running"
                                                                             : "No terminal to relaunch");
}

Outcome SelectPanelTab(const ActionCall& call) {
  const std::optional<int> number =
      util::ParseInt(call.args.empty() ? std::string_view{} : std::string_view(call.args[0]));
  return Outcome::HandledIf(
      number.has_value() && *number >= 1 &&
          call.context.tab_strips().ActivateBottomPanelTab(static_cast<std::size_t>(*number - 1)),
      "usage: panel-tab <n>, a tab of the panel strip");
}

Outcome Find(const ActionCall& call) {
  return Outcome::HandledIf(call.context.OpenTerminalFind(JoinCommandArguments(call.args, 0)),
                            "No terminal to search");
}

Outcome RenameTab(const ActionCall& call) {
  return Outcome::HandledIf(
      call.context.terminal_panel().RenameActiveTerminalTab(JoinCommandArguments(call.args, 0)),
      "No terminal to rename");
}

Outcome CopyLastCommand(const ActionCall& call) {
  if (const std::optional<std::string> text = call.context.LastTerminalCommandText()) {
    call.context.WriteClipboardText(*text);
  }
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(InProject<OpenTerminal>, {Id::Term});
  table.Assign(ClosePane, {Id::TermClose});
  table.Assign(SplitPane, {Id::TerminalSplit});
  table.Assign(FocusPaneBeside, {Id::TerminalFocusPaneLeft, Id::TerminalFocusPaneRight});
  table.Assign(CycleTab, {Id::TerminalNext, Id::TerminalPrev});
  table.Assign(FocusNextAlert, {Id::TerminalNextAlert});
  table.Assign(FocusAgent, {Id::AgentsFocus});
  table.Assign(SelectAll, {Id::TerminalSelectAll});
  table.Assign(Relaunch, {Id::TerminalRelaunch});
  table.Assign(InProject<InPanel<&TerminalPanelService::ToggleTerminal>>, {Id::TerminalToggle});
  table.Assign(InProject<InPanel<&TerminalPanelService::TogglePanel>>, {Id::PanelToggle});
  table.Assign(InProject<InPanel<&TerminalPanelService::TogglePanelMaximized>>, {Id::PanelToggleMaximized});
  table.Assign(InProject<SelectPanelTab>, {Id::PanelTabSelect});
  table.Assign(Find, {Id::TerminalFind});
  table.Assign(RenameTab, {Id::TerminalRename});
  table.Assign(CopyLastCommand, {Id::CopyLastTerminalCommand});
  return table;
}();

}

ActionHandler TerminalActionHandler(ActionId id) { return kHandlers[id]; }

}
