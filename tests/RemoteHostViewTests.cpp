#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "TestSupportSdl.h"
#include "support/SoftwareCanvas.h"

#include "platform/UnixSocket.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "terminal/TerminalSession.h"
#include "util/JsonValue.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/RemoteHostActivityRows.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using workspace::WorkspaceShell;
using WorkspaceShellTestAccess = workspace::WorkspaceShell::TestAccess;
using Item = plugin::PluginHost::SidebarItem;
using workspace::ActionId;

void Pump(WorkspaceShell& shell) {
  (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell);
  WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(shell);
}

bool PumpUntil(WorkspaceShell& shell, const std::function<bool()>& done,
               std::chrono::seconds timeout = std::chrono::seconds(30)) {
  return WaitUntil(
      [&] {
        Pump(shell);
        return done();
      },
      timeout, std::chrono::milliseconds(5));
}

void PointAtFakeHost(WorkspaceShell& shell, const FakeSshHost& host) {
  std::string ssh;
  for (const std::string& word : host.SshArgv()) {
    ssh += (ssh.empty() ? "" : " ") + word;
  }
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.ssh_command", ssh),
         "the ssh seam is set");
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "false"),
         "no automatic forwards");
}

std::shared_ptr<remote::RemoteServerClient> ConnectRaw(const FakeSshHost& host, const std::filesystem::path& root) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(host.server_dir()));
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()},
                                       &error),
         "a raw connection to the host's server: " + error);
  return client;
}

const Item* RowWithId(WorkspaceShell& shell, std::string_view id) {
  for (const Item& item : WorkspaceShellTestAccess::PluginSidebarItems(shell)) {
    if (item.id == id) {
      return &item;
    }
  }
  return nullptr;
}

std::string Rows(WorkspaceShell& shell) {
  std::string all;
  for (const Item& item : WorkspaceShellTestAccess::PluginSidebarItems(shell)) {
    all += "\n  " + std::string(static_cast<std::size_t>(item.depth) * 2, ' ') + item.id + " | " + item.label +
           " | " + item.detail;
  }
  return all;
}

bool SelectRow(WorkspaceShell& shell, std::string_view id) {
  const auto& items = WorkspaceShellTestAccess::PluginSidebarItems(shell);
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (items[i].id == id) {
      WorkspaceShellTestAccess::SetPluginSidebarSelectedIndex(shell, i);
      return true;
    }
  }
  return false;
}

void PressKey(WorkspaceShell& shell, SDL_Keycode key) {
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = key;
  event.key.down = true;
  (void)shell.HandleEvent(event);
}

std::optional<double> CpuOf(const Item& row) {
  const std::size_t percent = row.detail.find('%');
  if (percent == std::string::npos) {
    return std::nullopt;
  }
  std::size_t start = percent;
  while (start > 0 && (std::isdigit(static_cast<unsigned char>(row.detail[start - 1])) != 0 ||
                       row.detail[start - 1] == '.')) {
    --start;
  }
  return std::stod(row.detail.substr(start, percent - start)) * 10.0;
}

void TestTheDockShowsTheHostAndSubscribesOnlyWhileExpanded() {
  EnsureDummySdlVideoInitialized();
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "dock";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  SoftwareCanvas canvas(1280, 720);
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-dock-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const auto frame = [&] {
    Pump(shell);
    WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
    return true;
  };
  const workspace::LiveDockState& dock = WorkspaceShellTestAccess::LiveDock(shell);
  Expect(PumpUntil(shell, [&] { return frame() && dock.present && dock.host_connected; }),
         "a connected host brings the dock in, folded: " + dock.folded_text);
  Expect(dock.folded_text == target + " connected" && !WorkspaceShellTestAccess::LiveDockExpanded(shell) &&
             WorkspaceShellTestAccess::SidebarViewId(shell) == "tree",
         "its line names the host and its state, and the panel stays on Files: " + dock.folded_text);
  auto observer = ConnectRaw(host, host_root);
  const auto subscribers = [&] {
    std::string error;
    const std::optional<remote::ServerStatus> status = observer->Status(&error);
    return status.has_value() ? static_cast<int>(status->activity_subscribers) : -1;
  };
  for (int i = 0; i < 20; ++i) {
    (void)frame();
  }
  Expect(subscribers() == 0, "a folded dock subscribes to nothing");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "dock-toggle"), "the dock expands");
  const auto has_row = [&](std::string_view id) {
    return dock.rows != nullptr &&
           std::any_of(dock.rows->begin(), dock.rows->end(), [&](const Item& row) { return row.id == id; });
  };
  Expect(PumpUntil(shell, [&] { return frame() && has_row("dock:memory") && has_row(workspace::kDockSummaryRowId); }),
         "expanded, it lists the host, its meters and the server's summary");
  Expect(subscribers() == 1, "an expanded dock with a connected host subscribes");
  const Item& host_row = dock.rows->front();
  Expect(host_row.id == workspace::kDockHostRowId && host_row.label == target && host_row.detail == "connected",
         "the host row leads");
  const auto summary = std::find_if(dock.rows->begin(), dock.rows->end(),
                                    [](const Item& row) { return row.id == workspace::kDockSummaryRowId; });
  Expect(summary->label.rfind("server \xc2\xb7 ", 0) == 0 && summary->label.find("terminal") != std::string::npos,
         "the summary counts the server's terminals and processes: " + summary->label);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "dock-toggle"), "the dock folds");
  (void)frame();
  Expect(PumpUntil(shell, [&] { return frame() && subscribers() == 0; }), "folding unsubscribes");
}

void TestHostViewShowsAndEndsWhatTheHostRuns() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "activity";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-activity-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  terminal::TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
         "its terminal starts on the host");
  const std::uint64_t terminal_handle = session.host_identity().handle;
  session.SendBytes("yes > /dev/null\n");

  std::uint64_t tool_handle = 0;
  int tool_pid = -1;
  {
    auto tool_client = ConnectRaw(host, host_root);
    const remote::RemoteServerClient::Spawned spawned =
        tool_client->Spawn({"sleep", "300"}, host_root, {}, true, {});
    Expect(spawned.handle != 0, "the tool spawns: " + spawned.error);
    tool_handle = spawned.handle;
    tool_pid = spawned.pid;
    tool_client->peer().Fail("link dropped");
  }

  const auto shown = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-status");
  Expect(shown.ok, "Show Status runs: " + shown.error);
  Expect(WorkspaceShellTestAccess::SidebarViewId(shell) == "host", "and opens the Host view");
  Expect(shown.feedback.find(target) != std::string::npos, "the control channel still gets the text: " + shown.feedback);
  const std::string terminal_id = "terminal:" + std::to_string(terminal_handle);
  const std::string tool_id = "process:" + std::to_string(tool_handle);
  Expect(PumpUntil(shell,
                   [&] {
                     const Item* terminal = RowWithId(shell, terminal_id);
                     const Item* tool = RowWithId(shell, tool_id);
                     return terminal != nullptr && tool != nullptr && CpuOf(*terminal).value_or(0) > 100 &&
                            tool->label.find(" kept ") != std::string::npos;
                   }),
         [&] { return "the terminal running yes uses CPU, the tool is kept:" + Rows(shell); });
  const Item* host_row = RowWithId(shell, workspace::kSoleHostGroupRowId);
  Expect(host_row != nullptr && host_row->label == target && host_row->detail == "connected" &&
             RowWithId(shell, "server") != nullptr && RowWithId(shell, "workspace:" + host_root.string()) != nullptr,
         "under the host and its connection, with the server and the workspace:" + Rows(shell));
  Expect(PumpUntil(shell,
                   [&] {
                     const Item* cpu = RowWithId(shell, "cpu");
                     return cpu != nullptr && cpu->meter.has_value() && cpu->detail.find('%') != std::string::npos;
                   }),
         [&] { return "the host's CPU share, once two samples are in:" + Rows(shell); });
  const Item* memory = RowWithId(shell, "memory");
  Expect(memory != nullptr && memory->meter.has_value() && memory->meter->permille > 0 &&
             memory->detail.find(" / ") != std::string::npos,
         "the host's memory, used of total:" + Rows(shell));
  const auto& shown_rows = WorkspaceShellTestAccess::PluginSidebarItems(shell);
  const auto disk = std::find_if(shown_rows.begin(), shown_rows.end(),
                                 [](const Item& item) { return item.id.rfind("disk:", 0) == 0; });
  Expect(disk != shown_rows.end() && disk->meter.has_value() && disk->detail.find(" / ") != std::string::npos &&
             disk->label.rfind("Disk", 0) == 0,
         "the disk the workspace is on, used of total:" + Rows(shell));
  Expect(RowWithId(shell, "cpu")->label.size() == memory->label.size() && memory->label.size() == disk->label.size() &&
             RowWithId(shell, "cpu")->detail.size() - 1 == memory->detail.size() &&
             memory->detail.size() == disk->detail.size(),
         "the meters' labels and figures are padded to one width, so their bars line up:" + Rows(shell));
  Expect(RowWithId(shell, tool_id)->label.rfind("sleep 300 ", 0) == 0, "the tool named by its argv");
  Expect(!RowWithId(shell, "workspace:" + host_root.string())->dimmed &&
             RowWithId(shell, "workspace:" + host_root.string())->label.rfind("activity ", 0) == 0,
         "the workspace is this window's, named by its folder:" + Rows(shell));
  Expect(WorkspaceShellTestAccess::RemoteHosts(shell).StatusText().find(target + " server") != std::string::npos,
         "Show Status's text carries the host's totals: " + WorkspaceShellTestAccess::RemoteHosts(shell).StatusText());

  Expect(SelectRow(shell, "group:processes"), "the Processes group");
  PressKey(shell, SDLK_LEFT);
  Expect(RowWithId(shell, tool_id) == nullptr, "collapsing hides its rows");
  PressKey(shell, SDLK_RIGHT);
  Expect(RowWithId(shell, tool_id) != nullptr, "expanding shows them again");

  const std::size_t tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);
  Expect(SelectRow(shell, terminal_id), "the terminal row");
  PressKey(shell, SDLK_RETURN);
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs, "its tab is focused, none added");
  Expect(WorkspaceShellTestAccess::FocusIsPanel(shell), "with the keyboard in it");
  WorkspaceShellTestAccess::SetFocusSidebar(shell);

  Expect(SelectRow(shell, terminal_id), "the terminal row again");
  PressKey(shell, SDLK_DELETE);
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell) &&
             WorkspaceShellTestAccess::PromptSurfaceMessage(shell).find("End terminal #") == 0,
         "a confirm: " + WorkspaceShellTestAccess::PromptSurfaceMessage(shell));
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(PumpUntil(shell, [&] { return RowWithId(shell, terminal_id) == nullptr; }),
         [&] { return "the terminal ends on the host and leaves the view:" + Rows(shell); });

  Expect(SelectRow(shell, tool_id), "the tool row");
  PressKey(shell, SDLK_DELETE);
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell) &&
             WorkspaceShellTestAccess::PromptSurfaceMessage(shell).find("End sleep 300 (pid ") == 0,
         "a confirm naming it: " + WorkspaceShellTestAccess::PromptSurfaceMessage(shell));
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  Expect(PumpUntil(shell, [&] { return RowWithId(shell, tool_id) == nullptr && ::kill(tool_pid, 0) != 0; }),
         [&] { return "the tool ends and leaves the view:" + Rows(shell); });

  const auto hidden = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "sidebar-show tree");
  Expect(hidden.ok && WorkspaceShellTestAccess::SidebarViewId(shell) == "tree", "the tree replaces it");
  auto observer = ConnectRaw(host, host_root);
  std::string error;
  Expect(WaitUntil(
             [&] {
               const std::optional<remote::ServerStatus> status = observer->Status(&error);
               return status.has_value() && status->activity_subscribers == 0;
             },
             std::chrono::seconds(10)),
         "the host has no activity subscriber once the view hides");
  std::this_thread::sleep_for(remote::kActivityInterval * 2 + std::chrono::milliseconds(500));
  const std::optional<remote::ServerStatus> later = observer->Status(&error);
  Expect(later.has_value() && later->activity_subscribers == 0, "and gains none while it stays hidden");
}

std::string ServerEpoch(const FakeSshHost& host, const std::filesystem::path& root) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(host.server_dir()));
  std::string error;
  if (fd < 0 ||
      !client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()}, &error)) {
    return {};
  }
  std::string epoch = client->hello().daemon_epoch;
  client->peer().Fail("done");
  return epoch;
}

struct StopPromptShown {
  bool visible = false;
  std::string title;
  std::string body;
  std::string primary;
  std::string cancel;
  int selected = -1;
};

StopPromptShown ShownStopPrompt(WorkspaceShell& shell) {
  if (!WorkspaceShellTestAccess::PromptSurfaceVisible(shell)) {
    return {};
  }
  return StopPromptShown{.visible = true,
                         .title = WorkspaceShellTestAccess::PromptSurfaceTitle(shell),
                         .body = WorkspaceShellTestAccess::PromptSurfaceMessage(shell),
                         .primary = WorkspaceShellTestAccess::PromptSurfaceActionLabel(shell, 0),
                         .cancel = WorkspaceShellTestAccess::PromptSurfaceActionLabel(shell, 1),
                         .selected = WorkspaceShellTestAccess::PromptSurfaceSelectedButton(shell)};
}

std::string Describe(const StopPromptShown& prompt) {
  return prompt.visible ? "'" + prompt.title + "' / '" + prompt.body + "' [" + prompt.primary + " | " +
                              prompt.cancel + "] selected " + std::to_string(prompt.selected)
                        : std::string("no prompt");
}

void TestStoppingTheHostServerAsksWithWhatItEnds() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "stopping";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-stop-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  terminal::TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
         "its terminal starts on the host");
  const std::string epoch = session.host_identity().epoch;
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  const std::string unknown = "This ends every terminal and process running on " + target + ".";

  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteStopServer), "Remote > Stop Host Server");
  StopPromptShown prompt = ShownStopPrompt(shell);
  Expect(prompt.visible && prompt.title == "Stop the microide server on " + target + "?" && prompt.body == unknown &&
             prompt.primary == "Stop Server" && prompt.cancel == "Cancel" && prompt.selected == 0,
         "the prompt is up at once, before the host has answered how much runs: " + Describe(prompt));
  PressKey(shell, SDLK_ESCAPE);
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Escape cancels");
  Expect(PumpUntil(shell, [&] { return hosts.ServerStopEnds(target).has_value(); }),
         "the host's answer still arrives");
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "an answer after the prompt closed opens nothing");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-stop-server " + target), "the palette's verb");
  prompt = ShownStopPrompt(shell);
  Expect(prompt.visible && prompt.body == unknown, "the Host list is hidden, so a count of earlier is not trusted: " +
                                                       Describe(prompt));
  Expect(PumpUntil(shell, [&] { return ShownStopPrompt(shell).body != unknown; }),
         [&] { return "the answer arrives while the prompt is up: " + Describe(ShownStopPrompt(shell)); });
  const StopPromptShown counted = ShownStopPrompt(shell);
  Expect(counted.body == "This ends its 1 terminal." && counted.title == prompt.title &&
             counted.primary == prompt.primary && counted.selected == prompt.selected,
         "only the body changes, to what ends: " + Describe(counted));
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 1);
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Cancel closes it");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  Pump(shell);
  Expect(session.running() && session.host_identity().epoch == epoch, "and the server and its terminal live on");

  const auto shown = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-status");
  Expect(shown.ok && WorkspaceShellTestAccess::SidebarViewId(shell) == "host", "the Host view is shown");
  Expect(PumpUntil(shell, [&] { return hosts.LiveServerEnds(target).has_value(); }), "its status is live");
  Expect(SelectRow(shell, "server"), "the Server row");
  PressKey(shell, SDLK_RETURN);
  prompt = ShownStopPrompt(shell);
  Expect(prompt.visible && prompt.title == "Stop the microide server on " + target + "?" &&
             prompt.body == "This ends its 1 terminal.",
         "opening the Server row asks with the Host list's live count, at once: " + Describe(prompt));
  PressKey(shell, SDLK_ESCAPE);

  Expect(WorkspaceShellTestAccess::ExecuteAction(shell, ActionId::RemoteRestartServer, {target}),
         "the update notice's Restart Server");
  prompt = ShownStopPrompt(shell);
  Expect(prompt.visible && prompt.title == "Restart the microide server on " + target + "?" &&
             prompt.body == "This ends its 1 terminal. microide then reconnects and starts it again." &&
             prompt.primary == "Restart Server" && prompt.selected == 0,
         "the restart says what it ends and what follows: " + Describe(prompt));
  PressKey(shell, SDLK_RETURN);
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Enter takes the selected Restart Server");
  const auto segment = [&] {
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Remote);
  };
  Expect(PumpUntil(
             shell,
             [&] {
               const std::string now = ServerEpoch(host, host_root);
               return !now.empty() && now != epoch && hosts.LiveServerEnds(target).has_value() && segment() == target;
             },
             std::chrono::seconds(60)),
         [&] { return "microide reconnects by itself to a new server; the status bar reads '" + segment() + "'"; });
}

void TestAStoppedServerStaysStoppedUntilReconnect() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "stopped";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-stopped-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  terminal::TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
         "its terminal starts on the host");
  const std::string epoch = session.host_identity().epoch;
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  using State = project::remote::RemoteHostSession::State;
  const auto state = [&] {
    const auto snapshot = hosts.SnapshotOf(mirror);
    return snapshot.has_value() ? snapshot->state : State::Connecting;
  };
  const auto said = [&] {
    const editor::WelcomeRemoteStatus status = hosts.ProjectStatusOf(mirror);
    return status.stages.empty() ? std::string() : status.stages.front().text;
  };
  Expect(PumpUntil(shell, [&] { return state() == State::Ready; }), "the project is connected");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-stop-server " + target), "Stop Host Server");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 0);
  Expect(PumpUntil(shell, [&] { return ServerEpoch(host, host_root).empty() && state() == State::Disconnected; },
                   std::chrono::seconds(30)),
         [&] { return "the server stops and the project is disconnected, saying '" + said() + "'"; });
  Expect(said() == "You stopped the server; Reconnect starts it", "the project says why and what brings it back: '" +
                                                                    said() + "'");
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
  while (std::chrono::steady_clock::now() < until) {
    Pump(shell);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  Expect(state() == State::Disconnected && ServerEpoch(host, host_root).empty(),
         "nothing reconnects and starts the server again by itself");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "Reconnect");
  Expect(PumpUntil(
             shell,
             [&] {
               const std::string now = ServerEpoch(host, host_root);
               return state() == State::Ready && !now.empty() && now != epoch;
             },
             std::chrono::seconds(60)),
         [&] { return "Reconnect starts a new server and connects to it, saying '" + said() + "'"; });
}

void TestAStoppedServerStaysStoppedForTheNotesLinkToo() {
  FakeSshHost host;
  TemporaryDirectory data;
  const ScopedEnvVar data_home("XDG_DATA_HOME", data.path().string());
  WriteFile(data.path() / "microide" / "notes" / "plan.md", "plan\n");
  (void)host.MakeNotesHub();
  const std::filesystem::path host_root = host.home / "src" / "stopped-notes";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-stopped-notes-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  using State = project::remote::RemoteHostSession::State;
  const auto state = [&] {
    const auto snapshot = hosts.SnapshotOf(mirror);
    return snapshot.has_value() ? snapshot->state : State::Connecting;
  };
  Expect(PumpUntil(shell, [&] { return state() == State::Ready; }), "the project is connected");
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "notes.sync_host", target),
         "notes sync to the same host");
  workspace::NotesSyncService& notes_sync = WorkspaceShellTestAccess::NotesSync(shell);
  using LinkState = workspace::NotesSyncService::Link::State;
  const auto notes_state = [&] {
    const std::optional<workspace::NotesSyncService::Line> line = notes_sync.StatusLine();
    return line.has_value() ? line->state : LinkState::Stopped;
  };
  const auto notes_text = [&] {
    const std::optional<workspace::NotesSyncService::Line> line = notes_sync.StatusLine();
    return line.has_value() ? line->text : std::string();
  };
  Expect(PumpUntil(shell, [&] { return notes_state() == LinkState::Synced; }, std::chrono::seconds(60)),
         [&] { return "the notes link syncs: '" + notes_text() + "'"; });

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-stop-server " + target), "Stop Host Server");
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell, 0);
  Expect(PumpUntil(shell, [&] { return ServerEpoch(host, host_root).empty() && state() == State::Disconnected; },
                   std::chrono::seconds(30)),
         "the server stops and the project is disconnected");
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (std::chrono::steady_clock::now() < until) {
    Pump(shell);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  Expect(ServerEpoch(host, host_root).empty(), "the notes link does not start the stopped server again by itself");
  Expect(notes_state() == LinkState::Offline,
         [&] { return "the notes link is offline, not reconnecting: '" + notes_text() + "'"; });

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "Reconnect");
  Expect(PumpUntil(
             shell, [&] { return state() == State::Ready && notes_state() == LinkState::Synced; },
             std::chrono::seconds(60)),
         [&] { return "Reconnect brings back the project and the notes link: '" + notes_text() + "'"; });
}

void TestStoppingAHostServerThatRunsNothingDoesNotAsk() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "idle";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-idle-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  terminal::TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
         "its terminal starts on the host");
  const std::string terminal_id = "terminal:" + std::to_string(session.host_identity().handle);
  const auto shown = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-status");
  Expect(shown.ok && WorkspaceShellTestAccess::SidebarViewId(shell) == "host", "the Host view is shown");
  Expect(PumpUntil(shell, [&] { return RowWithId(shell, terminal_id) != nullptr; }), "listing the terminal");
  Expect(SelectRow(shell, terminal_id), "the terminal row");
  PressKey(shell, SDLK_DELETE);
  WorkspaceShellTestAccess::ConfirmPromptSurface(shell);
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  Expect(PumpUntil(shell,
                   [&] {
                     const std::optional<workspace::ServerEnds> ends = hosts.LiveServerEnds(target);
                     return ends.has_value() && ends->nothing();
                   }),
         [&] { return "nothing runs on the host any more:" + Rows(shell); });
  const auto server_epoch = [&] { return ServerEpoch(host, host_root); };
  const std::string before = server_epoch();
  Expect(!before.empty(), "the server answers before the stop");
  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteStopServer), "Remote > Stop Host Server");
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "with nothing to end, nothing is asked");
  Expect(PumpUntil(shell, [&] { return server_epoch() != before; }, std::chrono::seconds(60)),
         "the server stops at once");
}

void TestTheStopPromptSaysWhatEnds() {
  using workspace::ServerEnds;
  using workspace::ServerStopRequest;
  const ServerStopRequest stop{.host = "dev@box"};
  const ServerStopRequest restart{.host = "dev@box", .restart = true, .waiting_release = "3.2.0"};
  Expect(workspace::ServerStopTitle(stop) == "Stop the microide server on dev@box?", "the stop's title");
  Expect(workspace::ServerStopTitle(restart) == "Restart the microide server on dev@box to switch to 3.2.0?",
         "the restart's title names the release it switches to");
  Expect(workspace::ServerStopBody(stop, ServerEnds{.terminals = 5, .processes = 2}) ==
             "This ends its 5 terminals and 2 processes.",
         "both counts");
  Expect(workspace::ServerStopBody(stop, ServerEnds{.terminals = 1, .processes = 1}) ==
             "This ends its 1 terminal and 1 process.",
         "singular forms");
  Expect(workspace::ServerStopBody(stop, ServerEnds{.terminals = 3}) == "This ends its 3 terminals.",
         "only the kind that runs");
  Expect(workspace::ServerStopBody(stop, ServerEnds{.processes = 2}) == "This ends its 2 processes.",
         "only processes");
  Expect(workspace::ServerStopBody(stop, ServerEnds{}) == "Nothing is running on dev@box.", "nothing runs");
  Expect(workspace::ServerStopBody(restart, std::nullopt) ==
             "This ends every terminal and process running on dev@box. microide then reconnects and starts 3.2.0.",
         "counts unknown, then what the restart does");
  Expect(workspace::ServerStopActionLabel(false) == "Stop Server" && workspace::ServerStopActionLabel(true) ==
                                                                         "Restart Server",
         "the primary action says which");
}

void TestTheServerRowSaysARestartIsWaiting() {
  const std::set<std::string, std::less<>> collapsed;
  const auto server_row = [&](std::string waiting) {
    const std::vector<Item> rows = workspace::BuildHostActivityRows(workspace::HostActivityInput{
        .host = "box",
        .connection_state = "connected",
        .server_release = "3.1.4",
        .waiting_release = std::move(waiting),
        .collapsed = &collapsed,
    });
    const auto it = std::find_if(rows.begin(), rows.end(), [](const Item& row) { return row.id == "server"; });
    return it != rows.end() ? it->label : std::string();
  };
  Expect(server_row("3.2.0") == "Server 3.1.4 \xc2\xb7 restart for 3.2.0",
         "the row names the running release and what a restart brings: " + server_row("3.2.0"));
  Expect(server_row("") == "Server 3.1.4", "with nothing waiting, it reads as before: " + server_row(""));
}

void TestHostRowsFromAnOlderServer() {
  const std::optional<util::JsonValue> json = util::ParseJson(R"({
    "release": "2.10.0", "daemon_epoch": "e",
    "workspaces": [{"root": "/srv/p", "clients": 1, "terminals": 1, "processes": 0}],
    "terminals": [{"handle": 4, "root": "/srv/p", "cwd": "/srv/p/src", "clients": 0, "exited": false}],
    "processes": 2
  })");
  Expect(json.has_value(), "fixture parses");
  const remote::ServerStatus status = remote::ServerStatusFromJson(*json);
  const std::set<std::string, std::less<>> collapsed;
  const std::vector<Item> rows = workspace::BuildHostActivityRows(workspace::HostActivityInput{
      .host = "box",
      .connection_state = "connected",
      .server_release = "2.10.0",
      .status = &status,
      .own_roots = {"/srv/p"},
      .collapsed = &collapsed,
  });
  const auto find = [&](std::string_view id) -> const Item* {
    for (const Item& row : rows) {
      if (row.id == id) {
        return &row;
      }
    }
    return nullptr;
  };
  Expect(find("group:host") != nullptr && find("group:host")->label == "box" &&
             find("group:host")->detail == "connected" && find("group:host")->depth == 0,
         "the host's own row says how it is connected");
  Expect(find("server") != nullptr && find("server")->label == "Server 2.10.0" && find("server")->detail.empty() &&
             find("cpu") == nullptr && find("memory") == nullptr,
         "the server row, and no figure it did not report");
  Expect(find("terminal:4") != nullptr && find("terminal:4")->label == "#4 src \xc2\xb7 no tab" &&
             find("terminal:4")->detail.empty(),
         "the terminal row, with no figures: " + (find("terminal:4") ? find("terminal:4")->label : ""));
  Expect(find("group:processes") != nullptr && find("group:processes")->detail == "not reported" &&
             find("group:processes")->label == "Processes",
         "processes not reported, rather than none");
  Expect(find("workspace:/srv/p") != nullptr && find("workspace:/srv/p")->label == "p \xc2\xb7 /srv" &&
             !find("workspace:/srv/p")->dimmed,
         "a workspace is named by its folder, then where that is");
  Expect(workspace::ParseHostRowId("terminal:4")->kind == workspace::HostRowId::Kind::Terminal &&
             !workspace::ParseHostRowId("terminal:-1").has_value() && !workspace::ParseHostRowId("bogus").has_value(),
         "row ids parse, and a hostile one does not");
  const std::vector<Item> before_any = workspace::BuildHostActivityRows(
      workspace::HostActivityInput{.host = "box", .connection_state = "reconnecting"});
  Expect(before_any.size() == 2 && before_any[0].detail == "reconnecting" && before_any[1].id == "server",
         "before any status: the host's row and its server's");
}

void TestHostRowsCarryFiguresInColumns() {
  const std::optional<util::JsonValue> json = util::ParseJson(R"({
    "release": "3.0.1", "pid": 77,
    "server": {"uptime_ms": 7200000, "rss_bytes": 12582912, "cpu_permille": 1},
    "host": {"cpus": 16, "cpu_permille": 634, "memory_total": 68719476736, "memory_available": 4294967296},
    "workspaces": [
      {"root": "/srv/p", "clients": 1, "files": 5125, "watch": "native",
       "disk_free": 322122547200, "disk_total": 1003948441600, "disk_mount": "/"},
      {"root": "/data/big", "clients": 0, "files": 1, "watch": "polling",
       "disk_free": 1073741824, "disk_total": 21474836480, "disk_mount": "/data"}
    ],
    "terminals": [
      {"handle": 2, "root": "/srv/p", "cwd": "/srv/p", "command": "yes", "clients": 1, "pid": 10,
       "rss_bytes": 12582912, "cpu_permille": 755},
      {"handle": 3, "root": "/srv/p", "cwd": "/srv/p", "clients": 0, "pid": 11, "rss_bytes": 4194304, "cpu_permille": 0},
      {"handle": 5, "root": "/srv/p", "cwd": "/srv/p", "clients": 2, "exited": true}
    ],
    "processes": [
      {"handle": 9, "root": "/srv/p", "argv": ["/usr/bin/clangd"], "pid": 20, "kept": true, "detached_ms": 720000,
       "rss_bytes": 188743680, "cpu_permille": 0},
      {"handle": 10, "root": "/srv/p", "argv": ["make", "-j16"], "pid": 21, "rss_bytes": 1073741824,
       "cpu_permille": 15990}
    ]
  })");
  Expect(json.has_value(), "fixture parses");
  const remote::ServerStatus status = remote::ServerStatusFromJson(*json);
  std::set<std::string, std::less<>> collapsed;
  workspace::HostActivityInput input{.host = "box",
                                     .connection_state = "connected",
                                     .status = &status,
                                     .own_roots = {"/srv/p"},
                                     .collapsed = &collapsed};
  std::vector<Item> rows = workspace::BuildHostActivityRows(input);
  const auto find = [&](std::string_view id) -> const Item* {
    for (const Item& row : rows) {
      if (row.id == id) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto text = [&] {
    std::string all;
    for (const Item& row : rows) {
      all += "\n  " + std::string(static_cast<std::size_t>(row.depth) * 2, ' ') + row.id + " | " + row.label + " | " +
             row.detail + (row.meter.has_value() ? " | " + std::to_string(row.meter->permille) : std::string());
    }
    return all;
  };
  const auto is = [&](std::string_view id, std::string_view label, std::string_view detail) {
    const Item* row = find(id);
    return row != nullptr && row->label == label && row->detail == detail && row->detail_trailing;
  };
  using Level = Item::Meter::Level;
  Expect(is("cpu", "CPU       ", "63% \xc2\xb7 16 cores") &&
             find("cpu")->meter == Item::Meter{.permille = 634, .level = Level::High},
         "the host's CPU share over all its cores, high past three fifths:" + text());
  Expect(is("memory", "Memory    ", "60.0 / 64.0 GB") &&
             find("memory")->meter == Item::Meter{.permille = 937, .level = Level::Critical},
         "its memory used of its total, critical under a tenth available:" + text());
  Expect(is("disk:/", "Disk /    ", "  635 / 935 GB") && find("disk:/")->meter == Item::Meter{.permille = 679},
         "the first workspace's filesystem, named by its mount point beside another:" + text());
  Expect(is("disk:/data", "Disk /data", "19.0 / 20.0 GB") &&
             find("disk:/data")->meter == Item::Meter{.permille = 950, .level = Level::Critical},
         "the second, low on space:" + text());
  Expect(is("server", "Server 3.0.1 \xc2\xb7 up 2 h", " 0.1%   12 MB") && find("server")->depth == 1,
         "the server under its host:" + text());
  Expect(is("group:workspaces", "Workspaces 2", "") && is("workspace:/srv/p", "p \xc2\xb7 /srv", "5125 files") &&
             is("workspace:/data/big", "big \xc2\xb7 no client \xc2\xb7 polling \xc2\xb7 /data", "1 file") &&
             find("workspace:/data/big")->dimmed,
         "workspaces by folder; one no window of this app holds is dimmed and says what is unusual:" + text());
  Expect(is("group:terminals", "Terminals 3", "75.5%   16 MB") && is("terminal:2", "#2 yes", "75.5%   12 MB") &&
             is("terminal:3", "#3 p \xc2\xb7 no tab", " 0.0%    4 MB") &&
             is("terminal:5", "#5 p \xc2\xb7 exited", "") && find("terminal:5")->dimmed && !find("terminal:2")->dimmed,
         "terminals with their figures in columns under the group's totals:" + text());
  Expect(is("group:processes", "Processes 2", "1599%  1.2 GB") &&
             is("process:9", "clangd \xc2\xb7 kept 12 min", " 0.0%  180 MB") &&
             is("process:10", "make -j16", "1599%  1.0 GB"),
         "processes likewise, a running one with no state to say:" + text());

  collapsed.insert("group:host");
  rows = workspace::BuildHostActivityRows(input);
  Expect(find("group:host") != nullptr && find("group:host")->collapsed && find("cpu") == nullptr &&
             find("server") == nullptr && find("terminal:2") != nullptr,
         "collapsing the host hides its own rows; the groups beside it stay:" + text());
  collapsed.clear();
  collapsed.insert("@box");
  input.beside_other_hosts = true;
  rows = workspace::BuildHostActivityRows(input);
  Expect(rows.size() == 1 && rows.front().id == "@box" && rows.front().collapsed,
         "beside other hosts a collapsed host is one row:" + text());
  collapsed.clear();
  rows = workspace::BuildHostActivityRows(input);
  Expect(find("@box") != nullptr && find("@box cpu") != nullptr && find("@box cpu")->depth == 1 &&
             find("@box group:terminals") != nullptr && find("@box group:terminals")->depth == 1 &&
             find("@box terminal:2") != nullptr && find("@box terminal:2")->depth == 2 && find("cpu") == nullptr,
         "and an open one holds everything, one level down:" + text());
}

void TestHostViewListsEveryOpenHost() {
  TemporaryDirectory homes;
  const ScopedEnvVar state("XDG_STATE_HOME", (homes.path() / "state").string());
  const ScopedEnvVar config("XDG_CONFIG_HOME", (homes.path() / "config").string());
  FakeSshHost host;
  WriteFile(host.home / "src" / "one" / "a.txt", "a\n");
  WriteFile(host.home / "src" / "two" / "b.txt", "b\n");
  const std::string first = "dev@fake-view-one-" + std::to_string(::getpid());
  const std::string second = "dev@fake-view-two-" + std::to_string(::getpid());
  std::vector<std::string> collapsed;
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
               shell, "remote-open " + first + ":" + (host.home / "src" / "one").string()),
           "a project on the first host");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
               shell, "remote-open " + second + ":" + (host.home / "src" / "two").string()),
           "one on the second");
    const auto shown = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-status " + first);
    Expect(shown.ok, "Show Status runs: " + shown.error);
    const std::string first_group = "@" + first;
    const std::string second_group = "@" + second;
    Expect(PumpUntil(shell,
                     [&] {
                       const Item* a = RowWithId(shell, first_group + " server");
                       const Item* b = RowWithId(shell, second_group + " server");
                       return RowWithId(shell, first_group) != nullptr && RowWithId(shell, second_group) != nullptr &&
                              a != nullptr && b != nullptr && a->detail.find(" MB") != std::string::npos &&
                              b->detail.find(" MB") != std::string::npos;
                     }),
           [&] { return "both hosts, each a group with its own server row:" + Rows(shell); });
    Expect(RowWithId(shell, first_group)->depth == 0 && RowWithId(shell, first_group + " server")->depth == 1 &&
               RowWithId(shell, first_group + " group:workspaces")->depth == 1 &&
               RowWithId(shell, first_group + " workspace:" + (host.home / "src" / "one").string())->depth == 2,
           "one level down under the host" + Rows(shell));
    Expect(RowWithId(shell, "server") == nullptr, "no unprefixed rows beside other hosts");
    auto& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
    const auto stop = hosts.HostRowOpenCommand(second_group + " server");
    Expect(stop.has_value() && stop->command_line.find(second) != std::string::npos &&
               stop->command_line.find(first) == std::string::npos,
           "a row's command names its own host: " + (stop.has_value() ? stop->command_line : std::string()));

    Expect(hosts.ToggleHostGroup(second_group), "the second host's group collapses");
    Expect(RowWithId(shell, second_group + " server") == nullptr && RowWithId(shell, second_group) != nullptr &&
               RowWithId(shell, second_group)->collapsed,
           "its rows go, its group stays:" + Rows(shell));
    collapsed = hosts.CollapsedHostGroups();
    Expect(collapsed == std::vector<std::string>{second_group}, "and it is what the session keeps");
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    WorkspaceShellTestAccess::FlushPendingStateWrites(shell);
  }
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    (void)WorkspaceShellTestAccess::RestoreWorkspaceSession(shell);
    Expect(WorkspaceShellTestAccess::RemoteHosts(shell).CollapsedHostGroups() == collapsed,
           "a restored session collapses the same group");
  }
}


void TestTheHostServiceWakesTheLoopWhenEverItWasMade() {
  EnsureDummySdlVideoInitialized();
  workspace::WorkspaceShell shell;
  workspace::RemoteHostService& hosts = workspace::WorkspaceShell::TestAccess::RemoteHosts(shell);
  Expect(hosts.wake_channel() == 0, "a service made before the wake events are registered has no channel yet");
  workspace::WorkspaceShell::TestAccess::RegisterLifecycleWakeEvents(shell);
  Expect(hosts.wake_channel() != 0,
         "registering the wake events gives the host service the channel its replies wake the loop on");
}
}

void RegisterRemoteHostViewTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteHostView/StoppingTheHostServerAsksWithWhatItEnds", TestStoppingTheHostServerAsksWithWhatItEnds);
  AddTest(tests, "RemoteHostView/AStoppedServerStaysStoppedUntilReconnect", TestAStoppedServerStaysStoppedUntilReconnect);
  AddTest(tests, "RemoteHostView/AStoppedServerStaysStoppedForTheNotesLinkToo",
          TestAStoppedServerStaysStoppedForTheNotesLinkToo);
  AddTest(tests, "RemoteHostView/StoppingAHostServerThatRunsNothingDoesNotAsk",
          TestStoppingAHostServerThatRunsNothingDoesNotAsk);
  AddTest(tests, "RemoteHostView/TheServerRowSaysARestartIsWaiting", TestTheServerRowSaysARestartIsWaiting);
  AddTest(tests, "RemoteHostView/TheStopPromptSaysWhatEnds", TestTheStopPromptSaysWhatEnds);
  AddTest(tests, "RemoteHostView/ShowsAndEndsWhatTheHostRuns", TestHostViewShowsAndEndsWhatTheHostRuns);
  AddTest(tests, "RemoteHostView/TheDockShowsTheHostAndSubscribesOnlyWhileExpanded",
          TestTheDockShowsTheHostAndSubscribesOnlyWhileExpanded);
  AddTest(tests, "RemoteHostView/RowsFromAnOlderServer", TestHostRowsFromAnOlderServer);
  AddTest(tests, "RemoteHostView/RowsCarryFiguresInColumns", TestHostRowsCarryFiguresInColumns);
  AddTest(tests, "RemoteHostView/ListsEveryOpenHost", TestHostViewListsEveryOpenHost);
  AddTest(tests, "RemoteHostView/TheHostServiceWakesTheLoopWhenEverItWasMade",
          TestTheHostServiceWakesTheLoopWhenEverItWasMade);
}

}
