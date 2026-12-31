#include "ScriptedProcessLauncher.h"
#include "TestSupport.h"
#include "support/MockDapAdapter.h"

#include "editor/BreakpointStore.h"
#include "editor/FunctionBreakpointStore.h"
#include "editor/TextViewport.h"
#include "util/JsonValue.h"
#include "util/Waker.h"
#include "workspace/debug/DapProtocol.h"
#include "workspace/debug/DebugBreakpointsModel.h"
#include "workspace/debug/DebugFrameFocus.h"
#include "workspace/debug/DebugService.h"
#include "workspace/CommandSummary.h"
#include "workspace/debug/DebugSession.h"
#include "workspace/debug/DebugVariablesModel.h"
#include "workspace/debug/DebugViewModel.h"
#include "workspace/debug/DebugWatchModel.h"
#include "workspace/debug/LaunchConfig.h"
#include "workspace/PendingRequestTable.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/debug/WorkspaceDapManager.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <signal.h>
#include <sys/resource.h>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::util::JsonValue;
using microide::workspace::DapManager;
using microide::workspace::DebugSession;
using microide::workspace::DebugHoverModel;
using microide::workspace::DebugValueKind;
using microide::workspace::DebugValueTree;
using microide::workspace::DebugVariablesModel;
using microide::workspace::DebugWatchModel;
using microide::workspace::LaunchConfig;
namespace codec = microide::workspace::dap_protocol;

constexpr int kSession = 1;

std::vector<std::string> GdbFlavoredAdapterCommand(const std::filesystem::path& server_path,
                                                   const std::string& mode) {
  return {"python3", server_path.string(), mode, "gdb"};
}

constexpr std::chrono::milliseconds kAdapterHangCeiling{60000};

bool PollUntil(DapManager& manager, const std::function<bool()>& predicate) {
  return WaitUntil(predicate, kAdapterHangCeiling, std::chrono::milliseconds(5),
                   [&manager]() { manager.DrainCallbacks(); });
}

bool PollStaysFalse(DapManager& manager,
                    const std::function<bool()>& predicate,
                    std::chrono::milliseconds settle_window = std::chrono::milliseconds(2000)) {
  return WaitUntil(predicate, settle_window, std::chrono::milliseconds(5),
                   [&manager]() { manager.DrainCallbacks(); });
}

struct CapturedSession {
  std::vector<DebugSession::State> states;
  std::string output;
  bool got_terminated_event = false;
  bool got_terminated_callback = false;
  bool terminated_failed = false;
  std::string terminated_reason;
  std::vector<codec::DapStackFrame> last_frames;
  std::string last_stop_reason;
  int stop_count = 0;
  int resume_count = 0;
  std::vector<codec::DapThread> last_threads;
  std::vector<codec::DapExceptionFilter> advertised_filters;
  int capabilities_changed_count = 0;
};

DebugSession::Callbacks MakeCallbacks(CapturedSession& captured) {
  DebugSession::Callbacks callbacks;
  callbacks.on_output = [&captured](const codec::DapOutputEvent& output) {
    captured.output += output.output;
  };
  callbacks.on_state_changed = [&captured](DebugSession::State state) {
    captured.states.push_back(state);
    if (state == DebugSession::State::Terminated) {
      captured.got_terminated_event = true;
    }
  };
  callbacks.on_terminated = [&captured](DebugSession::State terminal_state,
                                        const std::string& reason) {
    captured.got_terminated_callback = true;
    captured.terminated_failed = terminal_state == DebugSession::State::Failed;
    captured.terminated_reason = reason;
  };
  callbacks.on_stopped = [&captured](const codec::DapStoppedEvent& stop,
                                     const std::vector<codec::DapStackFrame>& frames) {
    captured.last_stop_reason = stop.reason;
    captured.last_frames = frames;
    ++captured.stop_count;
  };
  callbacks.on_resumed = [&captured]() { ++captured.resume_count; };
  callbacks.on_threads = [&captured](const std::vector<codec::DapThread>& threads) {
    captured.last_threads = threads;
  };
  callbacks.on_exception_filters_available =
      [&captured](const std::vector<codec::DapExceptionFilter>& filters) {
        captured.advertised_filters = filters;
      };
  callbacks.on_capabilities_changed = [&captured]() { ++captured.capabilities_changed_count; };
  return callbacks;
}

bool SawState(const CapturedSession& captured, DebugSession::State state) {
  return std::find(captured.states.begin(), captured.states.end(), state) != captured.states.end();
}

void TestDebugSessionDrivesLaunchLifecycleWithConfigurationDone() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "config_done"));
  Expect(manager.HasAdapter("mock"), "adapter should be registered");

  CapturedSession captured;
  LaunchConfig config;
  config.name = "Launch";
  config.type = "mock";
  config.request = "launch";
  config.arguments = *util::ParseJson(R"({"program":"main.py"})");

  Expect(manager.StartSession(config, MakeCallbacks(captured)),
         "session should start against the registered adapter");

  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr &&
                            session->CurrentState() == DebugSession::State::Terminated;
                   }),
         "session should reach Terminated after the adapter emits terminated");

  Expect(SawState(captured, DebugSession::State::Initializing), "session should pass Initializing");
  Expect(SawState(captured, DebugSession::State::Running),
         "configurationDone should drive the session to Running");
  Expect(SawState(captured, DebugSession::State::Terminated), "session should end Terminated");
  Expect(captured.output.find("hello from adapter") != std::string::npos,
         "adapter output event should reach the console callback");
  Expect(captured.got_terminated_event, "terminated should drive the session to Terminated");
  Expect(captured.got_terminated_callback, "on_terminated fires on a clean terminated event");
  Expect(!captured.terminated_failed, "a clean exit reports failed=false");
  Expect(captured.terminated_reason.empty(), "a clean exit carries no reason");
  manager.ShutdownAll();
}

void TestDebugSessionRunsWithoutConfigurationDoneSupport() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "no_config_done"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";

  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr &&
                            session->CurrentState() == DebugSession::State::Terminated;
                   }),
         "session should terminate even without a configurationDone phase");
  Expect(SawState(captured, DebugSession::State::Running),
         "adapter without configurationDone should still reach Running");
  Expect(captured.output.find("hello from adapter") != std::string::npos,
         "output should stream without a configuration phase");
  manager.ShutdownAll();
}

void TestAnAdapterWithoutFiltersTakesNoDefaults() {
  microide::workspace::DebugBreakpointsModel model;
  Expect(!model.SetAdvertisedFilters("bare", {}), "an adapter without exception filters enables none");
  Expect(!model.ChoiceOf("bare").seeded, "and has taken no defaults: a later version of it with filters gets them");
  Expect(model.SetAdvertisedFilters("bare", {{.filter = "uncaught", .label = "Uncaught", .default_enabled = true}}),
         "once it has filters their defaults are taken");
  Expect(model.IsEnabled("uncaught"), "a filter that is on by default is on");
}

void TestEachAdapterKeepsItsOwnExceptionFilters() {
  using microide::workspace::DebugBreakpointsModel;
  using Options = std::vector<std::pair<std::string, std::string>>;
  DebugBreakpointsModel model;
  const std::vector<codec::DapExceptionFilter> python = {
      {.filter = "raised", .label = "Raised"},
      {.filter = "uncaught", .label = "Uncaught", .default_enabled = true, .supports_condition = true},
  };
  const std::vector<codec::DapExceptionFilter> cpp = {
      {.filter = "throw", .label = "Thrown", .default_enabled = true},
      {.filter = "uncaught", .label = "Uncaught"},
  };
  Expect(model.SetAdvertisedFilters("debugpy", python), "the first adapter's defaults are taken");
  Expect(model.ToggleFilter("raised") && model.SetFilterCondition("uncaught", "fatal"), "and the user changes them");

  Expect(model.SetAdvertisedFilters("cppdbg", cpp), "a second adapter's own defaults are taken too");
  Expect(model.ShownAdapter() == "cppdbg" && model.IsEnabled("throw"), "its filter that is on by default is on");
  Expect(!model.IsEnabled("uncaught") && model.FilterConditions().empty(),
         "and a filter both adapters call the same is its own switch, with its own condition");
  Expect(model.ToggleFilter("uncaught"), "which the user turns on for this adapter");
  Expect(model.ToggleFilter("throw"), "turning its default off");
  Expect((model.EnabledFilterOptions("cppdbg") == Options{{"uncaught", ""}}), "its session is sent its choice");
  Expect((model.EnabledFilterOptions("debugpy") == Options{{"uncaught", "fatal"}, {"raised", ""}}),
         "and the first adapter's session is still sent what was chosen for it");
  Expect(model.EnabledFilterOptions("lldb").empty(), "an adapter never seen is sent nothing");

  Expect(!model.SetAdvertisedFilters("debugpy", python), "the first adapter comes back with its choice, not its defaults");
  Expect(model.IsEnabled("raised") && model.IsEnabled("uncaught") && model.FilterConditions().size() == 1,
         "and the panel shows it");
  model.Rebuild(editor::BreakpointStore{}, editor::FunctionBreakpointStore{});
  Expect(model.Rows().size() == 3 && model.Rows()[2].enabled && model.Rows()[2].secondary == "when fatal",
         "in its rows");
}

void TestAnAdapterThatWaitsForTheLaunchIsLaunched() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("debugpy", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "debugpy"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "debugpy";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.got_terminated_event; }),
         "an adapter that announces itself only after the launch request gets that request");
  Expect(SawState(captured, DebugSession::State::Running), "the session runs once it is configured");
  Expect(!captured.terminated_failed, "the program runs to its end");
  manager.ShutdownAll();
}

void TestAnAdapterThatEndsAndExitsIsHeardToTheEnd() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "last_words"));
  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);
  bool asked = false;
  bool all_queued = false;
  callbacks.on_output = [&](const codec::DapOutputEvent& output) {
    captured.output += output.output;
    if (std::exchange(asked, true)) {
      return;
    }
    DebugSession& session = *manager.ActiveSession();
    session.RequestEvaluate("bye", -1, "repl", {});
    constexpr std::size_t kOutputTerminatedAndFailedEvaluate = 3;
    all_queued = WaitUntil(
        [&]() {
          return !session.Client().IsRunning() &&
                 session.Client().PendingRequestCount() >= kOutputTerminatedAndFailedEvaluate;
        },
        kAdapterHangCeiling, std::chrono::milliseconds(5));
  };
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     manager.ReapExitedSessions();
                     return captured.got_terminated_callback;
                   }),
         "the session ends");
  Expect(all_queued, "the adapter had exited with its last messages still queued");
  Expect(!captured.terminated_failed, "an adapter that announced the end did not fail");
  Expect(captured.output.find("last words") != std::string::npos, "its last output is shown");
  manager.ShutdownAll();
}

void TestAnAdapterThatFailsToStartSaysWhy() {
  for (const char* const type : {"mock", "gdb"}) {
    DapManager manager;
    manager.RegisterAdapter(type, platform::SharedLocalProcessLauncher(), {"sh", "-c", "read -r header; exit 3"});
    CapturedSession captured;
    LaunchConfig config;
    config.type = type;
    config.request = "launch";
    Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
    Expect(PollUntil(manager,
                     [&]() {
                       manager.ReapExitedSessions();
                       return captured.got_terminated_callback;
                     }),
           "the session ends");
    Expect(captured.terminated_failed, "an adapter that exits before it answers has failed");
    Expect(captured.terminated_reason.find("initialize response") != std::string::npos,
           "the reason names what the adapter left unanswered, not only that it is gone: " +
               captured.terminated_reason);
    manager.ShutdownAll();
  }
}

void TestDebugSessionLaunchHandshakeOrder() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("gdb", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "config_done"));

  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);

  const std::filesystem::path source_path = "/proj/main.py";
  callbacks.breakpoint_provider = [&]() {
    editor::BreakpointStore::FileBreakpoints file;
    file.path = source_path;
    file.breakpoints.push_back(editor::Breakpoint{.line = 4});
    file.breakpoints.push_back(editor::Breakpoint{.line = 9});
    return std::vector<editor::BreakpointStore::FileBreakpoints>{file};
  };
  std::vector<codec::DapBreakpoint> verified;
  std::vector<int> verified_requested_lines;
  std::filesystem::path verified_path;
  callbacks.on_breakpoints_verified =
      [&](const std::filesystem::path& path, const std::vector<int>& requested_lines,
          const std::vector<codec::DapBreakpoint>& breakpoints) {
        verified_path = path;
        verified_requested_lines = requested_lines;
        verified = breakpoints;
      };

  LaunchConfig config;
  config.type = "gdb";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "session should start");

  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr &&
                            session->CurrentState() == DebugSession::State::Terminated;
                   }),
         "session should reach Terminated");

  Expect(verified.size() == 2, "adapter should verify both breakpoints");
  if (verified.size() == 2) {
    Expect(verified[0].line == 5 && verified[1].line == 10,
           "0-based store lines should be sent as 1-based DAP lines");
    Expect(verified[0].verified && verified[1].verified, "breakpoints should report verified");
  }
  Expect(verified_path == source_path, "verification should carry the source path");
  Expect(verified_requested_lines == std::vector<int>({5, 10}),
         "verification should carry the requested 1-based lines in send order");

  Expect(!captured.terminated_failed, "spec-compliant handshake must not fail the session");

  const std::size_t order_pos = captured.output.find("commands:");
  Expect(order_pos != std::string::npos, "adapter should emit its command order");
  const std::size_t launch_pos = captured.output.find("launch", order_pos);
  const std::size_t set_pos = captured.output.find("setBreakpoints", order_pos);
  const std::size_t cfg_pos = captured.output.find("configurationDone", order_pos);
  Expect(launch_pos != std::string::npos && set_pos != std::string::npos &&
             cfg_pos != std::string::npos,
         "adapter should record launch, setBreakpoints, and configurationDone");
  Expect(set_pos < launch_pos,
         "setBreakpoints must be sent before launch, or an adapter that runs on "
         "launch never arms them");
  Expect(launch_pos < cfg_pos, "launch must be sent before configurationDone");
  manager.ShutdownAll();
}

void TestDebugSessionResolvesStackOnStopAndStepsResume() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "session should resolve a stack on the first stop");
  Expect(captured.last_stop_reason == "breakpoint", "stop reason should propagate");
  Expect(captured.last_frames.size() == 2, "both stack frames should resolve");
  if (captured.last_frames.size() == 2) {
    Expect(captured.last_frames[0].name == "main" && captured.last_frames[0].line == 10,
           "top frame should be the 1-based DAP line from the adapter");
    Expect(captured.last_frames[0].source.path == "/proj/main.py",
           "top frame should carry its source path");
  }

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  const int stops_before = captured.stop_count;
  session->StepOver();
  Expect(PollUntil(manager, [&]() { return captured.stop_count > stops_before; }),
         "step over should drive another stop");
  Expect(captured.output.find("cmd:next") != std::string::npos,
         "StepOver should send the DAP `next` command");
  Expect(captured.resume_count >= 1, "stepping should fire on_resumed optimistically");

  const auto step_and_wait = [&](const char* dap_command, auto&& send) {
    const int stops = captured.stop_count;
    const std::string marker = std::string("cmd:") + dap_command;
    send();
    Expect(PollUntil(manager,
                     [&]() {
                       return captured.output.find(marker) != std::string::npos &&
                              captured.stop_count > stops;
                     }),
           std::string("the session should send the DAP `") + dap_command +
               "` command and stop again (the mock adapter re-stops after every resume)");
  };
  step_and_wait("stepIn", [&] { session->StepIn(); });
  step_and_wait("stepOut", [&] { session->StepOut(); });
  session->Continue();
  Expect(PollUntil(manager,
                   [&]() { return captured.output.find("cmd:continue") != std::string::npos; }),
         "Continue should send the DAP `continue` command");
  manager.ShutdownAll();
}

void TestDebugSessionDropsStaleStackResolvedAfterResume() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stale_stack"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager,
                   [&]() {
                     const auto* s = manager.ActiveSession();
                     return s != nullptr && s->CurrentState() == DebugSession::State::Stopped;
                   }),
         "session should reach Stopped while the stack is still pending");
  Expect(captured.stop_count == 0, "on_stopped must not fire before the stack resolves");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  session->Continue();
  Expect(session->CurrentState() == DebugSession::State::Running,
         "Continue flips the session to Running synchronously");

  Expect(PollUntil(manager,
                   [&]() {
                     return captured.output.find("stale-stack-flushed") != std::string::npos;
                   }),
         "adapter should flush the stale stack after the resume");

  Expect(captured.stop_count == 0,
         "a stackTrace resolving after a resume must not re-project a stopped view");
  Expect(captured.resume_count == 1, "the resume should have fired exactly once");
  Expect(manager.ActiveSession() == nullptr ||
             manager.ActiveSession()->CurrentState() != DebugSession::State::Stopped,
         "the session must not be dragged back to Stopped by the stale stack");
  manager.ShutdownAll();
}

void TestDebugSessionRejectedResumeRestoresStoppedView() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "reject_resume"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "the session should reach the initial stop");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr && session->CurrentState() == DebugSession::State::Stopped,
         "the session should be stopped before the resume");
  const int stops_before = captured.stop_count;

  session->Continue();
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* s = manager.ActiveSession();
                     return s != nullptr &&
                            s->CurrentState() == DebugSession::State::Stopped &&
                            captured.stop_count > stops_before;
                   }),
         "a rejected resume must restore the Stopped state and re-project the stop");
  manager.ShutdownAll();
}

void TestDebugSessionPauseFromRunning() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "pause"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr &&
                            session->CurrentState() == DebugSession::State::Running;
                   }),
         "session should reach Running with no initial stop");

  manager.ActiveSession()->Pause();
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "pause should drive the adapter to a stop");
  Expect(captured.output.find("cmd:pause") != std::string::npos,
         "Pause should send the DAP `pause` command after resolving a thread");
  manager.ShutdownAll();
}

void TestDebugSessionPauseInterruptsAGdbStillStartingTheProgram() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          GdbFlavoredAdapterCommand(server_path, "gdb15_wedged"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr &&
                            session->CurrentState() == DebugSession::State::Running &&
                            session->debuggee_pid() > 0;
                   }),
         "the session runs and knows its program's process from the `process` event");

  manager.ActiveSession()->Pause();
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "Pause stops a program whose gdb is still inside configurationDone");
  manager.ShutdownAll();
}

void TestTheSelectedBreakpointRowFollowsItsBreakpoint() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::ProjectWorkspaceState& state = context.current_project_state;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = state.breakpoint_store;
  store.Set("/p/main.cpp", 4);
  store.Set("/p/main.cpp", 5);
  service.SyncBreakpointsPanel();
  int& selected = state.debug_pane.breakpoints_selected_row;
  const auto selected_row = [&]() -> const microide::workspace::DebugBreakpointRowView& {
    return state.debug_breakpoints_panel.Rows().at(static_cast<std::size_t>(selected));
  };
  selected = 2;
  Expect(selected_row().display == "main.cpp:6", "the second breakpoint is selected");

  store.Toggle("/p/alpha.cpp", 0);
  service.ResendBreakpointsForFile("/p/alpha.cpp");
  Expect(selected_row().display == "main.cpp:6", "a breakpoint set above it does not take its selection");

  state.debug_breakpoints_panel.SetAdvertisedFilters("mock", {codec::DapExceptionFilter{.filter = "throw", .label = "Throw"}});
  service.SyncBreakpointsPanel();
  Expect(selected_row().display == "main.cpp:6", "nor do the exception filters of a session that starts");

  Expect(service.ShiftBreakpointsForAppliedEdit(
             "/p/main.cpp", microide::editor::AppliedEdit{.range_before = {{0, 0}, {0, 0}},
                                                          .replacement_text = "\n",
                                                          .removed_on_end_line = {}}),
         "a line inserted at the top moves both breakpoints");
  Expect(selected_row().display == "main.cpp:7", "the selection moves with its line, not to the one now on line 6");

  service.FollowBreakpointsThroughRename("/p/main.cpp", "/p/aardvark.cpp");
  Expect(selected_row().display == "aardvark.cpp:7", "nor does a rename that sorts the file elsewhere lose it");

  store.Remove("/p/alpha.cpp", 0);
  store.Remove("/p/aardvark.cpp", 6);
  service.ResendBreakpointsForFile("/p/aardvark.cpp");
  Expect(state.debug_breakpoints_panel.Rows().size() == 4 && selected == 3,
         "a removed row hands the selection to a row that is there");
}

void TestBreakpointsFollowLinesDeletedAndTypedOverAtTwoCarets() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\nl1\nl2\nl3\nl4\nl5\nl6\nl7", path);
  store.Set(path, 6);
  const auto expect_at = [&](std::size_t line, const std::string& when) {
    const std::vector<microide::editor::Breakpoint>& held = *store.FindByPath(path);
    Expect(held.size() == 1 && held.front().line == line && viewport.lines()[line].ends_with("l6"),
           "the breakpoint is on l6 " + when + ", got line " + std::to_string(held.empty() ? 99 : held.front().line));
  };
  (void)service.ShiftBreakpointsForViewportEdit(viewport);

  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{3, 0}});
  Expect(viewport.DeleteCurrentLine() && viewport.lines().size() == 6, "a line goes at each caret");
  (void)service.ShiftBreakpointsForViewportEdit(viewport);
  expect_at(4, "after Delete Line");
  Expect(viewport.Undo(), "the deletion is undone");
  (void)service.ShiftBreakpointsForViewportEdit(viewport);
  expect_at(6, "after its undo");

  viewport.SetSecondaryCarets({});
  viewport.MoveCursorTo(0, 1);
  viewport.MoveCursorTo(1, 1, true);
  viewport.SetSecondaryCaretsWithRanges(std::vector<microide::editor::SelectionRange>{{{3, 1}, {4, 1}}});
  viewport.InsertCharacter('x');
  Expect(viewport.lines().size() == 6, "a character typed over two selections joins their lines");
  (void)service.ShiftBreakpointsForViewportEdit(viewport);
  expect_at(4, "after typing over them");
}

std::string JoinedBreakpointLines(const editor::BreakpointStore& store, const std::filesystem::path& path) {
  std::string joined;
  for (const editor::Breakpoint& breakpoint : *store.FindByPath(path)) {
    joined += (joined.empty() ? "" : ",") + std::to_string(breakpoint.line);
  }
  return joined;
}

void TestBreakpointsFollowAMultiCaretEditAndItsUndo() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\nl1\nl2\nl3\nl4\nl5", path);
  for (const std::size_t line : {1, 2, 4}) {
    store.Set(path, line);
  }
  const auto lines = [&] { return JoinedBreakpointLines(store, path); };
  Expect(!service.ShiftBreakpointsForViewportEdit(viewport), "an unedited buffer moves no breakpoint");

  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{3, 0}});
  viewport.InsertNewline();
  Expect(viewport.lines().size() == 8 && viewport.lines()[2] == "l1" && viewport.lines()[5] == "l3",
         "both carets push their line down");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,3,6",
         "the breakpoints follow their lines through an edit at two carets, got " + lines());

  Expect(viewport.Undo(), "the edit is undone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,4",
         "and come back with its undo, got " + lines());

  Expect(viewport.Redo(), "the edit is redone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,3,6",
         "and go again with its redo, got " + lines());

  viewport.MoveCursorTo(2, 1);
  viewport.SetSecondaryCarets({{5, 1}});
  viewport.InsertNewline();
  Expect(viewport.lines().size() == 10 && viewport.lines()[3] == "1" && viewport.lines()[7] == "3",
         "both carets split their line");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,4,8",
         "a split line keeps its breakpoint and the lines under it move, got " + lines());
}

void TestBreakpointsFollowAReplaceAllThatAddsLines() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\na;b\nl2\nc;d\nl4", path);
  for (const std::size_t line : {1, 2, 4}) {
    store.Set(path, line);
  }
  const auto lines = [&] { return JoinedBreakpointLines(store, path); };
  (void)service.ShiftBreakpointsForViewportEdit(viewport);

  Expect(viewport.ReplaceAllRanges({{{1, 1}, {1, 2}}, {{3, 1}, {3, 2}}}, ";\n").has_value() &&
             viewport.lines().size() == 7,
         "both separators become a line break");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,3,6",
         "the breakpoints follow their lines, got " + lines());
  Expect(viewport.Undo(), "the replacement is undone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,4",
         "and come back with its undo, got " + lines());
}

void TestBreakpointsFollowCaretsOnNeighbouringLines() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\nabcd\nefgh\nl3", path);
  store.Set(path, 1);
  store.Set(path, 2);
  const auto lines = [&] { return JoinedBreakpointLines(store, path); };
  (void)service.ShiftBreakpointsForViewportEdit(viewport);

  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{2, 0}});
  viewport.InsertNewline();
  Expect(viewport.lines().size() == 6 && viewport.lines()[2] == "abcd" && viewport.lines()[4] == "efgh",
         "each caret pushes its line down");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,4",
         "each breakpoint goes down with its line, got " + lines());

  viewport.MoveCursorTo(2, 2);
  viewport.SetSecondaryCarets({{4, 2}});
  viewport.InsertNewline();
  Expect(viewport.lines().size() == 8 && viewport.lines()[3] == "cd" && viewport.lines()[5] == "ef",
         "each caret splits its line");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,5",
         "each breakpoint stays on the first half of its line, got " + lines());
}

void TestBreakpointsFollowTheUndoOfCaretsOnNeighbouringLines() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\nabcd\nefgh\nl3", path);
  store.Set(path, 1);
  store.Set(path, 2);
  store.Set(path, 3);
  const auto lines = [&] { return JoinedBreakpointLines(store, path); };
  (void)service.ShiftBreakpointsForViewportEdit(viewport);

  viewport.MoveCursorTo(1, 0);
  viewport.SetSecondaryCarets({{2, 0}});
  viewport.InsertNewline();
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,4,5",
         "each breakpoint goes down with its line, got " + lines());
  Expect(viewport.Undo() && viewport.lines().size() == 4, "the two new lines are undone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,3",
         "each breakpoint comes back up with its line, got " + lines());
  Expect(viewport.Redo() && viewport.lines().size() == 6, "the two new lines are redone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,4,5",
         "each breakpoint goes down again with its line, got " + lines());
  Expect(viewport.Undo(), "and undone again");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,3",
         "an entry that went through redo still knows each caret, got " + lines());

  viewport.MoveCursorTo(1, 2);
  viewport.SetSecondaryCarets({{2, 2}});
  viewport.InsertNewline();
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,3,5",
         "each breakpoint stays on the first half of its line, got " + lines());
  Expect(viewport.Undo(), "the two splits are undone");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,3",
         "each breakpoint is on its joined line, got " + lines());

  viewport.MoveCursorTo(2, 0);
  viewport.SetSecondaryCarets({{3, 0}});
  viewport.Backspace();
  Expect(viewport.lines().size() == 2 && viewport.lines()[1] == "abcdefghl3", "both carets join their line to the one above");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1", "the joined lines share one breakpoint");
  store.Set(path, 0);
  Expect(viewport.Undo() && viewport.lines().size() == 4, "the joins are undone");
  Expect(!service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "0,1",
         "the breakpoint stays on the first of the lines that were joined, got " + lines());
}

void TestBreakpointsFollowTheUndoOfCaretsInsideAnUndoGroup() {
  struct Case {
    const char* what;
    bool an_edit_first;
    const char* done;
  };
  for (const Case& c : {Case{"alone in its group", false, "2,4,5"}, Case{"after another edit of its group", true, "3,5,6"}}) {
    microide::workspace::WorkspaceContext context;
    microide::workspace::DebugService service;
    service.Configure(context, microide::workspace::DebugService::Operations{});
    auto& store = context.current_project_state.breakpoint_store;
    const std::filesystem::path path = "/p/main.cpp";
    microide::editor::TextViewport viewport;
    viewport.LoadContent("l0\nabcd\nefgh\nl3", path);
    store.Set(path, 1);
    store.Set(path, 2);
    store.Set(path, 3);
    const auto lines = [&] {
      std::string joined;
      for (const microide::editor::Breakpoint& breakpoint : *store.FindByPath(path)) {
        joined += (joined.empty() ? "" : ",") + std::to_string(breakpoint.line);
      }
      return joined;
    };
    (void)service.ShiftBreakpointsForViewportEdit(viewport);

    viewport.BeginUndoGroup();
    std::size_t first_caret_line = 1;
    if (c.an_edit_first) {
      viewport.MoveCursorTo(0, 2);
      viewport.InsertNewline();
      first_caret_line = 2;
    }
    viewport.MoveCursorTo(first_caret_line, 0);
    viewport.SetSecondaryCarets({{first_caret_line + 1, 0}});
    viewport.InsertNewline();
    viewport.EndUndoGroup();
    const std::string what = std::string("an edit at two carets ") + c.what + ": ";
    Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == c.done,
           what + "each breakpoint goes down with its line, got " + lines());
    Expect(viewport.Undo() && viewport.lines().size() == 4, what + "the group is undone in one step");
    Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "1,2,3",
           what + "each breakpoint comes back up with its line, got " + lines());
    Expect(viewport.Redo(), what + "the group is redone");
    Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == c.done,
           what + "each breakpoint goes down again with its line, got " + lines());
  }
}

void TestBreakpointsFollowTheUndoOfDeletesAtCaretsOnNeighbouringLines() {
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  auto& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path path = "/p/main.cpp";
  microide::editor::TextViewport viewport;
  viewport.LoadContent("l0\nabcd\nefgh\nl3\nl4\nl5", path);
  store.Set(path, 4);
  store.Set(path, 5);
  const auto lines = [&] { return JoinedBreakpointLines(store, path); };
  (void)service.ShiftBreakpointsForViewportEdit(viewport);

  viewport.MoveCursorTo(2, 1);
  viewport.SetSecondaryCarets({{3, 1}});
  viewport.Backspace();
  (void)service.ShiftBreakpointsForViewportEdit(viewport);
  viewport.Backspace();
  Expect(viewport.lines().size() == 4 && viewport.lines()[1] == "abcdfgh3", "the second delete joins both lines");
  Expect(service.ShiftBreakpointsForViewportEdit(viewport) && lines() == "2,3",
         "the breakpoints under the joins go up two lines, got " + lines());
  while (viewport.lines().size() < 6 || viewport.lines()[2] != "efgh") {
    Expect(viewport.Undo(), "the deletes are undone");
    (void)service.ShiftBreakpointsForViewportEdit(viewport);
  }
  Expect(lines() == "4,5", "the breakpoints come back down with the lines, got " + lines());
  while (viewport.lines().size() > 4) {
    Expect(viewport.Redo(), "the deletes are redone");
    (void)service.ShiftBreakpointsForViewportEdit(viewport);
  }
  Expect(lines() == "2,3", "and go up again, got " + lines());
}

void TestDebugServiceStopAllDoesNotWaitOnAWedgedGdb() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          GdbFlavoredAdapterCommand(server_path, "gdb15_wedged"));
  LaunchConfig config;
  config.name = "session";
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session should start");
  const auto pump_until = [&](const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      service.ConsumeDapCallbacks();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return done();
  };
  int pid = 0;
  Expect(pump_until([&]() {
           const DebugSession* session = manager.ActiveSession();
           pid = session != nullptr ? session->debuggee_pid() : 0;
           return pid > 0;
         }),
         "the session runs its program, still inside configurationDone");

  service.StopAllDebugging();
  Expect(manager.SessionCount() == 1,
         "Stop All returns without joining the adapter (the session is still ending)");
  Expect(pump_until([&]() { return manager.SessionCount() == 0; }),
         "the session ends and is pruned");
  Expect(WaitUntil([pid] { return ::kill(pid, 0) != 0; }, std::chrono::seconds(20)), "and its program is gone");
}

void TestLeavingAProjectDoesNotWaitForItsDebugger() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "ignores_goodbye"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session starts");
  Expect(PollUntil(manager,
                   [&]() { return manager.ActiveSession()->CurrentState() == DebugSession::State::Running; }),
         "and runs");

  service.RetireCurrentProjectSessions();
  Expect(manager.SessionCount() == 0, "the project has no session left");
  Expect(service.RetiringSessionCount() == 1, "its adapter is still ending, and nobody waited for it");
  Await(
      [&] {
        service.ConsumeDapCallbacks();
        return service.RetiringSessionCount() == 0;
      },
      "and is let go once it has ended");
}

void TestDebugSessionPausesAThreadAnnouncedByEvent() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "pause_silent_threads"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr && session->CurrentState() == DebugSession::State::Running;
                   }),
         "session should reach Running");
  manager.ActiveSession()->Pause();
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "pause should stop a program whose adapter answers no `threads` while it runs");
  Expect(captured.output.find("cmd:pause") != std::string::npos, "the `pause` request is sent");
  manager.ShutdownAll();
}

void TestDebugSessionForgetsAPauseTheProgramStoppedBefore() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "pause_silent_threads"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr && session->CurrentState() == DebugSession::State::Running;
                   }),
         "session should reach Running");

  DebugSession& session = *manager.ActiveSession();
  const auto adapter_answered_everything_before = [&]() {
    bool answered = false;
    Expect(session.Client().SendRequestAsync("sync", JsonValue(nullptr),
                                             [&answered](const codec::DapResponse&) { answered = true; }),
           "a request is sent");
    return PollUntil(manager, [&answered]() { return answered; });
  };
  const auto deliver = [&](const std::string& event, util::JsonObject body) {
    session.Client().InjectTestEvent(event, JsonValue(std::move(body)));
    manager.DrainCallbacks();
  };
  const auto thread_event = [&](const char* reason, std::int64_t thread_id) {
    deliver("thread", {{"reason", JsonValue(reason)}, {"threadId", JsonValue(thread_id)}});
  };
  Expect(adapter_answered_everything_before(), "the adapter has announced its thread");
  thread_event("exited", 1);
  session.Pause();
  deliver("stopped", {{"reason", JsonValue("breakpoint")}, {"threadId", JsonValue(std::int64_t{1})}});
  Expect(session.CurrentState() == DebugSession::State::Stopped, "the program stops at a breakpoint first");
  deliver("continued", {{"threadId", JsonValue(std::int64_t{1})}, {"allThreadsContinued", JsonValue(true)}});
  Expect(session.CurrentState() == DebugSession::State::Running, "the program runs on after the breakpoint");
  thread_event("started", 2);
  Expect(adapter_answered_everything_before(), "the adapter has read every request");
  Expect(captured.output.find("cmd:pause") == std::string::npos,
         "a pause the breakpoint already answered is not sent once the program runs on");
  manager.ShutdownAll();
}

void TestDapManagerCountsTheRequestsStillInFlight() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  Expect(manager.PendingRequestCount() == 0, "no session has no request in flight");
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "pause_silent_threads"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr && session->CurrentState() == DebugSession::State::Running &&
                            manager.PendingRequestCount() == 0;
                   }),
         "the handshake's requests are all answered once the session runs");
  for (int i = 0; i < 2; ++i) {
    Expect(manager.ActiveSession()->Client().SendRequestAsync(
               "threads", util::JsonValue(nullptr), [](const codec::DapResponse&) {}),
           "a threads request is sent");
  }
  Expect(PollUntil(manager, [&]() { return manager.PendingRequestCount() == 2; }),
         "two threads requests the adapter never answers while the program runs are in flight, counted " +
             std::to_string(manager.PendingRequestCount()));
  const auto in_a_minute = std::chrono::steady_clock::now() + std::chrono::minutes(1);
  Expect(manager.OldestPendingMsByAdapter(in_a_minute)["mock"] >= 60'000, "a request ages while it waits");
  manager.ShutdownAll();
  Expect(manager.PendingRequestCount() == 0, "a shut-down session has no request in flight");
  Expect(manager.OldestPendingMsByAdapter(in_a_minute).empty(), "nor the age of one");
}

void TestDapManagerWakesForAnAnswerLeftInItsMailbox() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  constexpr util::WakeChannel kAdapterWake = 0x7d51;
  std::vector<util::WakeChannel> wakes;
  std::mutex wakes_mutex;
  util::SetWakePusherForTesting([&](util::WakeChannel channel) {
    std::scoped_lock lock(wakes_mutex);
    wakes.push_back(channel);
    return true;
  });
  const auto woken = [&]() {
    std::scoped_lock lock(wakes_mutex);
    return std::count(wakes.begin(), wakes.end(), kAdapterWake);
  };
  DapManager manager;
  manager.SetWakeChannel(kAdapterWake);
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "pause"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr && session->CurrentState() == DebugSession::State::Running &&
                            manager.PendingRequestCount() == 0;
                   }),
         "the session runs with its handshake answered");

  bool answered = false;
  const auto wakes_before = woken();
  Expect(manager.ActiveSession()->Client().SendRequestAsync(
             "threads", util::JsonValue(nullptr), [&answered](const codec::DapResponse&) { answered = true; }),
         "a threads request is sent");
  Expect(WaitUntil([&]() { return woken() > wakes_before; }, kAdapterHangCeiling,
                   std::chrono::milliseconds(5), []() {}),
         "the answer arrives and pushes its wake");
  Expect(!answered && manager.PendingRequestCount() == 1,
         "the answer waits in the mailbox until the main thread drains it");

  const auto wakes_after_answer = woken();
  manager.WakeForQueuedCallbacks();
  Expect(woken() == wakes_after_answer + 1,
         "an answer left in the mailbox -- its wake taken by another project's drain -- asks for its wake again");
  manager.DrainCallbacks();
  Expect(answered && manager.PendingRequestCount() == 0, "the drain delivers it");
  manager.WakeForQueuedCallbacks();
  Expect(woken() == wakes_after_answer + 1, "an empty mailbox asks for no wake");

  util::SetWakePusherForTesting(nullptr);
  manager.ShutdownAll();
}

void TestTeardownEndsALaunchedDebuggeeAndSparesAnAttachedOne() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  const auto record = temp_dir.path() / "disconnect.txt";
  ScopedEnvVar record_env("MOCK_DAP_RECORD", record.string());
  for (const std::string request : {"launch", "attach"}) {
    std::filesystem::remove(record);
    DapManager manager;
    manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "pause"));
    CapturedSession captured;
    LaunchConfig config;
    config.type = "mock";
    config.request = request;
    Expect(manager.StartSession(config, MakeCallbacks(captured)), request + ": the session should start");
    Expect(PollUntil(manager,
                     [&]() {
                       const auto* session = manager.ActiveSession();
                       return session != nullptr && session->CurrentState() == DebugSession::State::Running;
                     }),
           request + ": the session should run");
    manager.ShutdownAll();
    const std::string sent = ReadFile(record);
    const bool terminates = sent.find("\"terminateDebuggee\": true") != std::string::npos;
    Expect(request == "launch" ? terminates : !terminates,
           request + ": the teardown's disconnect " +
               (request == "launch" ? "ends the launched debuggee" : "leaves the attached process") + " (" +
               sent + ")");
  }
}

void TestAStoppedAttachLeavesItsProcess() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  const auto record = temp_dir.path() / "asked.txt";
  ScopedEnvVar record_env("MOCK_DAP_RECORD", record.string());
  for (const std::string request : {"launch", "attach"}) {
    std::filesystem::remove(record);
    DapManager manager;
    manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "pause"));
    CapturedSession captured;
    LaunchConfig config;
    config.type = "mock";
    config.request = request;
    Expect(manager.StartSession(config, MakeCallbacks(captured)), request + ": the session starts");
    Expect(PollUntil(manager, [&]() { return SawState(captured, DebugSession::State::Running); }), request + ": runs");
    manager.StopActiveSession();
    Expect(PollUntil(manager, [&]() { return captured.got_terminated_callback; }), request + ": and stops");
    manager.ShutdownAll();
    const std::string asked = ReadFile(record);
    Expect((asked.find("terminate\n") != std::string::npos) == (request == "launch"),
           request + ": only a launched program is asked to end (" + asked + ")");
  }
}

void TestOnlyAStopHasADeadline() {
  using Table = microide::workspace::PendingRequestTable<std::function<void()>>;
  Table table;
  int id = 0;
  for (const char* command : {"launch", "attach", "configurationDone", "stackTrace", "variables", "evaluate"}) {
    table.Add(++id, [] {}, codec::RequestDeadline(command));
  }
  const auto much_later = Table::Clock::now() + std::chrono::hours(1);
  Expect(table.Sweep(true, much_later, [](int, Table::Entry) {}) == 0, "an adapter may take as long as its work takes");
  table.Add(++id, [] {}, codec::RequestDeadline("terminate"));
  Expect(table.Sweep(true, much_later, [](int, Table::Entry) {}) == 1, "a stop it ignores is given up on");
}

void TestAnAdapterRunsUnderTheLimitsOfItsHost() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "limits"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "the session starts");
  Expect(PollUntil(manager, [&]() { return captured.output.find("address-space:") != std::string::npos; }),
         "the adapter says what it may map");
  rlimit own{};
  Expect(getrlimit(RLIMIT_AS, &own) == 0, "the host knows its own limit");
  const std::string expected = own.rlim_cur == RLIM_INFINITY ? "-1" : std::to_string(own.rlim_cur);
  Expect(captured.output == "address-space:" + expected + "\n", "it is the host's own: " + captured.output);
  manager.ShutdownAll();
}

void TestThreadsAnsweredBeforeTheStackAreShown() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "threads_first"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session starts");
  const auto& execution = context.current_project_state.debug_execution;
  Expect(PollUntil(manager, [&]() { return execution.stopped; }), "the program stops");
  Expect(execution.threads.size() == 2, "both threads are listed");
  service.StopAllDebugging();
}

void TestARefusedExpressionSaysWhy() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  std::string console;
  service.Configure(context, microide::workspace::DebugService::Operations{
                                 .append_console_output = [&](int, const std::string&, const codec::DapOutputEvent& event) {
                                   console += event.output;
                                 }});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "evaluate"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session starts");
  Expect(PollUntil(manager, [&]() { return context.current_project_state.debug_execution.stopped; }), "and stops");
  Expect(service.EvaluateRepl("refused"), "an expression is typed");
  Expect(PollUntil(manager, [&]() { return console.find("error: ") != std::string::npos; }), "it is refused");
  Expect(console.find("error: No symbol \"refused\" in current context.\n") != std::string::npos,
         "in the adapter's words: " + console);
  service.StopAllDebugging();
}

void TestAStopTheAdapterDoesNotAnswerEndsTheSession() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "silent_terminate"));
  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session != nullptr && session->CurrentState() == DebugSession::State::Running;
                   }),
         "session should reach Running");
  manager.StopActiveSession();
  Expect(PollUntil(manager,
                   [&]() {
                     const auto* session = manager.ActiveSession();
                     return session == nullptr || session->CurrentState() == DebugSession::State::Terminated ||
                            session->CurrentState() == DebugSession::State::Failed;
                   }),
         "a stop the adapter never answers still ends the session");
  manager.ShutdownAll();
}

void TestDebugSessionReverseStepAndContinue() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "reverse"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  Expect(session->Client().Capabilities().supports_step_back,
         "adapter should advertise supportsStepBack");

  const int stops_before = captured.stop_count;
  session->StepBack();
  Expect(PollUntil(manager, [&]() { return captured.stop_count > stops_before; }),
         "step back should drive another stop");
  Expect(captured.output.find("cmd:stepBack") != std::string::npos,
         "StepBack should send the DAP `stepBack` command");
  Expect(captured.resume_count >= 1, "stepping back should fire on_resumed optimistically");

  session->ReverseContinue();
  Expect(PollUntil(manager,
                   [&]() {
                     return captured.output.find("cmd:reverseContinue") != std::string::npos;
                   }),
         "ReverseContinue should send the DAP `reverseContinue` command");
  manager.ShutdownAll();
}

void TestDebugSessionReverseGatedOnCapability() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  Expect(!session->Client().Capabilities().supports_step_back,
         "adapter should not advertise supportsStepBack");

  const int resumes_before = captured.resume_count;
  session->StepBack();
  session->ReverseContinue();
  Expect(!PollStaysFalse(manager,
                    [&]() {
                      return captured.output.find("cmd:stepBack") != std::string::npos ||
                             captured.output.find("cmd:reverseContinue") != std::string::npos ||
                             captured.resume_count > resumes_before;
                    }),
         "reverse commands should be dropped when the adapter lacks supportsStepBack");
  manager.ShutdownAll();
}

void TestDebugSessionReverseEnabledByLateCapabilitiesEvent() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "reverse_late"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  Expect(!session->Client().Capabilities().supports_step_back,
         "adapter should not advertise supportsStepBack at init");
  const int resumes_before = captured.resume_count;
  session->StepBack();
  Expect(!PollStaysFalse(manager,
                    [&]() {
                      return captured.output.find("cmd:stepBack") != std::string::npos ||
                             captured.resume_count > resumes_before;
                    }),
         "step back is dropped before the capability is advertised");

  session->RequestEvaluate("record", 0, "repl", nullptr);
  Expect(PollUntil(manager,
                   [&]() { return session->Client().Capabilities().supports_step_back; }),
         "late capabilities event should flip supportsStepBack on");
  Expect(captured.capabilities_changed_count >= 1,
         "on_capabilities_changed should fire so capability-gated chrome repaints");

  session->StepBack();
  Expect(PollUntil(manager,
                   [&]() { return captured.output.find("cmd:stepBack") != std::string::npos; }),
         "StepBack should reach the wire once the late capability arrives");
  manager.ShutdownAll();
}

void TestDebugSessionVariablesTreeAndSetVariable() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "variables"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "adapter should stop so a frame is focusable");
  Expect(!captured.last_frames.empty(), "a stack frame should resolve on stop");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  const int frame_id = captured.last_frames.empty() ? 0 : captured.last_frames[0].id;

  DebugVariablesModel model;
  model.BeginFrame(frame_id);

  std::vector<DebugValueTree::ChildFetch> scope_fetches;
  bool scopes_done = false;
  session->RequestScopes(frame_id, [&](std::vector<codec::DapScope> scopes) {
    scope_fetches = model.ApplyScopes(scopes);
    scopes_done = true;
  });
  Expect(PollUntil(manager, [&]() { return scopes_done; }), "scopes should resolve");
  Expect(model.Rows()[0].display_name == "Locals" && model.Rows()[0].has_children &&
             model.Rows()[0].expanded,
         "Locals is the first scope and open by default");

  Expect(scope_fetches.size() == 1 && scope_fetches[0].reference == 1000,
         "auto-expanding Locals requests its variablesReference exactly once");
  const int locals_ref = scope_fetches[0].reference;
  bool locals_done = false;
  session->RequestVariables(locals_ref, 0, DebugValueTree::kChildPageSize,
                            [&](bool ok, std::vector<codec::DapVariable> vars) {
                              (void)ok;
                              (void)model.ApplyVariables(locals_ref, vars, 0);
                              locals_done = true;
                            });
  Expect(PollUntil(manager, [&]() { return locals_done; }), "Locals variables should resolve");
  Expect(model.Rows().size() == 4, "Locals + x + obj + Globals should flatten to four rows");
  Expect(model.Rows()[1].display_name == "x" && model.Rows()[1].depth == 1 &&
             !model.Rows()[1].has_children && model.Rows()[1].editable,
         "x should be an editable depth-1 leaf");
  Expect(model.Rows()[2].display_name == "obj" && model.Rows()[2].has_children,
         "obj should be an expandable child");

  const int obj_ref = model.ToggleRow(2).reference;
  Expect(obj_ref == 1001, "expanding obj should request its variablesReference");
  bool obj_done = false;
  session->RequestVariables(obj_ref, 0, DebugValueTree::kChildPageSize,
                            [&](bool ok, std::vector<codec::DapVariable> vars) {
                              (void)ok;
                              (void)model.ApplyVariables(obj_ref, vars, 0);
                              obj_done = true;
                            });
  Expect(PollUntil(manager, [&]() { return obj_done; }), "obj variables should resolve");
  Expect(model.Rows().size() == 5 && model.Rows()[3].display_name == "field" &&
             model.Rows()[3].depth == 2,
         "obj's field should appear nested at depth 2");
  Expect(model.ToggleRow(2).reference == 0 && model.Rows().size() == 4,
         "collapsing obj should drop its children without a refetch");

  const std::uint32_t x_node = model.Rows()[1].node_id;
  bool set_done = false;
  bool set_ok = false;
  session->SetVariable(1000, "x", "99", [&](bool ok, codec::DapSetVariableResult result) {
    set_ok = ok;
    if (ok) {
      model.ApplySetVariable(x_node, result);
    }
    set_done = true;
  });
  Expect(PollUntil(manager, [&]() { return set_done; }), "setVariable should respond");
  Expect(set_ok, "setVariable should succeed when the adapter supports it");
  Expect(model.Rows()[1].display_value == "99", "x's value should reflect the adapter's echo");
  manager.ShutdownAll();
}

void TestAConfigurationRefusedAfterTheLaunchEndsTheSession() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "refuse_config_done"));
  std::optional<DebugSession::State> ended;
  std::string why;
  DebugSession::Callbacks callbacks;
  callbacks.on_terminated = [&](DebugSession::State state, const std::string& reason) {
    ended = state;
    why = reason;
  };
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "the session starts");
  Expect(PollUntil(manager, [&]() { return ended.has_value(); }),
         "a session whose adapter refuses its configuration ends, also when the launch was answered first");
  Expect(ended == DebugSession::State::Failed && why == "not configured", "with the adapter's reason");
  manager.ShutdownAll();
}

void TestARefusedValueSaysWhy() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  std::vector<std::string> errors;
  service.Configure(context, microide::workspace::DebugService::Operations{
                                 .notify_error = [&](const std::string& message) { errors.push_back(message); }});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "variables"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session starts");
  DebugVariablesModel& variables = context.current_project_state.debug_variables;
  const auto x_row = [&]() {
    return static_cast<std::size_t>(
        std::ranges::find(variables.Rows(), "x", &microide::workspace::DebugVariableRowView::display_name) -
        variables.Rows().begin());
  };
  Expect(PollUntil(manager, [&]() { return x_row() < variables.Rows().size(); }), "the stop shows x");
  const auto set_x = [&](const char* value) {
    service.BeginVariableEdit(x_row());
    variables.EditBuffer().SetText(value);
    service.CommitVariableEdit();
    Expect(PollUntil(manager, [&]() { return manager.PendingRequestCount() == 0; }), "the adapter answers");
    return variables.Rows()[x_row()].display_value;
  };
  Expect(set_x("5") == "5" && errors.empty(), "a value the adapter takes is shown, and nothing is said");
  Expect(set_x("refused") == "5", "a value it refuses leaves the old one");
  Expect(errors == std::vector<std::string>{"Cannot set x: not an int"}, "and the adapter's reason is told");
  service.StopAllDebugging();
}

void TestDebugSessionSetVariableGatedOnCapability() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");

  bool callback_fired = false;
  bool callback_ok = true;
  manager.ActiveSession()->SetVariable(
      1000, "x", "5", [&](bool ok, codec::DapSetVariableResult) {
        callback_fired = true;
        callback_ok = ok;
      });
  Expect(PollUntil(manager, [&]() { return callback_fired; }),
         "setVariable callback should fire even when unsupported");
  Expect(!callback_ok, "setVariable should report failure when the adapter lacks the capability");
  manager.ShutdownAll();
}

void TestDebugSessionEvaluateHover() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "evaluate"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "adapter should stop so a frame is focusable");
  Expect(!captured.last_frames.empty(), "a stack frame should resolve on stop");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  Expect(session->Client().Capabilities().supports_evaluate_for_hovers,
         "evaluate-mode adapter advertises supportsEvaluateForHovers");
  const int frame_id = captured.last_frames[0].id;

  DebugHoverModel hover;
  Expect(hover.Classify(frame_id, "count") == DebugHoverModel::Lookup::Miss,
         "fresh model classifies any query as a miss");
  const std::uint64_t generation = hover.Begin(frame_id, "count");
  Expect(hover.Classify(frame_id, "count") == DebugHoverModel::Lookup::Pending,
         "an in-flight query classifies as pending (suppresses re-issue)");
  session->RequestEvaluate("count", frame_id, "hover",
                           [&](bool ok, codec::DapEvaluateResult result) {
                             if (ok) {
                               hover.Resolve(generation, std::move(result.result),
                                             std::move(result.type));
                             } else {
                               hover.Fail(generation);
                             }
                           });
  Expect(PollUntil(manager,
                   [&]() { return hover.status == DebugHoverModel::Status::Resolved; }),
         "evaluate should resolve the hover value");
  Expect(hover.Classify(frame_id, "count") == DebugHoverModel::Lookup::Hit,
         "the resolved value is served as a cache hit");
  Expect(hover.value == "count@" + std::to_string(frame_id) && hover.type == "int",
         "the adapter's evaluated result + type land in the model");
  manager.ShutdownAll();
}

void TestDebugSessionWatchEvaluate() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "evaluate"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "adapter should stop so a frame is focusable");
  Expect(!captured.last_frames.empty(), "a stack frame should resolve on stop");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  const int frame_id = captured.last_frames[0].id;

  DebugWatchModel watch;
  watch.AddExpression("count");
  Expect(watch.Rows().size() == 1 && watch.Rows()[0].display_value.empty(),
         "the watch root starts as a blank placeholder");
  bool resolved = false;
  session->RequestEvaluate(watch.Expressions()[0], frame_id, "watch",
                           [&](bool ok, codec::DapEvaluateResult result) {
                             if (ok) {
                               (void)watch.ApplyEvaluate(0, result);
                             }
                             resolved = true;
                           });
  Expect(PollUntil(manager, [&]() { return resolved; }), "watch evaluate should resolve");
  Expect(watch.Rows()[0].display_value == "count@" + std::to_string(frame_id),
         "the adapter's evaluated value folds onto the watch expression's root");
  manager.ShutdownAll();
}

void TestDebugSessionReplEvaluate() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "evaluate"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "adapter should stop so a frame is focusable");
  Expect(!captured.last_frames.empty(), "a stack frame should resolve on stop");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  const int frame_id = captured.last_frames[0].id;

  bool resolved = false;
  std::string repl_value;
  session->RequestEvaluate("answer", frame_id, "repl",
                           [&](bool ok, codec::DapEvaluateResult result) {
                             if (ok) {
                               repl_value = result.result;
                             }
                             resolved = true;
                           });
  Expect(PollUntil(manager, [&]() { return resolved; }), "repl evaluate should resolve");
  Expect(repl_value == "answer@" + std::to_string(frame_id),
         "the adapter's repl-context result echoes the expression evaluated in the frame");

  bool struct_resolved = false;
  int struct_ref = 0;
  session->RequestEvaluate("obj", frame_id, "repl",
                           [&](bool ok, codec::DapEvaluateResult result) {
                             if (ok) {
                               struct_ref = result.variables_reference;
                             }
                             struct_resolved = true;
                           });
  Expect(PollUntil(manager, [&]() { return struct_resolved; }),
         "structured repl evaluate should resolve");
  Expect(struct_ref == 1001, "a structured repl result carries a variablesReference to expand");
  bool children_resolved = false;
  std::vector<codec::DapVariable> children;
  session->RequestVariables(struct_ref, 0, DebugValueTree::kChildPageSize,
                            [&](bool ok, std::vector<codec::DapVariable> vars) {
                              (void)ok;
                              children = std::move(vars);
                              children_resolved = true;
                            });
  Expect(PollUntil(manager, [&]() { return children_resolved; }),
         "the follow-up variables request should resolve the structured children");
  Expect(children.size() == 1 && children[0].name == "field" && children[0].value == "7",
         "the structured repl result expands one level into its child fields");
  manager.ShutdownAll();
}

void TestDebugSessionHoverFallsBackToReplWithoutCapability() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  Expect(!captured.last_frames.empty(), "a stack frame should resolve on stop");
  const int frame_id = captured.last_frames[0].id;

  bool callback_fired = false;
  bool callback_ok = false;
  std::string value;
  manager.ActiveSession()->RequestEvaluate(
      "count", frame_id, "hover", [&](bool ok, codec::DapEvaluateResult result) {
        callback_fired = true;
        callback_ok = ok;
        if (ok) {
          value = result.result;
        }
      });
  Expect(PollUntil(manager, [&]() { return callback_fired; }),
         "hover evaluate callback should fire");
  Expect(callback_ok, "hover evaluate should succeed via the repl fallback without the capability");
  Expect(value == "count@" + std::to_string(frame_id),
         "the fallback evaluate echoes the expression evaluated in the frame");
  manager.ShutdownAll();
}

void TestDebugHoverModelBehavior() {
  DebugHoverModel hover;
  Expect(hover.status == DebugHoverModel::Status::Empty, "model starts Empty");
  Expect(hover.Classify(1, "x") == DebugHoverModel::Lookup::Miss, "empty model is a miss");

  const std::uint64_t gen = hover.Begin(1, "x");
  Expect(hover.Classify(2, "x") == DebugHoverModel::Lookup::Miss, "different frame is a miss");
  Expect(hover.Classify(1, "y") == DebugHoverModel::Lookup::Miss, "different expr is a miss");
  Expect(hover.Classify(1, "x") == DebugHoverModel::Lookup::Pending, "same key while pending");

  hover.Resolve(gen, "42", "int");
  Expect(hover.Classify(1, "x") == DebugHoverModel::Lookup::Hit && hover.value == "42",
         "resolve under the live generation lands a hit");

  const std::uint64_t gen2 = hover.Begin(1, "x");
  hover.Resolve(gen, "stale", "int");
  Expect(hover.status == DebugHoverModel::Status::Pending && hover.value.empty(),
         "a completion from a superseded generation is ignored");
  hover.Fail(gen2);
  Expect(hover.Classify(1, "x") == DebugHoverModel::Lookup::Failed, "fail marks the query failed");

  hover.Clear();
  Expect(hover.status == DebugHoverModel::Status::Empty &&
             hover.Classify(1, "x") == DebugHoverModel::Lookup::Miss,
         "Clear resets to Empty and bumps the generation");
}

void TestDebugVariablesSelectionStaysOnItsValueWhenChildrenArrive() {
  namespace codec = microide::workspace::dap_protocol;
  microide::workspace::DebugVariablesModel model;
  (void)model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 1000},
                           codec::DapScope{.name = "Globals", .variables_reference = 2000}});
  Expect(model.ToggleRow(0).reference == 1000, "Arguments asks for its children");
  model.SetSelectedRow(2);
  Expect(model.Rows()[2].display_name == "Globals", "Globals is selected below the loading row");

  (void)model.ApplyVariables(1000,
                             {codec::DapVariable{.name = "x", .value = "1", .variables_reference = 0},
                              codec::DapVariable{.name = "y", .value = "2", .variables_reference = 0},
                              codec::DapVariable{.name = "z", .value = "3", .variables_reference = 0}},
                             0);
  Expect(model.Rows()[model.SelectedRow()].display_name == "Globals",
         "the children that arrived above it do not take its selection");
}

void TestDebugVariablesModelTreeBehavior() {
  DebugVariablesModel model;
  model.BeginFrame(7);
  Expect(model.FrameId() == 7, "BeginFrame should record the focused frame id");

  std::vector<codec::DapScope> scopes = {
      codec::DapScope{.name = "Arguments", .variables_reference = 1000},
      codec::DapScope{.name = "Globals", .variables_reference = 2000},
  };
  model.ApplyScopes(scopes);
  Expect(model.Rows().size() == 2, "two scopes flatten to two rows");
  Expect(model.Rows()[0].has_children && !model.Rows()[0].expanded && !model.Rows()[0].editable,
         "a scope row is expandable, collapsed, and not editable");

  Expect(model.ToggleRow(0).reference == 1000,
         "expanding a not-loaded scope returns its reference to fetch");
  (void)model.ApplyVariables(1000,
                       {
                           codec::DapVariable{
                               .name = "x", .value = "1", .type = "int", .variables_reference = 0},
                           codec::DapVariable{.name = "obj",
                                              .value = "{...}",
                                              .type = "Obj",
                                              .variables_reference = 1001},
                       },
                       0);
  Expect(model.Rows().size() == 4, "expanded Arguments interleaves its children before Globals");
  Expect(model.Rows()[1].display_name == "x" && model.Rows()[1].depth == 1,
         "child x sits at depth 1");

  Expect(model.ToggleRow(2).reference == 1001, "expanding obj returns its reference");
  (void)model.ApplyVariables(
      1001, {codec::DapVariable{.name = "field", .value = "7", .variables_reference = 0}}, 0);
  Expect(model.Rows().size() == 5 && model.Rows()[3].depth == 2, "nested field flattens at depth 2");
  Expect(model.ToggleRow(2).reference == 0 && model.Rows().size() == 4,
         "collapse removes the subtree");
  Expect(model.ToggleRow(2).reference == 0 && model.Rows().size() == 5,
         "re-expanding a loaded node does not refetch");

  Expect(!model.BeginEdit(0), "scopes are not editable");
  Expect(model.BeginEdit(1) && model.IsEditing(), "a leaf variable enters edit");
  Expect(model.EditBuffer().text() == "1", "edit buffer seeds with the current value");
  const auto target = model.EditTargetForCommit();
  Expect(target.has_value() && target->container_reference == 1000 && target->name == "x",
         "commit target carries the container ref + name setVariable needs");
  model.ApplySetVariable(model.Rows()[1].node_id,
                         codec::DapSetVariableResult{.value = "42", .type = "int"});
  Expect(model.Rows()[1].display_value == "42", "setVariable result updates the row value");
  model.CancelEdit();
  Expect(!model.IsEditing(), "cancel exits edit mode");

  model.SetSelectedRow(99);
  Expect(model.SelectedRow() == model.Rows().size() - 1, "selection clamps to the last row");
  model.MoveSelection(-100);
  Expect(model.SelectedRow() == 0, "selection clamps to the first row");

  model.Clear();
  Expect(model.Empty() && model.Rows().empty(), "Clear empties the tree");
}

void TestDebugVariablesModelExpansionIsPerSiblingNotByNameOnly() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 1000}});
  Expect(model.ToggleRow(0).reference == 1000, "expanding the scope fetches its ref");
  (void)model.ApplyVariables(1000,
                       {
                           codec::DapVariable{.name = "item",
                                              .value = "a",
                                              .type = "T",
                                              .variables_reference = 1001},
                           codec::DapVariable{.name = "item",
                                              .value = "b",
                                              .type = "T",
                                              .variables_reference = 1002},
                       },
                       0);
  Expect(model.Rows().size() == 3, "scope plus two same-named children flatten to three rows");
  Expect(model.ToggleRow(1).reference == 1001, "expanding the first item fetches its ref");
  (void)model.ApplyVariables(
      1001, {codec::DapVariable{.name = "leaf", .value = "1", .variables_reference = 0}}, 0);
  Expect(model.Rows().size() == 4 && model.Rows()[1].expanded && !model.Rows()[3].expanded,
         "only the first item is expanded before the next stop");

  model.BeginFrame(2);
  model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 2000}});
  const auto child_fetches = model.ApplyVariables(
      2000,
      {
          codec::DapVariable{.name = "item", .value = "a", .type = "T", .variables_reference = 2001},
          codec::DapVariable{.name = "item", .value = "b", .type = "T", .variables_reference = 2002},
      },
      0);
  Expect(child_fetches.size() == 1 && child_fetches[0].reference == 2001,
         "restore must re-expand only the specific sibling that was open, not every same-named one");
}

void TestDebugVariablesShowMoreClearsOnEmptyOverReportedPage() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 1000}});
  model.ToggleRow(0);
  (void)model.ApplyVariables(1000,
                       {codec::DapVariable{.name = "arr",
                                           .value = "[...]",
                                           .type = "int[]",
                                           .variables_reference = 1001,
                                           .indexed_variables = 5,
                                           .count_reported = true}},
                       0);
  std::size_t arr_row = 0;
  for (std::size_t i = 0; i < model.Rows().size(); ++i) {
    if (model.Rows()[i].display_name == "arr") {
      arr_row = i;
      break;
    }
  }
  model.ToggleRow(arr_row);
  (void)model.ApplyVariables(
      1001,
      {codec::DapVariable{.name = "[0]", .value = "1", .variables_reference = 0},
       codec::DapVariable{.name = "[1]", .value = "2", .variables_reference = 0}},
      0);
  bool has_show_more = false;
  for (const auto& row : model.Rows()) {
    has_show_more = has_show_more || row.is_show_more;
  }
  Expect(has_show_more, "an over-reported total leaves a 'show more' affordance after the first page");

  (void)model.ApplyVariables(1001, {}, 2);
  bool still_show_more = false;
  for (const auto& row : model.Rows()) {
    still_show_more = still_show_more || row.is_show_more;
  }
  Expect(!still_show_more,
         "an empty over-range page clears 'show more' instead of persisting it forever");
}

void TestDebugVariablesLocalsOpenByDefault() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  const std::vector<codec::DapScope> scopes = {
      codec::DapScope{.name = "Locals", .variables_reference = 1000},
      codec::DapScope{.name = "Registers", .variables_reference = 2000},
  };

  std::vector<DebugValueTree::ChildFetch> fetches = model.ApplyScopes(scopes);
  Expect(fetches.size() == 1 && fetches[0].reference == 1000,
         "the default Locals scope auto-issues exactly one bounded child fetch");
  Expect(model.Rows()[0].display_name == "Locals" && model.Rows()[0].expanded,
         "Locals is expanded by default on the first stop");
  Expect(model.Rows().back().display_name == "Registers" && !model.Rows().back().expanded,
         "a non-default scope stays collapsed");

  (void)model.ApplyVariables(
      1000, {codec::DapVariable{.name = "x", .value = "1", .type = "int"}}, 0);
  Expect(model.Rows()[0].expanded && model.Rows()[1].display_name == "x",
         "Locals shows its child after the page arrives");
  model.ToggleRow(0);
  Expect(!model.Rows()[0].expanded, "the user collapses Locals");

  model.BeginFrame(1);
  fetches = model.ApplyScopes(scopes);
  Expect(fetches.empty() && !model.Rows()[0].expanded,
         "a collapsed Locals stays collapsed on the next stop (no auto-refetch)");

  model.BeginSession();
  model.BeginFrame(1);
  fetches = model.ApplyScopes(scopes);
  Expect(fetches.size() == 1 && model.Rows()[0].expanded,
         "a new session reopens Locals by default");
}

void TestDebugVariablesScopeCountDoesNotOverflow() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  const std::vector<codec::DapScope> scopes = {
      codec::DapScope{.name = "Locals",
                      .variables_reference = 1000,
                      .named_variables = 2'000'000'000,
                      .indexed_variables = 2'000'000'000,
                      .count_reported = true},
  };
  const std::vector<DebugValueTree::ChildFetch> fetches = model.ApplyScopes(scopes);
  Expect(fetches.size() == 1 && fetches[0].reference == 1000,
         "a huge-count scope still issues one bounded child fetch");
  Expect(fetches[0].count >= 0, "the bounded page count must not be negative");
  Expect(model.Rows()[0].display_name == "Locals",
         "the scope row is produced without overflow UB");
}

void TestDebugVariablesValueKindAndPlaceholder() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  model.ApplyScopes({codec::DapScope{.name = "Registers", .variables_reference = 1000}});
  Expect(model.Rows()[0].kind == DebugValueKind::Scope, "a scope row classifies as Scope");

  Expect(model.ToggleRow(0).reference == 1000,
         "expanding a scope returns its reference to fetch");
  Expect(model.Rows().size() == 2, "an unloaded expanded scope shows one placeholder child");
  Expect(model.Rows()[1].is_placeholder && model.Rows()[1].kind == DebugValueKind::Pending &&
             model.Rows()[1].depth == 1 && !model.Rows()[1].has_children,
         "the placeholder is a dim, non-expandable depth-1 row");

  (void)model.ApplyVariables(
      1000,
      {
          codec::DapVariable{.name = "i", .value = "42", .type = "int"},
          codec::DapVariable{.name = "ratio", .value = "0.5", .type = "double"},
          codec::DapVariable{.name = "label", .value = "\"hi\"", .type = "std::string"},
          codec::DapVariable{.name = "ok", .value = "true", .type = "bool"},
          codec::DapVariable{.name = "name", .value = "0x5555 \"a\"", .type = "const char *"},
          codec::DapVariable{
              .name = "pt", .value = "{...}", .type = "Point", .variables_reference = 1001},
      },
      0);
  Expect(model.Rows().size() == 7, "the placeholder is replaced by the six fetched children");
  const auto kind_of = [&](const char* name) {
    for (const auto& row : model.Rows()) {
      if (row.display_name == name) {
        return row.kind;
      }
    }
    return DebugValueKind::Plain;
  };
  Expect(kind_of("i") == DebugValueKind::Number, "an integer value classifies as Number");
  Expect(kind_of("ratio") == DebugValueKind::Number, "a float value classifies as Number");
  Expect(kind_of("label") == DebugValueKind::String, "a quoted value classifies as String");
  Expect(kind_of("ok") == DebugValueKind::Boolean, "true/false classifies as Boolean");
  Expect(kind_of("name") == DebugValueKind::Pointer, "a 0x… value classifies as Pointer");
  Expect(kind_of("pt") == DebugValueKind::Aggregate, "a structured value classifies as Aggregate");

  Expect(model.ToggleRow(6).reference == 1001, "expanding pt returns its reference");
  Expect(model.Rows().back().is_placeholder, "pt's children are still pending → placeholder");
  (void)model.ApplyVariables(1001, {codec::DapVariable{.name = "x", .value = "1", .type = "int"}}, 0);
  Expect(!model.Rows().back().is_placeholder && model.Rows().back().display_name == "x",
         "pt's fetched child replaces its placeholder");
}

void TestDebugVariablesPagingAndErrors() {
  constexpr int kPage = DebugValueTree::kChildPageSize;
  DebugVariablesModel model;
  model.BeginFrame(1);
  model.ApplyScopes({codec::DapScope{.name = "Registers", .variables_reference = 1000}});
  Expect(model.ToggleRow(0).reference == 1000, "expanding the scope requests its children");
  (void)model.ApplyVariables(1000,
                       {codec::DapVariable{.name = "arr",
                                           .value = "{...}",
                                           .type = "int[300]",
                                           .variables_reference = 1001,
                                           .indexed_variables = 300,
                                           .count_reported = true}},
                       0);
  Expect(model.Rows().size() == 2 && model.Rows()[1].display_name == "arr",
         "the array child is present under the scope");

  const DebugValueTree::ChildFetch first = model.ToggleRow(1);
  Expect(first.reference == 1001 && first.start == 0 && first.count == kPage,
         "expanding a 300-element array fetches a bounded first page, not the whole container");

  std::vector<codec::DapVariable> page0;
  for (int i = 0; i < kPage; ++i) {
    page0.push_back(codec::DapVariable{.name = "[" + std::to_string(i) + "]", .value = "0"});
  }
  (void)model.ApplyVariables(1001, page0, 0);
  Expect(model.Rows().size() == static_cast<std::size_t>(kPage) + 3,
         "the first page is followed by a clickable 'show more' row (300 > kPage)");
  Expect(model.Rows().back().is_show_more && !model.Rows().back().is_placeholder,
         "the trailing row is the 'show more' affordance");

  const DebugValueTree::ChildFetch more = model.ToggleRow(model.Rows().size() - 1);
  Expect(more.reference == 1001 && more.start == kPage && more.count == 300 - kPage,
         "'show more' fetches the remaining children at the loaded offset, clamped to the total");
  Expect(model.Rows().back().is_placeholder && !model.Rows().back().is_show_more,
         "the 'show more' row becomes a loading row while the next page is in flight");
  Expect(model.ToggleRow(model.Rows().size() - 1).reference == 0,
         "an in-flight loading row issues no duplicate fetch (request-storm guard)");

  std::vector<codec::DapVariable> page1;
  for (int i = kPage; i < 300; ++i) {
    page1.push_back(codec::DapVariable{.name = "[" + std::to_string(i) + "]", .value = "0"});
  }
  (void)model.ApplyVariables(1001, page1, kPage);
  Expect(model.Rows().size() == static_cast<std::size_t>(300) + 2,
         "the final page appends to 300 children with no further 'show more'");
  Expect(model.Rows().back().display_name == "[299]" && !model.Rows().back().is_show_more,
         "paging stops once the adapter-reported total is reached");

  DebugVariablesModel errored;
  errored.BeginFrame(1);
  errored.ApplyScopes({codec::DapScope{.name = "Registers", .variables_reference = 2000}});
  Expect(errored.ToggleRow(0).reference == 2000, "expanding requests the scope's children");
  Expect(errored.Rows().size() == 2 && errored.Rows()[1].kind == DebugValueKind::Pending,
         "before the response the child is a loading placeholder");
  errored.MarkChildrenError(2000, 0);
  Expect(errored.Rows().size() == 2 && errored.Rows()[1].is_placeholder &&
             errored.Rows()[1].kind == DebugValueKind::Error,
         "a failed fetch replaces the spinner with a finite error row");

  DebugVariablesModel small_scope;
  small_scope.BeginFrame(1);
  small_scope.ApplyScopes({codec::DapScope{.name = "Registers",
                                           .variables_reference = 3000,
                                           .named_variables = 9,
                                           .count_reported = true}});
  const DebugValueTree::ChildFetch scoped = small_scope.ToggleRow(0);
  Expect(scoped.reference == 3000 && scoped.start == 0 && scoped.count == 9,
         "expanding a 9-variable scope requests exactly 9, not kPage (gdb count clamp)");

  DebugVariablesModel empty_child;
  empty_child.BeginFrame(1);
  empty_child.ApplyScopes(
      {codec::DapScope{.name = "Registers", .variables_reference = 4000, .named_variables = 1}});
  empty_child.ToggleRow(0);
  (void)empty_child.ApplyVariables(4000,
                             {codec::DapVariable{.name = "v",
                                                 .value = "std::vector of length 0",
                                                 .type = "std::vector<int>",
                                                 .variables_reference = 4001,
                                                 .indexed_variables = 0,
                                                 .count_reported = true}},
                             0);
  const DebugValueTree::ChildFetch empty_fetch = empty_child.ToggleRow(1);
  Expect(empty_fetch.reference == 0,
         "expanding a known-empty container issues no fetch (gdb would reject a count request)");

  DebugVariablesModel keep;
  keep.BeginFrame(1);
  Expect(keep.ApplyScopes({codec::DapScope{
                              .name = "Registers", .variables_reference = 1, .named_variables = 2}})
                 .empty(),
         "first stop: nothing was expanded yet, so nothing to restore");
  keep.ToggleRow(0);
  (void)keep.ApplyVariables(1,
                      {codec::DapVariable{.name = "n", .value = "5", .type = "int"},
                       codec::DapVariable{.name = "pt",
                                          .value = "",
                                          .type = "Point",
                                          .variables_reference = 9,
                                          .named_variables = 2}},
                      0);
  keep.ToggleRow(2);
  (void)keep.ApplyVariables(9,
                      {codec::DapVariable{.name = "x", .value = "1", .type = "int"},
                       codec::DapVariable{.name = "y", .value = "2", .type = "int"}},
                      0);
  Expect(keep.Rows().size() == 5, "Locals > {n, pt > {x, y}} is fully expanded");

  const std::vector<DebugValueTree::ChildFetch> restore = keep.ApplyScopes(
      {codec::DapScope{.name = "Registers", .variables_reference = 100, .named_variables = 2}});
  Expect(restore.size() == 1 && restore[0].reference == 100,
         "the re-expanded scope (new ref) is queued for repopulation");
  const std::vector<DebugValueTree::ChildFetch> restore_children =
      keep.ApplyVariables(100,
                          {codec::DapVariable{.name = "n", .value = "6", .type = "int"},
                           codec::DapVariable{.name = "pt",
                                              .value = "",
                                              .type = "Point",
                                              .variables_reference = 109,
                                              .named_variables = 2}},
                          0);
  Expect(restore_children.size() == 1 && restore_children[0].reference == 109,
         "the previously-expanded 'pt' child (new ref) cascades into a follow-up fetch");
  (void)keep.ApplyVariables(109,
                      {codec::DapVariable{.name = "x", .value = "1", .type = "int"},
                       codec::DapVariable{.name = "y", .value = "2", .type = "int"}},
                      0);
  Expect(keep.Rows().size() == 5,
         "after the stop the tree is restored to Locals > {n, pt > {x, y}}");
}

void TestGdbAdapterClampsValueFormatting() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  {
    DapManager manager;
    manager.RegisterAdapter("gdb-mock", platform::SharedLocalProcessLauncher(), GdbFlavoredAdapterCommand(server_path, "no_config_done"));
    CapturedSession captured;
    LaunchConfig config;
    config.type = "gdb-mock";
    config.request = "launch";
    Expect(manager.StartSession(config, MakeCallbacks(captured)), "gdb session should start");
    Expect(PollUntil(manager,
                     [&]() {
                       const auto* session = manager.ActiveSession();
                       return session != nullptr &&
                              session->CurrentState() == DebugSession::State::Terminated;
                     }),
           "gdb session should reach Terminated");
    const std::string& out = captured.output;
    Expect(out.find("limit:set max-value-size 65536|frameId=none") != std::string::npos,
           "gdb adapter clamps max-value-size to the safe value with no frameId");
    Expect(out.find("limit:set print elements 200|frameId=none") != std::string::npos,
           "gdb adapter clamps print elements with no frameId");
    Expect(out.find("limit:set print characters 200|frameId=none") != std::string::npos,
           "gdb adapter clamps print characters with no frameId");
    Expect(out.find("limit:set print repeats 10|frameId=none") != std::string::npos,
           "gdb adapter clamps print repeats with no frameId");
    Expect(out.find("max-value-size 1048576") == std::string::npos,
           "the old unsafe 1 MiB max-value-size is no longer sent");
    manager.ShutdownAll();
  }

  {
    DapManager manager;
    manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "no_config_done"));
    CapturedSession captured;
    LaunchConfig config;
    config.type = "mock";
    config.request = "launch";
    Expect(manager.StartSession(config, MakeCallbacks(captured)), "mock session should start");
    Expect(PollUntil(manager,
                     [&]() {
                       const auto* session = manager.ActiveSession();
                       return session != nullptr &&
                              session->CurrentState() == DebugSession::State::Terminated;
                     }),
           "mock session should reach Terminated");
    Expect(captured.output.find("limit:") == std::string::npos,
           "a non-gdb adapter receives no value-formatting limit commands");
    manager.ShutdownAll();
  }
}

void TestDebugWatchModelBehavior() {
  DebugWatchModel model;
  Expect(!model.HasExpressions() && model.Rows().empty(), "an empty watch model has no rows");

  const std::size_t i0 = model.AddExpression("x");
  const std::size_t i1 = model.AddExpression("obj");
  Expect(i0 == 0 && i1 == 1, "AddExpression returns the new index");
  Expect(model.Expressions().size() == 2, "both expressions are tracked");
  Expect(model.Rows().size() == 2, "each expression pre-creates a placeholder root");
  Expect(model.Rows()[0].display_name == "x" && model.Rows()[0].depth == 0,
         "a root row shows the expression at depth 0");
  Expect(model.Rows()[0].editable && !model.Rows()[0].has_children,
         "an unevaluated scalar root is editable and not yet expandable");

  (void)model.ApplyEvaluate(
      0, codec::DapEvaluateResult{.result = "42", .type = "int", .variables_reference = 0});
  (void)model.ApplyEvaluate(
      1, codec::DapEvaluateResult{.result = "{...}", .type = "Obj", .variables_reference = 900});
  Expect(model.Rows()[0].display_value == "42", "a scalar result folds onto its root");
  Expect(model.Rows()[1].has_children, "a structured result makes the root expandable");

  Expect(model.ExpressionIndexForRow(0) == std::optional<std::size_t>(0),
         "row 0 maps back to expression 0");

  Expect(model.ToggleRow(1).reference == 900,
         "expanding a structured root returns its reference to fetch");
  const auto scalar_child_cascade = model.ApplyVariables(
      900, {codec::DapVariable{.name = "field", .value = "7", .variables_reference = 0}}, 0);
  Expect(scalar_child_cascade.empty(),
         "a freshly-attached scalar child produces no cascade fetch");
  Expect(model.Rows().size() == 3 && model.Rows()[2].depth == 1, "the child folds at depth 1");
  Expect(!model.ExpressionIndexForRow(2).has_value(), "a child row is not an expression root");

  model.EditExpression(0, "x + 1");
  Expect(model.Expressions()[0] == "x + 1", "EditExpression updates the string");
  Expect(model.Rows().size() == 2 && model.Rows()[0].display_value.empty(),
         "editing rebuilds blank placeholder roots");
  model.RemoveExpression(0);
  Expect(model.Expressions().size() == 1 && model.Expressions()[0] == "obj",
         "RemoveExpression drops the expression at the index");
  model.EditExpression(0, "");
  Expect(model.Expressions().empty(), "editing an expression to empty removes it");

  model.SetExpressions({"a", "b"});
  Expect(model.Expressions().size() == 2 && model.Rows().size() == 2,
         "SetExpressions rebuilds one root per restored expression");
  (void)model.ApplyEvaluate(0, codec::DapEvaluateResult{.result = "1"});
  model.ClearResults();
  Expect(model.Expressions().size() == 2, "ClearResults keeps the persistent expression list");
  Expect(model.Rows().size() == 2 && model.Rows()[0].display_value.empty(),
         "ClearResults blanks evaluated values but keeps the placeholder rows");
}

void TestDebugWatchModelPlaceholderRebuildFreshness() {
  DebugWatchModel model;
  Expect(!model.NeedsPlaceholderRebuild(), "a fresh model needs no rebuild");

  model.AddExpression("x");
  Expect(!model.NeedsPlaceholderRebuild(),
         "adding an expression rebuilds placeholders, leaving the tree pristine");

  (void)model.ApplyEvaluate(0, codec::DapEvaluateResult{.result = "42"});
  Expect(model.NeedsPlaceholderRebuild(),
         "folding a value in marks the tree dirty for the next evaluation pass");

  model.BeginEvaluation();
  Expect(!model.NeedsPlaceholderRebuild(), "BeginEvaluation clears the dirty flag");

  (void)model.ApplyEvaluate(0, codec::DapEvaluateResult{.result = "43"});
  model.EditExpression(0, "x + 1");
  Expect(!model.NeedsPlaceholderRebuild(),
         "editing rebuilds placeholders and clears the dirty flag");

  (void)model.ApplyEvaluate(0, codec::DapEvaluateResult{.result = "44"});
  model.ClearResults();
  Expect(!model.NeedsPlaceholderRebuild(), "ClearResults leaves a pristine tree");
}

void TestDebugValueTreeDeepSubtreeEraseDoesNotOverflow() {
  DebugValueTree tree;
  tree.AddRoot("root", "{...}", "T", 1, false);
  int ref = 1;
  constexpr int kDepth = 40000;
  for (int d = 0; d < kDepth; ++d) {
    const int child_ref = ref + 1;
    tree.ApplyVariables(
        ref, {codec::DapVariable{.name = "c", .variables_reference = child_ref}}, 0);
    ref = child_ref;
  }
  tree.ApplyVariables(1, {codec::DapVariable{.name = "fresh", .variables_reference = 0}}, 0);
  tree.Rebuild();
  Expect(tree.Rows().size() == 1, "the deep subtree erase completed and left only the collapsed root");
}

void TestDebugWatchModelCapsExpressions() {
  DebugWatchModel model;
  for (int i = 0; i < 1000; ++i) {
    model.AddExpression("expr" + std::to_string(i));
  }
  Expect(model.Expressions().size() == 512, "watch expression count is capped at 512");
  const std::size_t before = model.Expressions().size();
  const std::size_t returned = model.AddExpression("one-more");
  Expect(model.Expressions().size() == before && returned == before,
         "AddExpression past the cap is a no-op returning the current size");
  model.SetExpressions(std::vector<std::string>(2000, "x"));
  Expect(model.Expressions().size() == 512, "SetExpressions also clamps the restored list");
  model.EditExpression(0, std::string(10000, 'a'));
  Expect(model.Expressions()[0].size() == 4096, "an over-long expression is truncated");
}

void TestAnOpenWatchIsOpenAgainAtTheNextStop() {
  DebugWatchModel model;
  model.AddExpression("obj");
  (void)model.ApplyEvaluate(0, {.result = "{...}", .type = "Obj", .variables_reference = 900});
  Expect(model.ToggleRow(0).reference == 900, "the watch is opened");
  (void)model.ApplyVariables(900, {codec::DapVariable{.name = "inner", .value = "7"}}, 0);
  Expect(model.Rows().size() == 2, "and shows its member");

  model.ClearResults();
  (void)model.ApplyEvaluate(0, {.result = "{...}", .type = "Obj", .variables_reference = 950});
  Expect(model.Rows()[0].expanded, "the next stop evaluates it again and it is still open");
  (void)model.ApplyVariables(950, {codec::DapVariable{.name = "inner", .value = "8"}}, 0);
  Expect(model.Rows().size() == 2 && model.Rows()[1].display_value == "8", "with the new member");

  (void)model.ToggleRow(0);
  model.ClearResults();
  (void)model.ApplyEvaluate(0, {.result = "{...}", .type = "Obj", .variables_reference = 990});
  Expect(!model.Rows()[0].expanded, "a watch that was closed stays closed");
}

void TestDebugWatchNestedChildCascadeFetchIsReturned() {
  DebugWatchModel model;
  model.AddExpression("obj");
  (void)model.ApplyEvaluate(
      0, codec::DapEvaluateResult{.result = "{...}", .type = "Obj", .variables_reference = 900});

  Expect(model.ToggleRow(0).reference == 900, "expanding obj returns its fetch reference");
  const auto obj_cascade = model.ApplyVariables(
      900, {codec::DapVariable{.name = "inner", .value = "{...}", .variables_reference = 901}}, 0);
  Expect(obj_cascade.empty(),
         "inner is not yet expanded, so applying obj's children cascades nothing");
  Expect(model.ToggleRow(1).reference == 901, "expanding inner returns its fetch reference");
  const auto inner_cascade = model.ApplyVariables(
      901, {codec::DapVariable{.name = "leaf", .value = "7", .variables_reference = 0}}, 0);
  Expect(inner_cascade.empty(), "a scalar leaf cascades nothing");

  const auto re_cascade = model.ApplyVariables(
      900, {codec::DapVariable{.name = "inner", .value = "{...}", .variables_reference = 921}}, 0);
  bool has_inner_fetch = false;
  for (const auto& fetch : re_cascade) {
    if (fetch.reference == 921) {
      has_inner_fetch = true;
    }
  }
  Expect(has_inner_fetch,
         "re-applying a watch root's children must return a cascade fetch for the remembered "
         "nested child so the service can issue it");
}

void TestDebugSessionRestartViaRestartRequest() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "restart"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "adapter should stop after the first configurationDone");
  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr && session->Client().Capabilities().supports_restart_request,
         "restart-mode adapter advertises supportsRestartRequest");

  const int stops_before = captured.stop_count;
  session->Restart();
  Expect(PollUntil(manager, [&]() { return captured.stop_count > stops_before; }),
         "restart should drive the adapter to re-stop");
  Expect(captured.output.find("cmd:restart") != std::string::npos,
         "Restart should send the DAP `restart` command");
  manager.ShutdownAll();
}

void TestDebugSessionRestartNoOpWithoutCapability() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  DebugSession* session = manager.ActiveSession();
  Expect(!session->Client().Capabilities().supports_restart_request,
         "stop-mode adapter does not advertise supportsRestartRequest");
  session->Restart();
  (void)PollStaysFalse(
      manager, [&]() { return captured.output.find("cmd:restart") != std::string::npos; },
      std::chrono::milliseconds(200));
  Expect(captured.output.find("cmd:restart") == std::string::npos,
         "Restart must not send a `restart` request without the capability");
  manager.ShutdownAll();
}

void TestDebugSessionThreadsCachedAndSwitch() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "threads"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  Expect(PollUntil(manager, [&]() { return captured.last_threads.size() == 2; }),
         "the session should cache the adapter's full thread list on stop");
  Expect(captured.last_threads[0].name == "main" && captured.last_threads[1].name == "worker",
         "both threads should resolve with their names");
  Expect(captured.last_frames.size() == 2 && captured.last_frames[0].name == "main",
         "the initial stop resolves thread 1's frames");

  manager.ActiveSession()->SwitchThread(2);
  Expect(PollUntil(manager,
                   [&]() {
                     return !captured.last_frames.empty() &&
                            captured.last_frames[0].name == "worker";
                   }),
         "SwitchThread should re-resolve the picked thread's frames");
  manager.ShutdownAll();
}

void TestDebugSessionThreadEventRefreshesThreadList() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "thread_event"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  Expect(PollUntil(manager, [&]() { return captured.last_threads.size() == 2; }),
         "a thread event should refresh the cached thread list");
  Expect(captured.last_threads[1].id == 2 && captured.last_threads[1].name == "worker",
         "the refreshed list should include the newly started thread");
  manager.ShutdownAll();
}

void TestDebugSessionExceptionFiltersSentOnLaunchAndToggle() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "exception"));

  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);
  std::vector<std::string> enabled = {"raised", "bogus"};
  callbacks.exception_filter_provider = [&enabled]() {
    std::vector<microide::workspace::ExceptionFilterRequest> requests;
    for (const std::string& id : enabled) {
      requests.push_back(microide::workspace::ExceptionFilterRequest{.id = id});
    }
    return requests;
  };

  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  Expect(captured.advertised_filters.size() == 2,
         "the adapter's advertised exception filters should surface to the host");
  Expect(captured.advertised_filters[0].filter == "raised" &&
             captured.advertised_filters[1].default_enabled,
         "advertised filter ids + defaults should parse");
  Expect(captured.output.find("exc:raised\n") != std::string::npos,
         "only advertised enabled ids should be sent via setExceptionBreakpoints");

  enabled = {"raised", "uncaught"};
  manager.ActiveSession()->ResendExceptionFilters();
  Expect(PollUntil(manager,
                   [&]() { return captured.output.find("exc:raised,uncaught\n") != std::string::npos; }),
         "a live re-send should reflect the updated enabled set");
  manager.ShutdownAll();
}

void TestDebugBreakpointsModelPendingIsNotFailed() {
  using microide::workspace::DebugBreakpointsModel;
  using microide::workspace::DebugBreakpointRowView;

  const std::filesystem::path path = "/proj/prog.c";
  editor::BreakpointStore store;
  store.Set(path, 2);
  store.Set(path, 7);
  editor::FunctionBreakpointStore function_store;

  store.ApplyVerification(kSession, path, {
                                    editor::VerifiedBreakpoint{
                                        .id = 1, .verified = false, .line = 3,
                                        .message = "pending"},
                                    editor::VerifiedBreakpoint{
                                        .id = 2, .verified = false, .line = 8,
                                        .message = "failed"},
                                });

  DebugBreakpointsModel model;
  model.Rebuild(store, function_store);

  bool saw_pending = false;
  bool saw_failed = false;
  for (const DebugBreakpointRowView& row : model.Rows()) {
    if (row.kind != DebugBreakpointRowView::Kind::Breakpoint) {
      continue;
    }
    if (row.line == 2) {
      saw_pending = true;
      Expect(!row.failed,
             "a `pending` breakpoint must not be tinted as failed — gdb reports every "
             "pre-launch breakpoint that way and it still binds");
      Expect(row.secondary.find("pending") != std::string::npos,
             "the pending reason should still be surfaced in the muted trailer");
    }
    if (row.line == 7) {
      saw_failed = true;
      Expect(row.failed, "a `failed` breakpoint must still be tinted as failed");
      Expect(row.secondary.find("failed") != std::string::npos,
             "the failure reason should be surfaced in the trailer too");
    }
  }
  Expect(saw_pending && saw_failed, "both breakpoint rows should be present");
}

void TestDebugBreakpointsModelRebuildReusesRows() {
  using microide::workspace::DebugBreakpointsModel;
  using microide::workspace::DebugBreakpointRowView;

  editor::BreakpointStore store;
  const std::filesystem::path a = "/proj/alpha.cpp";
  const std::filesystem::path b = "/proj/beta.cpp";
  for (std::size_t line = 0; line < 6; ++line) {
    store.Set(a, line);
    store.Set(b, line);
  }
  store.SetCondition(a, 3, std::string("x > 0"));
  editor::FunctionBreakpointStore functions;
  functions.Add("main");

  DebugBreakpointsModel model;
  model.Rebuild(store, functions);
  const std::size_t wide_rows = model.RowCount();
  Expect(wide_rows == 1 + 1 + 1 + 12, "one function header+row, one breakpoint header, 12 rows");

  store.ClearFile(b);
  store.SetCondition(a, 3, std::nullopt);
  model.Rebuild(store, functions);
  Expect(model.RowCount() == 1 + 1 + 1 + 6, "the shrunken rebuild drops beta's six rows");
  for (const DebugBreakpointRowView& row : model.Rows()) {
    if (row.kind != DebugBreakpointRowView::Kind::Breakpoint) {
      continue;
    }
    Expect(row.path == a, "no row keeps the path of a file that is no longer in the store");
    Expect(row.display.find("alpha.cpp") != std::string::npos,
           "no row keeps a display string built for a different file");
    Expect(row.secondary.empty(),
           "a reused row must not keep the trailer of whatever occupied it before");
  }

  for (std::size_t line = 0; line < 6; ++line) {
    store.Set(b, line);
  }
  model.Rebuild(store, functions);
  Expect(model.RowCount() == wide_rows, "growing back restores every row");
  std::size_t beta_rows = 0;
  for (const DebugBreakpointRowView& row : model.Rows()) {
    if (row.kind == DebugBreakpointRowView::Kind::Breakpoint && row.path == b) {
      ++beta_rows;
      Expect(row.display.find("beta.cpp") != std::string::npos,
             "a re-grown row carries its own display string");
    }
  }
  Expect(beta_rows == 6, "every beta breakpoint comes back");

  for (int i = 0; i < 8; ++i) {
    functions.Add("fn_" + std::to_string(i));
  }
  model.Rebuild(store, functions);
  for (const DebugBreakpointRowView& row : model.Rows()) {
    if (row.kind == DebugBreakpointRowView::Kind::Breakpoint) {
      continue;
    }
    Expect(row.path.empty(),
           "a header/filter/function row must not inherit the path of whatever breakpoint "
           "row previously occupied its slot");
  }
}

void TestDebugBreakpointsModelBehavior() {
  using microide::workspace::DebugBreakpointsModel;
  using microide::workspace::DebugBreakpointRowView;
  DebugBreakpointsModel model;

  std::vector<codec::DapExceptionFilter> filters = {
      codec::DapExceptionFilter{.filter = "raised", .label = "Raised", .default_enabled = false},
      codec::DapExceptionFilter{.filter = "uncaught", .label = "Uncaught", .default_enabled = true},
  };
  Expect(model.SetAdvertisedFilters("mock", filters), "first advertise seeds defaults (a change)");
  Expect(model.ChoiceOf("mock").seeded, "the model records that defaults were seeded");
  Expect(model.IsEnabled("uncaught") && !model.IsEnabled("raised"),
         "the default-on filter is enabled, the default-off one is not");

  Expect(!model.SetAdvertisedFilters("mock", filters), "re-advertise after seeding is not a change");

  Expect(model.ToggleFilter("raised"), "toggling an advertised filter changes the set");
  Expect(!model.ToggleFilter("nope"), "toggling an unadvertised filter is a no-op");
  Expect(model.IsEnabled("raised") && model.IsEnabled("uncaught"), "both filters are now enabled");

  editor::BreakpointStore store;
  store.Set("/proj/a.py", 4);
  store.SetCondition("/proj/a.py", 9, "i > 3");
  editor::FunctionBreakpointStore function_store;
  model.Rebuild(store, function_store);
  const std::vector<DebugBreakpointRowView>& rows = model.Rows();
  Expect(!rows.empty() && rows[0].kind == DebugBreakpointRowView::Kind::Header,
         "the first row is the exception-filters header");
  bool saw_filter = false;
  bool saw_breakpoint = false;
  for (const DebugBreakpointRowView& row : rows) {
    if (row.kind == DebugBreakpointRowView::Kind::ExceptionFilter && row.filter_id == "uncaught") {
      saw_filter = row.enabled;
    }
    if (row.kind == DebugBreakpointRowView::Kind::Breakpoint && row.display == "a.py:10") {
      saw_breakpoint = (row.secondary == "when i > 3");
    }
  }
  Expect(saw_filter, "an enabled filter row reflects its enabled state");
  Expect(saw_breakpoint, "a conditional breakpoint row prebuilds file:line + a condition trailer");

}

void TestDebugManagerRejectsUnknownAdapterType() {
  DapManager manager;
  CapturedSession captured;
  LaunchConfig config;
  config.type = "does-not-exist";
  Expect(!manager.StartSession(config, MakeCallbacks(captured)),
         "starting an unregistered adapter type should fail");
  Expect(!manager.LastError().empty(), "an unknown adapter type should record an error");
  Expect(manager.ActiveSession() == nullptr, "no session should be created for an unknown type");
}

void TestSummarizeCommandForErrorRedactsArgs() {
  using microide::workspace::SummarizeCommandForError;
  const std::string summary =
      SummarizeCommandForError({"/opt/adapters/dap-adapter", "--token=SUPERSECRET", "--port=9"});
  Expect(summary.find("SUPERSECRET") == std::string::npos,
         "argv secrets must not appear in the redacted summary");
  Expect(summary == "dap-adapter (2 args)",
         "the summary is the executable basename plus the argument count");
  Expect(SummarizeCommandForError({}) == "(no command)", "an empty command is summarized safely");
  Expect(SummarizeCommandForError({"clangd"}) == "clangd (0 args)",
         "a bare command reports zero arguments");
}

void TestDebugManagerRetainAdaptersDropsStaleTypes() {
  DapManager manager;
  manager.RegisterAdapter("a", platform::SharedLocalProcessLauncher(), {"true"});
  manager.RegisterAdapter("b", platform::SharedLocalProcessLauncher(), {"true"});
  Expect(manager.HasAdapter("a") && manager.HasAdapter("b"), "both adapters should register");
  manager.RetainAdaptersIn({"b"});
  Expect(!manager.HasAdapter("a"), "stale adapter 'a' should be dropped on reconcile");
  Expect(manager.HasAdapter("b"), "retained adapter 'b' should survive reconcile");
}

void TestDebugManagerAdapterDetailsCarryCommand() {
  DapManager manager;
  manager.RegisterAdapter("gdb", platform::SharedLocalProcessLauncher(), {"gdb", "--interpreter=dap"});
  const std::vector<DapManager::AdapterInfo> details = manager.AdapterDetails();
  Expect(details.size() == 1, "one adapter should be reported");
  Expect(details[0].type == "gdb", "adapter type should be carried");
  Expect(details[0].command == std::vector<std::string>({"gdb", "--interpreter=dap"}),
         "adapter spawn command should be carried");
}

void TestDebugExecutionViewPanelRowDispatch() {
  using microide::workspace::DebugExecutionView;
  using Kind = DebugExecutionView::PanelRowRef::Kind;
  DebugExecutionView view;
  view.stopped = true;
  view.sessions = {{1, "server (paused)", false}, {2, "client (running)", true}};
  view.focused_session_id = 2;
  view.threads = {{1, "Thread 1"}, {2, "Thread 2"}};
  view.frames.resize(2);

  Expect(view.HasSessionSelector() && view.HasThreadSelector(), "both selectors are shown with >1");
  Expect(view.PanelRowCount() == 6, "2 sessions + 2 threads + 2 frames = 6 rows");
  Expect(view.PanelRowAt(0).kind == Kind::Session && view.PanelRowAt(0).index == 0, "row 0 = session 0");
  Expect(view.PanelRowAt(1).kind == Kind::Session && view.PanelRowAt(1).index == 1, "row 1 = session 1");
  Expect(view.PanelRowAt(2).kind == Kind::Thread && view.PanelRowAt(2).index == 0, "row 2 = thread 0");
  Expect(view.PanelRowAt(3).kind == Kind::Thread && view.PanelRowAt(3).index == 1, "row 3 = thread 1");
  Expect(view.PanelRowAt(4).kind == Kind::Frame && view.PanelRowAt(4).index == 0, "row 4 = frame 0");
  Expect(view.PanelRowAt(5).kind == Kind::Frame && view.PanelRowAt(5).index == 1, "row 5 = frame 1");

  view.sessions = {{1, "only", false}};
  Expect(!view.HasSessionSelector(), "one session hides the selector");
  Expect(view.PanelRowCount() == 4, "no session rows: 2 threads + 2 frames");
  Expect(view.PanelRowAt(0).kind == Kind::Thread, "row 0 is now the first thread");

  view.sessions = {{1, "a", false}, {2, "b", false}};
  view.focused_session_id = 2;
  view.Clear();
  Expect(view.sessions.size() == 2 && view.focused_session_id == 2,
         "Clear preserves the manager-sourced session selector");
  Expect(view.frames.empty() && view.threads.empty() && !view.stopped,
         "Clear drops the stop-scoped frames/threads/state");
}

void TestASessionThatFailsToStartLeavesTheActiveOneActive() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  CapturedSession first;
  CapturedSession second;
  CapturedSession broken;
  ScriptedProcessLauncher unreachable;
  unreachable.refuses_to_start = true;
  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));
  manager.RegisterAdapter("broken", project::BorrowLauncher(unreachable), {"adapter"});
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  const int id = manager.StartSession(config, MakeCallbacks(first));
  Expect(id != 0 && manager.StartSession(config, MakeCallbacks(second)) != 0, "two sessions start");
  manager.SetActiveSession(id);

  config.type = "broken";
  Expect(manager.StartSession(config, MakeCallbacks(broken)) == 0, "the third cannot start");
  Expect(manager.ActiveSessionId() == id, "the session the user was looking at is still the active one");
  manager.ShutdownAll();
}

void TestASecondStopEndsASessionWhoseProgramIgnoresTheFirst() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  CapturedSession captured;
  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "silent_terminate"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");
  Expect(PollUntil(manager,
                   [&]() { return manager.ActiveSession()->CurrentState() == DebugSession::State::Running; }),
         "session should reach Running");
  manager.StopActiveSession();
  Expect(manager.ActiveSession()->CurrentState() == DebugSession::State::Running,
         "the first stop asks the program to end");
  manager.StopActiveSession();
  Expect(manager.ActiveSession()->CurrentState() == DebugSession::State::Terminated,
         "the second does not ask again, it ends the session");
  manager.ShutdownAll();
}

void TestABreakpointChangeReachesEverySession() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  std::map<int, std::string> consoles;
  service.Configure(context, microide::workspace::DebugService::Operations{
                                 .append_console_output =
                                     [&](int id, const std::string&, const codec::DapOutputEvent& output) {
                                       consoles[id] += output.output;
                                     }});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "function"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the first session starts");
  const int first = manager.ActiveSessionId();
  Expect(service.StartDebugging(config), "the second session starts");
  const int second = manager.ActiveSessionId();
  const auto stopped = [&](int id) {
    const DebugSession* session = manager.SessionById(id);
    return session != nullptr && session->CurrentState() == DebugSession::State::Stopped;
  };
  Expect(PollUntil(manager, [&]() { return stopped(first) && stopped(second); }), "both sessions stop");

  service.AddFunctionBreakpoint("late");
  Expect(PollUntil(manager, [&]() { return manager.PendingRequestCount() == 0; }), "the adapters answer");
  Expect(consoles[second].find("fnbp:late\n") != std::string::npos, "the active session has the breakpoint");
  Expect(consoles[first].find("fnbp:late\n") != std::string::npos, "and so has the other session");
  service.StopAllDebugging();
}

void TestRestartRelaunchesTheActiveSessionsProgram() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  service.Configure(context, {});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  config.name = "first";
  Expect(service.StartDebugging(config, temp_dir.path().string()), "the first session starts");
  const int first = manager.ActiveSessionId();
  config.name = "second";
  Expect(service.StartDebugging(config, "/"), "the second session starts");
  const int second = manager.ActiveSessionId();
  const auto stopped = [&](int id) {
    const DebugSession* session = manager.SessionById(id);
    return session != nullptr && session->CurrentState() == DebugSession::State::Stopped;
  };
  Expect(PollUntil(manager, [&]() { return stopped(first) && stopped(second); }), "both sessions stop");

  service.FocusSession(first);
  service.Restart();
  Expect(WaitUntil([&]() { return manager.SessionCount() == 2; }, kAdapterHangCeiling,
                   std::chrono::milliseconds(5), [&]() { service.ConsumeDapCallbacks(); }),
         "the relaunch starts once the restarted session's adapter is gone");
  const DebugSession* restarted = manager.ActiveSession();
  Expect(restarted != nullptr && restarted->Config().name == "first" && manager.ActiveSessionId() != first,
         "a restart launches the program of the session it restarts");
  const DebugSession* other = manager.SessionById(second);
  Expect(other != nullptr && other->Config().name == "second", "and leaves the other session alone");
  service.StopAllDebugging();
}

void TestASessionThatEndsByItselfLeavesNoVerification() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  editor::BreakpointStore& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path file = temp_dir.path() / "main.py";
  store.Set(file, 3);
  microide::workspace::DebugService service;
  service.Configure(context, {});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "config_done"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session starts");
  Expect(WaitUntil([&]() { return manager.SessionCount() == 0; },
             kAdapterHangCeiling, std::chrono::milliseconds(5), [&]() { service.ConsumeDapCallbacks(); }),
         "the program runs to its end");
  Expect(!(*store.FindByPath(file))[0].answers.answered(),
         "no breakpoint keeps an answer of the adapter that is gone");
}

void TestEachSessionAnswersForABreakpointOnItsOwn() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  editor::BreakpointStore& store = context.current_project_state.breakpoint_store;
  const std::filesystem::path file = temp_dir.path() / "main.py";
  store.Set(file, 3);
  microide::workspace::DebugService service;
  service.Configure(context, {});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("runs_it", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));
  manager.RegisterAdapter("has_no_code", platform::SharedLocalProcessLauncher(),
                          MockAdapterCommand(server_path, "no_code"));
  const auto start_and_stop = [&](const char* type) {
    LaunchConfig config;
    config.type = type;
    config.request = "launch";
    Expect(service.StartDebugging(config), "the session starts");
    const int id = manager.ActiveSessionId();
    Expect(PollUntil(manager,
                     [&]() {
                       const DebugSession* session = manager.SessionById(id);
                       return session != nullptr && session->CurrentState() == DebugSession::State::Stopped;
                     }),
           "the program stops");
    return id;
  };
  const int runs_it = start_and_stop("runs_it");
  Expect((*store.FindByPath(file))[0].answers.verified(), "the first session places the breakpoint");
  (void)start_and_stop("has_no_code");
  Expect((*store.FindByPath(file))[0].answers.verified(),
         "a session that has no code there does not take back what the first one placed");

  service.FocusSession(runs_it);
  service.StopDebugging();
  Expect(WaitUntil([&]() { return manager.SessionCount() == 1; }, kAdapterHangCeiling,
                   std::chrono::milliseconds(5), [&]() { service.ConsumeDapCallbacks(); }),
         "the first session ends");
  Expect(!(*store.FindByPath(file))[0].answers.verified() &&
             (*store.FindByPath(file))[0].answers.message() == "no code here",
         "and only the answer of the one that is left stands");
  service.StopAllDebugging();
}

void TestDebugValueTreeLoadsTheChildrenOfAValueSetInPlace() {
  constexpr int kPage = DebugValueTree::kChildPageSize;
  const auto scope_with = [](codec::DapVariable variable) {
    DebugVariablesModel model;
    model.BeginFrame(1);
    model.ApplyScopes({codec::DapScope{.name = "Registers", .variables_reference = 1000}});
    model.ToggleRow(0);
    (void)model.ApplyVariables(1000, {std::move(variable)}, 0);
    return model;
  };
  DebugVariablesModel emptied = scope_with(
      {.name = "v", .value = "[]", .variables_reference = 10, .count_reported = true});
  emptied.ApplySetVariable(emptied.Rows()[1].node_id, {.value = "[1]", .variables_reference = 11});
  const DebugValueTree::ChildFetch filled = emptied.ToggleRow(1);
  Expect(filled.reference == 11 && filled.start == 0 && filled.count == kPage,
         "an empty list set to a full one asks for its children");

  DebugVariablesModel loading = scope_with({.name = "v", .value = "{...}", .variables_reference = 20});
  Expect(loading.ToggleRow(1).reference == 20, "expanding asks for the children");
  loading.ApplySetVariable(loading.Rows()[1].node_id, {.value = "{...}", .variables_reference = 21});
  Expect(loading.ToggleRow(1).reference == 21,
         "a value set while its old children were loading asks for its new ones");
}

void TestDebugWatchAsksForNoMoreChildrenThanTheValueHas() {
  const auto json = [](std::string_view text) { return *util::ParseJson(text); };
  DebugWatchModel watch;
  watch.AddExpression("point");
  (void)watch.ApplyEvaluate(0, codec::ParseEvaluateResult(json(
                             R"({"result":"{...}","variablesReference":7,"namedVariables":3})")));
  const DebugValueTree::ChildFetch members = watch.ToggleRow(0);
  Expect(members.reference == 7 && members.count == 3,
         "a watched value of three members asks for three, not " + std::to_string(members.count));

  DebugVariablesModel locals;
  locals.BeginFrame(1);
  locals.ApplyScopes({codec::DapScope{.name = "Registers", .variables_reference = 1000}});
  locals.ToggleRow(0);
  (void)locals.ApplyVariables(1000, {codec::DapVariable{.name = "v", .value = "0"}}, 0);
  locals.ApplySetVariable(locals.Rows()[1].node_id,
                          codec::ParseSetVariableResult(json(
                              R"({"value":"{...}","variablesReference":8,"indexedVariables":2})")));
  const DebugValueTree::ChildFetch elements = locals.ToggleRow(1);
  Expect(elements.reference == 8 && elements.count == 2,
         "a value set to one of two elements asks for two, not " + std::to_string(elements.count));
}

void TestDebugManagerMultipleConcurrentSessions() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession cap_a;
  CapturedSession cap_b;
  LaunchConfig config_a;
  config_a.name = "server";
  config_a.type = "mock";
  config_a.request = "launch";
  LaunchConfig config_b;
  config_b.name = "client";
  config_b.type = "mock";
  config_b.request = "launch";

  const int id_a = manager.StartSession(config_a, MakeCallbacks(cap_a));
  const int id_b = manager.StartSession(config_b, MakeCallbacks(cap_b));
  Expect(id_a != 0 && id_b != 0 && id_a != id_b, "two sessions get distinct non-zero ids");
  Expect(manager.SessionCount() == 2, "both sessions are live concurrently");
  Expect(manager.ActiveSessionId() == id_b, "the most recently started session is active");

  Expect(PollUntil(manager, [&]() { return cap_a.stop_count >= 1 && cap_b.stop_count >= 1; }),
         "both concurrent sessions reach a stop");

  const auto infos = manager.Sessions();
  Expect(infos.size() == 2, "Sessions() lists both sessions");
  Expect(infos[0].id == id_a && infos[0].name == "server", "first row keeps creation order + name");
  Expect(infos[1].id == id_b && infos[1].name == "client", "second row keeps creation order + name");
  Expect(infos[0].state == DebugSession::State::Stopped, "a stopped session reports Stopped");

  manager.SetSessionAttention(id_a, true);
  Expect(manager.Sessions()[0].attention, "attention flag is exposed for the switcher");
  manager.SetActiveSession(id_a);
  Expect(manager.ActiveSessionId() == id_a && manager.ActiveSession() == manager.SessionById(id_a),
         "SetActiveSession repoints the active session");

  const int before = cap_a.stop_count;
  manager.SessionById(id_a)->Reactivate();
  Expect(PollUntil(manager, [&]() { return cap_a.stop_count > before; }),
         "Reactivate re-resolves the stack and re-fires on_stopped");

  manager.StopActiveSession();
  Expect(PollUntil(manager,
                   [&]() {
                     manager.PruneTerminated();
                     return manager.SessionCount() == 1;
                   }),
         "the stopped active session is pruned once its adapter terminates");
  Expect(manager.ActiveSessionId() == id_b, "the active session advances to the survivor");

  manager.StopActiveSession();
  Expect(PollUntil(manager,
                   [&]() {
                     manager.PruneTerminated();
                     return manager.SessionCount() == 0;
                   }),
         "the last session prunes to an empty manager");
  Expect(manager.ActiveSessionId() == 0, "no active session id remains");
  manager.ShutdownAll();
}

void TestARestartByRelaunchWaitsForTheOldAdapterOffTheShellThread() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  DapManager& manager = service.CurrentDapManager();
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  LaunchConfig config;
  config.name = "x";
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the first session starts");
  const int first = manager.ActiveSessionId();
  const auto pump = [&service]() { service.ConsumeDapCallbacks(); };
  Expect(WaitUntil(
             [&]() {
               const DebugSession* session = manager.ActiveSession();
               return session != nullptr && session->CurrentState() == DebugSession::State::Stopped;
             },
             kAdapterHangCeiling, std::chrono::milliseconds(5), pump),
         "the first session stops at its breakpoint");
  Expect(!manager.ActiveSession()->Client().Capabilities().supports_restart_request,
         "the adapter has no restart request, so a restart is a relaunch");

  service.Restart();
  Expect(manager.SessionCount() == 0 && manager.RetiringSessionCount() == 1,
         "the restart returns with the old adapter still ending: nothing waited for it");

  Expect(WaitUntil([&]() { return manager.SessionCount() == 1; }, kAdapterHangCeiling,
                   std::chrono::milliseconds(5), pump),
         "the replacement starts once the old adapter is gone");
  Expect(manager.RetiringSessionCount() == 0, "the old session is released by then");
  Expect(manager.ActiveSessionId() != 0 && manager.ActiveSessionId() != first,
         "the replacement is the active session under a fresh id");
  manager.ShutdownAll();
}

void TestAStopCancelsARestartThatHasNotRelaunchedYet() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "config_done"));
  CapturedSession captured;
  LaunchConfig config;
  config.name = "x";
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)) != 0, "the session starts");

  manager.ReplaceActiveSessionWhenItEnds(config, {});
  Expect(!manager.TakeReadyReplacement().has_value(), "no replacement is ready while the old session is ending");
  manager.StopActiveSession();
  Expect(PollUntil(manager,
                   [&]() {
                     manager.ReapExitedSessions();
                     return manager.RetiringSessionCount() == 0;
                   }),
         "the old session ends");
  Expect(!manager.TakeReadyReplacement().has_value(), "a stop asked meanwhile leaves nothing to relaunch");
  manager.ShutdownAll();
}

void TestADestroyedManagerCallsNobodyBack() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  bool owner_gone = false;
  int calls_after_the_owner_left = 0;
  CapturedSession cap;
  {
    DapManager manager;
    manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));
    LaunchConfig config;
    config.type = "mock";
    config.request = "launch";
    DebugSession::Callbacks callbacks = MakeCallbacks(cap);
    callbacks.on_state_changed = [&](DebugSession::State) { calls_after_the_owner_left += owner_gone ? 1 : 0; };
    callbacks.on_terminated = [&](DebugSession::State, const std::string&) {
      calls_after_the_owner_left += owner_gone ? 1 : 0;
    };
    Expect(manager.StartSession(config, std::move(callbacks)) != 0, "the session starts");
    Expect(PollUntil(manager, [&]() { return cap.stop_count >= 1; }), "the program stops");
    manager.StopActiveSession();
    owner_gone = true;
  }
  Expect(calls_after_the_owner_left == 0, "a manager destroyed with a session still ending reports to nobody");
}

void TestDebugManagerStopAllSessions() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  CapturedSession cap_a;
  CapturedSession cap_b;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  const int id_a = manager.StartSession(config, MakeCallbacks(cap_a));
  const int id_b = manager.StartSession(config, MakeCallbacks(cap_b));
  Expect(id_a != 0 && id_b != 0 && manager.SessionCount() == 2, "two sessions start");
  Expect(PollUntil(manager, [&]() { return cap_a.stop_count >= 1 && cap_b.stop_count >= 1; }),
         "both sessions reach a stop");

  manager.BeginShutdownAll();
  manager.ShutdownAll();
  Expect(PollUntil(manager,
                   [&]() {
                     manager.PruneTerminated();
                     return manager.SessionCount() == 0;
                   }),
         "Stop All tears every session down to an empty manager");
  Expect(manager.ActiveSessionId() == 0, "no active session id remains after Stop All");
}

void TestDebugServiceTwoPhaseStopReporting() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();

  microide::workspace::DebugService service;
  struct Capture {
    int began = 0;
    int resolved = 0;
    std::string began_reason;
    int began_thread = 0;
    bool stopped_at_began = true;
    std::size_t frames_at_began = 99;
    bool stopped_at_resolved = false;
    std::size_t frames_at_resolved = 0;
    int order_began = 0;
    int order_resolved = 0;
    int tick = 0;
  } cap;
  const auto& exec = context.current_project_state.debug_execution;
  service.Configure(
      context,
      microide::workspace::DebugService::Operations{
          .notify_stop_began =
              [&](const std::string& reason, int thread_id) {
                ++cap.began;
                cap.began_reason = reason;
                cap.began_thread = thread_id;
                cap.stopped_at_began = exec.stopped;
                cap.frames_at_began = exec.frames.size();
                cap.order_began = ++cap.tick;
              },
          .notify_stop_resolved =
              [&]() {
                ++cap.resolved;
                cap.stopped_at_resolved = exec.stopped;
                cap.frames_at_resolved = exec.frames.size();
                cap.order_resolved = ++cap.tick;
              },
      });
  service.CurrentDapManager().RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  LaunchConfig config;
  config.name = "session";
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session should start");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
  while (std::chrono::steady_clock::now() < deadline && cap.resolved == 0) {
    service.ConsumeDapCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  service.ConsumeDapCallbacks();

  Expect(cap.began == 1, "notify_stop_began should fire exactly once");
  Expect(cap.began_reason == "breakpoint", "the immediate stop carries the real reason");
  Expect(cap.began_thread == 1, "the immediate stop carries the real thread id");
  Expect(!cap.stopped_at_began && cap.frames_at_began == 0,
         "notify_stop_began fires before frames resolve (execution view still empty)");
  Expect(cap.resolved == 1, "notify_stop_resolved should fire exactly once");
  Expect(cap.stopped_at_resolved && cap.frames_at_resolved > 0,
         "notify_stop_resolved fires after the execution view is populated");
  Expect(cap.order_began != 0 && cap.order_began < cap.order_resolved,
         "the immediate event precedes the resolved one");

  service.StopAllDebugging();
}

void TestDebugServiceBackgroundStopDoesNotBroadcast() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();

  microide::workspace::DebugService service;
  int began = 0;
  service.Configure(context, microide::workspace::DebugService::Operations{
                                 .notify_stop_began = [&](const std::string&, int) { ++began; },
                                 .notify_stop_resolved = [&]() {}});
  service.CurrentDapManager().RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop"));

  DapManager& manager = service.CurrentDapManager();
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";

  config.name = "A";
  Expect(service.StartDebugging(config), "session A should start");
  const int id_a = manager.ActiveSessionId();
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
    while (std::chrono::steady_clock::now() < deadline &&
           service.SessionState() != DebugSession::State::Stopped) {
      service.ConsumeDapCallbacks();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  Expect(service.SessionState() == DebugSession::State::Stopped, "session A is parked at a stop");
  began = 0;

  config.name = "B";
  Expect(service.StartDebugging(config), "session B should start");
  const int id_b = manager.ActiveSessionId();
  Expect(id_b != id_a, "B is a distinct session");
  service.FocusSession(id_a);
  Expect(manager.ActiveSessionId() == id_a, "A is re-activated before B's stop drains");

  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4000);
    while (std::chrono::steady_clock::now() < deadline &&
           (manager.SessionById(id_b) == nullptr ||
            manager.SessionById(id_b)->CurrentState() != DebugSession::State::Stopped)) {
      service.ConsumeDapCallbacks();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  Expect(manager.SessionById(id_b) != nullptr &&
             manager.SessionById(id_b)->CurrentState() == DebugSession::State::Stopped,
         "session B reached a background stop");
  Expect(began == 0, "a background session's stop does not drive the shared immediate broadcast");

  service.StopAllDebugging();
}

void TestDebugConsoleOutlivesItsSessionUntilTheNext() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  microide::workspace::DebugService service;
  std::vector<int> removed;
  std::string console;
  service.Configure(context, microide::workspace::DebugService::Operations{
                                 .append_console_output =
                                     [&](int, const std::string&, const codec::DapOutputEvent& output) {
                                       console += output.output;
                                     },
                                 .remove_debug_console = [&](int id) { removed.push_back(id); }});
  service.CurrentDapManager().RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                                              MockAdapterCommand(server_path, "config_done"));
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  config.name = "first";
  Expect(service.StartDebugging(config), "the first session should start");
  const int first = service.CurrentDapManager().ActiveSessionId();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8000);
  while (std::chrono::steady_clock::now() < deadline && service.CurrentDapManager().SessionCount() > 0) {
    service.ConsumeDapCallbacks();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  Expect(service.CurrentDapManager().SessionCount() == 0, "the first session runs to its end");
  Expect(console.find("hello from adapter") != std::string::npos, "its output reached the console");
  Expect(removed.empty(), "a cleanly ended session keeps its console for reading");

  config.name = "second";
  Expect(service.StartDebugging(config), "the second session should start");
  Expect(std::find(removed.begin(), removed.end(), first) != removed.end(),
         "starting the next session drops the ended one's console");
  service.StopAllDebugging();
}

void TestTwoProjectsNumberTheirDebugSessionsApart() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));
  microide::workspace::WorkspaceContext context;
  microide::workspace::DebugService service;
  service.Configure(context, {});
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  const auto start_session = [&]() {
    service.CurrentDapManager().RegisterAdapter("mock", platform::SharedLocalProcessLauncher(),
                                                MockAdapterCommand(server_path, "config_done"));
    Expect(service.StartDebugging(config), "the session starts");
    return service.ActiveSessionId();
  };

  const int first = start_session();
  microide::workspace::ProjectWorkspaceState left = std::move(context.current_project_state);
  context.current_project_state = microide::workspace::ProjectWorkspaceState{};
  const int second = start_session();
  Expect(first != second, "consoles are found by session number, so no two projects may share one");
  service.StopAllDebugging();

  context.current_project_state = std::move(left);
  Expect(service.ActiveSessionId() == first, "a session keeps its number while its project is away");
  Expect(start_session() > second, "and the next one continues after the other project's");
  service.StopAllDebugging();
}

void TestAnAdapterThatIgnoresPagesHasNothingMoreToShow() {
  constexpr int kChildren = DebugValueTree::kChildPageSize + 1;
  std::vector<codec::DapVariable> all;
  for (int i = 0; i < kChildren; ++i) {
    all.push_back(codec::DapVariable{.name = "field" + std::to_string(i), .value = "0"});
  }
  DebugVariablesModel model;
  model.BeginFrame(1);
  (void)model.ApplyScopes({codec::DapScope{.name = "Locals", .variables_reference = 7}});
  if (!model.Rows()[0].expanded) {
    (void)model.ToggleRow(0);
  }
  (void)model.ApplyVariables(7, all, 0);
  Expect(model.Rows().size() == all.size() + 1, "every child has its row, and there is no row to ask for more");
}

void TestAFullPageThatComesAgainIsNotAnotherPage() {
  constexpr int kPage = DebugValueTree::kChildPageSize;
  const auto page = [](int first, int count) {
    std::vector<codec::DapVariable> variables;
    for (int i = first; i < first + count; ++i) {
      variables.push_back(codec::DapVariable{.name = "[" + std::to_string(i) + "]", .value = "0"});
    }
    return variables;
  };
  const auto open_with_a_full_page = [&] {
    DebugValueTree tree;
    tree.AddRoot("list", "[...]", "list", 7, false);
    tree.Rebuild();
    (void)tree.ToggleRow(0);
    (void)tree.ApplyVariables(7, page(0, kPage), 0);
    Expect(tree.Rows().back().is_show_more, "a full page of an unknown number may have a next one");
    Expect(tree.ToggleRow(tree.Rows().size() - 1).start == kPage, "the next page is asked for");
    return tree;
  };

  DebugValueTree repeating = open_with_a_full_page();
  (void)repeating.ApplyVariables(7, page(0, kPage), kPage);
  Expect(repeating.Rows().size() == kPage + 1 && !repeating.Rows().back().is_show_more,
         "an adapter that answers with the first page again has no more values, got " +
             std::to_string(repeating.Rows().size()) + " rows");

  DebugValueTree paging = open_with_a_full_page();
  (void)paging.ApplyVariables(7, page(kPage, 5), kPage);
  Expect(paging.Rows().size() == kPage + 6 && !paging.Rows().back().is_show_more,
         "an adapter that pages adds its last values");
}

struct StubbedSession {
  using Answer = microide::workspace::DapClient::ResponseCallback;

  StubbedSession() {
    auto stub = std::make_unique<microide::workspace::DapClient>();
    stub->EnableTestStubMode();
    stub->SetTestRequestHandler([this](const std::string& command, const util::JsonValue&, Answer answer) {
      sent.emplace_back(command, std::move(answer));
    });
    client = stub.get();
    session = std::make_unique<DebugSession>(std::move(stub));
    session->SetCallbacks(MakeCallbacks(captured));
    Expect(session->Start(platform::SharedLocalProcessLauncher(), {"adapter"}, LaunchConfig{}, {}), "the session starts");
  }

  void Event(const char* event, std::string_view body) {
    client->InjectTestEvent(event, *util::ParseJson(body));
    session->DrainCallbacks();
  }

  void StopAtThreadOne() { Event("stopped", R"({"reason":"breakpoint","threadId":1})"); }

  std::size_t SentCount(std::string_view command) const {
    return static_cast<std::size_t>(
        std::ranges::count_if(sent, [&](const auto& request) { return request.first == command; }));
  }

  void AnswerLast(std::string_view command, const codec::DapResponse& response) {
    const auto request =
        std::find_if(sent.rbegin(), sent.rend(), [&](const auto& candidate) { return candidate.first == command; });
    Expect(request != sent.rend() && request->second != nullptr, std::string(command) + " was sent");
    request->second(response);
    session->DrainCallbacks();
  }

  std::vector<std::pair<std::string, Answer>> sent;
  CapturedSession captured;
  microide::workspace::DapClient* client = nullptr;
  std::unique_ptr<DebugSession> session;
};

void TestARejectedRestartLeavesTheProgramStopped() {
  StubbedSession stub;
  stub.client->ApplyCapabilitiesUpdate(*util::ParseJson(R"({"supportsRestartRequest":true})"));
  stub.StopAtThreadOne();
  const std::size_t stacks_before = stub.SentCount("stackTrace");
  stub.session->Restart();
  Expect(stub.session->CurrentState() == DebugSession::State::Running, "a restart runs the program");
  stub.AnswerLast("restart", {.success = false, .message = "cannot restart"});
  Expect(stub.session->CurrentState() == DebugSession::State::Stopped,
         "a restart the adapter refused leaves the program where it stopped");
  Expect(stub.SentCount("stackTrace") == stacks_before + 1, "and its stack is shown again");
}

void TestAResumeWithoutAnAnswerLeavesTheProgramRunning() {
  StubbedSession stub;
  stub.StopAtThreadOne();
  stub.session->Continue();
  stub.AnswerLast("continue", {.success = false, .answered = false});
  Expect(stub.session->CurrentState() == DebugSession::State::Running,
         "an adapter that has not answered yet did not say that the program is stopped");
  stub.StopAtThreadOne();
  Expect(stub.session->CurrentState() == DebugSession::State::Stopped, "the next stop is shown");
}

void TestAResumeThatNamesNoThreadLeavesTheProgramStopped() {
  StubbedSession stub;
  stub.Event("stopped", R"({"reason":"breakpoint"})");
  stub.session->Continue();
  stub.AnswerLast("threads", {.success = false, .message = "no threads"});
  Expect(stub.SentCount("continue") == 0, "there is no thread to continue");
  Expect(stub.session->CurrentState() == DebugSession::State::Stopped,
         "a program that was not told to go on is still stopped");
}

void TestAHoverIsNeverSentAsADebuggerCommand() {
  auto client = std::make_unique<microide::workspace::DapClient>();
  client->EnableTestStubMode();
  std::string context;
  client->SetTestRequestHandler([&](const std::string&, const microide::util::JsonValue& arguments,
                                    microide::workspace::DapClient::ResponseCallback) {
    context = arguments["context"].AsString();
  });
  DebugSession session(std::move(client));
  Expect(!session.Client().Capabilities().supports_evaluate_for_hovers, "the adapter has no hover context");
  session.RequestEvaluate("kill", 0, "hover", nullptr);
  Expect(context == "watch", "a variable named kill is read, not run as a command, got " + context);
}

void TestDebugValueTreeNodeIdsAreMonotonic() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 1000}});
  Expect(!model.Rows().empty(), "first frame builds a scope row");
  const std::uint32_t first_id = model.Rows()[0].node_id;

  model.BeginFrame(2);
  model.ApplyScopes({codec::DapScope{.name = "Arguments", .variables_reference = 1000}});
  Expect(!model.Rows().empty(), "second frame builds a scope row");
  const std::uint32_t second_id = model.Rows()[0].node_id;
  Expect(second_id > first_id, "node ids stay globally monotonic across rebuilds");
}

void TestDebugValueTreeLoadsEveryHolderOfAReference() {
  DebugVariablesModel model;
  model.BeginFrame(1);
  (void)model.ApplyScopes({codec::DapScope{.name = "Globals", .variables_reference = 10}});
  (void)model.ToggleRow(0);
  (void)model.ApplyVariables(10,
                             {codec::DapVariable{.name = "a", .value = "obj", .variables_reference = 20},
                              codec::DapVariable{.name = "b", .value = "obj", .variables_reference = 20}},
                             0);
  Expect(model.ToggleRow(2).reference == 20, "expanding the second holder asks for its children");
  (void)model.ApplyVariables(20, {codec::DapVariable{.name = "x", .value = "1"}}, 0);
  Expect(model.Rows().size() == 4 && model.Rows()[3].display_name == "x",
         "the children appear under the value that was expanded");
  Expect(model.ToggleRow(1).reference == 20, "expanding the first holder asks for its own children");
  model.MarkChildrenError(20, 0);
  Expect(model.Rows().size() == 5 && model.Rows()[2].kind == DebugValueKind::Error &&
             model.Rows()[4].display_name == "x",
         "a failed fetch marks the value that waited for it");
}

void TestDebugValueTreePagingBoundaries() {
  DebugValueTree tree;
  tree.AddRoot("arr", "[950]", "int[950]", 2000, false,
               950, true);
  tree.Rebuild();

  DebugValueTree::ChildFetch fetch = tree.ToggleRow(0);
  Expect(fetch.reference == 2000 && fetch.start == 0 &&
             fetch.count == DebugValueTree::kChildPageSize,
         "first expand fetches a bounded page (200), not all 950 children");

  int loaded = 0;
  int pages = 0;
  std::vector<int> page_counts;
  while (fetch.reference != 0) {
    Expect(fetch.count <= DebugValueTree::kChildPageSize, "every page stays within the page bound");
    Expect(fetch.start == loaded, "each page resumes exactly where the prior one ended");
    std::vector<codec::DapVariable> vars;
    vars.reserve(static_cast<std::size_t>(fetch.count));
    for (int i = 0; i < fetch.count; ++i) {
      codec::DapVariable v;
      v.name = "e" + std::to_string(fetch.start + i);
      v.value = "0";
      vars.push_back(std::move(v));
    }
    tree.ApplyVariables(fetch.reference, vars, fetch.start);
    loaded += fetch.count;
    page_counts.push_back(fetch.count);
    ++pages;
    const auto& rows = tree.Rows();
    if (!rows.empty() && rows.back().is_show_more) {
      fetch = tree.ToggleRow(rows.size() - 1);
    } else {
      break;
    }
  }

  Expect(loaded == 950, "the whole container loads across the page sequence");
  Expect(pages == 5, "950 elements stream in 5 bounded pages (200*4 + 150)");
  Expect(page_counts.back() == 150, "the final page clamps to the 150-element remainder");
  Expect(tree.Rows().size() == 951, "container row + 950 children, no trailing show-more");
  Expect(!tree.Rows().back().is_show_more, "no show-more affordance once fully paged");
}

void TestDebugValueTreeDeepNestingRestoreAcrossStops() {
  DebugValueTree tree;

  tree.AddRoot("Locals", {}, {}, 1000, true,
               1, true);
  tree.Rebuild();
  Expect(tree.ToggleRow(0).reference == 1000, "expanding Locals fetches its scope ref");
  codec::DapVariable node;
  node.name = "node";
  node.value = "{...}";
  node.variables_reference = 1001;
  node.named_variables = 1;
  node.count_reported = true;
  tree.ApplyVariables(1000, {node}, 0);
  std::size_t node_row = 0;
  for (std::size_t r = 0; r < tree.Rows().size(); ++r) {
    if (tree.Rows()[r].display_name == "node") {
      node_row = r;
    }
  }
  Expect(node_row != 0, "the struct child row is present after the first page");
  Expect(tree.ToggleRow(node_row).reference == 1001, "expanding the struct fetches its child ref");
  codec::DapVariable leaf;
  leaf.name = "leaf";
  leaf.value = "42";
  tree.ApplyVariables(1001, {leaf}, 0);
  Expect(tree.Rows().size() == 3, "Locals + node + leaf flatten to three rows");

  tree.ClearRoots();
  tree.AddRoot("Locals", {}, {}, 2000, true,
               1, true);
  const std::vector<DebugValueTree::ChildFetch> restore = tree.RestoreExpandedRoots();
  tree.Rebuild();
  Expect(restore.size() == 1 && restore[0].reference == 2000,
         "the previously-expanded Locals scope re-expands against its new ref");

  codec::DapVariable node2;
  node2.name = "node";
  node2.value = "{...}";
  node2.variables_reference = 2001;
  node2.named_variables = 1;
  node2.count_reported = true;
  const std::vector<DebugValueTree::ChildFetch> cascade = tree.ApplyVariables(2000, {node2}, 0);
  Expect(cascade.size() == 1 && cascade[0].reference == 2001,
         "nested expansion cascades to the renumbered struct ref by path tracking");
}

void TestDebugValueTreeSameNamedSiblingsExpandIndependently() {
  DebugValueTree tree;
  tree.AddRoot("Locals", {}, {}, 1000,
               true, 2, true);
  tree.Rebuild();
  Expect(tree.ToggleRow(0).reference == 1000, "expanding Locals fetches its scope ref");

  codec::DapVariable a;
  a.name = "item";
  a.value = "A";
  a.variables_reference = 1001;
  a.named_variables = 1;
  a.count_reported = true;
  codec::DapVariable b;
  b.name = "item";
  b.value = "B";
  b.variables_reference = 1002;
  b.named_variables = 1;
  b.count_reported = true;
  tree.ApplyVariables(1000, {a, b}, 0);
  Expect(tree.Rows().size() == 3, "two same-named siblings both flatten under Locals");
  Expect(tree.Rows()[1].display_name == "item" && tree.Rows()[2].display_name == "item",
         "both siblings share the display name");

  Expect(tree.ToggleRow(1).reference == 1001, "expanding the first item fetches its own ref");
  codec::DapVariable leaf;
  leaf.name = "leaf";
  leaf.value = "1";
  tree.ApplyVariables(1001, {leaf}, 0);
  Expect(tree.Rows().size() == 4, "only the first sibling's child is revealed");
  Expect(tree.Rows()[1].expanded && !tree.Rows()[3].expanded,
         "expanding one same-named sibling must not expand the other");
  Expect(tree.Rows()[2].display_name == "leaf" && tree.Rows()[2].depth == 2,
         "the first sibling's child interleaves before the second sibling");

  tree.ClearRoots();
  tree.AddRoot("Locals", {}, {}, 2000, true,
               2, true);
  tree.RestoreExpandedRoots();
  tree.Rebuild();
  codec::DapVariable a2 = a;
  a2.variables_reference = 2001;
  codec::DapVariable b2 = b;
  b2.variables_reference = 2002;
  const std::vector<DebugValueTree::ChildFetch> cascade = tree.ApplyVariables(2000, {a2, b2}, 0);
  Expect(cascade.size() == 1 && cascade[0].reference == 2001,
         "only the first same-named sibling re-expands by its ordinal-qualified path");
}

void TestDebugSessionReconciledWhenAdapterDiesSilently() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "die"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager,
                   [&]() {
                     const DebugSession* s = manager.ActiveSession();
                     return s != nullptr && !s->Client().IsRunning();
                   }),
         "adapter process should exit after reaching Running");

  Expect(manager.PruneTerminated().empty(), "a non-terminal session is not prunable on its own");
  const DebugSession* before = manager.ActiveSession();
  Expect(before != nullptr && before->CurrentState() != DebugSession::State::Terminated &&
             before->CurrentState() != DebugSession::State::Failed,
         "the dead-but-unreconciled session is still non-terminal");

  Expect(PollUntil(manager, [&]() { return manager.ReapExitedSessions(); }),
         "ReapExitedSessions should transition the dead session");
  const DebugSession* after = manager.ActiveSession();
  Expect(after != nullptr && after->CurrentState() == DebugSession::State::Failed,
         "a silently-dead adapter session becomes Failed");
  Expect(captured.got_terminated_callback,
         "on_terminated fires when the adapter dies without a DAP terminated event");
  Expect(captured.terminated_failed, "a silent adapter death reports failed=true");
  Expect(!captured.terminated_reason.empty(), "the terminated reason is populated for a crash");
  Expect(!captured.got_terminated_event,
         "no clean DAP terminated arrived, so the Terminated-state flag stays false");
  std::vector<microide::workspace::PrunedSession> pruned;
  Await([&] { return !(pruned = manager.PruneTerminated()).empty(); },
        "the reconciled session is pruned once nothing of it is left to wait for");
  Expect(pruned.front().failed, "the pruned entry is marked failed so its console is kept");
  Expect(!pruned.front().error.empty(), "the pruned entry carries the failure reason");
  Expect(manager.SessionCount() == 0, "no zombie session remains");
}

void TestDebugSessionFunctionBreakpointsSentOnLaunch() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "function"));

  editor::FunctionBreakpointStore fn_store;
  fn_store.Add("add");
  fn_store.Add("compute");
  fn_store.SetCondition(1, "n > 0");

  editor::BreakpointStore line_store;
  line_store.Set("/proj/main.c", 9);

  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);
  callbacks.breakpoint_provider = [&line_store]() { return line_store.SnapshotAll(); };
  callbacks.function_breakpoint_provider = [&fn_store]() { return fn_store.All(); };
  callbacks.on_function_breakpoints_verified =
      [&fn_store](const std::vector<std::string>& names,
                  const std::vector<codec::DapBreakpoint>& bps) {
        std::vector<editor::VerifiedFunctionBreakpoint> results;
        for (const codec::DapBreakpoint& bp : bps) {
          results.push_back(editor::VerifiedFunctionBreakpoint{
              .id = bp.id, .verified = bp.verified, .message = bp.message});
        }
        fn_store.ApplyVerification(kSession, names, results);
      };

  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");

  Expect(captured.output.find("fnbp:add,compute\n") != std::string::npos,
         "both function breakpoints should reach the wire by name");
  Expect(captured.output.find("fncond:,n > 0\n") != std::string::npos,
         "the per-breakpoint condition rides along (empty for the first)");
  const std::string& out = captured.output;
  const std::size_t commands_pos = out.find("commands:");
  Expect(commands_pos != std::string::npos, "the adapter echoes its received command order");
  const std::string commands = out.substr(commands_pos);
  const std::size_t set_bp = commands.find("setBreakpoints");
  const std::size_t set_fn = commands.find("setFunctionBreakpoints");
  const std::size_t config_done = commands.find("configurationDone");
  Expect(set_fn != std::string::npos && config_done != std::string::npos,
         "setFunctionBreakpoints + configurationDone are both on the wire");
  Expect(set_bp < set_fn && set_fn < config_done,
         "setFunctionBreakpoints lands after setBreakpoints and before configurationDone");
  Expect(fn_store.All().size() == 2 && fn_store.All()[0].answers.verified() && fn_store.All()[1].answers.verified(),
         "verification reflects back onto both function breakpoints");
  manager.ShutdownAll();
}

void TestDebugSessionExceptionFilterConditionsSent() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "exception"));

  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);
  callbacks.exception_filter_provider = []() {
    return std::vector<microide::workspace::ExceptionFilterRequest>{
        microide::workspace::ExceptionFilterRequest{.id = "raised", .condition = "x == 2"},
        microide::workspace::ExceptionFilterRequest{.id = "uncaught"},
    };
  };

  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, std::move(callbacks)), "session should start");
  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }), "adapter should stop");
  Expect(captured.output.find("excopt:raised=x == 2\n") != std::string::npos,
         "a conditioned filter is sent via filterOptions");
  Expect(captured.output.find("exc:uncaught\n") != std::string::npos,
         "an unconditioned filter stays in the plain filters array");
  manager.ShutdownAll();
}

void TestFunctionBreakpointStoreBehavior() {
  editor::FunctionBreakpointStore store;
  Expect(store.Add("main"), "adding a fresh name succeeds");
  Expect(!store.Add("main"), "adding a duplicate name is a no-op");
  Expect(!store.Add(""), "adding an empty name is a no-op");
  Expect(store.Add("helper"), "adding a second distinct name succeeds");
  Expect(store.Count() == 2, "two function breakpoints are stored");

  store.SetCondition(0, "argc > 1");
  Expect(store.All()[0].condition.has_value() && *store.All()[0].condition == "argc > 1",
         "a condition is stored on the right breakpoint");
  Expect(store.ToggleEnabled(1) && !store.All()[1].enabled, "toggling disables the second");

  std::vector<std::string> requested = {"helper", "main"};
  std::vector<editor::VerifiedFunctionBreakpoint> results = {
      editor::VerifiedFunctionBreakpoint{.id = 7, .verified = false, .message = "pending"},
      editor::VerifiedFunctionBreakpoint{.id = 8, .verified = true},
  };
  store.ApplyVerification(kSession, requested, results);
  Expect(store.All()[0].name == "main" && store.All()[0].answers.verified() && store.All()[0].answers.IdFrom(kSession) == 8,
         "main (requested second) verifies true with its adapter id");
  Expect(store.All()[1].name == "helper" && !store.All()[1].answers.verified() &&
             store.All()[1].answers.message() == "pending",
         "helper (requested first) reflects its pending reason");

  store.ForgetSession(kSession);
  Expect(!store.All()[0].answers.verified() && store.All()[0].answers.IdFrom(kSession) == 0,
         "ForgetSession drops transient adapter state");
  store.Remove(0);
  Expect(store.Count() == 1 && store.All()[0].name == "helper", "Remove drops the right row");
}

void TestFunctionBreakpointStoreReplaceAllDedupes() {
  editor::FunctionBreakpointStore store;
  editor::AdapterAnswers answered;
  answered.Put({.session_id = kSession, .id = 9, .verified = true});
  std::vector<editor::FunctionBreakpoint> restored = {
      editor::FunctionBreakpoint{.name = "main", .answers = answered},
      editor::FunctionBreakpoint{.name = ""},
      editor::FunctionBreakpoint{.name = "helper"},
      editor::FunctionBreakpoint{.name = "main"},
      editor::FunctionBreakpoint{.name = "helper"},
      editor::FunctionBreakpoint{.name = "tail"},
  };
  store.ReplaceAll(std::move(restored));
  Expect(store.Count() == 3, "empty and duplicate names are dropped");
  Expect(store.All()[0].name == "main" && store.All()[1].name == "helper" &&
             store.All()[2].name == "tail",
         "surviving names keep first-seen order");
  Expect(!store.All()[0].answers.verified() && store.All()[0].answers.IdFrom(kSession) == 0,
         "ReplaceAll drops persisted transient verification state");
}

void TestFunctionBreakpointStoreApplyVerificationManyNames() {
  editor::FunctionBreakpointStore store;
  constexpr int kCount = 2000;
  for (int i = 0; i < kCount; ++i) {
    Expect(store.Add("fn_" + std::to_string(i)), "each distinct name adds");
  }
  std::vector<std::string> requested = {"fn_1999", "fn_0", "fn_1000", "fn_missing"};
  std::vector<editor::VerifiedFunctionBreakpoint> results = {
      editor::VerifiedFunctionBreakpoint{.id = 11, .verified = true},
      editor::VerifiedFunctionBreakpoint{.id = 22, .verified = true},
      editor::VerifiedFunctionBreakpoint{.id = 33, .verified = false, .message = "no code"},
      editor::VerifiedFunctionBreakpoint{.id = 44, .verified = true},
  };
  store.ApplyVerification(kSession, requested, results);
  const auto find = [&](const std::string& name) -> const editor::FunctionBreakpoint* {
    for (const auto& bp : store.All()) {
      if (bp.name == name) {
        return &bp;
      }
    }
    return nullptr;
  };
  Expect(find("fn_1999")->answers.verified() && find("fn_1999")->answers.IdFrom(kSession) == 11, "last name verifies");
  Expect(find("fn_0")->answers.verified() && find("fn_0")->answers.IdFrom(kSession) == 22, "first name verifies");
  Expect(!find("fn_1000")->answers.verified() && find("fn_1000")->answers.message() == "no code",
         "middle name reflects rejection");
  Expect(find("fn_500")->answers.IdFrom(kSession) == 0, "unrelated rows stay untouched");
}

bool GdbDapAvailable() {
  FILE* pipe = ::popen("gdb --version 2>/dev/null", "r");
  if (pipe == nullptr) {
    return false;
  }
  std::string out;
  char buffer[256];
  std::size_t n = 0;
  while ((n = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
    out.append(buffer, n);
  }
  ::pclose(pipe);
  return out.find("GNU gdb") != std::string::npos;
}

bool CompileWithGcc(const std::filesystem::path& source, const std::filesystem::path& exe) {
  const std::string command =
      "gcc -g -O0 -o " + exe.string() + " " + source.string() + " 2>/dev/null";
  return std::system(command.c_str()) == 0;
}

void TestGdbRealFunctionBreakpointsE2E() {
  if (!GdbDapAvailable()) {
    return;
  }
  TemporaryDirectory temp_dir;
  const auto source = temp_dir.path() / "prog.c";
  WriteFile(source,
            "#include <stdio.h>\n"
            "#include <unistd.h>\n"
            "int add(int a, int b){ int s = a + b; return s; }\n"
            "int main(){\n"
            "  int z = 0;\n"
            "  for (int i = 0; i < 60000; i++) { z += add(i, i + 1); usleep(2000); }\n"
            "  printf(\"%d\\n\", z);\n"
            "  return 0;\n"
            "}\n");
  const auto exe = temp_dir.path() / "prog";
  if (!CompileWithGcc(source, exe)) {
    return;
  }

  DapManager manager;
  manager.RegisterAdapter("gdb", platform::SharedLocalProcessLauncher(), std::vector<std::string>{"gdb", "--interpreter=dap"});

  editor::FunctionBreakpointStore fn_store;
  fn_store.Add("add");

  LaunchConfig config;
  config.type = "gdb";
  config.request = "launch";
  {
    util::JsonObject args;
    args["program"] = JsonValue(exe.string());
    args["stopAtBeginningOfMainSubprogram"] = JsonValue(true);
    config.arguments = JsonValue(std::move(args));
  }

  CapturedSession captured;
  DebugSession::Callbacks callbacks = MakeCallbacks(captured);
  callbacks.function_breakpoint_provider = [&fn_store]() { return fn_store.All(); };
  callbacks.on_function_breakpoints_verified =
      [&fn_store](const std::vector<std::string>& names,
                  const std::vector<codec::DapBreakpoint>& bps) {
        std::vector<editor::VerifiedFunctionBreakpoint> results;
        for (const codec::DapBreakpoint& bp : bps) {
          results.push_back(editor::VerifiedFunctionBreakpoint{
              .id = bp.id, .verified = bp.verified, .message = bp.message});
        }
        fn_store.ApplyVerification(kSession, names, results);
      };
  callbacks.on_breakpoint_changed = [&fn_store](const std::filesystem::path&,
                                                const codec::DapBreakpoint& bp) {
    fn_store.ApplyBreakpointEvent(kSession, editor::VerifiedFunctionBreakpoint{
        .id = bp.id, .verified = bp.verified, .message = bp.message});
  };

  Expect(manager.StartSession(config, std::move(callbacks)),
         "the gdb session should start");

  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "gdb should stop at the beginning of main");
  const bool stopped_at_add_directly =
      !captured.last_frames.empty() &&
      captured.last_frames[0].name.find("add") != std::string::npos;
  Expect(PollUntil(manager,
                   [&]() { return !fn_store.All().empty() && fn_store.All()[0].answers.verified(); }),
         "the function breakpoint verifies against real gdb while stopped at main");

  bool stopped_in_add = stopped_at_add_directly;
  if (!stopped_in_add) {
    const int stops_before = captured.stop_count;
    DebugSession* session = manager.ActiveSession();
    Expect(session != nullptr, "the session should be active while stopped at main");
    session->Continue();
    Expect(PollUntil(manager, [&]() { return captured.stop_count > stops_before; }),
           "gdb should stop again once add() is called");
    stopped_in_add = !captured.last_frames.empty() &&
                     captured.last_frames[0].name.find("add") != std::string::npos;
  }
  manager.ShutdownAll();
  Expect(stopped_in_add, "gdb should stop inside add() via the function breakpoint");
}

void TestDebugServiceBreakpointVerificationStaysAtRequestedLine() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  microide::workspace::WorkspaceContext context;
  context.current_project_state.root = temp_dir.path();
  const std::filesystem::path bp_path = temp_dir.path() / "main.c";
  context.current_project_state.breakpoint_store.Set(bp_path, 9);
  context.current_project_state.breakpoint_store.Set(bp_path, 19);

  microide::workspace::DebugService service;
  service.Configure(context, microide::workspace::DebugService::Operations{});
  service.CurrentDapManager().RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "relocate"));

  LaunchConfig config;
  config.name = "session";
  config.type = "mock";
  config.request = "launch";
  Expect(service.StartDebugging(config), "the session should start");

  const auto stopped = [&]() {
    const DebugSession* session = service.CurrentDapManager().ActiveSession();
    return session != nullptr && session->CurrentState() == DebugSession::State::Stopped;
  };
  Expect(WaitUntil(stopped, kAdapterHangCeiling, std::chrono::milliseconds(5),
                   [&]() { service.ConsumeDapCallbacks(); }),
         "the program stops, after the response and the event about its breakpoints");

  const auto* bps = context.current_project_state.breakpoint_store.FindByPath(bp_path);
  Expect(bps != nullptr && bps->size() == 2, "both breakpoints remain, none added/dropped");
  if (bps != nullptr && bps->size() == 2) {
    const editor::Breakpoint* first = nullptr;
    const editor::Breakpoint* second = nullptr;
    for (const auto& bp : *bps) {
      if (bp.line == 9) first = &bp;
      if (bp.line == 19) second = &bp;
    }
    Expect(first != nullptr,
           "the relocated breakpoint stays at the user's requested line 9, not the adapter line");
    Expect(first != nullptr && first->answers.verified() && first->answers.IdFrom(kSession) == 1,
           "the requested-line breakpoint verifies with its own adapter id across response+event");
    Expect(second != nullptr && second->answers.verified() && second->answers.IdFrom(kSession) == 2,
           "an extra non-requested result must not clobber the second breakpoint's adapter id");
  }

  service.StopAllDebugging();
}

void TestDebugSessionPartialContinueDoesNotResume() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "partial_continue"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager,
                   [&]() {
                     return captured.output.find("partial-continue-sent") != std::string::npos;
                   }),
         "adapter should emit the stop and the partial continued event");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr && session->CurrentState() == DebugSession::State::Stopped,
         "a partial continued (allThreadsContinued=false) must not resume the session");
  Expect(captured.resume_count == 0,
         "on_resumed must not fire for a single-thread continue");
  manager.ShutdownAll();
}

void TestDebugSessionStopWithoutThreadIdResolvesThread() {
  TemporaryDirectory temp_dir;
  const auto server_path = temp_dir.path() / "adapter.py";
  WriteFile(server_path, std::string(MockAdapterSource()));

  DapManager manager;
  manager.RegisterAdapter("mock", platform::SharedLocalProcessLauncher(), MockAdapterCommand(server_path, "stop_no_thread"));

  CapturedSession captured;
  LaunchConfig config;
  config.type = "mock";
  config.request = "launch";
  Expect(manager.StartSession(config, MakeCallbacks(captured)), "session should start");

  Expect(PollUntil(manager, [&]() { return captured.stop_count >= 1; }),
         "a threadId-less stop should still resolve a stack (via a resolved thread)");
  Expect(captured.output.find("stack-thread:1") != std::string::npos,
         "stackTrace must target the resolved thread, not threadId 0");
  Expect(captured.output.find("stack-thread:0") == std::string::npos,
         "stackTrace must never send threadId 0");

  DebugSession* session = manager.ActiveSession();
  Expect(session != nullptr, "session should be active while stopped");
  session->Continue();
  Expect(PollUntil(manager,
                   [&]() { return captured.output.find("resume-thread:") != std::string::npos; }),
         "continue should reach the adapter");
  Expect(captured.output.find("resume-thread:1") != std::string::npos,
         "continue must target the resolved thread, not threadId 0");
  Expect(captured.output.find("resume-thread:0") == std::string::npos,
         "continue must never send threadId 0");
  manager.ShutdownAll();
}

void TestLaunchArgumentsExpandWorkspaceFolder() {
  auto parsed = util::ParseJson(
      R"({"program": "${workspaceFolder}/build/app", "args": ["--root", "${workspaceFolder}"],)"
      R"( "env": {"HOME": "${workspaceFolder}/home"}, "stopOnEntry": true})");
  Expect(parsed.has_value(), "the fixture parses");
  if (!parsed) {
    return;
  }
  workspace::ExpandLaunchVariables(*parsed, "/p/proj");
  Expect((*parsed)["program"].AsString() == "/p/proj/build/app", "program expands");
  Expect((*parsed)["args"].AsArray()[1].AsString() == "/p/proj", "array items expand");
  Expect((*parsed)["env"]["HOME"].AsString() == "/p/proj/home", "nested objects expand");
  Expect((*parsed)["stopOnEntry"].AsBool(), "non-strings are left alone");
}

void TestStopFocusesTheTopFrameWithSource() {
  using microide::workspace::TopFrameWithSource;
  using microide::workspace::dap_protocol::DapStackFrame;
  const auto frame = [](std::string path, std::string hint = {}) {
    DapStackFrame f;
    f.source.path = std::move(path);
    f.presentation_hint = std::move(hint);
    return f;
  };
  const auto on_disk = [](const std::string& path) { return path.rfind("/project/", 0) == 0; };
  const std::vector<DapStackFrame> paused = {frame("nptl/cancellation.c"),
                                             frame("sysdeps/unix/sysv/linux/clock_nanosleep.c"),
                                             frame(""), frame("/project/spin.c")};
  Expect(TopFrameWithSource(paused, on_disk) == 3, "the program's frame, past the library's");
  Expect(TopFrameWithSource(std::vector<DapStackFrame>{frame("/project/a.c"), frame("/project/b.c")},
                            on_disk) == 0,
         "a top frame with source stays the one");
  Expect(TopFrameWithSource(std::vector<DapStackFrame>{frame("/project/x.c", "label"),
                                                       frame("/project/y.c", "subtle"),
                                                       frame("/project/z.c")},
                            on_disk) == 2,
         "label and subtle frames are not the stop's");
  Expect(TopFrameWithSource(std::vector<DapStackFrame>{frame("libc.c"), frame("")}, on_disk) == 0,
         "with no source anywhere, the top frame, as before");
  Expect(TopFrameWithSource(std::vector<DapStackFrame>{}, on_disk) == 0, "no frames: index 0");
}

}

void RegisterDebugServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "DebugService/StopFocusesTheTopFrameWithSource", TestStopFocusesTheTopFrameWithSource);
  AddTest(tests, "DebugService/LaunchArgumentsExpandWorkspaceFolder", TestLaunchArgumentsExpandWorkspaceFolder);
  AddTest(tests, "DebugService/ValueTreeNodeIdsAreMonotonic",
          TestDebugValueTreeNodeIdsAreMonotonic);
  AddTest(tests, "DebugService/ValueTreePagingBoundaries", TestDebugValueTreePagingBoundaries);
  AddTest(tests, "DebugService/ValueTreeLoadsEveryHolderOfAReference",
          TestDebugValueTreeLoadsEveryHolderOfAReference);
  AddTest(tests, "DebugService/SessionForgetsAPauseTheProgramStoppedBefore",
          TestDebugSessionForgetsAPauseTheProgramStoppedBefore);
  AddTest(tests, "DebugService/ValueTreeDeepNestingRestoreAcrossStops",
          TestDebugValueTreeDeepNestingRestoreAcrossStops);
  AddTest(tests, "DebugService/ValueTreeSameNamedSiblingsExpandIndependently",
          TestDebugValueTreeSameNamedSiblingsExpandIndependently);
  AddTest(tests, "DebugService/SessionReconciledWhenAdapterDiesSilently",
          TestDebugSessionReconciledWhenAdapterDiesSilently);
  AddTest(tests, "DebugService/SessionDrivesLaunchLifecycleWithConfigurationDone",
          TestDebugSessionDrivesLaunchLifecycleWithConfigurationDone);
  AddTest(tests, "DebugService/SessionRunsWithoutConfigurationDoneSupport",
          TestDebugSessionRunsWithoutConfigurationDoneSupport);
  AddTest(tests, "DebugService/AnAdapterWithoutFiltersTakesNoDefaults", TestAnAdapterWithoutFiltersTakesNoDefaults);
  AddTest(tests, "DebugService/EachAdapterKeepsItsOwnExceptionFilters", TestEachAdapterKeepsItsOwnExceptionFilters);
  AddTest(tests, "DebugService/AnAdapterThatWaitsForTheLaunchIsLaunched",
          TestAnAdapterThatWaitsForTheLaunchIsLaunched);
  AddTest(tests, "DebugService/AnAdapterThatEndsAndExitsIsHeardToTheEnd",
          TestAnAdapterThatEndsAndExitsIsHeardToTheEnd);
  AddTest(tests, "DebugService/AnAdapterThatFailsToStartSaysWhy", TestAnAdapterThatFailsToStartSaysWhy);
  AddTest(tests, "DebugService/TheSelectedBreakpointRowFollowsItsBreakpoint",
          TestTheSelectedBreakpointRowFollowsItsBreakpoint);
  AddTest(tests, "DebugService/BreakpointsFollowCaretsOnNeighbouringLines", TestBreakpointsFollowCaretsOnNeighbouringLines);
  AddTest(tests, "DebugService/BreakpointsFollowTheUndoOfCaretsOnNeighbouringLines",
          TestBreakpointsFollowTheUndoOfCaretsOnNeighbouringLines);
  AddTest(tests, "DebugService/BreakpointsFollowTheUndoOfCaretsInsideAnUndoGroup",
          TestBreakpointsFollowTheUndoOfCaretsInsideAnUndoGroup);
  AddTest(tests, "DebugService/BreakpointsFollowTheUndoOfDeletesAtCaretsOnNeighbouringLines",
          TestBreakpointsFollowTheUndoOfDeletesAtCaretsOnNeighbouringLines);
  AddTest(tests, "DebugService/BreakpointsFollowLinesDeletedAndTypedOverAtTwoCarets",
          TestBreakpointsFollowLinesDeletedAndTypedOverAtTwoCarets);
  AddTest(tests, "DebugService/BreakpointsFollowAMultiCaretEditAndItsUndo",
          TestBreakpointsFollowAMultiCaretEditAndItsUndo);
  AddTest(tests, "DebugService/SessionLaunchHandshakeOrder",
          TestDebugSessionLaunchHandshakeOrder);
  AddTest(tests, "DebugService/SessionResolvesStackOnStopAndStepsResume",
          TestDebugSessionResolvesStackOnStopAndStepsResume);
  AddTest(tests, "DebugService/SessionDropsStaleStackResolvedAfterResume",
          TestDebugSessionDropsStaleStackResolvedAfterResume);
  AddTest(tests, "DebugService/SessionRejectedResumeRestoresStoppedView",
          TestDebugSessionRejectedResumeRestoresStoppedView);
  AddTest(tests, "DebugService/SessionPauseFromRunning", TestDebugSessionPauseFromRunning);
  AddTest(tests, "DebugService/SessionPauseInterruptsAGdbStillStartingTheProgram",
          TestDebugSessionPauseInterruptsAGdbStillStartingTheProgram);
  AddTest(tests, "DebugService/AStopTheAdapterDoesNotAnswerEndsTheSession",
          TestAStopTheAdapterDoesNotAnswerEndsTheSession);
  AddTest(tests, "DebugService/TeardownEndsALaunchedDebuggeeAndSparesAnAttachedOne",
          TestTeardownEndsALaunchedDebuggeeAndSparesAnAttachedOne);
  AddTest(tests, "DebugService/LeavingAProjectDoesNotWaitForItsDebugger",
          TestLeavingAProjectDoesNotWaitForItsDebugger);
  AddTest(tests, "DebugService/AStoppedAttachLeavesItsProcess", TestAStoppedAttachLeavesItsProcess);
  AddTest(tests, "DebugService/OnlyAStopHasADeadline", TestOnlyAStopHasADeadline);
  AddTest(tests, "DebugService/AnAdapterRunsUnderTheLimitsOfItsHost", TestAnAdapterRunsUnderTheLimitsOfItsHost);
  AddTest(tests, "DebugService/ThreadsAnsweredBeforeTheStackAreShown", TestThreadsAnsweredBeforeTheStackAreShown);
  AddTest(tests, "DebugService/ARefusedExpressionSaysWhy", TestARefusedExpressionSaysWhy);
  AddTest(tests, "DebugService/ConsoleOutlivesItsSessionUntilTheNext",
          TestDebugConsoleOutlivesItsSessionUntilTheNext);
  AddTest(tests, "DebugService/AnAdapterThatIgnoresPagesHasNothingMoreToShow",
          TestAnAdapterThatIgnoresPagesHasNothingMoreToShow);
  AddTest(tests, "DebugService/AFullPageThatComesAgainIsNotAnotherPage", TestAFullPageThatComesAgainIsNotAnotherPage);
  AddTest(tests, "DebugSession/AHoverIsNeverSentAsADebuggerCommand", TestAHoverIsNeverSentAsADebuggerCommand);
  AddTest(tests, "DebugService/AnOpenWatchIsOpenAgainAtTheNextStop", TestAnOpenWatchIsOpenAgainAtTheNextStop);
  AddTest(tests, "DebugSession/ARejectedRestartLeavesTheProgramStopped",
          TestARejectedRestartLeavesTheProgramStopped);
  AddTest(tests, "DebugSession/AResumeWithoutAnAnswerLeavesTheProgramRunning",
          TestAResumeWithoutAnAnswerLeavesTheProgramRunning);
  AddTest(tests, "DebugSession/AResumeThatNamesNoThreadLeavesTheProgramStopped",
          TestAResumeThatNamesNoThreadLeavesTheProgramStopped);
  AddTest(tests, "DebugService/EachSessionAnswersForABreakpointOnItsOwn",
          TestEachSessionAnswersForABreakpointOnItsOwn);
  AddTest(tests, "DebugService/TwoProjectsNumberTheirDebugSessionsApart",
          TestTwoProjectsNumberTheirDebugSessionsApart);
  AddTest(tests, "DebugService/SessionPausesAThreadAnnouncedByEvent",
          TestDebugSessionPausesAThreadAnnouncedByEvent);
  AddTest(tests, "DebugService/DapManagerCountsTheRequestsStillInFlight",
          TestDapManagerCountsTheRequestsStillInFlight);
  AddTest(tests, "DebugService/DapManagerWakesForAnAnswerLeftInItsMailbox",
          TestDapManagerWakesForAnAnswerLeftInItsMailbox);
  AddTest(tests, "DebugService/SessionReverseStepAndContinue",
          TestDebugSessionReverseStepAndContinue);
  AddTest(tests, "DebugService/SessionReverseGatedOnCapability",
          TestDebugSessionReverseGatedOnCapability);
  AddTest(tests, "DebugService/SessionReverseEnabledByLateCapabilitiesEvent",
          TestDebugSessionReverseEnabledByLateCapabilitiesEvent);
  AddTest(tests, "DebugService/SessionRestartViaRestartRequest",
          TestDebugSessionRestartViaRestartRequest);
  AddTest(tests, "DebugService/SessionRestartNoOpWithoutCapability",
          TestDebugSessionRestartNoOpWithoutCapability);
  AddTest(tests, "DebugService/SessionThreadsCachedAndSwitch",
          TestDebugSessionThreadsCachedAndSwitch);
  AddTest(tests, "DebugService/SessionThreadEventRefreshesThreadList",
          TestDebugSessionThreadEventRefreshesThreadList);
  AddTest(tests, "DebugService/SessionExceptionFiltersSentOnLaunchAndToggle",
          TestDebugSessionExceptionFiltersSentOnLaunchAndToggle);
  AddTest(tests, "DebugService/SessionFunctionBreakpointsSentOnLaunch",
          TestDebugSessionFunctionBreakpointsSentOnLaunch);
  AddTest(tests, "DebugService/SessionExceptionFilterConditionsSent",
          TestDebugSessionExceptionFilterConditionsSent);
  AddTest(tests, "DebugService/BreakpointVerificationStaysAtRequestedLine",
          TestDebugServiceBreakpointVerificationStaysAtRequestedLine);
  AddTest(tests, "DebugService/SessionPartialContinueDoesNotResume",
          TestDebugSessionPartialContinueDoesNotResume);
  AddTest(tests, "DebugService/SessionStopWithoutThreadIdResolvesThread",
          TestDebugSessionStopWithoutThreadIdResolvesThread);
  AddTest(tests, "DebugService/FunctionBreakpointStoreBehavior",
          TestFunctionBreakpointStoreBehavior);
  AddTest(tests, "DebugService/FunctionBreakpointStoreReplaceAllDedupes",
          TestFunctionBreakpointStoreReplaceAllDedupes);
  AddTest(tests, "DebugService/FunctionBreakpointStoreApplyVerificationManyNames",
          TestFunctionBreakpointStoreApplyVerificationManyNames);
  AddTest(tests, "DebugService/GdbRealFunctionBreakpointsE2E", TestGdbRealFunctionBreakpointsE2E);
  AddTest(tests, "DebugService/BreakpointsModelPendingIsNotFailed",
          TestDebugBreakpointsModelPendingIsNotFailed);
  AddTest(tests, "DebugService/BreakpointsModelRebuildReusesRows",
          TestDebugBreakpointsModelRebuildReusesRows);
  AddTest(tests, "DebugService/BreakpointsModelBehavior", TestDebugBreakpointsModelBehavior);
  AddTest(tests, "DebugService/BreakpointsFollowAReplaceAllThatAddsLines",
          TestBreakpointsFollowAReplaceAllThatAddsLines);
  AddTest(tests, "DebugService/SessionVariablesTreeAndSetVariable",
          TestDebugSessionVariablesTreeAndSetVariable);
  AddTest(tests, "DebugService/SessionEvaluateHover", TestDebugSessionEvaluateHover);
  AddTest(tests, "DebugService/SessionWatchEvaluate", TestDebugSessionWatchEvaluate);
  AddTest(tests, "DebugService/SessionReplEvaluate", TestDebugSessionReplEvaluate);
  AddTest(tests, "DebugService/ManagerStopAllSessions", TestDebugManagerStopAllSessions);
  AddTest(tests, "DebugService/StopAllDoesNotWaitOnAWedgedGdb", TestDebugServiceStopAllDoesNotWaitOnAWedgedGdb);
  AddTest(tests, "DebugService/TwoPhaseStopReporting", TestDebugServiceTwoPhaseStopReporting);
  AddTest(tests, "DebugService/BackgroundStopDoesNotBroadcast",
          TestDebugServiceBackgroundStopDoesNotBroadcast);
  AddTest(tests, "DebugService/HoverFallsBackToReplWithoutCapability",
          TestDebugSessionHoverFallsBackToReplWithoutCapability);
  AddTest(tests, "DebugService/HoverModelBehavior", TestDebugHoverModelBehavior);
  AddTest(tests, "DebugService/SessionSetVariableGatedOnCapability",
          TestDebugSessionSetVariableGatedOnCapability);
  AddTest(tests, "DebugService/AConfigurationRefusedAfterTheLaunchEndsTheSession",
          TestAConfigurationRefusedAfterTheLaunchEndsTheSession);
  AddTest(tests, "DebugService/ARefusedValueSaysWhy", TestARefusedValueSaysWhy);
  AddTest(tests, "DebugService/VariablesModelTreeBehavior", TestDebugVariablesModelTreeBehavior);
  AddTest(tests, "DebugService/VariablesSelectionStaysOnItsValueWhenChildrenArrive",
          TestDebugVariablesSelectionStaysOnItsValueWhenChildrenArrive);
  AddTest(tests, "DebugService/VariablesModelExpansionIsPerSibling",
          TestDebugVariablesModelExpansionIsPerSiblingNotByNameOnly);
  AddTest(tests, "DebugService/VariablesShowMoreClearsOnEmptyOverReportedPage",
          TestDebugVariablesShowMoreClearsOnEmptyOverReportedPage);
  AddTest(tests, "DebugService/VariablesLocalsOpenByDefault",
          TestDebugVariablesLocalsOpenByDefault);
  AddTest(tests, "DebugService/VariablesScopeCountDoesNotOverflow",
          TestDebugVariablesScopeCountDoesNotOverflow);
  AddTest(tests, "DebugService/VariablesValueKindAndPlaceholder",
          TestDebugVariablesValueKindAndPlaceholder);
  AddTest(tests, "DebugService/VariablesPagingAndErrors", TestDebugVariablesPagingAndErrors);
  AddTest(tests, "DebugService/GdbAdapterClampsValueFormatting",
          TestGdbAdapterClampsValueFormatting);
  AddTest(tests, "DebugService/WatchModelBehavior", TestDebugWatchModelBehavior);
  AddTest(tests, "DebugService/WatchModelPlaceholderRebuildFreshness",
          TestDebugWatchModelPlaceholderRebuildFreshness);
  AddTest(tests, "DebugService/ValueTreeDeepSubtreeEraseDoesNotOverflow",
          TestDebugValueTreeDeepSubtreeEraseDoesNotOverflow);
  AddTest(tests, "DebugService/WatchModelCapsExpressions", TestDebugWatchModelCapsExpressions);
  AddTest(tests, "DebugService/WatchNestedChildCascadeFetchIsReturned",
          TestDebugWatchNestedChildCascadeFetchIsReturned);
  AddTest(tests, "DebugService/ManagerRejectsUnknownAdapterType",
          TestDebugManagerRejectsUnknownAdapterType);
  AddTest(tests, "DebugService/SummarizeCommandForErrorRedactsArgs",
          TestSummarizeCommandForErrorRedactsArgs);
  AddTest(tests, "DebugService/ManagerRetainAdaptersDropsStaleTypes",
          TestDebugManagerRetainAdaptersDropsStaleTypes);
  AddTest(tests, "DebugService/ManagerAdapterDetailsCarryCommand",
          TestDebugManagerAdapterDetailsCarryCommand);
  AddTest(tests, "DebugService/ExecutionViewPanelRowDispatch",
          TestDebugExecutionViewPanelRowDispatch);
  AddTest(tests, "DebugService/ManagerMultipleConcurrentSessions",
          TestDebugManagerMultipleConcurrentSessions);
  AddTest(tests, "DebugService/ASessionThatFailsToStartLeavesTheActiveOneActive",
          TestASessionThatFailsToStartLeavesTheActiveOneActive);
  AddTest(tests, "DebugService/ASecondStopEndsASessionWhoseProgramIgnoresTheFirst",
          TestASecondStopEndsASessionWhoseProgramIgnoresTheFirst);
  AddTest(tests, "DebugService/ABreakpointChangeReachesEverySession",
          TestABreakpointChangeReachesEverySession);
  AddTest(tests, "DebugService/RestartRelaunchesTheActiveSessionsProgram",
          TestRestartRelaunchesTheActiveSessionsProgram);
  AddTest(tests, "DebugService/ASessionThatEndsByItselfLeavesNoVerification",
          TestASessionThatEndsByItselfLeavesNoVerification);
  AddTest(tests, "DebugService/DebugValueTreeLoadsTheChildrenOfAValueSetInPlace",
          TestDebugValueTreeLoadsTheChildrenOfAValueSetInPlace);
  AddTest(tests, "DebugService/DebugWatchAsksForNoMoreChildrenThanTheValueHas",
          TestDebugWatchAsksForNoMoreChildrenThanTheValueHas);
  AddTest(tests, "DebugService/ADestroyedManagerCallsNobodyBack", TestADestroyedManagerCallsNobodyBack);
  AddTest(tests, "DebugService/ARestartByRelaunchWaitsForTheOldAdapterOffTheShellThread",
          TestARestartByRelaunchWaitsForTheOldAdapterOffTheShellThread);
  AddTest(tests, "DebugService/AStopCancelsARestartThatHasNotRelaunchedYet",
          TestAStopCancelsARestartThatHasNotRelaunchedYet);
}

}
