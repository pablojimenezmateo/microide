#include "TestSupport.h"
#include "RemoteServerTestSupport.h"

#include "platform/UnixSocket.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "terminal/TerminalHostChannel.h"
#include "terminal/TerminalSession.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "support/HostTerminalList.h"
#include "support/RemoteHostServiceTestAccess.h"
#include "support/SoftwareCanvas.h"
#include "support/StoppedProcess.h"
#include "support/TerminalScreenText.h"
#include "support/TestPaths.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <csignal>
#include <vector>

#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using workspace::WorkspaceShell;
using WorkspaceShellTestAccess = workspace::WorkspaceShell::TestAccess;
using terminal::TerminalSession;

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
  workspace::RemoteHostServiceTestAccess::WaitForTheHostAtTeardown(WorkspaceShellTestAccess::RemoteHosts(shell));
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "false"),
         "no automatic forwards");
}

constexpr std::chrono::minutes kPastTheSuiteWatchdog{10};

const workspace::NotificationService::Notification* RowContaining(WorkspaceShell& shell,
                                                                   std::string_view text) {
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (row.message.find(text) != std::string::npos) {
      return &row;
    }
  }
  return nullptr;
}

std::shared_ptr<remote::RemoteServerClient> ConnectRawClient(const FakeSshHost& host,
                                                             const std::filesystem::path& root) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(host.server_dir()));
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()},
                                       &error),
         "a second client connects: " + error);
  return client;
}

std::shared_ptr<remote::RemoteTerminalChannel> OpenRawHostTerminal(
    const std::shared_ptr<remote::RemoteServerClient>& client, const std::filesystem::path& root,
    TerminalSession& session) {
  auto channel = remote::RemoteTerminalChannel::Open(
      client, terminal::HostTerminalSource::OpenRequest{.root = root, .working_directory = root, .shell = {"sh"}}, session,
      [](const std::filesystem::path& path) { return path; });
  Expect(channel != nullptr && WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)),
         "a raw host terminal opens");
  return channel;
}

struct ScopedAppHomes {
  TemporaryDirectory dir;
  ScopedEnvVar state{"XDG_STATE_HOME", (dir.path() / "state").string()};
  ScopedEnvVar config{"XDG_CONFIG_HOME", (dir.path() / "config").string()};
};

std::string Target(std::string_view name) { return "dev@" + std::string(name) + "-" + std::to_string(::getpid()); }

struct Machine {
  TemporaryDirectory dir;
};

struct OnMachine {
  explicit OnMachine(const Machine& machine)
      : state("XDG_STATE_HOME", (machine.dir.path() / "state").string()),
        config("XDG_CONFIG_HOME", (machine.dir.path() / "config").string()) {}
  ScopedEnvVar state;
  ScopedEnvVar config;
};

std::vector<std::uint64_t> RootHandles(const FakeSshHost& host, const std::filesystem::path& root) {
  std::vector<std::uint64_t> handles;
  for (const remote::ServerTerminal& row : HostTerminals(host)) {
    if (row.root == root.string()) {
      handles.push_back(row.handle);
    }
  }
  std::ranges::sort(handles);
  return handles;
}

std::vector<std::uint64_t> TabHandles(WorkspaceShell& shell) {
  std::vector<std::uint64_t> handles;
  for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
    handles.push_back(WorkspaceShellTestAccess::TerminalTabSession(shell, i).host_identity().handle);
  }
  std::ranges::sort(handles);
  return handles;
}

std::string Handles(const std::vector<std::uint64_t>& handles) {
  std::string text;
  for (const std::uint64_t handle : handles) {
    text += (text.empty() ? "" : ",") + std::to_string(handle);
  }
  return "[" + text + "]";
}

std::vector<std::uint64_t> RecordHostTerminals(const Machine& machine, const FakeSshHost& host,
                                               const std::string& open, std::size_t tabs) {
  OnMachine on(machine);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the remote project opens");
  for (std::size_t i = 1; i < tabs; ++i) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "another terminal tab");
  }
  Expect(PumpUntil(shell,
                   [&] {
                     for (std::size_t i = 0; i < tabs; ++i) {
                       const TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, i);
                       if (!session.running() || session.host_identity().handle == 0) {
                         return false;
                       }
                     }
                     return true;
                   }),
         "every terminal starts on the host");
  std::vector<std::uint64_t> handles = TabHandles(shell);
  shell.Shutdown();
  return handles;
}

void CloseOnHost(const std::shared_ptr<remote::RemoteServerClient>& client, std::uint64_t handle) {
  TerminalSession session;
  auto channel = remote::RemoteTerminalChannel::Attach(client, handle, session,
                                                       [](const std::filesystem::path& path) { return path; });
  Expect(channel != nullptr, "another machine attaches to the terminal");
  Expect(WaitUntil([&] { return session.running(); }, std::chrono::seconds(10)), "and sees it");
  channel->Leave(terminal::HostLeave::EndIfLast);
}

std::vector<std::uint64_t> OpenOnHost(const std::shared_ptr<remote::RemoteServerClient>& client,
                                      const std::filesystem::path& root, std::size_t count) {
  std::vector<std::uint64_t> handles;
  for (std::size_t i = 0; i < count; ++i) {
    TerminalSession session;
    auto channel = OpenRawHostTerminal(client, root, session);
    handles.push_back(channel->handle());
    channel->Leave(terminal::HostLeave::Detach);
  }
  std::ranges::sort(handles);
  return handles;
}

void StopHostServer(const FakeSshHost& host) {
  Expect(platform::RunSubprocess({ServerBinary(), "stop", "--socket-dir", host.server_dir().string()},
                                 platform::SubprocessOptions{.timeout_ms = 10000})
             .success(),
         "the host server stops");
}


void TestARemoteProjectOpensWithItsTerminal() {
  ScopedAppHomes homes;
  FakeSshHost host;
  host.HoldMaster();
  const std::filesystem::path host_root = host.home / "src" / "opens";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = Target("fake-opens");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1, "with its terminal tab, at once");
  TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(first.host_pending() && !first.running(), "waiting for the connection");
  Expect(PumpUntil(shell, [&] { return ScreenText(first).find("connecting to " + target) != std::string::npos; },
                   std::chrono::seconds(10)),
         [&] { return "and saying so:\n" + ScreenText(first); });
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "+ while connecting");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 2, "a second tab, at once");
  TerminalSession& second = WorkspaceShellTestAccess::TerminalTabSession(shell, 1);
  Expect(second.host_pending(), "pending too");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term-relaunch"),
         "a pending tab is not an exited one: nothing to relaunch");
  second.SendBytes("echo TYPED-WHILE-PENDING\n");

  host.LetMasterConnect();
  Expect(PumpUntil(shell, [&] { return first.running() && second.running(); }),
         [&] { return "both start once the link is Ready:\n" + ScreenText(first); });
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 2, "no tab added or removed");
  for (TerminalSession* session : {&first, &second}) {
    Expect(session->is_host_terminal(), "a host terminal");
    session->SendBytes("echo ON-HOST-$((40+2))\n");
    Expect(PumpUntil(shell, [&] { return ScreenText(*session).find("ON-HOST-42") != std::string::npos; },
                     std::chrono::seconds(15)),
           [&] { return "its shell runs on the host:\n" + ScreenText(*session); });
  }
  Expect(ScreenText(second).find("TYPED-WHILE-PENDING") == std::string::npos,
         "what was typed while pending never reached a shell");

  const std::uint64_t ended_handle = second.host_handle();
  second.SendBytes("exit\n");
  Expect(PumpUntil(shell, [&] { return second.host_status().shell_exited; }),
         [&] { return "the second tab's shell ends on the host:\n" + ScreenText(second); });
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(shell, 1), "its tab is active");
  WorkspaceShellTestAccess::SetFocusPanel(shell);
  SDL_Event enter{};
  enter.type = SDL_EVENT_KEY_DOWN;
  enter.key.key = SDLK_RETURN;
  (void)shell.HandleEvent(enter);
  Expect(PumpUntil(shell, [&] { return second.running() && second.host_handle() != ended_handle; }),
         [&] { return "Enter on a host tab whose shell ended starts a new one there:\n" + ScreenText(second); });
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 2, "in the same tab");
}

void TestAHostTerminalStartsAtItsPanesSize() {
  ScopedAppHomes homes;
  FakeSshHost host;
  host.HoldMaster();
  const std::filesystem::path host_root = host.home / "src" / "sized";
  WriteFile(host_root / "a.txt", "a\n");
  const std::filesystem::path local_root = host.home.parent_path() / "local-sized";
  WriteFile(local_root / "b.txt", "b\n");
  SoftwareCanvas canvas(1280, 720);
  WorkspaceShell shell;
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, local_root, false, false), "a local project opens first");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term") &&
             WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term-close"),
         "and shows its first terminal, the one at the index the remote project's terminal takes");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  const std::string target = Target("fake-sized");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(first.host_pending(), "its terminal waits for the connection");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  const std::size_t rows = first.rows();
  const std::size_t columns = first.columns();
  Expect(rows != 24 || columns != 80,
         "the remote project's waiting terminal is sized to its pane, though the local project's terminal took the "
         "same panel, tab index and pane count: " + std::to_string(rows) + "x" + std::to_string(columns));

  host.LetMasterConnect();
  Expect(PumpUntil(shell, [&] { return first.running(); }), [&] { return "the link comes up:\n" + ScreenText(first); });
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  first.SendBytes("stty size\n");
  const std::string wanted = std::to_string(rows) + " " + std::to_string(columns);
  Expect(PumpUntil(shell, [&] { return ScreenText(first).find(wanted) != std::string::npos; },
                   std::chrono::seconds(15)),
         [&] { return "the host's terminal is the pane's " + wanted + ", with no resize in between:\n" + ScreenText(first); });
}

void TestHostTerminalsSurviveQuitAndReattach() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path first_root = host.home / "src" / "keep";
  const std::filesystem::path second_root = host.home / "src" / "other";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  const std::string target = Target("fake-keep");
  const std::string open_first = "remote-open " + target + ":" + first_root.string();
  const std::string open_second = "remote-open " + target + ":" + second_root.string();

  std::uint64_t kept = 0;
  std::uint64_t inactive = 0;
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_second), "a second remote project");
    TerminalSession& other = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return other.running(); }), "its terminal starts");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_first), "the first project, now active");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return session.running(); }), "its terminal starts");
    session.SendBytes("echo BEFORE-$((6*7)); sleep 2; echo AFTER-$((7*7))\n");
    Expect(PumpUntil(shell, [&] { return ScreenText(session).find("BEFORE-42") != std::string::npos; }),
           [&] { return "the shell answers:\n" + ScreenText(session); });
    kept = session.host_identity().handle;
    inactive = other.host_identity().handle;
    Expect(kept != 0 && inactive != 0 && kept != inactive, "two host terminals");
    shell.Shutdown();
  }
  Expect(WaitUntil(
             [&] {
               const auto rows = HostTerminals(host);
               const auto* a = Listed(rows, kept);
               const auto* b = Listed(rows, inactive);
               return a != nullptr && a->clients == 0 && b != nullptr && b->clients == 0;
             },
             std::chrono::seconds(10)),
         "both shells -- the active project's and the inactive one's -- still run on the host, "
         "attached to nobody");

  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_first), "reopen the first project");
    Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1, "its tab is there at once");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(session.host_identity().handle == kept, "naming the recorded host terminal");
    Expect(PumpUntil(shell, [&] { return ScreenText(session).find("AFTER-49") != std::string::npos; }),
           [&] { return "the same shell: what it printed after the quit is on screen:\n" + ScreenText(session); });
    const std::string text = ScreenText(session);
    Expect(text.find("BEFORE-42") != std::string::npos, "and what it printed before");
    Expect(text.find("\xe2\x8b\xaf reattached \xe2\x8b\xaf") != std::string::npos, "under a reattached rule");
    Expect(PumpUntil(shell, [&] { return RowContaining(shell, "Reattached to " + target) != nullptr; },
                     std::chrono::seconds(10)),
           "one row says so");
    WorkspaceShellTestAccess::CloseProject(shell, WorkspaceShellTestAccess::ActiveProjectIndex(shell));
    Expect(WaitUntil(
               [&] {
                 const auto rows = HostTerminals(host);
                 const auto* row = Listed(rows, kept);
                 return row != nullptr && row->clients == 0;
               },
               std::chrono::seconds(10)),
           "close-project leaves the shell running, attached to nobody");
  }

  Expect(platform::RunSubprocess({ServerBinary(), "stop", "--socket-dir", host.server_dir().string()},
                                 platform::SubprocessOptions{.timeout_ms = 10000})
             .success(),
         "the host server stops");
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_first), "reopen once more");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return session.running(); }), "a shell starts");
    Expect(session.host_reattach() == terminal::HostReattach::ServerRestarted, "a fresh one");
    Expect(PumpUntil(shell,
                     [&] {
                       return RowContaining(shell, "1 started fresh (the host server restarted)") != nullptr;
                     },
                     std::chrono::seconds(10)),
           "the host's row says one started fresh because the server restarted");
    session.SendBytes("echo FRESH-$((3*3))\n");
    Expect(PumpUntil(shell, [&] { return ScreenText(session).find("FRESH-9") != std::string::npos; }),
           "and it runs");
  }
}

void TestABackgroundStartedHostTerminalIsRecordedAtQuit() {
  ScopedAppHomes homes;
  FakeSshHost host;
  host.HoldMaster();
  const std::filesystem::path first_root = host.home / "src" / "front";
  const std::filesystem::path second_root = host.home / "src" / "back";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  const std::string target = Target("fake-back");
  const std::string open_first = "remote-open " + target + ":" + first_root.string();
  const std::string open_second = "remote-open " + target + ":" + second_root.string();

  std::uint64_t background = 0;
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_second), "the background project");
    Expect(WorkspaceShellTestAccess::TerminalTabSession(shell, 0).host_pending(),
           "its terminal is pending: the link is still connecting");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_first),
           "switched away from while connecting: its session is written now, pending pane and all");
    host.LetMasterConnect();
    TerminalSession& front = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return front.running() && front.host_identity().handle != 0; }),
           "the front project's terminal starts");
    const std::uint64_t front_handle = front.host_identity().handle;
    std::string last_rows = " never answered";
    int unanswered = 0;
    Expect(PumpUntil(shell,
                     [&] {
                       const std::optional<std::vector<remote::ServerTerminal>> rows = HostTerminalsIfAnswered(host);
                       if (!rows.has_value()) {
                         ++unanswered;
                         return false;
                       }
                       last_rows.clear();
                       for (const remote::ServerTerminal& row : *rows) {
                         last_rows += " #" + std::to_string(row.handle) + "(clients=" +
                                      std::to_string(row.clients) + ")";
                         if (row.handle != front_handle && row.clients == 1) {
                           background = row.handle;
                         }
                       }
                       const auto& tabs = WorkspaceShellTestAccess::ProjectState(shell, 0).terminal_tabs;
                       return background != 0 && !tabs.empty() && !tabs.front()->panes.empty() &&
                              tabs.front()->panes.front()->session.host_identity().handle == background;
                     }),
           [&] {
             return "the background project's terminal started too, with nobody looking at it; "
                    "front #" + std::to_string(front_handle) + ", the host listed:" +
                    (last_rows.empty() ? std::string(" nothing") : last_rows) + " (" +
                    std::to_string(unanswered) + " polls unanswered); panes:" +
                    WorkspaceShellTestAccess::TerminalPanesSummary(shell);
           });
    shell.Shutdown();
  }
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_second), "reopen the background project");
    Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1, "one tab");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(session.host_identity().handle == background,
           "naming the shell that started in the background, not a fresh one");
    Expect(PumpUntil(shell, [&] { return session.host_reattach() == terminal::HostReattach::Reattached; }),
           "and reattached to it");
  }
}

void TestAHostTerminalOpeningAtQuitIsRecorded() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "quitopen";
  WriteFile(root / "a.txt", "a\n");
  const std::string open = "remote-open " + Target("fake-quitopen") + ":" + root.string();
  std::uint64_t opened_at_quit = 0;
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the remote project opens");
    TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return first.running() && first.host_identity().handle != 0; }),
           "its terminal starts");
    const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(host.server_dir()));
    auto client = remote::RemoteServerClient::Create();
    std::string error;
    Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test"}, &error), error);
    const std::optional<remote::ServerStatus> status = client->Status(&error);
    const pid_t server = static_cast<pid_t>(status.has_value() ? status->pid.value_or(0) : 0);
    Expect(server > 0, "the host server's pid is known: " + error);
    const StoppedProcess stopped(server);
    std::thread resume([&stopped] {
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      stopped.Continue();
    });
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "a second terminal");
    TerminalSession& opening = WorkspaceShellTestAccess::TerminalTabSession(shell, 1);
    Expect(opening.running() && opening.host_identity().empty(), "its open is on the wire, unanswered");
    shell.Shutdown();
    resume.join();
    opened_at_quit = opening.host_identity().handle;
    Expect(opened_at_quit != 0, "the quit waited for its answer");
  }
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project reopens");
    Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 2, "with both tabs");
    TerminalSession& second = WorkspaceShellTestAccess::TerminalTabSession(shell, 1);
    Expect(PumpUntil(shell, [&] { return second.host_reattach() == terminal::HostReattach::Reattached; }),
           [&] { return "the one opened at quit reattaches by its identity:" +
                        WorkspaceShellTestAccess::TerminalPanesSummary(shell); });
    Expect(second.host_identity().handle == opened_at_quit, "to the same shell");
    Expect(HostTerminals(host).size() == 2, "and no fresh shell was started beside it");
  }
}

void TestAFileDroppedOnAHostTerminalIsSentAndItsHostPathTyped() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "dropped";
  WriteFile(root / "a.txt", "a\n");
  TemporaryDirectory elsewhere;
  const std::filesystem::path shot = elsewhere.path() / "Screen shot.png";
  WriteFile(shot, std::string(100 * 1024, 'p'));

  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 720);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + Target("fake-drop") + ":" + root.string()),
         "the remote project opens");
  TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
         "its host terminal starts");
  Pump(shell);
  const SDL_FPoint cell = WorkspaceShellTestAccess::TerminalCellPoint(shell, 2, 4);
  SDL_Event drop{};
  drop.type = SDL_EVENT_DROP_FILE;
  drop.drop.x = cell.x;
  drop.drop.y = cell.y;
  const std::string dropped = shot.string();
  drop.drop.data = dropped.c_str();
  Expect(shell.HandleEvent(drop).handled, "the drop is handled");

  const std::filesystem::path uploads = host.server_dir() / "uploads";
  std::filesystem::path on_host;
  Expect(PumpUntil(shell,
                   [&] {
                     std::error_code error;
                     for (std::filesystem::recursive_directory_iterator it(uploads, error), end; !error && it != end;
                          it.increment(error)) {
                       if (it->path().filename() == "Screen shot.png") {
                         on_host = it->path();
                       }
                     }
                     return !on_host.empty() && ScreenText(session).find(on_host.parent_path().filename().string()) !=
                                                    std::string::npos;
                   },
                   std::chrono::seconds(20)),
         [&] { return "the file reaches the host and its host path is typed:\n" + ScreenText(session); });
  Expect(ReadFile(on_host) == ReadFile(shot), "byte for byte");
  Expect(ScreenText(session).find(elsewhere.path().string()) == std::string::npos, "not the local path");
}

void TestATerminalOpenedWhileTheLinkIsDownStartsAfterACoalescedReconnect() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "relink";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-relink");

  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + root.string()),
         "the remote project opens");
  TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return first.running(); }), "its terminal starts");
  const auto* source = dynamic_cast<const terminal::HostTerminalSource*>(
      &WorkspaceShellTestAccess::ProjectLauncher(shell));
  Expect(source != nullptr && source->Ready(), "a connected host terminal source");

  Expect(platform::RunSubprocess({ServerBinary(), "stop", "--socket-dir", host.server_dir().string()},
                                 platform::SubprocessOptions{.timeout_ms = 10000})
             .success(),
         "the host server stops");
  Expect(WaitUntil([&] { return !source->Ready(); }, std::chrono::seconds(10)), "the link goes down");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "a terminal is asked for");
  const std::size_t index = WorkspaceShellTestAccess::TerminalTabCount(shell) - 1;
  TerminalSession& waiting = WorkspaceShellTestAccess::TerminalTabSession(shell, index);
  Expect(waiting.host_pending(), "it waits for the link");
  Expect(WaitUntil([&] { return source->Ready(); }, std::chrono::seconds(20)),
         "the session reconnects by itself");

  Expect(PumpUntil(shell, [&] { return waiting.running(); }, std::chrono::seconds(15)),
         [&] { return "the waiting terminal starts once the shell sees the link back:\n" + ScreenText(waiting); });
}

void TestHostTerminalLifetimeAndUnclaimedTerminals() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "life";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-life");
  const std::string open = "remote-open " + target + ":" + root.string();

  std::uint64_t closed_by_x = 0;
  std::uint64_t exited = 0;
  std::uint64_t opted_out = 0;
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the remote project opens");
    TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return first.running() && first.host_identity().handle != 0; }),
           "its terminal starts");
    closed_by_x = first.host_identity().handle;
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "a second tab");
    TerminalSession& second = WorkspaceShellTestAccess::TerminalTabSession(shell, 1);
    Expect(PumpUntil(shell, [&] { return second.running() && second.host_identity().handle != 0; }),
           "it starts");
    exited = second.host_identity().handle;
    second.SendBytes("exit\n");
    Expect(PumpUntil(shell, [&] { return !second.running(); }), [&] { return "the second shell is ended (Ctrl+D)"; });
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term-prev"), "back to the first tab");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term-close"), "close it with its X");
    Expect(WaitUntil([&] { return Listed(HostTerminals(host), closed_by_x) == nullptr; }, std::chrono::seconds(10)),
           "closing a running tab ends its shell on the host");
    Expect(Listed(HostTerminals(host), exited) != nullptr, "the exited one is kept until seen");
    shell.Shutdown();
  }
  Expect(WaitUntil([&] { return Listed(HostTerminals(host), exited) == nullptr; }, kPastTheSuiteWatchdog),
         "a shell that exited while watched is closed at quit, not kept as a dead buffer");

  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "reopen");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
           "the exited tab revives as a fresh shell");
    Expect(session.host_reattach() == terminal::HostReattach::None,
           "through a plain open: it was recorded with no host terminal, so nothing asked to reattach it");
    opted_out = session.host_identity().handle;
    Expect(opted_out != exited, "a new one");
    Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "terminal.restore_sessions", "false"),
           "opt out of revival");
    shell.Shutdown();
  }
  Expect(WaitUntil([&] { return Listed(HostTerminals(host), opted_out) == nullptr; }, kPastTheSuiteWatchdog),
         "opted out, quit closes the host terminal: nothing is left behind");

  const auto open_raw = [&](const std::shared_ptr<remote::RemoteServerClient>& client, TerminalSession& session) {
    return OpenRawHostTerminal(client, root, session);
  };
  const auto connect_raw = [&] { return ConnectRawClient(host, root); };
  std::uint64_t orphan = 0;
  std::uint64_t orphan_to_close = 0;
  {
    auto crashed = connect_raw();
    TerminalSession a;
    TerminalSession b;
    auto channel_a = open_raw(crashed, a);
    auto channel_b = open_raw(crashed, b);
    a.SendBytes("echo ORPHAN-$((5*5))\n");
    Expect(WaitUntil([&] { return ScreenText(a).find("ORPHAN-25") != std::string::npos; }, std::chrono::seconds(10)),
           "the orphan's shell answers");
    orphan = channel_a->handle();
    orphan_to_close = channel_b->handle();
    channel_a->Leave(terminal::HostLeave::Detach);
    channel_b->Leave(terminal::HostLeave::Detach);
  }
  auto holder = connect_raw();
  TerminalSession held;
  auto held_channel = open_raw(holder, held);
  const auto offered_handle = [](const std::vector<std::string>& args, std::uint64_t handle) {
    return std::find(args.begin(), args.end(), std::to_string(handle)) != args.end();
  };
  const auto holds = [](WorkspaceShell& shell, std::uint64_t handle) {
    for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
      if (WorkspaceShellTestAccess::TerminalTabSession(shell, i).host_identity().handle == handle) {
        return true;
      }
    }
    return false;
  };

  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "reopen");
    const workspace::NotificationService::Notification* row = nullptr;
    Expect(PumpUntil(shell,
                     [&] {
                       row = RowContaining(shell, "2 terminals left running with no tab, reopened");
                       return row != nullptr;
                     },
                     std::chrono::seconds(15)),
           "the connect's row says the two terminals nobody was attached to are reopened");
    Expect(row->actions.empty() || row->actions[0].label != "Attach", "with nothing left to Attach");
    Expect(holds(shell, orphan) && holds(shell, orphan_to_close), "each in a tab of its own");
    Expect(!holds(shell, held_channel->handle()), "a terminal another client is attached to is not taken");
    std::size_t adopted_tab = 0;
    for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
      if (WorkspaceShellTestAccess::TerminalTabSession(shell, i).host_identity().handle == orphan) {
        adopted_tab = i;
      }
    }
    Expect(adopted_tab != 0, "appended after the project's own tab");
    TerminalSession& adopted = WorkspaceShellTestAccess::TerminalTabSession(shell, adopted_tab);
    Expect(PumpUntil(shell, [&] { return ScreenText(adopted).find("ORPHAN-25") != std::string::npos; }),
           [&] { return "showing its screen:\n" + ScreenText(adopted); });
    Expect(WorkspaceShellTestAccess::RemoteHosts(shell).StatusText().find("with no tab") == std::string::npos,
           "Show Status lists none left: " + WorkspaceShellTestAccess::RemoteHosts(shell).StatusText());
    shell.Shutdown();
  }

  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "terminal.restore_sessions", "false"),
         "opt out of revival before connecting");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "reopen");
  const workspace::NotificationService::Notification* row = nullptr;
  Expect(PumpUntil(shell,
                   [&] {
                     row = RowContaining(shell, "running with no tab");
                     return row != nullptr && row->actions.size() == 2;
                   },
                   std::chrono::seconds(15)),
         "the connect's row offers the terminals nobody is attached to");
  Expect(row->actions[0].label == "Attach" && row->actions[1].label == "Close", "with Attach and Close");
  const std::vector<std::string> offered = row->actions[0].args;
  Expect(offered_handle(offered, orphan) && offered_handle(offered, orphan_to_close),
         "the two recorded by the last window, which this one does not revive");
  Expect(!offered_handle(offered, held_channel->handle()), "a terminal another client is attached to is not offered");
  Expect(WorkspaceShellTestAccess::RemoteHosts(shell).StatusText().find("host terminals with no tab") !=
             std::string::npos,
         "Show Status lists them: " + WorkspaceShellTestAccess::RemoteHosts(shell).StatusText());

  const std::size_t tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "remote-attach-terminals " + target + " " + std::to_string(orphan)),
         "Attach the orphan");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs + 1, "in a new tab");
  TerminalSession& attached = WorkspaceShellTestAccess::TerminalTabSession(shell, tabs);
  Expect(PumpUntil(shell, [&] { return ScreenText(attached).find("ORPHAN-25") != std::string::npos; }),
         [&] { return "showing its screen:\n" + ScreenText(attached); });
  Expect(attached.host_identity().handle == orphan, "the orphan itself");
  std::string close_line = "remote-close-terminals " + target;
  for (const std::string& handle : offered) {
    if (handle != target && handle != std::to_string(orphan)) {
      close_line += " " + handle;
    }
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, close_line), "Close the others");
  Expect(WaitUntil([&] { return Listed(HostTerminals(host), orphan_to_close) == nullptr; }, std::chrono::seconds(10)),
         "Close ends it on the host");
  Expect(RowContaining(shell, "running with no tab") == nullptr, "and with none left the row goes");
  held.Stop();
}

void TestATerminalWhoseCloseNeverArrivedIsReopenedAtTheNextConnect() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "unsent";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-unsent");
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + root.string()),
           "the remote project opens, which starts the host's server");
    Expect(PumpUntil(shell, [&] { return WorkspaceShellTestAccess::TerminalTabSession(shell, 0).running(); }),
           "its terminal starts");
    Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "terminal.restore_sessions", "false"),
           "and is closed at the quit");
    shell.Shutdown();
  }
  std::uint64_t unsent = 0;
  {
    const auto client = ConnectRawClient(host, root);
    TerminalSession session;
    const auto channel = OpenRawHostTerminal(client, root, session);
    unsent = channel->handle();
    client->peer().Stop();
    channel->Leave(terminal::HostLeave::End);
  }
  Expect(WaitUntil(
             [&] {
               const auto rows = HostTerminals(host);
               const remote::ServerTerminal* row = Listed(rows, unsent);
               return row != nullptr && row->clients == 0;
             },
             kPastTheSuiteWatchdog),
         "a terminal whose close the link never carried stays on the host with no client");

  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + root.string()), "reopen");
  Expect(PumpUntil(shell,
                   [&] { return RowContaining(shell, "1 terminal left running with no tab, reopened") != nullptr; },
                   std::chrono::seconds(15)),
         "the next connect says the terminal was left running and is reopened");
  bool in_a_tab = false;
  for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
    in_a_tab = in_a_tab || WorkspaceShellTestAccess::TerminalTabSession(shell, i).host_identity().handle == unsent;
  }
  Expect(in_a_tab, "in a tab, where the user can close it again");
  shell.Shutdown();
}

void TestAHostTerminalOpenedFromTheHostViewGoesToItsOwnProject() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path first_root = host.home / "src" / "first";
  const std::filesystem::path second_root = host.home / "src" / "second";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  const std::string target = Target("fake-own");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + first_root.string()),
         "the first project opens");
  TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return first.running() && first.host_identity().handle != 0; }),
         "its terminal starts");
  const std::uint64_t handle = first.host_identity().handle;
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "and a second tab, so the first is not in front");
  const std::size_t first_project = WorkspaceShellTestAccess::ActiveProjectIndex(shell);
  const std::size_t first_tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + second_root.string()),
         "a second project on the same host, in front");
  Expect(PumpUntil(shell,
                   [&] {
                     if (WorkspaceShellTestAccess::TerminalTabCount(shell) == 0) {
                       return false;
                     }
                     TerminalSession& own = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
                     return own.running() && own.host_identity().handle != 0 && own.host_identity().handle != handle;
                   }),
         "with its own terminal, connected");
  const std::size_t second_project = WorkspaceShellTestAccess::ActiveProjectIndex(shell);
  Expect(second_project != first_project, "it is another project");
  const std::size_t second_tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-attach-terminals " + target + " " +
                                                                 std::to_string(handle)),
         "the Host view's row for the first project's terminal is clicked");
  Expect(WorkspaceShellTestAccess::ActiveProjectIndex(shell) == first_project,
         "the project that has the terminal comes forward");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == first_tabs, "with no tab added to it");
  Expect(WorkspaceShellTestAccess::TerminalTabSession(shell, WorkspaceShellTestAccess::ActiveTerminalTabIndex(shell))
                 .host_identity()
                 .handle == handle,
         "and that terminal's tab is the one shown");
  std::size_t held_by_second = 0;
  for (const auto& tab : WorkspaceShellTestAccess::ProjectState(shell, second_project).terminal_tabs) {
    for (const auto& pane : tab->panes) {
      held_by_second += pane != nullptr && pane->session.host_identity().handle == handle ? 1 : 0;
    }
  }
  Expect(held_by_second == 0 && WorkspaceShellTestAccess::ProjectState(shell, second_project).terminal_tabs.size() ==
                                    second_tabs,
         "the project that was in front gets no copy of it");
  shell.Shutdown();
}

void TestAnUnclaimedTerminalIsAdoptedByItsBackgroundProject() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path front_root = host.home / "src" / "front";
  const std::filesystem::path back_root = host.home / "src" / "back";
  WriteFile(front_root / "a.txt", "a\n");
  WriteFile(back_root / "b.txt", "b\n");
  const std::string target = Target("fake-adopt");
  const std::string open_front = "remote-open " + target + ":" + front_root.string();
  const std::string open_back = "remote-open " + target + ":" + back_root.string();
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_back), "the background project, once");
    TerminalSession& first = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return first.running() && first.host_identity().handle != 0; }),
           "its terminal starts");
    shell.Shutdown();
  }
  std::uint64_t orphan = 0;
  {
    auto crashed = ConnectRawClient(host, {});
    TerminalSession session;
    auto channel = OpenRawHostTerminal(crashed, back_root, session);
    orphan = channel->handle();
    channel->Leave(terminal::HostLeave::Detach);
  }
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_back), "reopen the background project");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open_front), "and switch away from it at once");
  const auto back_holds_orphan = [&] {
    for (const auto& tab : WorkspaceShellTestAccess::ProjectState(shell, 0).terminal_tabs) {
      for (const auto& pane : tab->panes) {
        if (pane != nullptr && pane->session.host_identity().handle == orphan) {
          return true;
        }
      }
    }
    return false;
  };
  Expect(PumpUntil(shell, back_holds_orphan, std::chrono::seconds(15)),
         [&] {
           return "the orphan is adopted into the background project:" +
                  WorkspaceShellTestAccess::TerminalPanesSummary(shell);
         });
  for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
    Expect(WorkspaceShellTestAccess::TerminalTabSession(shell, i).host_identity().handle != orphan,
           "not into the active one");
  }
  shell.Shutdown();
  Expect(Listed(HostTerminals(host), orphan) != nullptr, "quit detaches it, as any recorded terminal");
}

void TestAHostTerminalArmsTheCrashSafetyFlush() {
  ScopedAppHomes homes;
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "flush";
  WriteFile(root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + Target("fake-flush") + ":" +
                                                                 root.string()),
         "the remote project opens");
  TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  bool armed = false;
  Expect(PumpUntil(shell,
                   [&] {
                     armed = armed || WorkspaceShellTestAccess::SessionFlushArmed(shell);
                     return session.host_identity().handle != 0 && armed;
                   }),
         "its handle arms the flush, with no buffer dirty");
  Expect(PumpUntil(shell,
                   [&] {
                     (void)WorkspaceShellTestAccess::HandleScheduledWake(shell);
                     return !WorkspaceShellTestAccess::SessionFlushArmed(shell) &&
                            !WorkspaceShellTestAccess::CurrentProjectState(shell).host_terminals_unrecorded;
                   },
                   std::chrono::seconds(10)),
         "and the flush writes the session that names it");
  shell.Shutdown();
}

}

void TestTerminalsClosedOnAnotherMachineAreNotReopened() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "elsewhere";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-elsewhere");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  const std::vector<std::uint64_t> recorded = RecordHostTerminals(laptop, host, open, 4);
  Expect(WaitUntil([&] { return RootHandles(host, root) == recorded; }, std::chrono::seconds(10)),
         "the laptop's four terminals run on the host, attached to nobody");

  std::vector<std::uint64_t> desktop;
  {
    auto client = ConnectRawClient(host, root);
    for (const std::uint64_t handle : recorded) {
      CloseOnHost(client, handle);
    }
    desktop = OpenOnHost(client, root, 2);
  }
  Expect(WaitUntil([&] { return RootHandles(host, root) == desktop; }, std::chrono::seconds(10)),
         "the desktop closed them and works in two terminals of its own");

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the laptop reopens the project");
  Expect(PumpUntil(shell,
                   [&] {
                     return RowContaining(shell, "4 terminals not reopened (closed since this machine's last session)") != nullptr;
                   },
                   std::chrono::seconds(20)),
         [&] { return "the host's row says the laptop's four were closed since its last session; tabs " +
                      Handles(TabHandles(shell)); });
  Expect(PumpUntil(shell, [&] { return TabHandles(shell) == desktop; }),
         [&] { return "the laptop ends with the desktop's two terminals and no others: " + Handles(TabHandles(shell)); });
  Expect(WorkspaceShellTestAccess::BottomPanelVisible(shell) &&
             WorkspaceShellTestAccess::CurrentProjectState(shell).panel.content == workspace::PanelContentKind::Terminal,
         "and the panel that showed the stale ones still shows them, never hidden in between");
  Expect(RootHandles(host, root) == desktop,
         [&] { return "and no shell was started for the closed ones: " + Handles(RootHandles(host, root)); });
}

void TestARestartedServerWithNewerTerminalsStartsNoStaleShells() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "rebuilt";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-rebuilt");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  Machine desktop;
  (void)RecordHostTerminals(laptop, host, open, 4);
  StopHostServer(host);
  const std::vector<std::uint64_t> rebuilt = RecordHostTerminals(desktop, host, open, 2);
  Expect(WaitUntil([&] { return RootHandles(host, root) == rebuilt; }, std::chrono::seconds(10)),
         "after the restart the desktop rebuilt two terminals");

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the laptop reopens the project");
  Expect(PumpUntil(shell,
                   [&] {
                     return RowContaining(shell, "4 terminals not reopened (the host server restarted and the "
                                                 "project has newer terminals)") != nullptr;
                   },
                   std::chrono::seconds(20)),
         [&] { return "the host's row says why the laptop's four were not reopened; tabs " +
                      Handles(TabHandles(shell)); });
  Expect(PumpUntil(shell, [&] { return TabHandles(shell) == rebuilt; }),
         [&] { return "the laptop ends with the desktop's two: " + Handles(TabHandles(shell)); });
  Expect(WorkspaceShellTestAccess::BottomPanelVisible(shell), "on the panel that was showing");
  Expect(RootHandles(host, root) == rebuilt,
         [&] { return "and started no shell of its own: " + Handles(RootHandles(host, root)); });
}

void TestARestartedServerWithOnlyExitedTerminalsStartsNoStaleShells() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "exited";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-exited");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  Machine desktop;
  (void)RecordHostTerminals(laptop, host, open, 2);
  StopHostServer(host);
  std::uint64_t build = 0;
  {
    OnMachine on(desktop);
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the desktop opens the project");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
           "its terminal starts");
    build = session.host_identity().handle;
    session.SendBytes("sleep 1; echo BUILD-$((6*7)); exit\n");
    shell.Shutdown();
  }
  Expect(WaitUntil(
             [&] {
               const auto rows = HostTerminals(host);
               const auto* row = Listed(rows, build);
               return row != nullptr && row->exited && RootHandles(host, root).size() == 1;
             },
             std::chrono::seconds(15)),
         "the desktop's build finished after it quit: the project's only terminal has exited");

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the laptop reopens the project");
  Expect(PumpUntil(shell,
                   [&] {
                     return RowContaining(shell, "2 terminals not reopened (the host server restarted and the "
                                                 "project has newer terminals)") != nullptr;
                   },
                   std::chrono::seconds(20)),
         [&] { return "an exited terminal is newer too; tabs " + Handles(TabHandles(shell)); });
  Expect(PumpUntil(shell, [&] { return TabHandles(shell) == std::vector<std::uint64_t>{build}; }),
         [&] { return "the laptop shows only the desktop's finished build: " + Handles(TabHandles(shell)); });
  TerminalSession& adopted = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(PumpUntil(shell, [&] { return ScreenText(adopted).find("BUILD-42") != std::string::npos; }),
         [&] { return "with its last output:\n" + ScreenText(adopted); });
  Expect(RootHandles(host, root) == std::vector<std::uint64_t>{build},
         [&] { return "and no fresh shell: " + Handles(RootHandles(host, root)); });
}

void TestABuildThatFinishedWhileClosedReattachesWithItsOutput() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "finished";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-finished");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  std::uint64_t build = 0;
  {
    OnMachine on(laptop);
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project opens");
    TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    Expect(PumpUntil(shell, [&] { return session.running() && session.host_identity().handle != 0; }),
           "its terminal starts");
    build = session.host_identity().handle;
    session.SendBytes("sleep 1; echo DONE-$((5*5)); exit\n");
    Expect(PumpUntil(shell, [&] { return ScreenText(session).find("echo DONE-") != std::string::npos; }),
           "the host has the command");
    shell.Shutdown();
  }
  Expect(WaitUntil(
             [&] {
               const auto rows = HostTerminals(host);
               const auto* row = Listed(rows, build);
               return row != nullptr && row->exited && row->clients == 0;
             },
             std::chrono::seconds(15)),
         "the build finished and its shell exited while microide was closed");

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "reopen");
  Expect(PumpUntil(shell, [&] { return RowContaining(shell, "Reattached to " + target) != nullptr; },
                   std::chrono::seconds(20)),
         "the row says it reattached");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1, "one tab");
  TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  Expect(session.host_identity().handle == build, "the recorded terminal itself");
  Expect(PumpUntil(shell, [&] { return ScreenText(session).find("DONE-25") != std::string::npos; }),
         [&] { return "showing the build's last output:\n" + ScreenText(session); });
  Expect(RootHandles(host, root) == std::vector<std::uint64_t>{build}, "and no fresh shell");
}

void TestASplitKeepsItsLivePaneWhenTheOtherWasClosedElsewhere() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "split";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-split");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  std::uint64_t kept = 0;
  std::uint64_t closed = 0;
  {
    OnMachine on(laptop);
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project opens");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term-split"), "its terminal is split");
    Expect(WorkspaceShellTestAccess::TerminalPaneCount(shell) == 2, "two panes in one tab");
    TerminalSession& left = WorkspaceShellTestAccess::TerminalPaneSession(shell, 0);
    TerminalSession& right = WorkspaceShellTestAccess::TerminalPaneSession(shell, 1);
    Expect(PumpUntil(shell,
                     [&] {
                       return left.running() && right.running() && left.host_identity().handle != 0 &&
                              right.host_identity().handle != 0;
                     }),
           "both panes start on the host");
    kept = left.host_identity().handle;
    closed = right.host_identity().handle;
    shell.Shutdown();
  }
  {
    auto client = ConnectRawClient(host, root);
    CloseOnHost(client, closed);
  }
  Expect(WaitUntil([&] { return RootHandles(host, root) == std::vector<std::uint64_t>{kept}; },
                   std::chrono::seconds(10)),
         "another machine closed the right pane's terminal");

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "reopen");
  Expect(PumpUntil(shell,
                   [&] {
                     return RowContaining(shell, "1 terminal reattached") != nullptr &&
                            RowContaining(shell, "1 terminal not reopened (closed since this machine's last session)") != nullptr;
                   },
                   std::chrono::seconds(20)),
         "the row says one reattached and one was closed since this machine's last session");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == 1 && WorkspaceShellTestAccess::TerminalPaneCount(shell) == 1,
         [&] { return "the tab keeps its live pane only: " + WorkspaceShellTestAccess::TerminalPanesSummary(shell); });
  Expect(WorkspaceShellTestAccess::TerminalPaneSession(shell, 0).host_identity().handle == kept, "the live one");
  Expect(RootHandles(host, root) == std::vector<std::uint64_t>{kept}, "and no fresh shell");
}

void TestARestartedServerWithNoTerminalsStartsEachFresh() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "fresh";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-fresh");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  const std::vector<std::uint64_t> recorded = RecordHostTerminals(laptop, host, open, 4);
  StopHostServer(host);

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the laptop reopens the project");
  Expect(PumpUntil(shell,
                   [&] { return RowContaining(shell, "4 started fresh (the host server restarted)") != nullptr; },
                   std::chrono::seconds(20)),
         [&] { return "the row says all four started fresh; tabs " + Handles(TabHandles(shell)); });
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == recorded.size(), "in their four tabs");
  Expect(PumpUntil(shell, [&] { return RootHandles(host, root).size() == 4 && RootHandles(host, root) == TabHandles(shell); }),
         [&] { return "four fresh shells on the host, one per tab: host " + Handles(RootHandles(host, root)) +
                      ", tabs " + Handles(TabHandles(shell)); });
}

void TestARestartedServerStartsTheProjectsOwnExitedTabFreshToo() {
  FakeSshHost host;
  const std::filesystem::path root = host.home / "src" / "ownexit";
  WriteFile(root / "a.txt", "a\n");
  const std::string target = Target("fake-ownexit");
  const std::string open = "remote-open " + target + ":" + root.string();
  Machine laptop;
  {
    OnMachine on(laptop);
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project opens");
    for (int i = 1; i < 4; ++i) {
      Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "another terminal tab");
    }
    Expect(PumpUntil(shell,
                     [&] {
                       for (std::size_t i = 0; i < 4; ++i) {
                         const TerminalSession& session = WorkspaceShellTestAccess::TerminalTabSession(shell, i);
                         if (!session.running() || session.host_identity().handle == 0) {
                           return false;
                         }
                       }
                       return true;
                     }),
           "four terminals start on the host");
    TerminalSession& ended = WorkspaceShellTestAccess::TerminalTabSession(shell, 3);
    ended.SendBytes("exit\n");
    Expect(PumpUntil(shell, [&] { return ended.host_status().shell_exited; }), "the last one's shell exits");
    shell.Shutdown();
  }
  StopHostServer(host);

  OnMachine on(laptop);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the laptop reopens the project");
  Expect(PumpUntil(shell,
                   [&] { return RowContaining(shell, "3 started fresh (the host server restarted)") != nullptr; },
                   std::chrono::seconds(20)),
         [&] { return "the row counts the three recorded ones as started fresh; tabs " + Handles(TabHandles(shell)); });
  Expect(RowContaining(shell, "not reopened") == nullptr,
         "and none as not reopened: the tab whose shell had exited is no newer terminal of someone else's");
  Expect(PumpUntil(shell,
                   [&] {
                     return WorkspaceShellTestAccess::TerminalTabCount(shell) == 4 && RootHandles(host, root).size() == 4 &&
                            RootHandles(host, root) == TabHandles(shell);
                   }),
         [&] { return "four fresh shells, one per tab: host " + Handles(RootHandles(host, root)) + ", tabs " +
                      Handles(TabHandles(shell)); });
}

void RegisterRemoteTerminalRestoreTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteTerminalRestore/ARemoteProjectOpensWithItsTerminal", TestARemoteProjectOpensWithItsTerminal);
  AddTest(tests, "RemoteTerminalRestore/AHostTerminalStartsAtItsPanesSize", TestAHostTerminalStartsAtItsPanesSize);
  AddTest(tests, "RemoteTerminalRestore/HostTerminalsSurviveQuitAndReattach",
          TestHostTerminalsSurviveQuitAndReattach);
  AddTest(tests, "RemoteTerminalRestore/AHostTerminalOpeningAtQuitIsRecorded", TestAHostTerminalOpeningAtQuitIsRecorded);
  AddTest(tests, "RemoteTerminalRestore/AFileDroppedOnAHostTerminalIsSentAndItsHostPathTyped",
          TestAFileDroppedOnAHostTerminalIsSentAndItsHostPathTyped);
  AddTest(tests, "RemoteTerminalRestore/ABackgroundStartedHostTerminalIsRecordedAtQuit",
          TestABackgroundStartedHostTerminalIsRecordedAtQuit);
  AddTest(tests, "RemoteTerminalRestore/ATerminalOpenedWhileTheLinkIsDownStartsAfterACoalescedReconnect",
          TestATerminalOpenedWhileTheLinkIsDownStartsAfterACoalescedReconnect);
  AddTest(tests, "RemoteTerminalRestore/HostTerminalLifetimeAndUnclaimedTerminals",
          TestHostTerminalLifetimeAndUnclaimedTerminals);
  AddTest(tests, "RemoteTerminalRestore/ATerminalWhoseCloseNeverArrivedIsReopenedAtTheNextConnect",
          TestATerminalWhoseCloseNeverArrivedIsReopenedAtTheNextConnect);
  AddTest(tests, "RemoteTerminalRestore/AHostTerminalArmsTheCrashSafetyFlush", TestAHostTerminalArmsTheCrashSafetyFlush);
  AddTest(tests, "RemoteTerminalRestore/AHostTerminalOpenedFromTheHostViewGoesToItsOwnProject",
          TestAHostTerminalOpenedFromTheHostViewGoesToItsOwnProject);
  AddTest(tests, "RemoteTerminalRestore/AnUnclaimedTerminalIsAdoptedByItsBackgroundProject",
          TestAnUnclaimedTerminalIsAdoptedByItsBackgroundProject);
  AddTest(tests, "RemoteTerminalRestore/TerminalsClosedOnAnotherMachineAreNotReopened",
          TestTerminalsClosedOnAnotherMachineAreNotReopened);
  AddTest(tests, "RemoteTerminalRestore/ARestartedServerWithNewerTerminalsStartsNoStaleShells",
          TestARestartedServerWithNewerTerminalsStartsNoStaleShells);
  AddTest(tests, "RemoteTerminalRestore/ARestartedServerWithOnlyExitedTerminalsStartsNoStaleShells",
          TestARestartedServerWithOnlyExitedTerminalsStartsNoStaleShells);
  AddTest(tests, "RemoteTerminalRestore/ABuildThatFinishedWhileClosedReattachesWithItsOutput",
          TestABuildThatFinishedWhileClosedReattachesWithItsOutput);
  AddTest(tests, "RemoteTerminalRestore/ASplitKeepsItsLivePaneWhenTheOtherWasClosedElsewhere",
          TestASplitKeepsItsLivePaneWhenTheOtherWasClosedElsewhere);
  AddTest(tests, "RemoteTerminalRestore/ARestartedServerWithNoTerminalsStartsEachFresh",
          TestARestartedServerWithNoTerminalsStartsEachFresh);
  AddTest(tests, "RemoteTerminalRestore/ARestartedServerStartsTheProjectsOwnExitedTabFreshToo",
          TestARestartedServerStartsTheProjectsOwnExitedTabFreshToo);
}

}
