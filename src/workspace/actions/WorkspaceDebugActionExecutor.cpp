#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/Parse.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/debug/DebugService.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

using BreakpointStore = editor::BreakpointStore;

template <ActionHandler handler>
Outcome WithDebugger(const ActionCall& call) {
  return call.context.DebuggerEnabled()
             ? handler(call)
             : Outcome::Rejected("Debugging is disabled (enable it in Settings → Debugger)");
}

template <ActionHandler handler>
Outcome FromTheRowMenu(const ActionCall& call) {
  return call.source == ActionSource::ContextMenu && call.context.DebuggerEnabled() ? handler(call)
                                                                                    : Outcome::Handled();
}

template <auto step>
Outcome Step(const ActionCall& call) {
  (void)(call.context.debug().*step)();
  return Outcome::Handled();
}

Outcome StartOrContinue(const ActionCall& call) {
  if (call.context.debug().IsSessionActive()) {
    call.context.debug().Continue();
  } else {
    call.context.StartDebuggingWithFeedback();
  }
  return Outcome::Handled();
}

template <auto step>
Outcome StepBackwards(const ActionCall& call) {
  if (!call.context.debug().SupportsStepBack()) {
    return Outcome::Rejected(std::string(call.id == Id::DebugStepBack ? "Step Back" : "Reverse Continue") +
                             " needs a debug session whose adapter can run backwards "
                             "(supportsStepBack); this one cannot");
  }
  return Step<step>(call);
}

Outcome SwitchSession(const ActionCall& call) {
  if (call.context.debug().SessionCount() < 2) {
    return Outcome::Rejected("Need at least two debug sessions to switch");
  }
  const std::optional<int> index = call.args.empty() ? std::optional<int>(-1) : util::ParseInt(call.args[0]);
  if (!index.has_value()) {
    return Outcome::Rejected("debug-switch-session expects a session number");
  }
  call.context.debug().SwitchSession(*index);
  return Outcome::Handled();
}

template <auto stop>
Outcome StopSession(const ActionCall& call) {
  return call.context.debug().IsSessionActive() ? Do<stop>(call) : Outcome::Rejected("No debug session is running");
}

Outcome OpenRepl(const ActionCall& call) {
  if (!call.context.debug().IsSessionActive()) {
    return Outcome::Rejected("Start a debug session to evaluate expressions");
  }
  call.context.OpenDebugReplPrompt();
  return Outcome::Handled();
}

template <DebugPaneMode mode>
Outcome ShowPane(const ActionCall& call) {
  call.context.ShowDebugPaneSurface(mode);
  return Outcome::Handled();
}

Outcome CopyValue(const ActionCall& call) {
  const WorkspaceActionContext::DebugValueRowSelection row = call.context.SelectedDebugValueRow();
  if (!row.valid || row.value.empty()) {
    return Outcome::Rejected(row.valid ? "That row has no value to copy" : "No debug value selected");
  }
  call.context.WriteClipboardText(row.value);
  call.context.WritePrimarySelectionText(row.value);
  return Outcome::Handled();
}

Outcome AddToWatch(const ActionCall& call) {
  const WorkspaceActionContext::DebugValueRowSelection row = call.context.SelectedDebugValueRow();
  if (!row.valid || row.name.empty()) {
    return Outcome::Rejected(row.valid ? "That row has no expression to watch" : "No debug value selected");
  }
  call.context.AddDebugWatchExpression(row.name);
  return Outcome::Handled();
}

template <auto act>
Outcome OnTheBreakpointOfTheMenu(const ActionCall& call) {
  (void)(call.context.*act)(call.id);
  return Outcome::Handled();
}

Outcome ToggleBreakpointAtTheCaret(const ActionCall& call) {
  const editor::TextViewport* viewport = call.context.ActiveEditableViewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return Outcome::Rejected("No active file");
  }
  const std::filesystem::path path = viewport->path();
  call.context.MutableBreakpointStore().Toggle(path, viewport->cursor_line());
  call.context.ResendBreakpoints(path);
  call.context.NotifyEditorCaretMoved();
  return Outcome::Handled();
}

std::string CommandPrefix(const ActionCall& call) {
  return std::string(FindWorkspaceActionSpec(call.id)->command_name) + ": ";
}

std::filesystem::path InTheProject(const ActionCall& call, const std::string& named) {
  const std::filesystem::path path(named);
  return (path.is_absolute() ? path : call.context.ProjectRoot() / path).lexically_normal();
}

std::optional<std::string> Expression(const ActionCall& call, std::size_t from) {
  std::string text = JoinCommandArguments(call.args, from);
  return text.empty() ? std::nullopt : std::optional<std::string>(std::move(text));
}

struct BreakpointAt {
  BreakpointStore& store;
  std::filesystem::path path;
  std::size_t line = 0;
};

template <void (*change)(const ActionCall&, const BreakpointAt&)>
Outcome AtTheNamedLine(const ActionCall& call) {
  const std::string command = CommandPrefix(call);
  if (call.args.size() < 2) {
    return Outcome::Rejected(command + "expected <file> <line>");
  }
  const std::optional<std::size_t> line = util::ParseSize(call.args[1]);
  if (!line.has_value() || *line < 1) {
    return Outcome::Rejected(command + "<line> must be an integer >= 1");
  }
  const BreakpointAt at{.store = call.context.MutableBreakpointStore(),
                        .path = InTheProject(call, call.args[0]),
                        .line = *line - 1};
  change(call, at);
  call.context.ResendBreakpoints(at.path);
  return Outcome::Handled();
}

void Set(const ActionCall& call, const BreakpointAt& at) {
  at.store.Set(at.path, at.line);
  if (std::optional<std::string> condition = Expression(call, 2)) {
    at.store.SetCondition(at.path, at.line, std::move(*condition));
  }
}

void Remove(const ActionCall&, const BreakpointAt& at) { at.store.Remove(at.path, at.line); }

void SetEnabled(const ActionCall& call, const BreakpointAt& at) {
  at.store.Set(at.path, at.line, call.id == Id::BreakpointEnable);
}

template <auto set>
void SetModifier(const ActionCall& call, const BreakpointAt& at) {
  (void)(at.store.*set)(at.path, at.line, Expression(call, 2));
}

Outcome ClearEveryFile(const ActionCall& call) {
  BreakpointStore& store = call.context.MutableBreakpointStore();
  const std::vector<BreakpointStore::FileBreakpoints> files = store.SnapshotAll();
  store.Clear();
  for (const BreakpointStore::FileBreakpoints& file : files) {
    call.context.ResendBreakpoints(file.path);
  }
  return Outcome::Handled();
}

Outcome Clear(const ActionCall& call) {
  if (call.args.empty()) {
    return ClearEveryFile(call);
  }
  const std::filesystem::path path = InTheProject(call, call.args[0]);
  call.context.MutableBreakpointStore().ClearFile(path);
  call.context.ResendBreakpoints(path);
  return Outcome::Handled();
}

template <auto act>
Outcome OnTheNamedFunction(const ActionCall& call) {
  const std::string name = JoinCommandArguments(call.args, 0);
  if (name.empty()) {
    return Outcome::Rejected(CommandPrefix(call) + "a function name is required");
  }
  (void)(call.context.debug().*act)(name);
  return Outcome::Handled();
}

Outcome SetFunctionCondition(const ActionCall& call) {
  if (call.args.empty() || call.args[0].empty()) {
    return Outcome::Rejected("breakpoint-function-condition: a function name is required");
  }
  call.context.debug().SetFunctionBreakpointConditionByName(call.args[0], Expression(call, 1));
  return Outcome::Handled();
}

Outcome SetExceptionCondition(const ActionCall& call) {
  if (call.args.empty() || call.args[0].empty()) {
    return Outcome::Rejected("breakpoint-exception-condition: a filter id is required");
  }
  return Outcome::HandledUnless(
      call.context.debug().SetExceptionFilterCondition(call.args[0], Expression(call, 1)));
}

Outcome Launch(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.StartNamedDebugConfig(JoinCommandArguments(call.args, 0)));
}

Outcome RunProgram(const ActionCall& call) {
  const bool typed = !call.args.empty() && call.args[0] == "--type";
  if (typed && call.args.size() < 2) {
    return Outcome::Rejected("debug-run: --type requires an adapter name");
  }
  const std::size_t program = typed ? 2 : 0;
  if (program >= call.args.size() || call.args[program].empty()) {
    return Outcome::Rejected("debug-run: a program path is required");
  }
  const std::vector<std::string> program_args(call.args.begin() + static_cast<std::ptrdiff_t>(program) + 1,
                                              call.args.end());
  return Outcome::HandledUnless(call.context.StartAdHocDebug(call.args[program], program_args,
                                                             typed ? call.args[1] : std::string()));
}

consteval void AddSessionActions(ActionTable<ActionHandler>& table) {
  using Context = WorkspaceActionContext;
  table.Assign(Do<&Context::ToggleDebuggerEnabled>, {Id::DebugToggleEnabled});
  table.Assign(WithDebugger<StartOrContinue>, {Id::DebugStartOrContinue});
  table.Assign(WithDebugger<Step<&DebugService::Continue>>, {Id::DebugContinue});
  table.Assign(WithDebugger<Step<&DebugService::StepOver>>, {Id::DebugStepOver});
  table.Assign(WithDebugger<Step<&DebugService::StepIn>>, {Id::DebugStepIn});
  table.Assign(WithDebugger<Step<&DebugService::StepOut>>, {Id::DebugStepOut});
  table.Assign(WithDebugger<Step<&DebugService::Pause>>, {Id::DebugPause});
  table.Assign(WithDebugger<Step<&DebugService::Restart>>, {Id::DebugRestart});
  table.Assign(WithDebugger<StepBackwards<&DebugService::StepBack>>, {Id::DebugStepBack});
  table.Assign(WithDebugger<StepBackwards<&DebugService::ReverseContinue>>, {Id::DebugReverseContinue});
  table.Assign(WithDebugger<SwitchSession>, {Id::DebugSwitchSession});
  table.Assign(WithDebugger<Do<&Context::StartDebuggingWithFeedback>>, {Id::StartDebugging});
  table.Assign(WithDebugger<StopSession<&Context::StopDebuggingWithFeedback>>, {Id::StopDebugging});
  table.Assign(WithDebugger<StopSession<&Context::StopAllDebugSessions>>, {Id::DebugStopAllSessions});
  table.Assign(WithDebugger<Do<&Context::OpenLaunchConfigPicker>>, {Id::PickLaunchConfig});
  table.Assign(WithDebugger<OpenRepl>, {Id::DebugConsoleRepl});
  table.Assign(WithDebugger<Launch>, {Id::DebugLaunch});
  table.Assign(WithDebugger<RunProgram>, {Id::DebugRun});
}

consteval void AddPaneActions(ActionTable<ActionHandler>& table) {
  using Context = WorkspaceActionContext;
  table.Assign(WithDebugger<Do<&Context::ToggleDebugPane>>, {Id::DebugPaneToggle});
  table.Assign(WithDebugger<Do<&Context::ShowDebugOutput>>, {Id::DebugShowOutput});
  table.Assign(WithDebugger<ShowPane<DebugPaneMode::CallStack>>, {Id::DebugPaneShowCallStack});
  table.Assign(WithDebugger<ShowPane<DebugPaneMode::Variables>>, {Id::DebugPaneShowVariables});
  table.Assign(WithDebugger<ShowPane<DebugPaneMode::Watch>>, {Id::DebugPaneShowWatch});
  table.Assign(WithDebugger<ShowPane<DebugPaneMode::Breakpoints>>, {Id::DebugPaneShowBreakpoints});
  table.Assign(FromTheRowMenu<CopyValue>, {Id::DebugCopyValue});
  table.Assign(FromTheRowMenu<AddToWatch>, {Id::DebugAddToWatch});
}

consteval void AddBreakpointActions(ActionTable<ActionHandler>& table) {
  using Context = WorkspaceActionContext;
  table.Assign(FromTheRowMenu<Do<&Context::RemoveBreakpointFromMenu>>, {Id::DebugBreakpointRemove});
  table.Assign(FromTheRowMenu<OnTheBreakpointOfTheMenu<&Context::BreakpointQuickActionFromMenu>>,
               {Id::DebugBreakpointClearCondition, Id::DebugBreakpointToggleEnabled});
  table.Assign(FromTheRowMenu<OnTheBreakpointOfTheMenu<&Context::EditBreakpointModifierFromMenu>>,
               {Id::DebugBreakpointEditCondition, Id::DebugBreakpointEditHitCondition,
                Id::DebugBreakpointEditLogMessage});
  table.Assign(WithDebugger<ToggleBreakpointAtTheCaret>, {Id::BreakpointToggle});
  table.Assign(WithDebugger<AtTheNamedLine<Set>>, {Id::BreakpointSet});
  table.Assign(WithDebugger<AtTheNamedLine<Remove>>, {Id::BreakpointRemove});
  table.Assign(WithDebugger<AtTheNamedLine<SetEnabled>>, {Id::BreakpointEnable, Id::BreakpointDisable});
  table.Assign(WithDebugger<AtTheNamedLine<SetModifier<&BreakpointStore::SetCondition>>>, {Id::BreakpointCondition});
  table.Assign(WithDebugger<AtTheNamedLine<SetModifier<&BreakpointStore::SetHitCondition>>>,
               {Id::BreakpointHitCondition});
  table.Assign(WithDebugger<AtTheNamedLine<SetModifier<&BreakpointStore::SetLogMessage>>>,
               {Id::BreakpointLogMessage});
  table.Assign(WithDebugger<Clear>, {Id::BreakpointClear});
  table.Assign(WithDebugger<OnTheNamedFunction<&DebugService::AddFunctionBreakpoint>>, {Id::BreakpointFunctionAdd});
  table.Assign(WithDebugger<OnTheNamedFunction<&DebugService::RemoveFunctionBreakpointByName>>,
               {Id::BreakpointFunctionRemove});
  table.Assign(WithDebugger<OnTheNamedFunction<&DebugService::ToggleFunctionBreakpointByName>>,
               {Id::BreakpointFunctionToggle});
  table.Assign(WithDebugger<SetFunctionCondition>, {Id::BreakpointFunctionCondition});
  table.Assign(WithDebugger<SetExceptionCondition>, {Id::BreakpointExceptionCondition});
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  AddSessionActions(table);
  AddPaneActions(table);
  AddBreakpointActions(table);
  return table;
}();

}

ActionHandler DebugActionHandler(ActionId id) { return kHandlers[id]; }

}
