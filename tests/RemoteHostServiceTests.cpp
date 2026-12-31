#include "TestSupport.h"
#include "TestSupportSdl.h"
#include "WorkspaceShellEventHelpers.h"
#include "platform/AsyncSubprocess.h"
#include "RemoteServerTestSupport.h"
#include "TerminalSessionTestAccess.h"

#include "terminal/TerminalSession.h"
#include "util/JsonValue.h"
#include "util/Parse.h"
#include "util/DurableFile.h"
#include "util/Sha256.h"
#include "util/TextFileIO.h"
#include "workspace/services/RemoteHostService.h"
#include "workspace/services/TerminalPanelService.h"
#include "compare/BranchReviewStateService.h"
#include "workspace/git/BranchReviewStateBridge.h"
#include "workspace/persistence/RoamingReview.h"
#include "workspace/FileUri.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/services/AssistService.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/persistence/PersistenceService.h"
#include "project/remote/MirrorWriteGate.h"
#include "project/remote/RemoteProject.h"
#include "support/CounterDelta.h"
#include "support/FlowFixture.h"
#include "support/MirrorSession.h"
#include "support/RemoteHostServiceTestAccess.h"
#include "support/RetainedRedraw.h"
#include "support/JoinArgv.h"
#include "support/ScopedOpenFileLimit.h"
#include "support/SoftwareCanvas.h"
#include "support/TerminalScreenText.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <thread>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::workspace {
struct AssistServiceTestAccess {
  static void NavigateToLspLocation(AssistService& assist, const LspClient::Location& location) {
    assist.navigation().NavigateToLspLocation(location, lsp_encoding::PositionEncoding::Utf16);
  }
};
}

namespace microide::tests {
namespace {

using workspace::ActionId;
using workspace::StatusBarSegmentId;
using workspace::WorkspaceShell;
using WorkspaceShellTestAccess = workspace::WorkspaceShell::TestAccess;

void Pump(WorkspaceShell& shell) {
  (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell);
  WorkspaceShellTestAccess::ConsumeTerminalSessionUpdates(shell);
}

bool MirrorIsSynced(WorkspaceShell& shell) {
  const editor::WelcomeRemoteStatus& status = WorkspaceShellTestAccess::ProjectRemoteStatus(shell);
  return status.stages.size() == 3 && status.stages[2].text.starts_with("synced ");
}

void DisconnectAndWait(WorkspaceShell& shell, const std::string& target) {
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect " + target), "disconnects");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote)
                          .find("disconnected") != std::string::npos;
             },
        [&] {
           return "the link goes down: '" +
                  WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote) + "'";
         });
  const auto& segment = WorkspaceShellTestAccess::StatusBarSegment(shell, StatusBarSegmentId::Remote);
  Expect(segment.run_count == 1 && segment.runs[0].glyph == microide::workspace::StatusGlyph::Host &&
             segment.runs[0].text == segment.text && segment.runs[0].tone == segment.tone,
         "the host segment draws the host glyph before its state, in its tone");
}

void PointAtFakeHost(WorkspaceShell& shell, const FakeSshHost& host, bool needs_auth = false) {
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.ssh_command", JoinArgv(host.SshArgv(needs_auth))),
         "the ssh seam is set");
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "false"),
         "no automatic forwards");
}

void RemoveFakeMaster(const std::string& target);

std::string WhatTheShellSaid(WorkspaceShell& shell) {
  std::string said = "feedback '" + WorkspaceShellTestAccess::CommandFeedbackText(shell) + "', notifications:";
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    said += " | " + row.message;
  }
  return said;
}

std::string DescribeFileOf(const microide::editor::TextViewport& editor) {
  if (editor.path().empty()) {
    return editor.is_placeholder() ? "no file: the active view is the welcome text" : "no file: an untitled buffer";
  }
  std::error_code error;
  if (!std::filesystem::is_regular_file(editor.path(), error)) {
    return editor.path().string() + " is missing";
  }
  return editor.path().string() + " holds '" + ReadFile(editor.path()) + "'";
}

void ExpectSavedLocally(WorkspaceShell& shell, std::size_t index, std::string_view what) {
  Expect(WorkspaceShellTestAccess::SaveTab(shell, index), [&] {
    const auto& editor = WorkspaceShellTestAccess::ActiveEditor(shell);
    const auto& group = WorkspaceShellTestAccess::CurrentProjectState(shell).focused_group();
    return std::string(what) + ": " + WhatTheShellSaid(shell) + "; banners " +
           WorkspaceShellTestAccess::DescribeEditorBanners(shell) + "; " + std::to_string(group.open_tabs.size()) +
           " tab(s) open; " + DescribeFileOf(editor) + ", the buffer has " + std::to_string(editor.lines().size()) +
           " lines";
  });
}

const workspace::NotificationService::Notification* FindRow(WorkspaceShell& shell, std::string_view key) {
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    if (row.key == key) {
      return &row;
    }
  }
  return nullptr;
}

void TestRemoteProjectTerminalsSayWhereTheyRun() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "terms";
  WriteFile(host_root / "a.txt", "a\n");
  TemporaryDirectory local_project;
  WorkspaceShell shell;
  PointAtFakeHost(shell, host, true);
  const std::string target = "dev@fake-terms-" + std::to_string(::getpid());
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open -oProxyCommand=x:/tmp"),
         "a hostile host is refused by the command itself");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const auto labels = [&] { return WorkspaceShellTestAccess::BottomPanelTerminalLabels(shell); };
  const auto tab_with_prefix = [&](std::string_view prefix) -> std::optional<std::size_t> {
    for (std::size_t i = 0; i < WorkspaceShellTestAccess::TerminalTabCount(shell); ++i) {
      if (WorkspaceShellTestAccess::TerminalTabLabelPrefix(shell, i) == prefix) {
        return i;
      }
    }
    return std::nullopt;
  };
  Await([&] {
               Pump(shell);
               return tab_with_prefix("ssh \xc2\xb7 ").has_value();
             },
        [&] {
           std::string shown;
           for (const std::string& label : labels()) {
             shown += (shown.empty() ? "" : ", ") + label;
           }
           return "the authentication tab opens, prefixed ssh; the panel shows [" + shown + "]";
         });
  Expect(WorkspaceShellTestAccess::TerminalTabLauncher(shell, *tab_with_prefix("ssh \xc2\xb7 ")).is_local(),
         "and runs here: ssh prompts on this machine");
  const auto segment = [&] {
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote);
  };
  Await([&] {
               Pump(shell);
               return segment() == target;
             },
        [&] { return "authenticated there, the project connects and the status bar names its host: '" + segment() + "'"; });

  const std::size_t before_host = WorkspaceShellTestAccess::TerminalTabCount(shell);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "Terminal > New");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == before_host + 1, "a tab opens");
  const std::size_t host_tab = before_host;
  terminal::TerminalSession& host_session = WorkspaceShellTestAccess::TerminalTabSession(shell, host_tab);
  Expect(host_session.is_host_terminal() &&
             WorkspaceShellTestAccess::TerminalTabLabelPrefix(shell, host_tab).empty(),
         "a host terminal through the project's launcher, with no prefix of its own");
  host_session.SendBytes("echo ON-HOST-$((20+22)) \"$HOME\"\n");
  Await([&] {
               Pump(shell);
               return ScreenText(host_session).find("ON-HOST-42 " + host.home.string()) != std::string::npos;
             },
        [&] { return "its shell runs on the host:\n" + ScreenText(host_session); });
  {
    std::vector<std::string> opened;
    WorkspaceShellTestAccess::SetExternalUrlOpener(shell, [&](std::string_view url) {
      opened.emplace_back(url);
      return true;
    });
    host_session.SendBytes("\"$BROWSER\" https://example.com/from-host; echo BROWSER=$?\n");
    Await([&] {
                 Pump(shell);
                 return !opened.empty();
               },
          [&] { return "the host program's URL reaches this machine's opener:\n" + ScreenText(host_session); });
    Expect(opened.size() == 1 && opened[0] == "https://example.com/from-host", "exactly once, exactly it");
    Await([&] {
                 Pump(shell);
                 return ScreenText(host_session).find("BROWSER=0") != std::string::npos;
               },
          "and the program is told it opened");
  }
  {
    WriteFile(host_root / "COMMIT_EDITMSG", "subject\n\nbody\n");
    host_session.SendBytes("\"$EDITOR\" +3 COMMIT_EDITMSG; echo EDITOR-$?-DONE\n");
    const auto editing = [&] {
      return WorkspaceShellTestAccess::ActiveEditor(shell).path().filename() == "COMMIT_EDITMSG";
    };
    Await([&] {
                 Pump(shell);
                 return editing();
               },
          [&] { return "the host program's file opens in a tab:\n" + ScreenText(host_session); });
    if (editing()) {
      editor::TextViewport& viewport = WorkspaceShellTestAccess::ActiveEditor(shell);
      const std::filesystem::path copy = viewport.path();
      Expect(util::ReadTextFile(copy) == "subject\n\nbody\n" && viewport.cursor_line() == 2,
             "with the host file's text, at the line the program named");
      Expect(!copy.string().starts_with(host.home.string()), "as a copy on this machine");
      viewport.MoveCursorTo(0, 0);
      viewport.InsertText("new ");
      Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "save"), "saved");
      Pump(shell);
      Expect(util::ReadTextFile(host_root / "COMMIT_EDITMSG") == "subject\n\nbody\n" &&
                 ScreenText(host_session).find("EDITOR-0-DONE") == std::string::npos,
             "a save alone neither writes the host file nor releases the program");
      Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::CloseActiveTab, {}),
             "the tab closes");
      Await([&] {
                   Pump(shell);
                   return ScreenText(host_session).find("EDITOR-0-DONE") != std::string::npos;
                 },
            [&] { return "closing it releases the program:\n" + ScreenText(host_session); });
      Expect(util::ReadTextFile(host_root / "COMMIT_EDITMSG") == "new subject\n\nbody\n",
             "with what was saved, in the host's file");
      Await([&] {
                   Pump(shell);
                   return !std::filesystem::exists(copy);
                 },
            "and the copy is gone once the host has it");
    }
  }

  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, workspace::ActionId::RemoteOpenLocalTerminal),
         "the local terminal is offered in a remote project");
  const std::filesystem::path wrapper = local_project.path() / "marked-shell";
  WriteFile(wrapper, "#!/bin/sh\nexport QA_SHELL_MARK=local-shell\nexec /bin/sh \"$@\"\n");
  std::filesystem::permissions(wrapper, std::filesystem::perms::owner_all);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "terminal.shell", wrapper.string()),
         "terminal.shell is set");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-local-terminal"), "Open Local Terminal");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == before_host + 2, "a tab opens");
  const std::size_t local_tab = before_host + 1;
  terminal::TerminalSession& local_session = WorkspaceShellTestAccess::TerminalTabSession(shell, local_tab);
  Expect(!local_session.is_host_terminal() &&
             WorkspaceShellTestAccess::TerminalTabLauncher(shell, local_tab).is_local() &&
             WorkspaceShellTestAccess::TerminalTabLabelPrefix(shell, local_tab) == "local \xc2\xb7 ",
         "it runs here, prefixed local");
  local_session.SendBytes("echo LOCAL-$((40+2))-$QA_SHELL_MARK\n");
  Await([&] {
               Pump(shell);
               return ScreenText(local_session).find("LOCAL-42-local-shell") != std::string::npos;
             },
        [&] { return "its shell is terminal.shell, on this machine:\n" + ScreenText(local_session); });
  {
    const auto all = labels();
    Expect(all.size() == before_host + 2 && all[host_tab].rfind(target + " \xc2\xb7 ", 0) == 0 &&
               all[local_tab].rfind("local \xc2\xb7 ", 0) == 0,
           "mixed, each says where it runs: '" + all[host_tab] + "' / '" + all[local_tab] + "'");
  }

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open"), "the prompt opens");
  Expect(WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "it is up");
  WorkspaceShellTestAccess::SetPromptSurfaceInput(shell, target.substr(0, target.size() - 2));
  {
    SDL_Event tab{};
    tab.type = SDL_EVENT_KEY_DOWN;
    tab.key.key = SDLK_TAB;
    (void)shell.HandleEvent(tab);
  }
  Expect(WorkspaceShellTestAccess::PromptSurfaceInput(shell) == target + ":",
         "Tab completes the connected host, on to the path: '" +
             WorkspaceShellTestAccess::PromptSurfaceInput(shell) + "'");
  {
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  }
  Expect(!WorkspaceShellTestAccess::PromptSurfaceVisible(shell), "Escape closes it");

  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-forward-port 0"),
         "a port out of range is refused");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-forward-port 39218"),
         "the forward is accepted (the only host)");
  const std::string forward_key = "remote.forward." + target + ".39218";
  Await([&] {
               Pump(shell);
               return FindRow(shell, forward_key) != nullptr;
             },
        "a row reports the forward");
  {
    const auto* row = FindRow(shell, forward_key);
    Expect(row != nullptr && row->message.find("is available at localhost:") != std::string::npos &&
               row->actions.size() == 2 && row->actions[0].label == "Open in Browser" &&
               row->actions[0].args.size() == 1 && row->actions[0].args[0].rfind("http://localhost:", 0) == 0 &&
               row->actions[1].label == "Copy Address",
           "with the local address, Open in Browser and Copy Address: '" +
               (row != nullptr ? row->message : std::string()) + "'");
  }
  Expect(segment() == target + " \xc2\xb7 1 port", "the status bar counts it: '" + segment() + "'");
  std::vector<std::string> opened;
  WorkspaceShellTestAccess::SetExternalUrlOpener(shell, [&](std::string_view url) {
    opened.emplace_back(url);
    return true;
  });
  Expect(WorkspaceShellTestAccess::RemoteHosts(shell).OpenHostLocalUrl(
             WorkspaceShellTestAccess::TerminalTabLauncher(shell, host_tab), "http://localhost:39220/app?x=1"),
         "the host terminal's link is taken");
  Expect(!WorkspaceShellTestAccess::RemoteHosts(shell).OpenHostLocalUrl(
             WorkspaceShellTestAccess::TerminalTabLauncher(shell, local_tab), "http://localhost:39220/"),
         "the local terminal's link is not the host's");
  Await([&] {
               Pump(shell);
               return !opened.empty();
             },
        "and opens once forwarded");
  Expect(opened.size() == 1 && opened[0].rfind("http://localhost:", 0) == 0 &&
             opened[0].ends_with("/app?x=1"),
         "at the local end of the forward: '" + (opened.empty() ? std::string() : opened[0]) + "'");
  for (const ActionId id : {ActionId::RemoteShowStatus, ActionId::RemoteShowLog, ActionId::RemoteReconnect,
                            ActionId::RemoteDisconnect, ActionId::RemoteStopServer, ActionId::RemoteForwardPort,
                            ActionId::RemoteUnforwardPort, ActionId::RemoteShowHostChanges,
                            ActionId::RemoteShowConflicts}) {
    Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, id),
           "a Remote menu verb is available with a host connected: " + std::to_string(static_cast<int>(id)));
  }
  Expect(WorkspaceShellTestAccess::StatusBarSegmentTooltip(shell, StatusBarSegmentId::Remote).ends_with("Remote menu"),
         "the segment's click opens the Remote menu: '" +
             WorkspaceShellTestAccess::StatusBarSegmentTooltip(shell, StatusBarSegmentId::Remote) + "'");
  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteUnforwardPort), "the menu row runs");
  {
    const auto& pick = WorkspaceShellTestAccess::QuickPick(shell);
    const auto lists = [&](std::string_view port) {
      return std::any_of(pick.items.begin(), pick.items.end(), [&](const auto& item) {
        return item.value.starts_with("remote-unforward-port " + std::string(port) + " ") &&
               item.value.find(target) != std::string::npos &&
               item.primary_label.starts_with(std::string(port) + " \u2192 localhost:") &&
               item.secondary_label == target;
      });
    };
    Expect(WorkspaceShellTestAccess::OverlayVisible(shell) && pick.title == "Stop Forwarding a Port" &&
               pick.items.size() == 2 && lists("39218") && lists("39220"),
           "Stop Forwarding a Port… lists the forwarded ports: " + [&] {
             std::string all;
             for (const auto& item : pick.items) {
               all += " | " + item.value + " / " + item.primary_label + " / " + item.secondary_label;
             }
             return all;
           }());
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-unforward-port 39220"),
         "the clicked port's forward stops too");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-unforward-port 39218"),
         "stop forwarding is accepted");
  Await([&] {
               Pump(shell);
               return segment() == target;
             },
        "and the count goes");

  const std::size_t remote_index = WorkspaceShellTestAccess::ActiveProjectIndex(shell);
  Expect(WorkspaceShellTestAccess::OpenProjectTabWithLocality(shell, local_project.path(), {}), "a local project");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, workspace::ActionId::RemoteOpenLocalTerminal),
         "the local terminal is not offered in a local project (the menu item dims)");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-local-terminal"),
         "and the command is refused there");
  if (WorkspaceShellTestAccess::TerminalTabCount(shell) == 0) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "term"), "Terminal > New");
  }
  for (const std::string& label : labels()) {
    Expect(label.find(" \xc2\xb7 ") == std::string::npos, "a local project's terminal has no prefix: " + label);
  }
  Expect(WorkspaceShellTestAccess::TerminalTabLauncher(shell, 0).is_local(), "and runs here");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, remote_index), "back to the remote project");

  TerminalSessionTestAccess::SetDetachGrace(host_session, std::chrono::milliseconds(300));
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect"), "disconnect");
  Await([&] {
               Pump(shell);
               return !host_session.running();
             },
        "the host terminal shows its link ended");
  Expect(local_session.running(), "the local one is not the host's to end");
  if (!host_session.host_status().detached) {
    const WorkspaceShell::IdleWaitState wait = shell.CurrentIdleWaitState();
    Expect(wait.hint != WorkspaceShell::IdleHint::Idle && wait.caret_remaining_ms <= 300,
           "a down link bounds the idle wait by what is left of the grace");
  }
  Await([&] {
               return WorkspaceShellTestAccess::HandleScheduledWake(shell).handled && host_session.host_status().detached;
             },
        "the grace's end is a scheduled wake that shows the tab detached");
  host_session.SendBytes("typed while away");
  Pump(shell);
  WorkspaceShellTestAccess::RefreshStatusBar(shell);
  {
    const std::string notice =
        WorkspaceShellTestAccess::StatusBarSegmentText(shell, workspace::StatusBarSegmentId::Message);
    Expect(notice.starts_with("Typing is off in ") && notice.ends_with(" is back"),
           "typing into a detached host terminal says it is off: '" + notice + "'");
  }
  {
    const std::vector<std::string> strip = WorkspaceShellTestAccess::BottomPanelTerminalLabels(shell);
    Expect(host_tab < strip.size() && strip[host_tab].ends_with(" \xc2\xb7 detached") &&
               local_tab < strip.size() && !strip[local_tab].ends_with("detached"),
           "the host tab's label says detached: '" + (host_tab < strip.size() ? strip[host_tab] : std::string()) +
               "'");
  }
  {
    const std::uint64_t handle = host_session.host_handle();
    const std::size_t tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);
    Expect(WorkspaceShellTestAccess::ActivateTerminalTab(shell, host_tab), "the detached tab is active");
    WorkspaceShellTestAccess::SetFocusPanel(shell);
    Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, workspace::ActionId::TerminalRelaunch) &&
               WorkspaceShellTestAccess::ActionDisabledReason(shell, workspace::ActionId::TerminalRelaunch) ==
                   "the host is unreachable; the shell returns when it is back",
           "Relaunch is unavailable on a detached tab, and says why: '" +
               WorkspaceShellTestAccess::ActionDisabledReason(shell, workspace::ActionId::TerminalRelaunch) + "'");
    SDL_Event enter{};
    enter.type = SDL_EVENT_KEY_DOWN;
    enter.key.key = SDLK_RETURN;
    (void)shell.HandleEvent(enter);
    Pump(shell);
    Expect(!host_session.running() && host_session.host_handle() == handle &&
               WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs,
           "Enter on a detached tab starts nothing: handle " + std::to_string(host_session.host_handle()) + " was " +
               std::to_string(handle));
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect"), "reconnect");
    Await([&] {
                 Pump(shell);
                 return host_session.running();
               },
          "the tab gets its shell back");
    Expect(host_session.host_handle() == handle && WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs,
           "the same shell, in the same tab, and no tab added: handle " +
               std::to_string(host_session.host_handle()) + " was " + std::to_string(handle));
  }
  RemoveFakeMaster(target);
}

void TestAClosedProjectDoesNotAnswerForItsHost() {
  FakeSshHost host;
  const std::filesystem::path first_root = host.home / "src" / "first";
  const std::filesystem::path second_root = host.home / "src" / "second";
  WriteFile(first_root / "a.txt", "a\n");
  WriteFile(second_root / "b.txt", "b\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-closed-" + std::to_string(::getpid());
  using State = project::remote::RemoteHostSession::State;
  auto& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  const auto state_of = [&](const std::filesystem::path& mirror) {
    const auto snapshot = hosts.SnapshotOf(mirror);
    return snapshot.has_value() ? snapshot->state : State::Disconnected;
  };
  std::vector<std::filesystem::path> mirrors;
  for (const std::filesystem::path& root : {first_root, second_root}) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + root.string()),
           "a remote project opens: " + root.string());
    mirrors.push_back(WorkspaceShellTestAccess::ProjectRoot(shell));
    Await([&] {
                 Pump(shell);
                 return state_of(mirrors.back()) == State::Ready;
               },
          "and connects");
  }
  const std::size_t closed = mirrors[0] < mirrors[1] ? 0 : 1;
  const std::filesystem::path open_mirror = mirrors[1 - closed];
  WorkspaceShellTestAccess::CloseProject(shell, closed);
  Await([&] {
               Pump(shell);
               return state_of(mirrors[closed]) == State::Disconnected;
             },
        "the closed project's connection goes");
  Expect(hosts.SoleHost() == target, "the open project's host is the only host");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-show-log " + target),
         "Show Log reaches the open project's live session, not the closed one's");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnect");
  Await([&] {
               Pump(shell);
               return state_of(open_mirror) == State::Ready;
             },
        "the open project is connected");
  Expect(state_of(mirrors[closed]) == State::Disconnected,
         "and the closed one stays down: its tab is gone");
  RemoveFakeMaster(target);
}

void TestForwardAPortAsksForTheHostWhenSeveralAreOpen() {
  FakeSshHost host;
  TemporaryDirectory local_project;
  WriteFile(host.home / "src" / "one" / "a.txt", "a\n");
  WriteFile(host.home / "src" / "two" / "b.txt", "b\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string first = "dev@fake-fwd-one-" + std::to_string(::getpid());
  const std::string second = "dev@fake-fwd-two-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "remote-open " + first + ":" + (host.home / "src" / "one").string()),
         "a project on the first host");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "remote-open " + second + ":" + (host.home / "src" / "two").string()),
         "one on the second");
  Expect(WorkspaceShellTestAccess::OpenProjectTabWithLocality(shell, local_project.path(), {}),
         "and a local project, active: no host is implied");
  const auto picked = [&](std::string_view command, std::string_view title) {
    const auto& pick = WorkspaceShellTestAccess::QuickPick(shell);
    const auto offers = [&](const std::string& target) {
      return std::any_of(pick.items.begin(), pick.items.end(), [&](const auto& item) {
        return item.value.starts_with(std::string(command) + " ") && item.value.find(target) != std::string::npos &&
               item.primary_label == target;
      });
    };
    return WorkspaceShellTestAccess::OverlayVisible(shell) && pick.title == title && pick.items.size() == 2 &&
           offers(first) && offers(second);
  };
  const auto dismiss = [&]() {
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  };
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-forward-port 39231"),
         "the port alone is accepted");
  Expect(picked("remote-forward-port 39231", "Forward Port 39231 on"),
         "and the host is asked for, the open hosts offered: '" +
             WorkspaceShellTestAccess::QuickPick(shell).title + "'");
  dismiss();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-unforward-port 39231"),
         "Stop Forwarding with the port alone too");
  Expect(picked("remote-unforward-port 39231", "Stop Forwarding Port 39231 on"), "asks the same way");
  dismiss();
  RemoveFakeMaster(first);
  RemoveFakeMaster(second);
}

void TestAFolderInsideARemoteProjectOpensOnItsHost() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "whole";
  WriteFile(host_root / "part" / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  const std::string target = "dev@fake-inside-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::filesystem::path inside = WorkspaceShellTestAccess::ProjectRoot(shell) / "part";
  std::filesystem::create_directories(inside);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, inside, true, true), "a folder of its mirror opens");
  const project::ProjectId opened = WorkspaceShellTestAccess::CurrentProjectState(shell).id;
  Expect(opened == project::ProjectId::ForRemote(target, (host_root / "part").string()),
         "as that folder on the host, not as a local project on the cache: " + opened.Location());
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == opened.IoRoot() &&
             WorkspaceShellTestAccess::ProjectCount(shell) == 2,
         "in a tab of its own, with a mirror of its own");
  RemoveFakeMaster(target);
}

void TestAFailedInstallOffersTheInstallCommand() {
  using Kind = workspace::EditorBannerState::Kind;
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "install";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  std::string copied;
  WorkspaceShellTestAccess::SetClipboardTextWriter(shell, [&](std::string_view text) {
    copied = std::string(text);
    return true;
  });
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.server_install", "false"),
         "installing is off");
  const std::string target = "dev@fake-install-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::string key = "remote.project." + WorkspaceShellTestAccess::ProjectRoot(shell).string();
  Await([&] {
               Pump(shell);
               return workspace::HostBannerKind(WorkspaceShellTestAccess::ProjectRemoteStatus(shell)) ==
                      std::optional(Kind::HostInstallFailed);
             },
        "the connection fails with the install banner");
  const auto buttons = workspace::EditorBannerButtonsFor(Kind::HostInstallFailed);
  Expect(buttons.size() == 3 && buttons[0].label == "Reconnect" && buttons[1].label == "Copy ssh command" &&
             buttons[2].label == "Copy install command",
         "with Reconnect, Copy ssh command and Copy install command");
  Expect(FindRow(shell, key) == nullptr, "and no notification says it a second time");
  Expect(WorkspaceShellTestAccess::ProjectRemoteStatus(shell).detail.empty(),
         "nor does the welcome page");
  const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Copy install command");
  Expect(outcome.ok && !copied.empty() && copied != WorkspaceShellTestAccess::ProjectRemoteStatus(shell).host,
         "the banner's Copy install command copies the command: " + outcome.error + " '" + copied + "'");
  RemoveFakeMaster(target);
}

void TestAHostNamedInstallIsNotAnInstallFailure() {
  using Kind = workspace::EditorBannerState::Kind;
  editor::WelcomeRemoteStatus status;
  status.host = "install-box";
  status.link_down = true;
  status.link_error = "ssh: connect to host install-box port 22: Connection refused";
  Expect(workspace::HostBannerKind(status) == std::optional(Kind::HostDisconnected),
         "the banner's kind comes from what failed, not from a word in the error");
  status.install_failed = true;
  Expect(workspace::HostBannerKind(status) == std::optional(Kind::HostInstallFailed),
         "a failed install is the install banner");
  status.link_down = false;
  Expect(!workspace::HostBannerKind(status).has_value(), "and a link that is up has no banner");
}

void TestARefusedConnectionIsOneBannerAndRecoveryClearsIt() {
  using Kind = workspace::EditorBannerState::Kind;
  EnsureDummySdlVideoInitialized();
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "refused";
  WriteFile(host_root / "a.txt", "a\n");
  const std::filesystem::path reachable = host.dir.scratch() / "reachable";
  const std::string fake_ssh = JoinArgv(host.SshArgv());
  const std::filesystem::path refuse = host.dir.scratch() / "refuse-ssh";
  WriteFile(refuse, "#!/bin/sh\nif [ -e '" + reachable.string() + "' ]; then exec " + fake_ssh +
                        " \"$@\"; fi\necho 'ssh: connect to host box port 22: Connection refused' >&2\nexit 255\n");
  std::filesystem::permissions(refuse, std::filesystem::perms::owner_all);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.ssh_command", refuse.string()),
         "ssh is refused");
  constexpr int kWidth = 1280;
  constexpr int kHeight = 720;
  WorkspaceShellTestAccess::SetWindowSize(shell, kWidth, kHeight);
  SoftwareCanvas canvas(kWidth, kHeight);
  shell.Render(canvas.renderer(), kWidth, kHeight);
  (void)shell.ConsumePendingRenderInvalidation();
  const std::string target = "dev@fake-refused-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::string key = "remote.project." + WorkspaceShellTestAccess::ProjectRoot(shell).string();
  const auto banner = [&]() { return workspace::HostBannerKind(WorkspaceShellTestAccess::ProjectRemoteStatus(shell)); };
  Await([&] {
               Pump(shell);
               return banner() == std::optional(Kind::HostDisconnected);
             },
        "a refused connection raises the disconnected banner");
  const auto fresh = [&](const std::string& what) {
    const auto diff = PaintAndDiffWithFullRepaint(shell, canvas, kWidth, kHeight,
                                                  shell.ConsumePendingRenderInvalidation(), [] {});
    Expect(diff.identical(), what + " paints what a full repaint paints; " + DescribePixelDiff(diff));
  };
  fresh("the banner appearing");
  const SDL_FRect strip = WorkspaceShellTestAccess::CurrentLayout(shell).host_banner;
  Expect(strip.h > 0.0f && strip.y < WorkspaceShellTestAccess::CurrentLayout(shell).tab_strip.y,
         "across the editor column, above the tab strip");
  const std::string error = WorkspaceShellTestAccess::ProjectRemoteStatus(shell).link_error;
  Expect(error.find("refused") != std::string::npos, "the banner says why: '" + error + "'");
  Expect(FindRow(shell, key) == nullptr, "no notification says it again: " + WhatTheShellSaid(shell));
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    Expect(row.message.find("refused") == std::string::npos, "no other row carries the failure: " + row.message);
  }
  Expect(WorkspaceShellTestAccess::ProjectRemoteStatus(shell).detail.empty(), "nor the welcome page");
  Expect(WorkspaceShellTestAccess::PanelContent(shell) != WorkspaceShell::PanelContentKind::Output &&
             WorkspaceShellTestAccess::TerminalTabCount(shell) == 1,
         "and no panel tab opens for it: only the project's own terminal, " +
             std::to_string(WorkspaceShellTestAccess::TerminalTabCount(shell)) + " terminals");
  const auto& segment = WorkspaceShellTestAccess::StatusBarSegment(shell, StatusBarSegmentId::Remote);
  Expect(segment.text.find("disconnected") != std::string::npos && segment.tone == workspace::StatusTone::Error,
         "the host segment reads disconnected in the error tone: '" + segment.text + "'");

  WriteFile(reachable, "");
  const auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "banner-action Reconnect");
  Expect(outcome.ok, "the banner's Reconnect is pressable: " + outcome.error);
  Await([&] {
               Pump(shell);
               return !banner().has_value() &&
                      WorkspaceShellTestAccess::ProjectRemoteStatus(shell).stages.size() >= 2;
             },
        [&] {
           const auto& status = WorkspaceShellTestAccess::ProjectRemoteStatus(shell);
           return "recovering takes the banner down: link_down " + std::to_string(status.link_down) + " error '" +
                  status.link_error + "' stages " + std::to_string(status.stages.size()) + " " +
                  (status.stages.empty() ? std::string() : status.stages[0].text);
         });
  fresh("the banner clearing");
  Expect(WorkspaceShellTestAccess::CurrentLayout(shell).host_banner.h == 0.0f, "and gives the row back");
  RemoveFakeMaster(target);
}

void TestASignInIsReachedFromTheHostSegment() {
  using workspace::ActionId;
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "signin";
  WriteFile(host_root / "a.txt", "a\n");
  const std::filesystem::path hold = host.dir.scratch() / "hold-sign-in";
  WriteFile(hold, "");
  std::string fake_ssh;
  for (const std::string& word : host.SshArgv(true)) {
    fake_ssh += (fake_ssh.empty() ? "" : " ") + word;
  }
  const std::filesystem::path held = host.dir.scratch() / "held-ssh";
  WriteFile(held, "#!/bin/sh\ncase \" $* \" in\n*BatchMode=yes*) ;;\n*) while [ -e '" + hold.string() +
                      "' ]; do sleep 0.02; done ;;\nesac\nexec " + fake_ssh + " \"$@\"\n");
  std::filesystem::permissions(held, std::filesystem::perms::owner_all);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host, true);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.ssh_command", held.string()),
         "the sign-in waits for the test");
  const std::string target = "dev@fake-signin-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::string key = "remote.project." + WorkspaceShellTestAccess::ProjectRoot(shell).string();
  const auto segment = [&]() -> const workspace::StatusBarSegmentValue& {
    return WorkspaceShellTestAccess::StatusBarSegment(shell, StatusBarSegmentId::Remote);
  };
  Await([&] {
               Pump(shell);
               return segment().command == "remote-sign-in";
             },
        [&] { return "a host that needs a sign-in makes its segment the way to the sign-in: '" + segment().text + "'"; });
  Expect(segment().command_arg == target && segment().menu == workspace::MenuId::None &&
             segment().tone == workspace::StatusTone::Warning,
         "the segment names the host to sign in to, in the warning tone");
  Expect(FindRow(shell, key) == nullptr, "no notification repeats the state: " + WhatTheShellSaid(shell));
  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteSignIn), "the command is available");

  const std::size_t tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);
  const std::size_t sign_in = WorkspaceShellTestAccess::ActiveTerminalTabIndex(shell);
  Expect(tabs >= 2 && sign_in == tabs - 1, [&] {
    std::string kinds;
    for (std::size_t tab = 0; tab < tabs; ++tab) {
      kinds += (kinds.empty() ? "'" : ", '") + WorkspaceShellTestAccess::TerminalTabLabelPrefix(shell, tab) +
               (WorkspaceShellTestAccess::TerminalTabSession(shell, tab).running() ? "' running" : "' stopped");
    }
    return "the sign-in terminal opened once, beside the project's own: " + std::to_string(tabs) +
           " tabs, the active one " + std::to_string(sign_in) + ", label prefixes [" + kinds + "], segment '" +
           segment().text + "'; " + WhatTheShellSaid(shell);
  });
  Expect(WorkspaceShellTestAccess::ActivateTerminalTab(shell, 0), "the user looks at another terminal");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, segment().command + " " + segment().command_arg),
         "clicking the segment runs its command: " + WhatTheShellSaid(shell));
  Expect(WorkspaceShellTestAccess::ActiveTerminalTabIndex(shell) == sign_in &&
             WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs,
         "which focuses the sign-in terminal that is already there");

  WorkspaceShellTestAccess::CloseTerminalTab(shell, sign_in);
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs - 1, "the user closes the sign-in terminal");
  constexpr std::string_view kOpenFailed = workspace::TerminalPanelService::kOpenFailedNotificationKey;
  const auto open_failures = [&] {
    const auto& rows = WorkspaceShellTestAccess::ActiveNotifications(shell);
    return std::count_if(rows.begin(), rows.end(), [&](const auto& row) { return row.key == kOpenFailed; });
  };
  for (const std::string_view attempt : {"a terminal that cannot start says why", "and asking again does not stack"}) {
    {
      ScopedOpenFileLimit no_descriptors(0);
      (void)WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-sign-in");
    }
    Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs - 1 && open_failures() == 1 &&
               WorkspaceShellTestAccess::CommandFeedbackText(shell).empty(),
           [&] { return std::string(attempt) + ", and only the warning says it: " + WhatTheShellSaid(shell); });
  }
  const auto* failure = FindRow(shell, kOpenFailed);
  Expect(failure != nullptr && failure->tone == workspace::NotificationService::Tone::Warning &&
             failure->message == "Could not open a terminal: " + std::string(std::strerror(EMFILE)),
         [&] { return "one warning gives the system's reason: " + WhatTheShellSaid(shell); });
  Expect(segment().command == "remote-sign-in", "the segment still offers the sign-in");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-sign-in"), "and asks for it again");
  Expect(WorkspaceShellTestAccess::TerminalTabCount(shell) == tabs, "which opens a new one");
  Expect(open_failures() == 0, [&] { return "and takes the warning down: " + WhatTheShellSaid(shell); });

  std::filesystem::remove(hold);
  Await([&] {
               Pump(shell);
               return segment().menu == workspace::MenuId::Remote;
             },
        [&] {
           return "signing in gives the segment its menu back: '" + segment().text + "' " + WhatTheShellSaid(shell);
         });
  Expect(segment().command.empty(), "and takes the sign-in command away");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteSignIn),
         "with no host waiting, the command is unavailable");
  RemoveFakeMaster(target);
}

void RemoveFakeMaster(const std::string& target) {
  if (const char* runtime = std::getenv("XDG_RUNTIME_DIR"); runtime != nullptr) {
    const std::filesystem::path control = std::filesystem::path(runtime) / "microide-ssh" /
                                          ("m-" + util::Sha256Hex(target).substr(0, 16));
    std::error_code ec;
    std::filesystem::remove(control, ec);
    std::filesystem::remove(control.string() + ".log", ec);
  }
}

void TestASignInNeededBeforeTheProjectIsShownStillGetsItsTerminal() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "early-signin";
  WriteFile(host_root / "a.txt", "a\n");
  const std::filesystem::path hold = host.dir.scratch() / "hold-sign-in";
  const std::filesystem::path refused = host.dir.scratch() / "key-refused";
  WriteFile(hold, "");
  std::string fake_ssh;
  for (const std::string& word : host.SshArgv(true)) {
    fake_ssh += (fake_ssh.empty() ? "" : " ") + word;
  }
  const std::filesystem::path held = host.dir.scratch() / "held-ssh";
  WriteFile(held, "#!/bin/sh\ncase \" $* \" in\n*BatchMode=yes*) " + fake_ssh + " \"$@\"; status=$?; : > '" +
                      refused.string() + "'; exit $status ;;\n*) while [ -e '" + hold.string() +
                      "' ]; do sleep 0.02; done ;;\nesac\nexec " + fake_ssh + " \"$@\"\n");
  std::filesystem::permissions(held, std::filesystem::perms::owner_all);
  WorkspaceShell shell;
  PointAtFakeHost(shell, host, true);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.ssh_command", held.string()),
         "the sign-in waits for the test");
  const std::string target = "dev@fake-early-signin-" + std::to_string(::getpid());
  const std::string folder = target + ":" + host_root.string();
  std::string error;
  Expect(WorkspaceShellTestAccess::RemoteHosts(shell).PrepareRemoteFolder(folder, &error).has_value(),
         "the host's session starts before its project is shown: " + error);
  Await([&] { return std::filesystem::exists(refused); },
        "the host refuses the key while the shell is still busy elsewhere");
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + folder), "the remote project opens");
  const auto segment = [&]() -> const workspace::StatusBarSegmentValue& {
    return WorkspaceShellTestAccess::StatusBarSegment(shell, StatusBarSegmentId::Remote);
  };
  Await([&] {
               Pump(shell);
               return segment().command == "remote-sign-in";
             },
        [&] { return "the segment offers the sign-in: '" + segment().text + "'"; });
  const std::size_t tabs = WorkspaceShellTestAccess::TerminalTabCount(shell);
  Expect(tabs >= 2 && WorkspaceShellTestAccess::ActiveTerminalTabIndex(shell) == tabs - 1 &&
             WorkspaceShellTestAccess::TerminalTabLabelPrefix(shell, tabs - 1).starts_with("ssh"),
         [&] {
           return "the sign-in terminal is in the project that needs it, not in the one that was being left: " +
                  std::to_string(tabs) + " tabs; " + WhatTheShellSaid(shell);
         });
  std::filesystem::remove(hold);
  RemoveFakeMaster(target);
}

void TestHostTerminalSettingsReachTheProjectLauncher() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "settings";
  WriteFile(host_root / "a.txt", "a\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.term_credit_bytes", "65536") &&
             WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.scrollback_prefetch_lines",
                                                                "1234"),
         "the settings are set");
  const std::string target = "dev@fake-settings-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const auto* launcher = dynamic_cast<const project::remote::RemoteProcessLauncher*>(
      &WorkspaceShellTestAccess::ProjectLauncher(shell));
  Expect(launcher != nullptr, "the project's launcher is the host's");
  Expect(launcher != nullptr && launcher->options().terminal_credit_bytes == 65536 &&
             launcher->options().terminal_prefetch_lines == 1234,
         "and carries both settings");
  RemoveFakeMaster(target);
}

void TestUnfetchedFilesAreListedAndOpenWhenFetched() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "lazy";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::string big(2 * 1024 * 1024, 'x');
  WriteFile(host_root / "logs" / "big.log", big);
  const std::string target = "dev@fake-lazy-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.backfill_max_file_mib", "1"),
         "files over 1 MiB wait to be opened");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  const auto listed = [&] {
    const std::vector<std::string> paths = WorkspaceShellTestAccess::ProjectFinderPaths(shell);
    return std::find(paths.begin(), paths.end(), "logs/big.log") != paths.end();
  };
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c") && listed();
             },
        "the small file arrives, and quick-open lists the big one too");
  Expect(!std::filesystem::exists(mirror / "logs" / "big.log"), "which is not on disk");
  const auto row = [&](const std::filesystem::path& path) -> const project::TreeEntry* {
    for (const auto& entry : WorkspaceShellTestAccess::TreeEntries(shell)) {
      if (entry.path == path) {
        return &entry;
      }
    }
    return nullptr;
  };
  const project::TreeEntry* logs = row(mirror / "logs");
  Expect(logs != nullptr && logs->pending && logs->is_directory, "the tree lists its folder, dimmed");

  WorkspaceShellTestAccess::OpenFile(shell, mirror / "logs" / "big.log");
  const std::string fetching_key = "remote.fetching." + (mirror / "logs" / "big.log").string();
  const auto fetching_row = [&] {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == fetching_key) {
        return true;
      }
    }
    return false;
  };
  Expect(fetching_row(), "a row says it is being fetched");
  const std::filesystem::path other = host.home / "other-project";
  WriteFile(other / "here.txt", "here\n");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, other, false, false), "another project comes to the front");
  const std::size_t tabs_here = WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell);
  Await([&] {
          Pump(shell);
          return !fetching_row();
        },
        "the fetch ends meanwhile");
  Expect(WorkspaceShellTestAccess::FocusedGroupOpenTabCount(shell) == tabs_here,
         "and does not open its file among this project's tabs");
  Expect(WorkspaceShellTestAccess::SwitchProject(shell, 0), "back to the project that asked");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveEditor(shell).path() == mirror / "logs" / "big.log";
             },
        "opening it fetches it, then opens it");
  Expect(!fetching_row(), "and the row goes");
  Expect(ReadFile(mirror / "logs" / "big.log") == big, "with the host's bytes");
  Await([&] {
               Pump(shell);
               const project::TreeEntry* fetched = row(mirror / "logs");
               return fetched != nullptr && !fetched->pending;
             },
        "and nothing is pending any more");
  RemoveFakeMaster(target);
}

void TestConflictMergesThreeWaysToTheHost() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "merge";
  WriteFile(host_root / "notes.txt", "a\nb\nc\n");
  const std::string target = "dev@fake-merge-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  const std::filesystem::path file = mirror / "notes.txt";
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(file) && ReadFile(file) == "a\nb\nc\n" && MirrorIsSynced(shell);
             },
        "the mirror fills");
  WorkspaceShellTestAccess::OpenFile(shell, file);
  DisconnectAndWait(shell, target);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(2, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("X");
  ExpectSavedLocally(shell, 0, "the save succeeds locally");
  WriteFile(host_root / "notes.txt", "A\nb\nc\n");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnects");
  const std::string row_key = "remote.conflict." + file.string();
  const auto find_row = [&]() -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == row_key) {
        return &row;
      }
    }
    return nullptr;
  };
  Await([&] {
               Pump(shell);
               return find_row() != nullptr;
             },
        "a conflict row appears");
  const auto* row = find_row();
  Expect(row != nullptr && row->actions.size() == 3 && row->actions[0].label == "Merge",
         "with Merge first");
  std::filesystem::permissions(host_root / "notes.txt", std::filesystem::perms::none);
  if (::access((host_root / "notes.txt").c_str(), R_OK) != 0) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve " + file.string() + " remote"),
           "Take Remote is accepted");
    Await([&] {
                 Pump(shell);
                 return std::ranges::any_of(WorkspaceShellTestAccess::ActiveNotifications(shell), [](const auto& shown) {
                   return shown.message.starts_with("Cannot take the remote version of notes.txt: ") &&
                          shown.message.find("Permission denied") != std::string::npos;
                 });
               },
          "a version the host cannot read is reported for its file, with why");
  }
  std::filesystem::permissions(host_root / "notes.txt", std::filesystem::perms::owner_all);
  const std::filesystem::path other = host.home / "other-project";
  WriteFile(other / "here.txt", "here\n");
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, other, false, false), "another project comes to the front");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve " + file.string() + " merge"),
         "Merge is accepted");
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == mirror, "and brings the file's project forward");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveTabIsMerge(shell);
             },
        "the merge editor opens");
  Expect(WorkspaceShellTestAccess::ActiveMerge(shell).result_viewport.SerializeDocumentText() == "A\nb\nXc\n",
         "both sides' edits merge cleanly: '" + WorkspaceShellTestAccess::ActiveMerge(shell).result_viewport.SerializeDocumentText() +
             "'");
  WorkspaceShellTestAccess::MarkMergeResolved(shell);
  Expect(WorkspaceShellTestAccess::ActiveMerge(shell).marked_resolved,
         "Mark Resolved is accepted: " + WorkspaceShellTestAccess::ActiveMerge(shell).status_message);
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "notes.txt") == "A\nb\nXc\n" && find_row() == nullptr;
             },
        [&] { return "the result reaches the host and the row goes: '" + ReadFile(host_root / "notes.txt") + "'"; });
  RemoveFakeMaster(target);
}

void TestAOneSidedConflictOffersNoMerge() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "onesided";
  WriteFile(host_root / "changes/x/design.md", "base\n");
  const std::string target = "dev@fake-onesided-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  const std::filesystem::path file = mirror / "changes/x/design.md";
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(file) && MirrorIsSynced(shell);
             },
        "the mirror fills");
  DisconnectAndWait(shell, target);
  WorkspaceShellTestAccess::OpenFile(shell, file);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("local ");
  ExpectSavedLocally(shell, 0, "the offline save succeeds locally");
  std::filesystem::create_directories(host_root / "changes/archive");
  std::filesystem::rename(host_root / "changes/x", host_root / "changes/archive/2026-10-29-x");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnects");

  const std::string row_key = "remote.conflict." + file.string();
  const auto find = [&](const std::string& key) -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == key) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto messages = [&] {
    std::string all;
    for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) all += " | " + n.message;
    return all;
  };
  Await([&] {
               Pump(shell);
               return find(row_key) != nullptr;
             },
        [&] {
           std::string host_files;
           for (const auto& entry : std::filesystem::recursive_directory_iterator(host_root)) {
             host_files += " " + std::filesystem::relative(entry.path(), host_root).string();
             if (entry.is_regular_file()) {
               host_files += "=[" + ReadFile(entry.path()) + "]";
             }
           }
           return "a conflict row appears:" + messages() + " || remote=" +
                  util::SerializeJson(WorkspaceShellTestAccess::ControlQuery(shell, "status")["remote"]) +
                  " local=" + (std::filesystem::exists(file) ? "[" + ReadFile(file) + "]" : std::string("missing")) +
                  " host:" + host_files;
         });
  {
    const auto* row = find(row_key);
    std::string labels;
    for (const auto& action : row->actions) labels += " " + action.label;
    Expect(row->message.find("deleted on " + target) != std::string::npos,
           "the row says the remote deleted it: " + row->message);
    Expect(row->actions.size() == 2 && row->actions[0].label == "Keep Local" &&
               row->actions[1].label == "Take Remote",
           "and offers Keep Local and Take Remote, no Merge:" + labels);
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve " + file.string() + " merge"),
         "a Merge asked for anyway is answered");
  Await([&] {
               Pump(shell);
               return messages().find("nothing to merge") != std::string::npos;
             },
        [&] { return "it says there is nothing to merge:" + messages(); });
  for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    Expect(n.tone != workspace::NotificationService::Tone::Error, "and raises no error: " + n.message);
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve " + file.string() + " remote"),
         "Take Remote is accepted");
  Await([&] {
               Pump(shell);
               return !std::filesystem::exists(file) && find(row_key) == nullptr;
             },
        [&] { return "the local copy goes as the remote's did, and the row with it:" + messages(); });
  for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    Expect(n.tone != workspace::NotificationService::Tone::Error, "no error after Take Remote: " + n.message);
  }
}

void TestASaveTheHostRefusesHasARowWithRetry() {
  if (::geteuid() == 0) {
    return;
  }
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "refusing";
  WriteFile(host_root / "locked/a.txt", "base\n");
  const std::string target = "dev@fake-refusing-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  const std::filesystem::path file = mirror / "locked/a.txt";
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(file) && MirrorIsSynced(shell);
             },
        "the mirror fills");
  namespace fs = std::filesystem;
  fs::permissions(host_root / "locked", fs::perms::owner_read | fs::perms::owner_exec);
  WorkspaceShellTestAccess::OpenFile(shell, file);
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("mine ");
  ExpectSavedLocally(shell, 0, "the save succeeds locally");

  const std::string row_key = "remote.blocked-save." + file.string();
  const auto find = [&]() -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == row_key) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto messages = [&] {
    std::string all;
    for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) all += " | " + n.message;
    return all;
  };
  Await([&] {
               Pump(shell);
               return find() != nullptr;
             },
        [&] { return "a blocked-save row appears:" + messages(); });
  {
    const auto* row = find();
    std::string labels;
    for (const auto& action : row->actions) labels += " " + action.label;
    Expect(row->message.find("Cannot save locked/a.txt on " + target) != std::string::npos &&
               row->message.find("Permission denied") != std::string::npos,
           "the row names the file, the host and its reason: " + row->message);
    Expect(row->actions.size() == 2 && row->actions[0].label == "Retry" &&
               row->actions[1].label == "Replace on Host",
           "and offers Retry and Replace on Host:" + labels);
  }
  const util::JsonValue remote = WorkspaceShellTestAccess::ControlQuery(shell, "status")["remote"];
  Expect(remote["blocked"].AsInt(-1) == 1 && remote["unsentPushes"].AsInt(-1) == 0,
         "it is blocked, not unsent: " + util::SerializeJson(remote));
  for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    Expect(n.message.rfind("Sync with ", 0) != 0, "no generic sync error repeats it: " + n.message);
  }

  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Expect(find() == nullptr, "closing the project takes its row along:" + messages());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the project is opened again");
  Await([&] {
               Pump(shell);
               return find() != nullptr;
             },
        [&] { return "and the row is back with it:" + messages(); });

  fs::permissions(host_root / "locked", fs::perms::owner_all);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-blocked " + file.string() + " retry"),
         "Retry is accepted");
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "locked/a.txt") == "mine base\n" && find() == nullptr;
             },
        [&] { return "the retried save lands on the host and the row goes:" + messages(); });
  Expect(WorkspaceShellTestAccess::ControlQuery(shell, "status")["remote"]["blocked"].AsInt(-1) == 0,
         "nothing is blocked any more");
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-blocked " + file.string() + " retry"),
         "a Retry with nothing blocked is refused");
}

void TestTickingAConflictKeepsTheFloatingChangesPanelOpen() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "narrow";
  WriteFile(host_root / "a.txt", "a\n");
  const std::string target = "dev@fake-narrow-" + std::to_string(::getpid());
  constexpr int kCompactWidth = 600;
  constexpr int kHeight = 800;
  FlowFixture flow{"local.txt", "local\n", kCompactWidth, kHeight};
  WorkspaceShell& shell = flow.shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "a.txt") && MirrorIsSynced(shell);
             },
        "the mirror fills");
  DisconnectAndWait(shell, target);
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "a.txt");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("mine ");
  ExpectSavedLocally(shell, 0, "the offline save succeeds locally");
  WriteFile(host_root / "a.txt", "agent\n");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnects");
  using Section = workspace::GitSidebarEntry::Section;
  const auto rows = [&]() { return WorkspaceShellTestAccess::HostSectionRows(shell, Section::HostConflicts); };
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "sidebar-show git"), "Changes opens");
  Await([&] {
               Pump(shell);
               return rows().size() == 5;
             },
        "the conflict is listed");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-conflicts"), "the Host Conflicts section opens");
  const auto click = [&](std::string_view name, Uint8 clicks) {
    shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    const std::optional<SDL_FRect> row = flow.ElementRect(name);
    Expect(row.has_value(), "the row " + std::string(name) + " is on screen");
    if (row.has_value()) {
      (void)flow.Click(*row, clicks);
    }
  };
  const auto panel_is_open = [&]() {
    const workspace::WorkspaceLayout layout = WorkspaceShellTestAccess::CurrentLayout(shell);
    return layout.sidebar_floats && layout.sidebar.w > 0.0f &&
           WorkspaceShellTestAccess::CurrentProjectState(shell).surface.focus == workspace::FocusTarget::Sidebar;
  };
  Expect(panel_is_open(), "the narrow window shows Changes as a floating panel");
  click("row:git/[ ] a.txt", 1);
  Expect(rows()[4].label == "[x] a.txt" && panel_is_open(), "a click ticks the file and leaves the panel open");
  click("row:git/[x] a.txt", 2);
  Expect(rows()[4].label == "[ ] a.txt" && panel_is_open(), "so does the second click of a double click");
  click("row:git/Select all", 1);
  Expect(rows()[4].label == "[x] a.txt" && panel_is_open(), "and Select all");
  click("row:git/Merge", 1);
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveTabIsMerge(shell);
             },
        "Merge opens the merge tab");
  Expect(!panel_is_open(), "which takes the keyboard and closes the panel");
  RemoveFakeMaster(target);
}

void ShowConflictsThenLetGitRowsArrive(const std::function<void(FlowFixture&)>& before_the_rows,
                                       const std::function<void(FlowFixture&)>& after_the_rows) {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "below";
  WriteFile(host_root / "a.txt", "a\n");
  Expect(RunGitCommand(host_root, {"init", "-q"}) == 0, "the host's project is a repository");
  const std::string target = "dev@fake-below-" + std::to_string(::getpid());
  FlowFixture flow{"local.txt", "local\n"};
  WorkspaceShell& shell = flow.shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "a.txt") && MirrorIsSynced(shell);
             },
        "the mirror fills");
  DisconnectAndWait(shell, target);
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "a.txt");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("mine ");
  ExpectSavedLocally(shell, 0, "the offline save succeeds locally");
  WriteFile(host_root / "a.txt", "agent\n");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnects");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ControlQuery(shell, "status")["remote"]["conflicts"].AsInt(0) == 1;
             },
        "the conflict is raised");
  constexpr int kUntracked = 80;
  for (int i = 0; i < kUntracked; ++i) {
    WriteFile(host_root / ("new" + std::to_string(100 + i) + ".txt"), "new\n");
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-conflicts"), "the Host Conflicts section opens");
  before_the_rows(flow);
  Await([&] {
               Pump(shell);
               WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell);
               return std::ranges::count(WorkspaceShellTestAccess::GitSidebarEntries(shell),
                                         workspace::GitSidebarEntry::Section::Untracked,
                                         &workspace::GitSidebarEntry::section) > kUntracked;
             },
        "the git rows arrive above the section");
  shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  after_the_rows(flow);
  RemoveFakeMaster(target);
}

void TestTheConflictsViewStaysOnItsSectionAsTheGitRowsArrive() {
  ShowConflictsThenLetGitRowsArrive([](FlowFixture&) {},
                                    [](FlowFixture& flow) {
                                      Expect(flow.ElementRect("row:git/[ ] a.txt").has_value(),
                                             "the conflict that was asked for is still on screen");
                                    });
}

void TestAConflictsViewScrolledToItsTopStaysThereAsTheGitRowsArrive() {
  ShowConflictsThenLetGitRowsArrive(
      [](FlowFixture& flow) {
        flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
        const auto row = flow.ElementRect("row:git/[ ] a.txt");
        Expect(row.has_value(), "the conflict is on screen");
        (void)DispatchEvents(flow.shell, {MouseWheelEvent(row->x + 4.0f, row->y + 4.0f, 100.0f)});
      },
      [](FlowFixture& flow) {
        Expect(WorkspaceShellTestAccess::SidebarScrollRow(flow.shell) == 0,
               "whoever scrolled to the top is left there");
      });
}

void TestConflictsBatchIntoOneRowAndTheConflictsView() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "many";
  WriteFile(host_root / "a.txt", "a\n");
  WriteFile(host_root / "b.txt", "b\n");
  WriteFile(host_root / "c.txt", "c\n");
  const std::string target = "dev@fake-many-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               const auto holds = [&](const char* name, const char* bytes) {
                 return std::filesystem::exists(mirror / name) && ReadFile(mirror / name) == bytes;
               };
               return holds("a.txt", "a\n") && holds("b.txt", "b\n") && holds("c.txt", "c\n") &&
                      MirrorIsSynced(shell);
             },
        "the mirror fills");
  DisconnectAndWait(shell, target);
  for (std::size_t i = 0; const char* name : {"a.txt", "b.txt", "c.txt"}) {
    WorkspaceShellTestAccess::OpenFile(shell, mirror / name);
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
    WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("mine ");
    ExpectSavedLocally(shell, i++, std::string("the offline save of ") + name + " succeeds locally");
    WriteFile(host_root / name, std::string("agent ") + name + "\n");
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnects");
  const std::string summary_key = "remote.conflicts." + mirror.string();
  const auto row_with_key = [&](const std::string& key) -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == key) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto own_rows = [&]() {
    std::size_t count = 0;
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      count += row.key.rfind("remote.conflict.", 0) == 0 ? 1 : 0;
    }
    return count;
  };
  Await([&] {
               Pump(shell);
               const auto* row = row_with_key(summary_key);
               return row != nullptr && row->message.rfind("3 files changed locally and on", 0) == 0;
             },
        "one counted row for the three conflicts");
  {
    const auto* row = row_with_key(summary_key);
    Expect(row != nullptr && row->actions.size() == 3 && row->actions[0].label == "Keep All Local" &&
               row->actions[1].label == "Take All Remote" && row->actions[2].label == "Manage\u2026",
           "with Keep All Local, Take All Remote and Manage…");
    Expect(own_rows() == 0, "and no row per file: " + std::to_string(own_rows()));
  }

  WorkspaceShellTestAccess::SetWindowSize(shell, 1000, 260);
  WorkspaceShellTestAccess::SetSidebarScrollRow(shell, 1000);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-conflicts"), "Manage… is accepted");
  using Section = workspace::GitSidebarEntry::Section;
  const auto rows = [&]() { return WorkspaceShellTestAccess::HostSectionRows(shell, Section::HostConflicts); };
  Expect(WorkspaceShellTestAccess::SidebarViewId(shell) == "git" &&
             WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell) == rows().front().entry_index,
         "Changes opens at its Host Conflicts section");
  {
    const std::vector<std::string> labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
    const auto header = std::ranges::find_if(
        labels, [](const std::string& label) { return label.starts_with("Host Conflicts"); });
    Expect(header != labels.end() &&
               WorkspaceShellTestAccess::SidebarScrollRow(shell) == std::distance(labels.begin(), header),
           "the section's header is the first row shown, so its files are on screen: scroll " +
               std::to_string(WorkspaceShellTestAccess::SidebarScrollRow(shell)) + " header " +
               std::to_string(std::distance(labels.begin(), header)) + " of " + std::to_string(labels.size()));
  }
  const auto row_ids = [&]() {
    std::string ids;
    for (const auto& item : rows()) {
      ids += " " + item.id + "=" + item.label;
    }
    return ids;
  };
  Expect(rows().size() == 7 && rows()[0].id == "@select-all" && rows()[0].label == "Select all" &&
             rows()[1].id == "@keep-local" && rows()[2].id == "@take-remote" && rows()[3].id == "@merge" &&
             rows()[4].id == "a.txt" && rows()[4].label == "[ ] a.txt" && rows()[5].id == "b.txt" &&
             rows()[6].id == "c.txt",
         "four action rows, then the three files unticked:" + row_ids());
  Expect(rows()[1].detail == "tick files first" && rows()[4].detail == "changed on both sides",
         "the actions say they need a tick: " + rows()[1].detail + " / " + rows()[4].detail);
  const auto header_screen_row = [&]() {
    const std::vector<std::string> labels = WorkspaceShellTestAccess::GitSidebarLineLabels(shell);
    const auto header = std::ranges::find_if(
        labels, [](const std::string& label) { return label.starts_with("Host Conflicts"); });
    return static_cast<int>(std::distance(labels.begin(), header)) - WorkspaceShellTestAccess::SidebarScrollRow(shell);
  };
  const int header_row_before_tick = header_screen_row();
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, rows()[4].entry_index), "Enter on a.txt is taken");
  Expect(rows().size() == 7 && rows()[4].label == "[x] a.txt" && rows()[0].detail == "1 of 3 selected" &&
             rows()[1].detail == "overwrites remote: 1 file",
         "a.txt is ticked and counted:" + row_ids());
  Expect(header_screen_row() == header_row_before_tick,
         "the tick leaves the section where it was on screen: row " + std::to_string(header_row_before_tick) +
             " -> " + std::to_string(header_screen_row()));
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, rows()[5].entry_index), "Enter on b.txt is taken");
  Expect(rows()[5].label == "[x] b.txt" && rows()[0].detail == "2 of 3 selected", "b.txt too:" + row_ids());
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, rows()[1].entry_index), "Keep Local is taken");
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "a.txt") == "mine a\n" && ReadFile(host_root / "b.txt") == "mine b\n" &&
                      row_with_key(summary_key) == nullptr && own_rows() == 1 &&
                      row_with_key("remote.conflict." + (mirror / "c.txt").string()) != nullptr;
             },
        "the host takes the two; the one left has its own row and the counted row is gone");
  Expect(rows().size() == 5 && rows()[4].id == "c.txt" && rows()[4].label == "[ ] c.txt" &&
             rows()[0].detail == "0 of 1 selected",
         "the view follows: one file left, its tick gone with the settled ones:" + row_ids());
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, rows()[0].entry_index), "Select all is taken");
  Expect(rows().size() == 5 && rows()[0].label == "Clear selection" && rows()[4].label == "[x] c.txt",
         "every file is ticked and the row offers to clear:" + row_ids());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve-all " + mirror.string() + " remote"),
         "Take All Remote is accepted");
  Await([&] {
               Pump(shell);
               return ReadFile(mirror / "c.txt") == "agent c.txt\n" && own_rows() == 0 && rows().empty();
             },
        [&] { return "the mirror takes the host's c.txt; no row and no conflict is left:" + row_ids(); });
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-resolve-all remote"),
         "with nothing in conflict the command is rejected");
  RemoveFakeMaster(target);
}

std::uint16_t ProcessPortBase(std::uint16_t range_start) {
  static std::map<std::uint16_t, std::uint16_t> claimed;
  if (const auto known = claimed.find(range_start); known != claimed.end()) {
    return known->second;
  }
  constexpr unsigned kRangeWidth = 20;
  constexpr unsigned kRanges = 100;
  for (unsigned range = 0; range < kRanges; ++range) {
    const auto base = static_cast<std::uint16_t>(range_start + range * kRangeWidth);
    const std::string lock = "/tmp/microide-test-ports-" + std::to_string(base) + ".lock";
    const int fd = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      claimed.emplace(range_start, base);
      return base;
    }
    if (fd >= 0) {
      ::close(fd);
    }
  }
  Expect(false, "every test port range from " + std::to_string(range_start) + " is held by another process");
  return range_start;
}

std::pair<int, std::uint16_t> BindOnAChosenPort(std::uint16_t from) {
  for (std::uint32_t port = from; port < 32000; ++port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
      return {fd, static_cast<std::uint16_t>(port)};
    }
    if (fd >= 0) {
      ::close(fd);
    }
  }
  return {-1, 0};
}

std::pair<int, std::uint16_t> ListenOnAChosenPort(std::uint16_t from) {
  for (std::uint32_t port = from; port < 32000; ++port) {
    auto [fd, bound] = BindOnAChosenPort(static_cast<std::uint16_t>(port));
    if (fd < 0) {
      return {-1, 0};
    }
    if (::listen(fd, 1) == 0) {
      return {fd, bound};
    }
    ::close(fd);
    port = bound;
  }
  return {-1, 0};
}

bool TerminalShows(terminal::TerminalSession& session, std::string_view text) {
  constexpr std::size_t kLines = 200;
  const std::size_t count = session.LineCount();
  for (const terminal::TerminalLine& line : session.SnapshotLineRange(count > kLines ? count - kLines : 0, kLines)) {
    std::string shown;
    for (const terminal::TerminalCell& cell : line.cells) {
      shown += cell.DisplayText();
    }
    if (shown.find(text) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void PrintBannerOnTheHost(WorkspaceShell& shell, terminal::TerminalSession& session, std::uint16_t port) {
  session.SendBytes("printf '  Local:   http://localhost:%s/\\n' " + std::to_string(port) + "\r");
  const std::string banner = "localhost:" + std::to_string(port) + "/";
  Await([&] {
               Pump(shell);
               return TerminalShows(session, banner);
             },
        "the host terminal printed " + banner);
}

void TestMentionsLocalPortReadsADevServersBanner() {
  using workspace::RemoteHostService;
  Expect(RemoteHostService::MentionsLocalPort("  Local:   http://localhost:5173/", 5173), "Vite's banner");
  Expect(RemoteHostService::MentionsLocalPort("Listening on 0.0.0.0:8000", 8000), "any-address");
  Expect(RemoteHostService::MentionsLocalPort("http://127.0.0.1:3000", 3000), "loopback v4");
  Expect(RemoteHostService::MentionsLocalPort("serving at http://[::1]:9000/x", 9000), "loopback v6");
  Expect(!RemoteHostService::MentionsLocalPort("http://localhost:51730/", 5173), "not a prefix of a longer port");
  Expect(!RemoteHostService::MentionsLocalPort("http://example.com:5173/", 5173), "not another host");
  Expect(!RemoteHostService::MentionsLocalPort("port 5173 is busy", 5173), "not a bare number");
}

void TestAPortTheProjectsTerminalPrintedIsTheProjects() {
  FakeSshHost host;
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "true"),
         "automatic forwards on, the default source");
  const std::filesystem::path host_root = host.home / "src" / "printed";
  WriteFile(host_root / "a.txt", "a\n");
  const std::string target = "dev@fake-printed-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "connect");
  const auto pump_until = [&](auto predicate, std::string_view what) {
    Await(
        [&] {
          Pump(shell);
          return predicate();
        },
        what);
  };
  terminal::TerminalSession& terminal = WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
  pump_until([&] { return WorkspaceShellTestAccess::RemoteHosts(shell).PortsWatched(target) &&
                                 terminal.running() && terminal.is_host_terminal(); },
      "connected, ports watched, the project's host terminal up");
  const auto forwarded = [&](std::uint16_t port) {
    return WorkspaceShellTestAccess::RemoteHosts(shell).CommandText(target, "port:" + std::to_string(port)).has_value();
  };
  auto [server, port] = BindOnAChosenPort(ProcessPortBase(23000));
  Expect(server >= 0, "a free port");
  PrintBannerOnTheHost(shell, terminal, port);
  Expect(::listen(server, 1) == 0, "the server listens");
  auto [unprinted, unprinted_port] = ListenOnAChosenPort(static_cast<std::uint16_t>(port + 1));
  Expect(unprinted >= 0, "and a listener nobody printed");
  pump_until([&] { return forwarded(port); }, "the printed one is forwarded as the project's");
  pump_until([&] { return WorkspaceShellTestAccess::RemoteHosts(shell).WaitsForItsBanner(target, unprinted_port); },
             "the host's sample finds the unprinted one, and it waits for its banner");
  Expect(!forwarded(unprinted_port), "the unprinted one is left alone");
  ::close(server);
  ::close(unprinted);
}

int BindSharingThePort(std::uint16_t port) {
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  const int on = 1;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  if (fd < 0 || ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on)) != 0 ||
      ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    if (fd >= 0) {
      ::close(fd);
    }
    return -1;
  }
  return fd;
}

std::pair<int, std::uint16_t> BindSharingAChosenPort(std::uint16_t from) {
  for (std::uint32_t port = from; port < 32000; ++port) {
    if (const int fd = BindSharingThePort(static_cast<std::uint16_t>(port)); fd >= 0) {
      return {fd, static_cast<std::uint16_t>(port)};
    }
  }
  return {-1, 0};
}

struct PrintedPortHost {
  FakeSshHost host;
  WorkspaceShell shell;
  std::string target = "dev@fake-restart-" + std::to_string(::getpid());
  terminal::TerminalSession* terminal = nullptr;

  void Connect() {
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "true"),
           "automatic forwards on, the default source");
    const std::filesystem::path host_root = host.home / "src" / "restart";
    WriteFile(host_root / "a.txt", "a\n");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
           "connect");
    terminal = &WorkspaceShellTestAccess::TerminalTabSession(shell, 0);
    PumpUntil([&] { return WorkspaceShellTestAccess::RemoteHosts(shell).PortsWatched(target) &&
                                  terminal->running() && terminal->is_host_terminal(); },
        "connected, ports watched, the project's host terminal up");
  }

  void PumpUntil(const std::function<bool()>& predicate, std::string_view what) {
    Await(
        [&] {
          Pump(shell);
          return predicate();
        },
        what);
  }

  void AwaitAListenerPrintedAfter(std::uint16_t port) {
    auto [later, later_port] = BindSharingAChosenPort(static_cast<std::uint16_t>(port + 1));
    Expect(later >= 0 && ::listen(later, 1) == 0, "a later program listens");
    Print(later_port);
    PumpUntil([&] { return Forwarded(later_port) && Announced(later_port); },
              "a listener printed later is forwarded and announced: the samples and banners before it were all decided");
    ::close(later);
  }

  void Print(std::uint16_t port) { PrintBannerOnTheHost(shell, *terminal, port); }

  bool Forwarded(std::uint16_t port) {
    return WorkspaceShellTestAccess::RemoteHosts(shell).CommandText(target, "port:" + std::to_string(port)).has_value();
  }

  bool Announced(std::uint16_t port) {
    const std::string key = "remote.forward." + target + "." + std::to_string(port);
    return std::ranges::any_of(WorkspaceShellTestAccess::ActiveNotifications(shell),
                               [&key](const auto& row) { return row.key == key; });
  }
};

void TestAListenerThatReplacesOneFromBeforeTheConnectionIsDecided() {
  PrintedPortHost fixture;
  auto [before, port] = BindSharingAChosenPort(static_cast<std::uint16_t>(ProcessPortBase(23000) + 10));
  Expect(before >= 0 && ::listen(before, 1) == 0, "a dev server listens before the connection");
  fixture.Connect();
  fixture.AwaitAListenerPrintedAfter(port);
  Expect(!fixture.Forwarded(port), "a port listening at connect is left alone");
  const int after = BindSharingThePort(port);
  Expect(after >= 0, "the dev server restarts on the same port");
  fixture.Print(port);
  Expect(::listen(after, 1) == 0, "and listens again, having printed where");
  ::close(before);
  fixture.PumpUntil([&] { return fixture.Forwarded(port); },
      "the listener that replaced the one from before the connection is forwarded as the project's");
  ::close(after);
}

void TestARestartOfAForwardedPortKeepsItsForwardSilently() {
  PrintedPortHost fixture;
  fixture.Connect();
  auto [first, port] = BindSharingAChosenPort(static_cast<std::uint16_t>(ProcessPortBase(23000) + 15));
  Expect(first >= 0, "a dev server binds its port");
  fixture.Print(port);
  Expect(::listen(first, 1) == 0, "and listens, having printed where");
  fixture.PumpUntil([&] { return fixture.Forwarded(port) && fixture.Announced(port); },
      "it is forwarded and announced");
  (void)WorkspaceShellTestAccess::ExpireNotificationsAt(fixture.shell, std::numeric_limits<std::uint64_t>::max());
  Expect(!fixture.Announced(port), "the announcement is gone");
  for (int restart = 0; restart < 3; ++restart) {
    const int next = BindSharingThePort(port);
    Expect(next >= 0 && ::listen(next, 1) == 0, "the dev server restarts on its port");
    fixture.Print(port);
    ::close(first);
    first = next;
    fixture.AwaitAListenerPrintedAfter(port);
    Expect(fixture.Forwarded(port), "the forward is kept through restart " + std::to_string(restart + 1));
    Expect(!fixture.Announced(port), "and nothing is shown for it");
  }
  ::close(first);
}

void TestAPortThatListensBeforeItsBannerIsForwardedWhenPrinted() {
  PrintedPortHost fixture;
  fixture.Connect();
  auto [server, port] = BindSharingAChosenPort(static_cast<std::uint16_t>(ProcessPortBase(23000) + 5));
  Expect(server >= 0 && ::listen(server, 1) == 0, "a dev server listens before it prints where");
  fixture.PumpUntil([&] { return WorkspaceShellTestAccess::RemoteHosts(fixture.shell).WaitsForItsBanner(
                                            fixture.target, port); },
      "the host's sample finds it, and it waits for its banner");
  Expect(!fixture.Forwarded(port), "unprinted, it is not forwarded yet");
  fixture.Print(port);
  fixture.PumpUntil([&] { return fixture.Forwarded(port) && fixture.Announced(port); },
      "once the project's terminal prints it, it is forwarded as the project's and announced");
  Expect(!WorkspaceShellTestAccess::RemoteHosts(fixture.shell).WaitsForItsBanner(fixture.target, port),
         "and no longer waits");
  ::close(server);
}

void TestAPortWaitingForItsBannerIsForgottenWhenItStopsListening() {
  PrintedPortHost fixture;
  fixture.Connect();
  auto [server, port] = BindSharingAChosenPort(static_cast<std::uint16_t>(ProcessPortBase(23000) + 18));
  Expect(server >= 0 && ::listen(server, 1) == 0, "a program listens and prints nothing");
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(fixture.shell);
  fixture.PumpUntil([&] { return hosts.WaitsForItsBanner(fixture.target, port); },
      "it waits for its banner");
  ::close(server);
  fixture.PumpUntil([&] { return !hosts.WaitsForItsBanner(fixture.target, port); },
      "once it stops listening it is forgotten");
  fixture.Print(port);
  fixture.AwaitAListenerPrintedAfter(port);
  Expect(!fixture.Forwarded(port), "and a later banner forwards nothing that is not listening");
}

void TestTwoProjectsOnAHostSubscribeToItsPortsOnceEach() {
  PrintedPortHost fixture;
  const CounterDelta subscriptions(util::PerfCounterId::RemotePortSubscriptions);
  fixture.Connect();
  const std::filesystem::path second = fixture.host.home / "src" / "second";
  WriteFile(second / "b.txt", "b\n");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             fixture.shell, "remote-open " + fixture.target + ":" + second.string()),
         "a second project on the same host");
  fixture.PumpUntil([&] { return subscriptions() == 2; },
      "each connection subscribes to the host's ports");
  const std::filesystem::path first = fixture.host.home / "src" / "restart";
  for (const std::string text : {"once\n", "twice\n", "thrice\n"}) {
    for (const std::filesystem::path& file : {first / "a.txt", second / "b.txt"}) {
      const std::filesystem::path mirrored =
          project::ProjectId::ForRemote(fixture.target, file.parent_path().string()).IoRoot() / file.filename();
      WriteFile(file, text);
      fixture.PumpUntil([&] { return Holds(mirrored, text); },
          "a change on the host reaches its project");
    }
  }
  const auto [listener, port] = BindSharingAChosenPort(static_cast<std::uint16_t>(ProcessPortBase(23000) + 21));
  Expect(listener >= 0 && WorkspaceShellTestAccess::RemoteHosts(fixture.shell).ForwardPort(fixture.target, port),
         "a job queued behind whatever the switches asked for");
  fixture.PumpUntil([&] { return fixture.Forwarded(port); }, "and done");
  ::close(listener);
  Expect(subscriptions() == 2, "and not again: " + std::to_string(subscriptions()));
}

void TestAPortThatStartsListeningIsForwarded() {
  FakeSshHost host;
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports", "true"),
         "automatic forwards on");
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports_source", "any"),
         "of any program on the host, to start with");
  const std::filesystem::path host_root = host.home / "src" / "ports";
  WriteFile(host_root / "a.txt", "a\n");
  const std::string target = "dev@fake-ports-" + std::to_string(::getpid());
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "connect");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::RemoteHosts(shell).PortsWatched(target);
             },
        "connected, and the host's ports are watched");
  const auto row_for = [&](std::uint16_t port) -> const workspace::NotificationService::Notification* {
    const std::string key = "remote.forward." + target + "." + std::to_string(port);
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == key) {
        return &row;
      }
    }
    return nullptr;
  };
  const auto announced = [&](std::uint16_t port) {
    const auto* row = row_for(port);
    return row != nullptr && row->message.find("is available at localhost:") != std::string::npos;
  };
  const auto forwarded = [&](std::uint16_t port) {
    return WorkspaceShellTestAccess::RemoteHosts(shell).CommandText(target, "port:" + std::to_string(port)).has_value();
  };
  const auto pump_until = [&](auto predicate, auto&& what) {
    Await(
        [&] {
          Pump(shell);
          return predicate();
        },
        what);
  };

  auto [fd, port] = ListenOnAChosenPort(ProcessPortBase(20000));
  Expect(fd >= 0, "a dev server starts listening on the host");
  pump_until([&] { return announced(port); }, "it is forwarded and announced");
  ::close(fd);
  pump_until([&] { return row_for(port) == nullptr && !forwarded(port); },
      [&] {
           return std::string("when it stops listening the automatic forward goes, quietly (row ") +
                  (row_for(port) != nullptr ? "still shown" : "gone") + ", forward " +
                  (forwarded(port) ? "still registered" : "gone") + ")";
         });
  auto [again, again_port] = ListenOnAChosenPort(port);
  Expect(again >= 0 && again_port == port, "the dev server restarts on its port");
  pump_until([&] { return forwarded(port); }, "its forward is made again");
  Expect(row_for(port) == nullptr, "without a second row");
  ::close(again);

  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports_source", "project"),
         "back to the default");
  auto [stranger, stranger_port] = ListenOnAChosenPort(static_cast<std::uint16_t>(port + 1));
  Expect(stranger >= 0, "a program of no project starts listening");
  const auto spawn_listener = [&](platform::AsyncSubprocess& process, std::uint16_t from) -> std::uint16_t {
    Expect(WorkspaceShellTestAccess::ProjectLauncher(shell).StartAsync(
               process,
               {"python3", "-c",
                "import socket,sys,time\ns=socket.socket()\np=int(sys.argv[1])\n"
                "while True:\n"
                "  try:\n    s.bind(('127.0.0.1',p)); break\n"
                "  except OSError:\n    p+=1\n"
                "s.listen()\nprint(s.getsockname()[1],flush=True)\ntime.sleep(60)",
                std::to_string(from)},
               WorkspaceShellTestAccess::ProjectRoot(shell), {}),
           "the project starts a listener on the host");
    std::string printed;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (printed.find('\n') == std::string::npos && std::chrono::steady_clock::now() < deadline) {
      const std::optional<std::string> chunk = process.Read(64, 200);
      if (!chunk.has_value()) {
        break;
      }
      printed += *chunk;
    }
    const auto port = util::ParseInt(util::TrimAsciiWhitespaceView(printed));
    Expect(port.has_value() && *port > 0 && *port < 65536, "the listener says which port it holds: " + printed);
    return port.has_value() ? static_cast<std::uint16_t>(*port) : std::uint16_t{0};
  };
  platform::AsyncSubprocess ephemeral;
  (void)spawn_listener(ephemeral, 0);
  platform::AsyncSubprocess dev_server;
  const std::uint16_t chosen = spawn_listener(dev_server, static_cast<std::uint16_t>(stranger_port + 1));
  pump_until([&] {
           const auto* row = row_for(chosen);
           return row != nullptr && row->message.find(" on " + target + " in ports is available at localhost:") !=
                                        std::string::npos;
         },
      "the project's dev server is forwarded and announced as the project's");
  Expect(!forwarded(stranger_port) && row_for(stranger_port) == nullptr,
         "a listener no project started is not forwarded");
  std::ifstream range_file("/proc/sys/net/ipv4/ip_local_port_range");
  std::uint32_t low = 32768;
  std::uint32_t high = 60999;
  range_file >> low >> high;
  std::string ephemeral_rows;
  for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
    const std::string prefix = "remote.forward." + target + ".";
    if (!row.key.starts_with(prefix)) {
      continue;
    }
    const auto row_port = util::ParseInt(std::string_view(row.key).substr(prefix.size()));
    if (row_port.has_value() && static_cast<std::uint32_t>(*row_port) >= low &&
        static_cast<std::uint32_t>(*row_port) <= high) {
      ephemeral_rows += " | " + row.key + ": " + row.message;
    }
  }
  Expect(ephemeral_rows.empty(), "nor is the project's ephemeral one (range " + std::to_string(low) + "-" +
                                     std::to_string(high) + "):" + ephemeral_rows);
  dev_server.Shutdown(1000);
  ephemeral.Shutdown(1000);
  ::close(stranger);
  pump_until([&] { return !forwarded(chosen); }, "the dev server's forward goes with it");

  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "remote.auto_forward_ports_notify", "false"),
         "announcements off");
  platform::AsyncSubprocess quiet_server;
  const std::uint16_t quiet = spawn_listener(quiet_server, static_cast<std::uint16_t>(chosen + 1));
  pump_until([&] { return forwarded(quiet); }, "the project's dev server is forwarded");
  Expect(row_for(quiet) == nullptr, "with no row");
  quiet_server.Shutdown(1000);
  RemoveFakeMaster(target);
}

void TestProjectHomeStatusBlockFollowsTheConnection() {
  using State = project::remote::RemoteHostSession::State;
  using Stage = editor::WelcomeStageState;
  project::remote::MirrorSyncEngine::Status sync;
  const auto block = [&](State state, std::string error = {}) {
    return workspace::RemoteHostService::StatusBlock(
        "box", "/srv/app", project::remote::RemoteHostSession::Status{.state = state, .message = {}, .error = error},
        sync, "2.13.0");
  };
  const editor::WelcomeRemoteStatus failed = block(State::Offline, "Connection refused");
  Expect(failed.heading == "box:/srv/app" && failed.stages.size() == 1 && failed.stages[0].state == Stage::Failed &&
             failed.retry && failed.detail.empty(),
         "a failure offers Retry and leaves its text to the banner: '" + failed.detail + "'");
  Expect(failed.link_down && failed.link_error == "Connection refused", "the link is down, and the banner says why");
  const editor::WelcomeRemoteStatus left = block(State::Disconnected);
  Expect(!left.link_down, "a disconnect the user asked for raises no banner");
  Expect(left.stages.size() == 1 && left.stages[0].text == "disconnected", "and reads disconnected");
  const editor::WelcomeRemoteStatus stopped = workspace::RemoteHostService::StatusBlock(
      "box", "/srv/app",
      project::remote::RemoteHostSession::Status{
          .state = State::Disconnected, .message = "You stopped the server; Reconnect starts it", .error = {}},
      sync, "2.13.0");
  Expect(stopped.stages.size() == 1 && stopped.stages[0].text == "You stopped the server; Reconnect starts it" &&
             stopped.retry && !stopped.link_down,
         "a disconnect for a stopped server says what brings it back, and raises no banner");
  Expect(block(State::Offline).link_down, "an offline host does, with or without an error");
  const editor::WelcomeRemoteStatus starting = block(State::StartingServer);
  Expect(starting.stages.size() == 2 && starting.stages[0].state == Stage::Done &&
             starting.stages[1].state == Stage::Active && !starting.retry,
         "connected, the server starting");
  sync.files = 10;
  sync.absent = 7;
  const editor::WelcomeRemoteStatus syncing = block(State::Ready);
  Expect(syncing.stages.size() == 3 && syncing.stages[1].text == "server 2.13.0" &&
             syncing.stages[2].text == "syncing 3 / 10 files" &&
             syncing.stages[2].state == Stage::Active,
         "a first sync's progress: '" + (syncing.stages.size() == 3 ? syncing.stages[2].text : std::string()) + "'");
  sync.passes_completed = 1;
  sync.absent = 0;
  sync.dirty = 2;
  const editor::WelcomeRemoteStatus synced = block(State::Ready);
  Expect(synced.stages.size() == 3 && synced.stages[2].text == "synced 10 files · 2 unsent" &&
             synced.stages[2].state == Stage::Done,
         "then what it holds and what is not on the host yet");
}

void TestRemoveMirrorDimsForAMirrorDeletedOutsideTheEditor() {
  TemporaryDirectory homes;
  const ScopedEnvVar state("XDG_STATE_HOME", (homes.path() / "state").string());
  const ScopedEnvVar config("XDG_CONFIG_HOME", (homes.path() / "config").string());
  const ScopedEnvVar data("XDG_DATA_HOME", (homes.path() / "data").string());
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "gone";
  WriteFile(host_root / "a.txt", "a\n");
  const std::string target = "dev@fake-gone-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteRemoveMirror),
         "no recents, no mirror: dimmed");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "a.txt");
             },
        "the mirror fills");
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteRemoveMirror),
         "an open project's mirror is not removable: dimmed");
  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteRemoveMirror);
             },
        "closed, its mirror is removable");
  for (int attempt = 0; attempt < 100 && std::filesystem::exists(mirror.parent_path()); ++attempt) {
    std::error_code ignored;
    std::filesystem::remove_all(mirror.parent_path(), ignored);
  }
  Expect(!std::filesystem::exists(mirror.parent_path()), "the mirror is gone from disk");
  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteRemoveMirror), "the row runs");
  Expect(WorkspaceShellTestAccess::QuickPick(shell).items.empty(), "the pick finds nothing to remove");
  SDL_Event escape{};
  escape.type = SDL_EVENT_KEY_DOWN;
  escape.key.key = SDLK_ESCAPE;
  (void)shell.HandleEvent(escape);
  Expect(!WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteRemoveMirror),
         "and the row dims, the recents unchanged");
  RemoveFakeMaster(target);
}

void TestRemoveMirrorDeletesAClosedMirrorAndKeepsUnsentSaves() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::string target = "dev@fake-remove-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell,
                                                      "remote-open " + target + ":" + host_root.string()),
         "the remote project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c") && MirrorIsSynced(shell);
             },
        "the mirror fills from the host");
  const std::weak_ptr<const platform::ProcessLauncher> launcher = WorkspaceShellTestAccess::SharedProjectLauncher(shell);
  auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-remove-mirror " + mirror.string());
  Expect(!outcome.ok && outcome.error.find("close the project first") != std::string::npos,
         "an open project's mirror is not removed under it: " + outcome.error);
  Expect(std::filesystem::exists(mirror / "main.c"), "and nothing was deleted");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect"), "disconnect");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote)
                          .find("disconnected") != std::string::npos;
             },
        "disconnected");
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// offline\n");
  ExpectSavedLocally(shell, 0, "the offline save succeeds locally");
  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Await([&] {
               Pump(shell);
               return !WorkspaceShellTestAccess::StatusBarSegmentVisible(shell, StatusBarSegmentId::Remote);
             },
        "the project is closed");

  Expect(WorkspaceShellTestAccess::IsActionEnabled(shell, ActionId::RemoteRemoveMirror),
         "Remove Mirror is available for a closed remote project");
  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteRemoveMirror), "the menu row runs");
  {
    const auto& pick = WorkspaceShellTestAccess::QuickPick(shell);
    const bool listed = std::any_of(pick.items.begin(), pick.items.end(), [&](const auto& item) {
      return item.value.starts_with("remote-remove-mirror ") && item.value.find(mirror.string()) != std::string::npos &&
             item.secondary_label.starts_with(target + ":") && item.secondary_label.ends_with("/src/app");
    });
    Expect(WorkspaceShellTestAccess::OverlayVisible(shell) && pick.title == "Remove Mirror" && listed,
           "Remove Mirror… lists the closed mirror among " + std::to_string(pick.items.size()));
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  }
  Expect(WorkspaceShellTestAccess::ExecuteMenuAction(shell, ActionId::RemoteOpenFolder),
         "Open Folder on Host runs from the menu");
  {
    const auto& pick = WorkspaceShellTestAccess::QuickPick(shell);
    Expect(WorkspaceShellTestAccess::OverlayVisible(shell) && pick.title == "Open Folder on Host" &&
               pick.items.size() >= 2 && pick.items.front().primary_label == "app" &&
               pick.items.front().secondary_label == target + ":" + (host_root.string()) &&
               pick.items.front().value == "remote-open " + workspace::QuoteCommandArg(target + ":" + host_root.string()) &&
               pick.items.back().value == "remote-open",
           "it lists the recent remote folder first and ends with typing one in, among " +
               std::to_string(pick.items.size()));
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  }
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open") &&
             WorkspaceShellTestAccess::PromptSurfaceVisible(shell),
         "the pick's last row, remote-open without a folder, opens the host and folder prompt");
  {
    SDL_Event escape{};
    escape.type = SDL_EVENT_KEY_DOWN;
    escape.key.key = SDLK_ESCAPE;
    (void)shell.HandleEvent(escape);
  }
  const std::string removal_key = "remote.remove-mirror." + mirror.string();
  const auto removal_said = [&](workspace::NotificationService::Tone tone, std::string_view text,
                                const std::function<std::string()>& describe) {
    Await(
        [&] {
          Pump(shell);
          const auto* row = FindRow(shell, removal_key);
          return row != nullptr && row->tone == tone && row->message.find(text) != std::string::npos;
        },
        describe);
  };
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-remove-mirror " + mirror.string());
  Expect(outcome.ok, "the removal is taken without the window waiting on the disk: " + outcome.error);
  removal_said(workspace::NotificationService::Tone::Warning, "1 change that never reached",
      [&] { return "a mirror with an unsent save is kept, and the refusal names the count: " + WhatTheShellSaid(shell); });
  Expect(FindRow(shell, removal_key)->message.find("discard") != std::string::npos,
         "and says how to remove it anyway: " + WhatTheShellSaid(shell));
  Expect(std::filesystem::exists(mirror / "main.c"), "the mirror is still there");

  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(
      shell, "remote-remove-mirror " + mirror.string() + " discard");
  Expect(outcome.ok, "with discard the removal is taken: " + outcome.error);
  removal_said(workspace::NotificationService::Tone::Info, "Removed the mirror of",
               [&] { return "and the mirror is removed: " + WhatTheShellSaid(shell); });
  Expect(!std::filesystem::exists(mirror.parent_path()),
         "the tree and its metadata are gone: " + mirror.parent_path().string());
  Expect(!launcher.expired(), "a git command or search still running through the launcher keeps a live one");
  {
    std::error_code ignored;
    std::size_t left = 0;
    for (const auto& entry : std::filesystem::directory_iterator(mirror.parent_path().parent_path(), ignored)) {
      left += entry.path().filename().string().find(util::kTemporaryStagingMarker) != std::string::npos ? 1 : 0;
    }
    Expect(left == 0, "nothing of it is left set aside: " + std::to_string(left));
  }
  const auto& recents = WorkspaceShellTestAccess::RecentProjects(shell);
  Expect(std::none_of(recents.begin(), recents.end(),
                      [&](const project::ProjectId& id) { return id.IoRoot() == mirror; }),
         "and the recents list no longer offers it");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(shell, "remote-remove-mirror " + mirror.string());
  Expect(!outcome.ok && outcome.error.find("not the mirror") != std::string::npos,
         "a path that is not a mirror is refused by name: " + outcome.error);
}

void TestARemoteProjectIsOpenInOneWindowAtATime() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::string target = "dev@fake-windows-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  WorkspaceShell first;
  PointAtFakeHost(first, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(first, open), "the first window opens the project");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(first);
  Await([&] {
               Pump(first);
               return std::filesystem::exists(mirror / "main.c");
             },
        "its mirror fills");

  WorkspaceShell second;
  PointAtFakeHost(second, host);
  const std::string_view why = "it is open in another microide window";
  auto outcome = WorkspaceShellTestAccess::ExecuteControlCommand(second, open);
  Expect(!outcome.ok && outcome.error.find(why) != std::string::npos,
         "the second window is refused by name: " + outcome.error);
  Expect(!WorkspaceShellTestAccess::OpenProjectTabWithLocality(second, mirror, {}),
         "and by the mirror's path, as recents and a restored session open it");
  Expect(WhatTheShellSaid(second).find(why) != std::string::npos, "saying why: " + WhatTheShellSaid(second));
  Expect(!WorkspaceShellTestAccess::RemoteHosts(second).IsRemoteProject(mirror), "it holds no project of it");
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(second, "remote-remove-mirror " + mirror.string() + " discard");
  Expect(outcome.ok, "a removal is taken: " + outcome.error);
  Await([&] {
               Pump(second);
               const auto* row = FindRow(second, "remote.remove-mirror." + mirror.string());
               return row != nullptr && row->message.find(why) != std::string::npos;
             },
        [&] { return "and refused while the first window has the project open: " + WhatTheShellSaid(second); });
  Expect(ReadFile(mirror / "main.c") == "int main(void) { return 0; }\n", "the first window's mirror is untouched");

  WorkspaceShellTestAccess::CloseProject(first, 0);
  Await([&] {
               Pump(first);
               Pump(second);
               return WorkspaceShellTestAccess::ExecuteCommandLine(second, open);
             },
        [&] { return "closing the project in the first window, still running, lets the second open it: " +
             WhatTheShellSaid(second); });
  outcome = WorkspaceShellTestAccess::ExecuteControlCommand(first, open);
  Expect(!outcome.ok && outcome.error.find(why) != std::string::npos, "now the first is refused: " + outcome.error);
  RemoveFakeMaster(target);
}

void ReopenRightAfterClosingWithAnUnsentSave(bool connected) {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const std::string target = "dev@fake-reopen-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return MirrorIsSynced(shell) && std::filesystem::exists(mirror / "main.c") &&
                      ReadFile(mirror / "main.c") == "int x;\n";
             },
        "its mirror fills");
  if (!connected) {
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect"), "disconnect");
    Await([&] {
                 Pump(shell);
                 return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote)
                            .find("disconnected") != std::string::npos;
               },
          "disconnected");
  }
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// unsent\n");
  ExpectSavedLocally(shell, 0, "the save succeeds locally");
  for (int round = 0; round < 3; ++round) {
    WorkspaceShellTestAccess::CloseProject(shell, 0);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open),
           "closed and reopened at once, it is not refused as open elsewhere: " + WhatTheShellSaid(shell));
  }
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "main.c") == "// unsent\nint x;\n";
             },
        [&] { return "the save reaches the host: '" + ReadFile(host_root / "main.c") + "' " + WhatTheShellSaid(shell); });
  RemoveFakeMaster(target);
}

void TestReopeningAProjectRightAfterClosingItKeepsAnUnsentSave() {
  ReopenRightAfterClosingWithAnUnsentSave(false);
  ReopenRightAfterClosingWithAnUnsentSave(true);
}

class PipeNobodyReads {
 public:
  explicit PipeNobodyReads(std::filesystem::path path) : path_(std::move(path)) {
    std::filesystem::remove(path_);
    Expect(::mkfifo(path_.c_str(), 0600) == 0, "a pipe takes the file's place: " + path_.string());
  }
  PipeNobodyReads(const PipeNobodyReads&) = delete;
  PipeNobodyReads& operator=(const PipeNobodyReads&) = delete;
  ~PipeNobodyReads() {
    LetWritersThrough();
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }

  void LetWritersThrough() {
    if (!reader_.IsValid()) {
      reader_.Reset(::open(path_.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
    }
  }

 private:
  std::filesystem::path path_;
  util::UniqueFd reader_;
};

void TestOnlyQuittingWaitsForAHeldTableSaveAndOnlyItsBudget() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  constexpr int kFiles = 12;
  for (int i = 0; i < kFiles; ++i) {
    WriteFile(host_root / ("f" + std::to_string(i) + ".c"), "int x;\n");
  }
  const std::string target = "dev@fake-held-save-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  TemporaryDirectory local_project;
  WriteFile(local_project.path() / "local.txt", "local\n");
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, local_project.path()), "a local project opens");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the remote project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               for (int i = 0; i < kFiles; ++i) {
                 const std::filesystem::path file = mirror / ("f" + std::to_string(i) + ".c");
                 if (!std::filesystem::exists(file) || ReadFile(file) != "int x;\n") {
                   return false;
                 }
               }
               return true;
             },
        "its mirror fills");
  WorkspaceShellTestAccess::RemoteHosts(shell).SettleForQuit();

  const std::filesystem::path meta = mirror.parent_path() / "meta";
  PipeNobodyReads held_save(meta / "state.log");
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  const auto quit_gives_up = [&] {
    workspace::RemoteHostServiceTestAccess::SetQuitBudget(hosts, std::chrono::milliseconds(1));
    hosts.SettleForQuit();
    workspace::RemoteHostServiceTestAccess::SetQuitBudget(hosts, std::chrono::hours(1));
  };
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "f0.c");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// held\n");
  ExpectSavedLocally(shell, 0, "the save succeeds locally");
  quit_gives_up();

  WorkspaceShellTestAccess::CloseTab(shell, 0);
  (void)WorkspaceShellTestAccess::SwitchProject(shell, 0);
  (void)WorkspaceShellTestAccess::SwitchProject(shell, 1);
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == mirror, "the remote project is active again");
  WorkspaceShellTestAccess::CloseProject(shell, 1);
  {
    project::remote::MirrorLock other_window(meta);
    std::string error;
    Expect(other_window.Take(&error) == project::remote::MirrorLock::Result::HeldElsewhere,
           "the closed project still holds its mirror: its save is not done");
  }
  quit_gives_up();
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the reopen is accepted: " + WhatTheShellSaid(shell));
  WorkspaceShellTestAccess::CloseProject(shell, 1);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open),
         "the second reopen is accepted: " + WhatTheShellSaid(shell));
  quit_gives_up();
  WorkspaceShellTestAccess::CloseProject(shell, 1);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open),
         "it opens again after a quit that ended its session: " + WhatTheShellSaid(shell));
  held_save.LetWritersThrough();
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "f0.c") == "// held\nint x;\n";
             },
        [&] { return "once the save ends, the edit is on the host: '" + ReadFile(host_root / "f0.c") + "'"; });
  RemoveFakeMaster(target);
}

void TestASaveRightBeforeOrAfterAProjectClosesReachesTheHost() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const std::string target = "dev@fake-save-close-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the project opens");
  const std::filesystem::path mirrored = WorkspaceShellTestAccess::ProjectRoot(shell) / "main.c";
  const auto host_gets = [&](const std::string& text, const std::string& what) {
    Await([&] {
                 Pump(shell);
                 return ReadFile(host_root / "main.c") == text;
               },
          [&] { return what + ": '" + ReadFile(host_root / "main.c") + "' " + WhatTheShellSaid(shell); });
  };
  Await([&] {
               Pump(shell);
               return MirrorIsSynced(shell) && std::filesystem::exists(mirrored) && ReadFile(mirrored) == "int x;\n";
             },
        "its mirror fills");
  WorkspaceShellTestAccess::OpenFile(shell, mirrored);
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path() == mirrored,
         [&] { return "the file opens: " + WhatTheShellSaid(shell); });
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 4);
  WorkspaceShellTestAccess::ActiveEditor(shell).DeleteForward();
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("y");
  (void)DispatchEvents(shell, {KeyDownEvent(SDLK_S, SDL_KMOD_CTRL)});
  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Expect(ReadFile(mirrored) == "int y;\n", "Ctrl+S and an immediate close still write the file");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "it reopens");
  host_gets("int y;\n", "a save of the same size right before the close reaches the host");

  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Expect(project::LocalFileWriteGate().WriteText(mirrored, "int z;\n", project::WriteExpectation::Anything()).ok, "a write lands after the close");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "it reopens again");
  host_gets("int z;\n", "a write of the same size the closed project never saw reaches it too");
  RemoveFakeMaster(target);
}

void TestAQuitTellsEachSessionWhenTheQuitGivesUp() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const std::string target = "dev@fake-quit-ends-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c");
             },
        "its mirror fills");
  workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
  using workspace::RemoteHostServiceTestAccess;
  Expect(RemoteHostServiceTestAccess::WhenEachSessionGivesUp(hosts) ==
             std::vector<std::optional<std::chrono::steady_clock::time_point>>{std::nullopt},
         "a session that is not ending has no time to give up at");
  constexpr auto kBudget = std::chrono::hours(1);
  RemoteHostServiceTestAccess::SetQuitBudget(hosts, kBudget);
  const auto before = std::chrono::steady_clock::now();
  hosts.SettleForQuit();
  const auto after = std::chrono::steady_clock::now();
  const auto ends = RemoteHostServiceTestAccess::WhenEachSessionGivesUp(hosts);
  Expect(ends.size() == 1 && ends.front().has_value() && *ends.front() >= before + kBudget &&
             *ends.front() <= after + kBudget,
         "the quit gives the project's session its own deadline: the flush of what is queued ends when the quit does");
  RemoveFakeMaster(target);
}

void TestQuittingRightAfterAProjectClosedWaitsForItsTable() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const std::string target = "dev@fake-quit-close-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the project opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c");
             },
        "its mirror fills");
  WorkspaceShellTestAccess::CloseProject(shell, 0);
  workspace::RemoteHostServiceTestAccess::SetQuitBudget(WorkspaceShellTestAccess::RemoteHosts(shell), std::chrono::hours(1));
  WorkspaceShellTestAccess::RemoteHosts(shell).SettleForQuit();
  project::remote::MirrorLock lock(mirror.parent_path() / "meta");
  std::string error;
  Expect(lock.Take(&error) == project::remote::MirrorLock::Result::Held,
         "the quit's save returns only once the closed project's engine has saved its table and let go: " + error);
  RemoveFakeMaster(target);
}

void TestClosingAProjectWhoseSshHangsFreesItAtOnce() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const std::filesystem::path hold = host.dir.scratch() / "hold";
  WriteFile(hold, "");
  const std::filesystem::path held = host.dir.scratch() / "held-ssh";
  WriteFile(held, "#!/bin/sh\n: > '" + hold.string() + ".waiting'\nwhile [ -e '" + hold.string() +
                      "' ]; do sleep 0.02; done\nexit 255\n");
  std::filesystem::permissions(held, std::filesystem::perms::owner_all);
  const std::string target = "dev@fake-hung-close-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  WorkspaceShell second;
  PointAtFakeHost(second, host);
  {
    WorkspaceShell first;
    PointAtFakeHost(first, host);
    Expect(WorkspaceShellTestAccess::SetSettingValueTransient(first, "remote.ssh_command", held.string()),
           "the first window's ssh hangs");
    workspace::RemoteHostServiceTestAccess::WaitForSshWithoutEnd(WorkspaceShellTestAccess::RemoteHosts(first));
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(first, open), "the project opens, connecting");
    Await([&] {
                 Pump(first);
                 return std::filesystem::exists(hold.string() + ".waiting");
               },
          "its ssh hangs");
    WorkspaceShellTestAccess::CloseProject(first, 0);
    Await([&] { return WorkspaceShellTestAccess::ExecuteCommandLine(second, open); },
          [&] { return "a second window opens it while the first's ssh still hangs: " + WhatTheShellSaid(second); });
    std::filesystem::remove(hold);
  }
  Await([&] {
               Pump(second);
               const std::filesystem::path synced = WorkspaceShellTestAccess::ProjectRoot(second) / "main.c";
               return std::filesystem::exists(synced) && ReadFile(synced) == "int x;\n";
             },
        "and it syncs there");
  RemoveFakeMaster(target);
}

void TestASaveDoesNotReplaceAHostChangeThatArrivedAfterItsCheck() {
  MirrorSession session;
  WriteFile(session.host / "a.txt", "one\n");
  session.Connect();
  session.Sync();
  project::remote::MirrorWriteGate gate(*session.store, *session.engine);
  editor::TextViewport view;
  Expect(view.OpenFile(session.Tree("a.txt")), "the mirrored file opens");
  view.InsertText("mine ");
  Expect(!view.SaveWouldOverwriteUnseenDisk(), "nothing changed under the buffer when the save starts");
  const std::optional<editor::TextViewport::PreparedSave> prepared = view.PrepareSave();
  Expect(prepared.has_value(), "the save is prepared");

  WriteFile(session.host / "a.txt", "the agent's version\n");
  session.Sync();
  Expect(ReadFile(session.Tree("a.txt")) == "the agent's version\n", "the host's change arrives before the write");

  (void)view.ApplyWrittenSave(*prepared, editor::TextViewport::WritePreparedSave(*prepared, gate));
  session.Sync();
  Expect(ReadFile(session.host / "a.txt") == "the agent's version\n",
         "the host's change is not replaced unseen: '" + ReadFile(session.host / "a.txt") + "'");
  Expect(view.dirty() && ReadFile(session.Tree("a.txt")) == "the agent's version\n",
         "the edit stays in the buffer, unsaved");
}

void TestOpenFolderOnHostEditsTheHostTree() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  Expect(std::system(("git -C '" + host_root.string() +
                      "' init -q && git -C '" + host_root.string() +
                      "' -c user.name=t -c user.email=t@t add -A && git -C '" + host_root.string() +
                      "' -c user.name=t -c user.email=t@t commit -qm init")
                         .c_str()) == 0,
         "the host folder is a repository");
  const std::string target = "dev@fake-open-" + std::to_string(::getpid());
  std::filesystem::path mirror;
  {
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":relative"),
         "a relative host path is refused");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell,
                                                      "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Expect(mirror.filename() == "app" && mirror != host_root,
         "the project is the mirror, named after the host folder: " + mirror.string());
  Expect(!WorkspaceShellTestAccess::ProjectLauncher(shell).is_local(),
         "the project's processes run on the host");
  {
    const std::string location = target + ":" + host_root.string();
    Expect(WorkspaceShellTestAccess::ProjectCatalogId(shell, 0) ==
               project::ProjectId::ForRemote(target, host_root.string()),
           "the project's id is the host folder: " + WorkspaceShellTestAccess::ProjectCatalogId(shell, 0).Location());
    Expect(WorkspaceShellTestAccess::ProjectTabDisplayTitle(shell, 0) == "app",
           "the project tab reads the host folder's name: " + WorkspaceShellTestAccess::ProjectTabDisplayTitle(shell, 0));
    Expect(WorkspaceShellTestAccess::ProjectTabTooltipLabel(shell, 0).rfind(location + "\n", 0) == 0,
           "its tooltip starts with host:/path, not the mirror path: " +
               WorkspaceShellTestAccess::ProjectTabTooltipLabel(shell, 0));
    Expect(WorkspaceShellTestAccess::ProjectLabel(shell) == "app",
           "prompts name the host folder: " + WorkspaceShellTestAccess::ProjectLabel(shell));
    SoftwareCanvas canvas(1280, 800);
    WorkspaceShellTestAccess::SetWindowSize(shell, 1280, 800);
    shell.Render(canvas.renderer(), 1280, 800);
    const std::string title = WorkspaceShellTestAccess::ControlUi(shell)["windowTitle"].AsString();
    Expect(title == "app \u2014 microide", "the window title names the host folder: " + title);
  }

  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c");
             },
        "the mirror fills from the host");
  Await([&] {
               Pump(shell);
               const editor::WelcomeRemoteStatus& block = WorkspaceShellTestAccess::ProjectRemoteStatus(shell);
               return block.heading == target + ":" + host_root.string() && block.stages.size() == 3 &&
                      block.stages[2].text.rfind("synced ", 0) == 0;
             },
        "the project home shows the connection and the sync");
  {
    const util::JsonValue status = WorkspaceShellTestAccess::ExecuteControlQuery(shell, "status");
    Expect(status.HasKey("remote"), "status carries the remote project");
    const util::JsonValue& remote = status["remote"];
    Expect(remote["host"].AsString() == target && remote["hostRoot"].AsString() == host_root.string(),
           "status.remote names the host and its root");
    Expect(remote["state"].AsString() == "ready" && remote["files"].AsInt() == 1 &&
               remote["filesPending"].AsInt() == 0 && remote["unsentPushes"].AsInt() == 0,
           "status.remote is ready with everything pulled: " + remote["state"].AsString());
    Expect(remote["unsentUntilHostReads"].AsInt(-1) == 0,
           "and says how many unsent saves wait for the host to read their file: none");
    const util::JsonValue projects = WorkspaceShellTestAccess::ExecuteControlQuery(shell, "projects");
    bool marked = false;
    for (const util::JsonValue& project : projects.AsArray()) {
      marked = marked || (project["root"].AsString() == mirror.string() &&
                          project["host"].AsString() == target);
    }
    Expect(marked, "the projects query marks the mirror with its host");
  }
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// edited\n");
  ExpectSavedLocally(shell, 0, "the save succeeds locally");
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "main.c") == "// edited\nint main(void) { return 0; }\n";
             },
        [&] { return "and the edit reaches the host's file: '" + ReadFile(host_root / "main.c") + "'"; });

  DisconnectAndWait(shell, target);
  WriteFile(host_root / "main.c", "// the agent's version\n");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// mine\n");
  ExpectSavedLocally(shell, 0, "the second save succeeds locally");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "it reconnects");
  const std::string row_key = "remote.conflict." + (mirror / "main.c").string();
  const auto find_row = [&]() -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.key == row_key) {
        return &row;
      }
    }
    return nullptr;
  };
  Await([&] {
               Pump(shell);
               return find_row() != nullptr;
             },
        "a conflict row appears");
  const auto* row = find_row();
  Expect(row != nullptr && row->actions.size() == 3 && row->actions[0].label == "Merge" &&
             row->actions[1].label == "Keep Local" && row->actions[2].label == "Take Remote",
         "with Merge, Keep Local and Take Remote");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "remote-resolve " + (mirror / "main.c").string() + " compare"),
         "Compare is accepted");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveTabIsCompare(shell);
             },
        [&] { return "a compare tab opens: the host's version beside the mirror's" + [&] {
           std::string all;
           for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) all += " | " + n.message;
           return all;
         }(); });
  Expect(WorkspaceShellTestAccess::ActiveCompare(shell).left_label == "main.c (remote: " + target + ")" &&
             WorkspaceShellTestAccess::ActiveCompare(shell).right_label == "main.c (local)",
         "each side says whose it is: '" + WorkspaceShellTestAccess::ActiveCompare(shell).left_label +
             "' / '" + WorkspaceShellTestAccess::ActiveCompare(shell).right_label + "'");
  Expect(ReadFile(host_root / "main.c") == "// the agent's version\n" &&
             ReadFile(mirror / "main.c").rfind("// mine\n", 0) == 0,
         "and neither side was overwritten");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(
             shell, "remote-resolve " + (mirror / "main.c").string() + " remote"),
         "taking the host's version is accepted");
  Await([&] {
               Pump(shell);
               return ReadFile(mirror / "main.c") == "// the agent's version\n" && find_row() == nullptr;
             },
        "the mirror takes the host's bytes and the row goes");

  bool counted = false;
  const auto pump_watching = [&] {
    Pump(shell);
    for (const auto& note : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      counted = counted || (note.key == "remote.changes." + mirror.string() && !note.actions.empty() &&
                            note.actions[0].label == "Show" &&
                            note.message.ends_with(" changed on " + target + " in app") &&
                            note.actions[0].args == std::vector<std::string>{mirror.string()});
    }
  };
  WriteFile(host_root / "agent.c", "int agent;\n");
  Await([&] { pump_watching(); return std::filesystem::exists(mirror / "agent.c"); },
        "the agent's new file arrives");
  WriteFile(host_root / "main.c", "// the agent's second version\n");
  Await([&] {
               pump_watching();
               return ReadFile(mirror / "main.c") == "// the agent's second version\n";
             },
        "and its rewrite");
  Expect(counted, "one counted 'changed on host' row with a Show button");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-changes"), "Show is accepted");
  using Section = workspace::GitSidebarEntry::Section;
  const auto host_changes = [&]() { return WorkspaceShellTestAccess::HostSectionRows(shell, Section::HostChanged); };
  Expect(WorkspaceShellTestAccess::SidebarViewId(shell) == "git" && !host_changes().empty() &&
             WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell) == host_changes().front().entry_index,
         "Changes opens at its Changed on Host section");
  {
    const auto rows = host_changes();
    Expect(rows.size() >= 2 && rows[0].id == "main.c" && rows[0].detail.rfind("modified", 0) == 0 &&
               rows[1].id == "agent.c" && rows[1].detail == "added",
           "newest first: the rewrite, then the added file (" + std::to_string(rows.size()) + " rows)");
  }
  Expect(WorkspaceShellTestAccess::OpenGitSidebarEntry(shell, host_changes().front().entry_index),
         "the modified row opens");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveTabIsCompare(shell) &&
                      WorkspaceShellTestAccess::ActiveCompare(shell).left_label == "main.c (before)";
             },
        [&] { return "as a compare of the version before against the host's" + [&] {
           std::string all = WorkspaceShellTestAccess::ActiveTabIsCompare(shell)
                                 ? " compare:" + WorkspaceShellTestAccess::ActiveCompare(shell).left_label
                                 : std::string(" not a compare");
           for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) all += " | " + n.message;
           return all;
         }(); });
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-clear-changes"), "Clear is accepted");
  Await([&] {
               Pump(shell);
               return host_changes().empty();
             },
        "and the cleared view is empty");
  Expect(WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell) == 0 &&
             WorkspaceShellTestAccess::SidebarScrollRow(shell) == 0,
         "the selection whose row went falls back to the first entry, shown at the list's start: entry " +
             std::to_string(WorkspaceShellTestAccess::GitSidebarSelectedIndex(shell)) + " of " +
             std::to_string(WorkspaceShellTestAccess::GitSidebarEntries(shell).size()));

  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-file-history"), "File History is accepted");
  {
    const auto& pick = WorkspaceShellTestAccess::QuickPick(shell);
    Expect(pick.title == "File History: main.c" && !pick.matches.empty() &&
               pick.matches[0].secondary_label.starts_with("replaced "),
           "the versions the host replaced are listed: " + pick.title + ", " + std::to_string(pick.matches.size()));
  }
  {
    SDL_Event enter{};
    enter.type = SDL_EVENT_KEY_DOWN;
    enter.key.key = SDLK_RETURN;
    Expect(shell.HandleEvent(enter).handled, "Enter on the newest");
  }
  Expect(!WorkspaceShellTestAccess::OverlayVisible(shell), "the pick closes");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::ActiveTabIsCompare(shell) &&
                      WorkspaceShellTestAccess::ActiveCompare(shell).right_label == "main.c (now)";
             },
        "the chosen version opens as a compare against the file as it is now");
  Expect(WorkspaceShellTestAccess::ActiveCompare(shell).left_label.starts_with("main.c (20"),
         "the version's side says when it was replaced: " + WorkspaceShellTestAccess::ActiveCompare(shell).left_label);
  Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-file-history ffffffffffff"),
         "a version that is not there is refused");

  {
    workspace::RemoteHostService& hosts = WorkspaceShellTestAccess::RemoteHosts(shell);
    hosts.SetMachineNameForTesting("laptop-a");
    WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 5);
    WorkspaceShellTestAccess::OpenFile(shell, mirror / "agent.c");
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 4);
    WorkspaceShellTestAccess::SaveSessionState(shell);
    const auto offered = [&] {
      for (const auto& note : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
        if (note.key == "remote.session." + mirror.string()) {
          return std::optional<std::string>(note.message);
        }
      }
      return std::optional<std::string>();
    };
    using LinkState = project::remote::RemoteHostSession::State;
    const auto ready = [&] {
      const auto snapshot = hosts.SnapshotOf(mirror);
      return snapshot.has_value() && snapshot->state == LinkState::Ready;
    };
    const auto reconnect = [&] {
      Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect " + target), "disconnect");
      Await([&] { Pump(shell); return !ready(); },
            "the link is down");
      Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnect");
      Await([&] { Pump(shell); return ready(); },
            "the project is connected again");
      Await([&] { Pump(shell); return hosts.SnapshotOf(mirror)->review_read; },
            "the host's review is read, behind the session it left");
    };
    const auto left_on_host = [&]() -> std::string {
      std::error_code ec;
      for (std::filesystem::recursive_directory_iterator it(host.home, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() == "session" &&
            it->path().parent_path().parent_path().filename() == "workspace-state") {
          return ReadFile(it->path());
        }
      }
      return {};
    };
    Await([&] { Pump(shell); return left_on_host().find("\"column\":4") != std::string::npos; },
          [&] { return "an opened file is left on the host at once, with its caret: " + left_on_host(); });
    WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 2);
    WorkspaceShellTestAccess::SaveSessionState(shell);
    Pump(shell);
    workspace::RemoteHostServiceTestAccess::SendWhatIsQueued(hosts, mirror);
    Expect(left_on_host().find("\"column\":4") != std::string::npos,
           "a save with only the caret moved sends nothing: " + left_on_host());
    {
      SDL_Event focus_lost{};
      focus_lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
      (void)shell.HandleEvent(focus_lost);
      SDL_Event focus_gained{};
      focus_gained.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
      (void)shell.HandleEvent(focus_gained);
    }
    Await([&] { Pump(shell); return left_on_host().find("\"column\":2") != std::string::npos; },
          [&] { return "leaving the window leaves the caret where it now is: " + left_on_host(); });
    reconnect();
    Expect(!offered().has_value(), "a machine is not offered what it left itself");

    hosts.SetMachineNameForTesting("laptop-b");
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::CloseAllTabs, {}),
           "laptop-b has nothing open");
    reconnect();
    const std::optional<std::string> offer = offered();
    Expect(offer.has_value() && offer->find(" open on laptop-a") != std::string::npos,
           "the other machine's files are offered: " + offer.value_or("(no offer)"));
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open-session " + mirror.string()),
           "Open Them is accepted");
    Await([&] {
                 Pump(shell);
                 const auto* viewport = WorkspaceShellTestAccess::ActiveEditorOrNull(shell);
                 return viewport != nullptr && viewport->path() == mirror / "agent.c" &&
                        viewport->cursor_column() == 2;
               },
          "the file that was in front opens at its caret");
    {
      WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
      const editor::TextViewport& behind = WorkspaceShellTestAccess::ActiveEditor(shell);
      Expect(behind.cursor_line() == 0 && behind.cursor_column() == 5,
             "a file behind it opens at the caret the other machine left: " + std::to_string(behind.cursor_line()) +
                 ":" + std::to_string(behind.cursor_column()) + " in '" + std::string(behind.lines().LineView(0)) +
                 "'");
      WorkspaceShellTestAccess::OpenFile(shell, mirror / "agent.c");
    }
    Expect(!offered().has_value() &&
               !WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open-session " + mirror.string()),
           "the offer is taken once");

    WorkspaceShellTestAccess::SaveSessionState(shell);
    Await([&] { Pump(shell); return left_on_host().find("\"laptop-b\"") != std::string::npos; },
          [&] { return "laptop-b leaves the file it opened: " + left_on_host(); });
    Expect(WorkspaceShellTestAccess::ExecuteAction(shell, WorkspaceShell::ActionId::CloseAllTabs, {}),
           "laptop-b closes it");
    WorkspaceShellTestAccess::SaveSessionState(shell);
    std::string theirs = left_on_host();
    const std::size_t name = theirs.find("\"laptop-b\"");
    Expect(name != std::string::npos, "the record on the host is still laptop-b's: " + theirs);
    if (name != std::string::npos) {
      theirs.replace(name, std::string_view("\"laptop-b\"").size(), "\"desktop-c\"");
      std::error_code ec;
      for (std::filesystem::recursive_directory_iterator it(host.home, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename() == "session" &&
            it->path().parent_path().parent_path().filename() == "workspace-state") {
          WriteFile(it->path(), theirs);
        }
      }
      reconnect();
      const std::optional<std::string> third = offered();
      Expect(third.has_value() && third->find(" open on desktop-c") != std::string::npos,
             "the files this machine closed are offered when another machine has them: " +
                 third.value_or("(no offer)"));
    }

    {
      const auto review_file = [&]() -> std::filesystem::path {
        std::error_code ec;
        for (std::filesystem::recursive_directory_iterator it(host.home, ec), end; !ec && it != end; it.increment(ec)) {
          if (it->path().filename() == "review" &&
              it->path().parent_path().parent_path().filename() == "workspace-state") {
            return it->path();
          }
        }
        return {};
      };
      const auto review_on_host = [&] { return review_file().empty() ? std::string() : ReadFile(review_file()); };
      const auto leave_the_window = [&] {
        SDL_Event focus_lost{};
        focus_lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
        (void)shell.HandleEvent(focus_lost);
        SDL_Event focus_gained{};
        focus_gained.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
        (void)shell.HandleEvent(focus_gained);
      };
      compare::BranchReviewStateService& review = WorkspaceShellTestAccess::CurrentProjectState(shell).branch_review;
      const compare::BranchReviewTargetIdentity target =
          compare::MakeBranchReviewTargetIdentity(mirror, "origin/main", "HEAD");
      Await([&] {
                   Pump(shell);
                   const auto snapshot = hosts.SnapshotOf(mirror);
                   return snapshot.has_value() && snapshot->review_read;
                 },
            "the connect reads the host's review first: a note made before that read lands goes out with the "
             "merge it starts, not on its own");
      review.SetNote(target, compare::BranchReviewNoteScope::File, mirror / "agent.c", std::nullopt, "noted on this machine");
      hosts.ReviewChanged(mirror);
      Pump(shell);
      workspace::RemoteHostServiceTestAccess::SendWhatIsQueued(hosts, mirror);
      Expect(review_on_host().empty(), "a note alone sends nothing: " + review_on_host());
      leave_the_window();
      Await([&] { Pump(shell); return review_on_host().find("noted on this machine") != std::string::npos; },
            [&] { return "leaving the window leaves the review's notes on the host: " + review_on_host(); });
      Expect(review_on_host().find(mirror.string()) == std::string::npos, "without this machine's paths");

      compare::BranchReviewStateService theirs;
      const std::filesystem::path their_mirror = "/home/other/mirror";
      const compare::BranchReviewTargetIdentity their_target =
          compare::MakeBranchReviewTargetIdentity(their_mirror, "origin/main", "HEAD");
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      theirs.SetNote(their_target, compare::BranchReviewNoteScope::File, "agent.c", std::nullopt, "noted on the other machine");
      theirs.MarkFileReviewed(their_target, "main.c", 42);
      WriteFile(review_file(), workspace::EncodeRoamingReview(workspace::ToPersistedBranchReviewState(theirs), their_mirror));
      reconnect();
      Await([&] { Pump(shell); return review.NotesAsReferences(target) == "agent.c: noted on the other machine"; },
            [&] { return "the newer copy is this machine's after a connect: " + review.NotesAsReferences(target); });
      const compare::BranchReviewTargetState* merged = review.FindTarget(target);
      Expect(merged != nullptr && merged->reviewed_files.size() == 1 && merged->reviewed_files[0].path == "main.c",
             "with the files it marked reviewed");

      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      review.SetNote(target, compare::BranchReviewNoteScope::File, mirror / "agent.c", std::nullopt, "and answered here");
      hosts.ReviewChanged(mirror);
      leave_the_window();
      Await([&] { Pump(shell); return review_on_host().find("and answered here") != std::string::npos; },
            [&] { return "this machine's later note goes back: " + review_on_host(); });
    }
  }

  {
    const std::filesystem::path other = host.home.parent_path() / "local-other";
    WriteFile(other / "notes.txt", "local\n");
    Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, other, true, false), "a local project in front");
    Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == other.lexically_normal(), "the local one is active");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-changes " + mirror.string()),
           "the row's Show is accepted from another project");
    Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == mirror &&
               WorkspaceShellTestAccess::SidebarViewId(shell) == "git",
           "it brings the remote project forward on Changes: " +
               WorkspaceShellTestAccess::ProjectRoot(shell).string());
    Expect(!WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-changes " + other.string()),
           "a root that is not a remote project is refused");
  }

  const auto segment = [&] {
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote);
  };
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect"), "disconnect");
  Await([&] {
               Pump(shell);
               return segment().find("disconnected") != std::string::npos;
             },
        [&] { return "the project's connection goes down: '" + segment() + "'"; });
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// offline\n");
  ExpectSavedLocally(shell, 0, "an offline save succeeds locally");
  Await([&] {
               Pump(shell);
               return segment().find("1 unsent") != std::string::npos;
             },
        [&] { return "the segment counts the unsent save: '" + segment() + "'"; });
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnect");
  Await([&] {
               Pump(shell);
               return segment() == target;
             },
        [&] { return "and comes back: '" + segment() + "'"; });

  const auto pump_quietly = [&] { (void)WorkspaceShellTestAccess::ReloadProjectIfFilesChanged(shell); };
  const auto settle_git = [&] {
    pump_quietly();
    WorkspaceShellTestAccess::DrainProjectBackgroundExecutor(shell);
    WorkspaceShellTestAccess::ConsumeGitSidebarRefresh(shell);
    WorkspaceShellTestAccess::RefreshStatusBar(shell);
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Branch);
  };
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-disconnect"), "disconnect again");
  Await([&] { pump_quietly(); return segment().find("disconnected") != std::string::npos; },
        "down again");
  (void)WorkspaceShellTestAccess::ExecuteCommandLine(shell, "git-refresh");
  Await([&] { return settle_git().empty(); },
        [&] {
           return "a git refresh that could not reach the host shows no branch, not a guess: '" + settle_git() + "'";
         });
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-reconnect " + target), "reconnect");
  Await([&] { return !settle_git().empty(); },
        [&] { return "and the reconnect refreshes git by itself: '" + settle_git() + "'"; });

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-show-log " + target),
         "show log is accepted");
  Await([&] {
               Pump(shell);
               const auto* entries =
                   WorkspaceShellTestAccess::OutputChannelEntries(shell, "remote.log." + target);
               return entries != nullptr && entries->size() > 1 &&
                      entries->front().find("server.log") != std::string::npos;
             },
        "the host's server log arrives in an output channel");

  WriteFile(host.home / "include" / "outside.h", "#define FROM_THE_HOST 1\nint the_definition;\n");
  const std::filesystem::path cached = WorkspaceShellTestAccess::ProjectLauncher(shell).LocalPathFromHost(
      host.home / "include" / "outside.h");
  Expect(cached != host.home / "include" / "outside.h" &&
             cached.string().find("host-files") != std::string::npos,
         "an out-of-project host path maps into the cache: " + cached.string());
  Expect(WorkspaceShellTestAccess::ProjectLauncher(shell).ResolveWorkingDirectory(cached) ==
             host.home / "include" / "outside.h",
         "and maps back to the host path");
  Expect(!WorkspaceShellTestAccess::OpenFileInNewTab(shell, cached),
         "the open waits for the fetch");
  Await([&] {
               Pump(shell);
               const auto* viewport = WorkspaceShellTestAccess::ActiveEditorOrNull(shell);
               return viewport != nullptr && viewport->path() == cached;
             },
        "then opens the host's file");
  Expect(ReadFile(cached) == "#define FROM_THE_HOST 1\nint the_definition;\n", "with the host's bytes");

  WriteFile(host.home / "include" / "other.h", "\n\n\nint target;\n");
  workspace::LspClient::Location location;
  location.uri = workspace::FileUriForPath(
      WorkspaceShellTestAccess::ProjectLauncher(shell).LocalPathFromHost(host.home / "include" / "other.h"));
  location.range.start.line = 3;
  location.range.start.character = 4;
  workspace::AssistServiceTestAccess::NavigateToLspLocation(WorkspaceShellTestAccess::Assist(shell), location);
  Await([&] {
               Pump(shell);
               const auto* viewport = WorkspaceShellTestAccess::ActiveEditorOrNull(shell);
               return viewport != nullptr && viewport->path().filename() == "other.h";
             },
        "the definition's file is fetched and opened");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).cursor_line() == 3 &&
             WorkspaceShellTestAccess::ActiveEditor(shell).cursor_column() == 4,
         "at the definition, not at the top");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).read_only(), "the host file's copy is read-only");
  {
    const std::string crumb = WorkspaceShellTestAccess::BreadcrumbLabel(shell);
    const std::string host_file = ":" + (host.home / "include" / "other.h").generic_string();
    Expect(crumb.size() > host_file.size() &&
               crumb.compare(crumb.size() - host_file.size(), host_file.size(), host_file) == 0 &&
               crumb.find("host-files") == std::string::npos,
           "the path bar shows host:/abs/path, got '" + crumb + "'");
  }
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("typed");
  Expect(!WorkspaceShellTestAccess::ActiveEditor(shell).dirty(), "and typing does not change it");
  {
    SDL_Event typed{};
    typed.type = SDL_EVENT_TEXT_INPUT;
    const std::string text = "x";
    typed.text.text = text.c_str();
    (void)shell.HandleEvent(typed);
    bool said = false;
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      said = said || row.message == "Cannot edit in read-only editor";
    }
    Expect(said && !WorkspaceShellTestAccess::ActiveEditor(shell).dirty(),
           "typing into the read-only copy says so");
    editor::TextViewport restored;
    restored.LoadContent("int restored;\n",
                         WorkspaceShellTestAccess::ActiveEditor(shell).path());
    WorkspaceShellTestAccess::ApplyEditorPreferences(shell, restored);
    Expect(restored.read_only(), "a copy's view made any other way is read-only too");
  }
  const std::filesystem::path other_copy =
      WorkspaceShellTestAccess::ProjectLauncher(shell).LocalPathFromHost(host.home / "include" / "other.h");
  std::filesystem::permissions(other_copy, std::filesystem::perms::owner_all);
  WriteFile(other_copy, "stale local copy\n");
  WriteFile(host.home / "include" / "other.h", "\n\n\nint target; // updated on the host\n");
  Expect(!WorkspaceShellTestAccess::OpenFileInNewTab(shell, other_copy), "reopening fetches again");
  Await([&] {
               Pump(shell);
               return ReadFile(other_copy) == "\n\n\nint target; // updated on the host\n";
             },
        "the copy is the host's current bytes, not the stale local ones");

  WorkspaceShellTestAccess::CloseProject(shell, 0);
  Await([&] {
               Pump(shell);
               return !WorkspaceShellTestAccess::StatusBarSegmentVisible(shell, StatusBarSegmentId::Remote);
             },
        [&] { return "a closed remote project leaves no connection behind: '" +
             WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote) + "'"; });
  Expect(WorkspaceShellTestAccess::OpenProjectTabWithLocality(shell, mirror, {}), "reopened");
  Await([&] {
               Pump(shell);
               return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote) ==
                      target;
             },
        [&] { return "and connected again: '" +
             WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote) + "' " + [&] {
               (void)WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-status");
               std::string all;
               for (const auto& n : WorkspaceShellTestAccess::ActiveNotifications(shell)) all += " | " + n.message;
               return all;
             }(); });
  }
  {
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::OpenProjectTabWithLocality(shell, mirror, {}),
           "the mirror opens as a path");
    Expect(!WorkspaceShellTestAccess::ProjectLauncher(shell).is_local(),
           "and is recognized as the remote project it mirrors");
  }
  {
    std::filesystem::remove_all(mirror.parent_path());
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
           "the remote project reopens by its name");
    Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == mirror &&
               WorkspaceShellTestAccess::ProjectCatalogId(shell, 0).IsRemote(),
           "as the same remote project, at the same mirror");
    Await([&] {
                 Pump(shell);
                 return std::filesystem::exists(mirror / "main.c");
               },
          "and the mirror fills from the host again");
  }
  RemoveFakeMaster(target);
}

void TestAMirrorWhoseRecordIsDamagedSaysSoInTheStatus() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "damaged";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::string target = "dev@fake-damaged-" + std::to_string(::getpid());
  const std::string spec = target + ":" + host_root.string();
  std::filesystem::path meta;
  {
    WorkspaceShell first;
    PointAtFakeHost(first, host);
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(first, "remote-open " + spec), "the remote folder opens");
    Await([&] {
                 Pump(first);
                 return MirrorIsSynced(first);
               },
          "the mirror fills from the host");
    meta = WorkspaceShellTestAccess::ProjectRoot(first).parent_path() / "meta";
  }
  for (const char* record : {"state", "state.bak"}) {
    WriteFile(meta / record, "junk");
  }
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + spec), "it opens again");
  const auto remote_status = [&] { return WorkspaceShellTestAccess::ControlQuery(shell, "status")["remote"]; };
  Await([&] {
               Pump(shell);
               return WhatTheShellSaid(shell).find("is unreadable") != std::string::npos;
             },
        "the user is told that the record cannot be read");
  Expect(remote_status()["error"].AsString().find("is unreadable") != std::string::npos,
         "the status gives the same reason: " + util::SerializeJson(remote_status()));
  Expect(remote_status()["state"].AsString() == "sync-failed",
         "and does not say it is still syncing: " + util::SerializeJson(remote_status()));
  RemoveFakeMaster(target);
}

void TestOpeningADisconnectedHostFolderAgainConnectsIt() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "again";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::string target = "dev@fake-again-" + std::to_string(::getpid());
  const std::string open = "remote-open " + target + ":" + host_root.string();
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "the remote folder opens");
  Await([&] {
               Pump(shell);
               return MirrorIsSynced(shell);
             },
        "the mirror fills from the host");
  DisconnectAndWait(shell, target);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, open), "it is opened again");
  const auto segment = [&] {
    return WorkspaceShellTestAccess::StatusBarSegmentText(shell, StatusBarSegmentId::Remote);
  };
  Await([&] {
               Pump(shell);
               return segment().find("disconnected") == std::string::npos && MirrorIsSynced(shell);
             },
        [&] { return "which connects it, and it syncs: '" + segment() + "'"; });
  RemoveFakeMaster(target);
}

void TestAHostThatRefusesToReportChangesIsNamed() {
  const std::pair<std::string_view, std::string_view> refusals[] = {
      {"watch/subscribe", "changes made there"}, {"git/subscribe", "git status"}};
  for (const auto& [method, what] : refusals) {
    FakeSshHost host;
    const std::filesystem::path host_root = host.home / "src" / "unwatched";
    WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
    const std::filesystem::path rules = host.dir.scratch() / "answers.json";
    WriteFile(rules, "[{\"method\": \"" + std::string(method) + "\", \"error\": \"no more watches\"}]");
    const std::string target = "dev@fake-unwatched-" + std::to_string(::getpid());
    WorkspaceShell shell;
    PointAtFakeHost(shell, host);
    const std::filesystem::path altered = TestRoot().parent_path() / "tools" / "qa" / "altered_server.py";
    Expect(WorkspaceShellTestAccess::SetSettingValueTransient(
               shell, "remote.server_command", JoinArgv({"python3", altered.string(), rules.string(), ServerBinary()})),
           "the host's server refuses one request");
    Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
           "the remote folder opens");
    Await([&] {
                 Pump(shell);
                 return MirrorIsSynced(shell);
               },
          [&] { return "the mirror fills from the host: " + WhatTheShellSaid(shell); });
    const std::string said = WhatTheShellSaid(shell);
    Expect(said.find("no more watches") != std::string::npos && said.find(what) != std::string::npos,
           "refusing " + std::string(method) + " is told, with what it means: " + said);
    RemoveFakeMaster(target);
  }
}

void TestASaveIntoAMirrorFromALocalProjectReachesTheHost() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "routed";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  TemporaryDirectory local_dir;
  const std::filesystem::path local_root = local_dir.path() / "local";
  WriteFile(local_root / "notes.txt", "local\n");
  const std::string target = "dev@fake-routed-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the remote folder opens");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "main.c") && MirrorIsSynced(shell);
             },
        "the mirror fills from the host");

  Expect(WorkspaceShellTestAccess::OpenProjectTab(shell, local_root, true, false),
         "a local project opens in front");
  Expect(WorkspaceShellTestAccess::ProjectRoot(shell) == local_root, "the local project is the active one");
  WorkspaceShellTestAccess::OpenFile(shell, mirror / "main.c");
  Expect(WorkspaceShellTestAccess::ActiveEditor(shell).path() == mirror / "main.c", [&] {
    return "the mirror's file opens in the local window: " + WhatTheShellSaid(shell) + "; the active editor is '" +
           WorkspaceShellTestAccess::ActiveEditor(shell).path().string() + "'";
  });
  WorkspaceShellTestAccess::ActiveEditor(shell).MoveCursorTo(0, 0);
  WorkspaceShellTestAccess::ActiveEditor(shell).InsertText("// from the local window\n");
  ExpectSavedLocally(shell, WorkspaceShellTestAccess::ActiveTabIndex(shell), "the save succeeds locally");
  Await([&] {
               Pump(shell);
               return ReadFile(host_root / "main.c") ==
                      "// from the local window\nint main(void) { return 0; }\n";
             },
        [&] { return "the edit reaches the host's file: '" + ReadFile(host_root / "main.c") + "'"; });
}

void TestARestoredRemoteProjectIsNamedBeforeItIsActivated() {
  TemporaryDirectory state_home;
  ScopedEnvVar scoped_state("XDG_STATE_HOME", state_home.path().string());
  TemporaryDirectory local_dir;
  const std::filesystem::path local = local_dir.path() / "local";
  std::filesystem::create_directories(local);
  const std::string host = "dev@restored-" + std::to_string(::getpid());
  const std::string host_root = "/home/dev/repo";
  const project::ProjectId remote_id = project::ProjectId::ForRemote(host, host_root);
  const std::filesystem::path tree = remote_id.IoRoot();
  std::filesystem::create_directories(tree);
  std::filesystem::create_directories(tree.parent_path() / "meta");
  Expect(project::remote::RemoteProject::WriteRecord(tree, {.host = host, .host_root = host_root}),
         "the mirror's record is written");

  for (const bool legacy : {false, true}) {
    const std::string form = legacy ? " (legacy session)" : "";
    workspace::PersistedWorkspaceSessionState session;
    session.project_roots = {local, tree};
    if (!legacy) {
      session.projects = {project::ProjectId::ForLocal(local), remote_id};
    }
    const workspace::PersistenceService persistence;
    Expect(persistence.SaveWorkspaceSession(state_home.path() / "microide" / "workspace-session", session),
           "the session is written" + form);
    persistence.FlushPendingWrites();

    WorkspaceShell shell;
    Expect(WorkspaceShellTestAccess::RestoreWorkspaceSession(shell), "the session restores" + form);
    Expect(WorkspaceShellTestAccess::ProjectCount(shell) == 2, "both projects are listed" + form);
    Expect(!WorkspaceShellTestAccess::ProjectCatalogEntryInitialized(shell, 1),
           "the remote project is not activated" + form);
    Expect(WorkspaceShellTestAccess::ProjectCatalogId(shell, 1) == remote_id,
           "its entry is already remote" + form + ": " + WorkspaceShellTestAccess::ProjectCatalogId(shell, 1).Location());
    Expect(WorkspaceShellTestAccess::ProjectTabDisplayTitle(shell, 1) == "repo" &&
               WorkspaceShellTestAccess::ProjectTabTooltipLabel(shell, 1) ==
                   host + ":" + host_root + "\nnot connected yet",
           "its tab is named by the host folder and says it has not connected" + form + ": " +
               WorkspaceShellTestAccess::ProjectTabTooltipLabel(shell, 1));
    const util::JsonValue projects = WorkspaceShellTestAccess::ExecuteControlQuery(shell, "projects");
    Expect(projects.AsArray().size() == 2 && projects.AsArray()[1]["host"].AsString() == host &&
               projects.AsArray()[1]["hostRoot"].AsString() == host_root && !projects.AsArray()[0].HasKey("host"),
           "the projects query marks it remote before it connects" + form);
    Expect(!WorkspaceShellTestAccess::StatusBarSegmentVisible(shell, StatusBarSegmentId::Remote),
           "and nothing has connected" + form);
    WorkspaceShellTestAccess::SaveWorkspaceSession(shell);
    workspace::PersistedWorkspaceSessionState saved;
    Expect(persistence.LoadWorkspaceSession(state_home.path() / "microide" / "workspace-session", &saved) &&
               saved.projects.size() == 2 && saved.projects[1] == remote_id && saved.project_roots[1] == tree,
           "saving writes the identity beside its root" + form);
  }
}

void TestHeldMassDeleteIsAppliedFromItsRow() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "held";
  for (int i = 0; i < 150; ++i) {
    WriteFile(i < 140 ? host_root / "gone" / ("f" + std::to_string(i)) : host_root / ("f" + std::to_string(i)),
              "x");
  }
  const std::string target = "dev@fake-held-" + std::to_string(::getpid());
  WorkspaceShell shell;
  PointAtFakeHost(shell, host);
  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "remote-open " + target + ":" + host_root.string()),
         "the command is accepted");
  const std::filesystem::path mirror = WorkspaceShellTestAccess::ProjectRoot(shell);
  Await([&] {
               Pump(shell);
               return std::filesystem::exists(mirror / "f149");
             },
        "the mirror fills from the host");

  Await([&] {
               Pump(shell);
               const auto snapshot = WorkspaceShellTestAccess::RemoteHosts(shell).SnapshotOf(mirror);
               return snapshot.has_value() && snapshot->sync.synced_once() && !snapshot->sync.syncing &&
                      snapshot->sync.absent == 0 && std::filesystem::exists(mirror / "gone" / "f139");
             },
        "the first sync completes, the directory mirrored too");
  std::filesystem::rename(host_root / "gone", host.home / "gone-elsewhere");
  const auto held_row = [&]() -> const workspace::NotificationService::Notification* {
    for (const auto& row : WorkspaceShellTestAccess::ActiveNotifications(shell)) {
      if (row.message.find("would delete 140 files") != std::string::npos) {
        return &row;
      }
    }
    return nullptr;
  };
  Await([&] {
               Pump(shell);
               return held_row() != nullptr;
             },
        "the held delete is a row");
  const workspace::NotificationService::Notification* row = held_row();
  Expect(row->actions.size() == 2 && row->actions[0].label == "Apply" && row->actions[1].label == "Disconnect",
         "with Apply and Disconnect");
  Expect(std::filesystem::exists(mirror / "gone" / "f0"), "and nothing was deleted yet");

  Expect(WorkspaceShellTestAccess::ExecuteCommandLine(shell, "notification-action " + row->key + " Apply"),
         "Apply is pressed");
  Await([&] {
               Pump(shell);
               return !std::filesystem::exists(mirror / "gone" / "f0") && held_row() == nullptr;
             },
        "the deletes apply and the row goes");
  Expect(std::filesystem::exists(mirror / "f149"), "what the host kept stays");
}

void TestLoopbackUrlsAreRecognized() {
  using workspace::RemoteHostService;
  const auto parsed = RemoteHostService::ParseLoopbackUrl("http://localhost:5173/src/main.ts?t=1#top");
  Expect(parsed.has_value() && parsed->scheme == "http" && parsed->port == 5173 &&
             parsed->rest == "/src/main.ts?t=1#top",
         "a Vite address splits into scheme, port and the rest");
  Expect(RemoteHostService::ParseLoopbackUrl("https://127.0.0.1:8443").has_value() &&
             RemoteHostService::ParseLoopbackUrl("http://0.0.0.0:8000/").has_value() &&
             RemoteHostService::ParseLoopbackUrl("http://[::1]:3000").has_value(),
         "127.0.0.1, 0.0.0.0 and [::1] are loopback too");
  Expect(!RemoteHostService::ParseLoopbackUrl("http://localhost/").has_value() &&
             !RemoteHostService::ParseLoopbackUrl("http://example.com:3000").has_value() &&
             !RemoteHostService::ParseLoopbackUrl("ftp://localhost:21").has_value() &&
             !RemoteHostService::ParseLoopbackUrl("http://localhost:99999").has_value() &&
             !RemoteHostService::ParseLoopbackUrl("http://localhost.evil.com:80").has_value(),
         "no port, another host, another scheme or a bad port is not one");
}

void TestStatusPathsAbbreviateHome() {
  using workspace::HomeAbbreviatedPath;
  Expect(HomeAbbreviatedPath("/home/u/.local/share/microide/remote/h/app-1/app", "/home/u") ==
             "~/.local/share/microide/remote/h/app-1/app",
         "the home prefix becomes ~");
  Expect(HomeAbbreviatedPath("/home/u", "/home/u/") == "~", "home itself, trailing slash or not");
  Expect(HomeAbbreviatedPath("/home/u2/x", "/home/u") == "/home/u2/x", "a sibling is not home");
  Expect(HomeAbbreviatedPath("/srv/x", "/home/u") == "/srv/x", "elsewhere is unchanged");
  Expect(HomeAbbreviatedPath("/home/u/x", "") == "/home/u/x" &&
             HomeAbbreviatedPath("/home/u/x", "/") == "/home/u/x",
         "no HOME, or HOME=/, abbreviates nothing");
}

}

void RegisterRemoteHostServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteHostService/ARestoredRemoteProjectIsNamedBeforeItIsActivated",
          TestARestoredRemoteProjectIsNamedBeforeItIsActivated);
  AddTest(tests, "RemoteHostService/HeldMassDeleteIsAppliedFromItsRow", TestHeldMassDeleteIsAppliedFromItsRow);
  AddTest(tests, "RemoteHostService/StatusPathsAbbreviateHome", TestStatusPathsAbbreviateHome);
  AddTest(tests, "RemoteHostService/LoopbackUrlsAreRecognized", TestLoopbackUrlsAreRecognized);
  AddTest(tests, "RemoteHostService/RemoteProjectTerminalsSayWhereTheyRun",
          TestRemoteProjectTerminalsSayWhereTheyRun);
  AddTest(tests, "RemoteHostService/ForwardAPortAsksForTheHostWhenSeveralAreOpen",
          TestForwardAPortAsksForTheHostWhenSeveralAreOpen);
  AddTest(tests, "RemoteHostService/AClosedProjectDoesNotAnswerForItsHost",
          TestAClosedProjectDoesNotAnswerForItsHost);
  AddTest(tests, "RemoteHostService/ARefusedConnectionIsOneBannerAndRecoveryClearsIt",
          TestARefusedConnectionIsOneBannerAndRecoveryClearsIt);
  AddTest(tests, "RemoteHostService/AHostNamedInstallIsNotAnInstallFailure",
          TestAHostNamedInstallIsNotAnInstallFailure);
  AddTest(tests, "RemoteHostService/ASignInIsReachedFromTheHostSegment", TestASignInIsReachedFromTheHostSegment);
  AddTest(tests, "RemoteHostService/ASignInNeededBeforeTheProjectIsShownStillGetsItsTerminal",
          TestASignInNeededBeforeTheProjectIsShownStillGetsItsTerminal);
  AddTest(tests, "RemoteHostService/AFolderInsideARemoteProjectOpensOnItsHost",
          TestAFolderInsideARemoteProjectOpensOnItsHost);
  AddTest(tests, "RemoteHostService/AFailedInstallOffersTheInstallCommand",
          TestAFailedInstallOffersTheInstallCommand);
  AddTest(tests, "RemoteHostService/HostTerminalSettingsReachTheProjectLauncher",
          TestHostTerminalSettingsReachTheProjectLauncher);
  AddTest(tests, "RemoteHostService/UnfetchedFilesAreListedAndOpenWhenFetched",
          TestUnfetchedFilesAreListedAndOpenWhenFetched);
  AddTest(tests, "RemoteHostService/ConflictMergesThreeWaysToTheHost", TestConflictMergesThreeWaysToTheHost);
  AddTest(tests, "RemoteHostService/ConflictsBatchIntoOneRowAndTheConflictsView",
          TestConflictsBatchIntoOneRowAndTheConflictsView);
  AddTest(tests, "RemoteHostService/TheConflictsViewStaysOnItsSectionAsTheGitRowsArrive",
          TestTheConflictsViewStaysOnItsSectionAsTheGitRowsArrive);
  AddTest(tests, "RemoteHostService/AConflictsViewScrolledToItsTopStaysThereAsTheGitRowsArrive",
          TestAConflictsViewScrolledToItsTopStaysThereAsTheGitRowsArrive);
  AddTest(tests, "RemoteHostService/TickingAConflictKeepsTheFloatingChangesPanelOpen",
          TestTickingAConflictKeepsTheFloatingChangesPanelOpen);
  AddTest(tests, "RemoteHostService/AOneSidedConflictOffersNoMerge", TestAOneSidedConflictOffersNoMerge);
  AddTest(tests, "RemoteHostService/ASaveTheHostRefusesHasARowWithRetry", TestASaveTheHostRefusesHasARowWithRetry);
  AddTest(tests, "RemoteHostService/TwoProjectsOnAHostSubscribeToItsPortsOnceEach",
          TestTwoProjectsOnAHostSubscribeToItsPortsOnceEach);
  AddTest(tests, "RemoteHostService/APortThatStartsListeningIsForwarded", TestAPortThatStartsListeningIsForwarded);
  AddTest(tests, "RemoteHostService/MentionsLocalPortReadsADevServersBanner", TestMentionsLocalPortReadsADevServersBanner);
  AddTest(tests, "RemoteHostService/AListenerThatReplacesOneFromBeforeTheConnectionIsDecided",
          TestAListenerThatReplacesOneFromBeforeTheConnectionIsDecided);
  AddTest(tests, "RemoteHostService/ARestartOfAForwardedPortKeepsItsForwardSilently",
          TestARestartOfAForwardedPortKeepsItsForwardSilently);
  AddTest(tests, "RemoteHostService/APortThatListensBeforeItsBannerIsForwardedWhenPrinted",
          TestAPortThatListensBeforeItsBannerIsForwardedWhenPrinted);
  AddTest(tests, "RemoteHostService/APortWaitingForItsBannerIsForgottenWhenItStopsListening",
          TestAPortWaitingForItsBannerIsForgottenWhenItStopsListening);
  AddTest(tests, "RemoteHostService/APortTheProjectsTerminalPrintedIsTheProjects",
          TestAPortTheProjectsTerminalPrintedIsTheProjects);
  AddTest(tests, "RemoteHostService/ProjectHomeStatusBlockFollowsTheConnection",
          TestProjectHomeStatusBlockFollowsTheConnection);
  AddTest(tests, "RemoteHostService/RemoveMirrorDimsForAMirrorDeletedOutsideTheEditor",
          TestRemoveMirrorDimsForAMirrorDeletedOutsideTheEditor);
  AddTest(tests, "RemoteHostService/ASaveDoesNotReplaceAHostChangeThatArrivedAfterItsCheck",
          TestASaveDoesNotReplaceAHostChangeThatArrivedAfterItsCheck);
  AddTest(tests, "RemoteHostService/ARemoteProjectIsOpenInOneWindowAtATime",
          TestARemoteProjectIsOpenInOneWindowAtATime);
  AddTest(tests, "RemoteHostService/ReopeningAProjectRightAfterClosingItKeepsAnUnsentSave",
          TestReopeningAProjectRightAfterClosingItKeepsAnUnsentSave);
  AddTest(tests, "RemoteHostService/OnlyQuittingWaitsForAHeldTableSaveAndOnlyItsBudget",
          TestOnlyQuittingWaitsForAHeldTableSaveAndOnlyItsBudget);
  AddTest(tests, "RemoteHostService/ASaveRightBeforeOrAfterAProjectClosesReachesTheHost",
          TestASaveRightBeforeOrAfterAProjectClosesReachesTheHost);
  AddTest(tests, "RemoteHostService/AQuitTellsEachSessionWhenTheQuitGivesUp",
          TestAQuitTellsEachSessionWhenTheQuitGivesUp);
  AddTest(tests, "RemoteHostService/QuittingRightAfterAProjectClosedWaitsForItsTable",
          TestQuittingRightAfterAProjectClosedWaitsForItsTable);
  AddTest(tests, "RemoteHostService/ClosingAProjectWhoseSshHangsFreesItAtOnce",
          TestClosingAProjectWhoseSshHangsFreesItAtOnce);
  AddTest(tests, "RemoteHostService/RemoveMirrorDeletesAClosedMirrorAndKeepsUnsentSaves",
          TestRemoveMirrorDeletesAClosedMirrorAndKeepsUnsentSaves);
  AddTest(tests, "RemoteHostService/OpenFolderOnHostEditsTheHostTree",
          TestOpenFolderOnHostEditsTheHostTree);
  AddTest(tests, "RemoteHostService/AMirrorWhoseRecordIsDamagedSaysSoInTheStatus",
          TestAMirrorWhoseRecordIsDamagedSaysSoInTheStatus);
  AddTest(tests, "RemoteHostService/OpeningADisconnectedHostFolderAgainConnectsIt",
          TestOpeningADisconnectedHostFolderAgainConnectsIt);
  AddTest(tests, "RemoteHostService/AHostThatRefusesToReportChangesIsNamed",
          TestAHostThatRefusesToReportChangesIsNamed);
  AddTest(tests, "RemoteHostService/ASaveIntoAMirrorFromALocalProjectReachesTheHost",
          TestASaveIntoAMirrorFromALocalProjectReachesTheHost);
}

}
