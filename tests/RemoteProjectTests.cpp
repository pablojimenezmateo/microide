#include "TestSupport.h"

#include "RemoteServerTestSupport.h"
#include "project/remote/MirrorLock.h"
#include "project/remote/RemoteProject.h"
#include "support/CounterDelta.h"
#include "support/TestPaths.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>

#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;

void TestRemoteProjectOpensAMirrorOverSsh() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  WriteFile(host_root / "lib/util.h", "#pragma once\n");

  remote::RemoteProject::Config config;
  config.session.target = *remote::ParseRemoteHostTarget("dev@fake-host", nullptr);
  config.session.ssh = host.SshArgv();
  config.session.control_dir = host.dir.scratch() / "c";
  config.session.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
  config.session.release = "test";
  config.session.min_backoff = std::chrono::milliseconds(50);
  config.session.workspace_root = host_root.string();
  config.mirror_directory = host.dir.scratch() / "m";
  remote::RemoteProject project(config, {});
  std::string error;
  Expect(project.Open(&error), "the project opens: " + error);
  Expect(project.tree().filename() == "app", "the mirror's tree is named after the host root");

  Await(
      [&] {
        project.engine().Flush();
        return project.engine().status().synced_once();
      },
      [&] {
        return "it connects and syncs: " + project.engine().status().error + " / " + project.session().status().error;
      });
  Expect(project.host_reports().watch_native == std::optional(true),
         "the host reports how it watches the tree (natively, here)");
  Expect(ReadFile(project.tree() / "main.c") == "int main(void) { return 0; }\n" &&
             ReadFile(project.tree() / "lib/util.h") == "#pragma once\n",
         "the mirror holds the host's tree");

  const project::ProjectLocality locality = project.locality();
  Expect(locality.launcher != nullptr && !locality.launcher->is_local(),
         "its processes run on the host");
  const auto written = locality.write_gate->WriteText(project.tree() / "main.c", "int x;\n", project::WriteExpectation::Anything());
  Expect(written.ok, "a save through the project's gate lands locally");
  project.engine().Flush();
  Expect(ReadFile(host_root / "main.c") == "int x;\n", "and reaches the host");

  const auto ran = locality.launcher->Run({"cat", "main.c"},
                                          platform::SubprocessOptions{.cwd = project.tree()});
  Expect(ran.success() && ran.stdout_text == "int x;\n",
         "a process started in the mirror runs in the host tree: " + ran.stderr_text);

  const auto record = remote::RemoteProject::ReadRecord(project.tree());
  Expect(record.has_value() && record->host == "dev@fake-host" &&
             record->host_root == host_root.string(),
         "the mirror tree is recognizable as a remote project");
  Expect(!remote::RemoteProject::ReadRecord(host_root).has_value(),
         "an ordinary folder is not");

  project.session().Disconnect();
  Await([&] { return project.session().status().state == remote::RemoteHostSession::State::Disconnected; },
        [&] { return std::string("Disconnect takes the project offline: ") +
             std::string(remote::RemoteHostSession::StateName(project.session().status().state)); });
}

remote::RemoteProject::Config ProjectOn(const FakeSshHost& host, const std::filesystem::path& host_root) {
  remote::RemoteProject::Config config;
  config.session.target = *remote::ParseRemoteHostTarget("dev@fake-host", nullptr);
  config.session.ssh = host.SshArgv();
  config.session.control_dir = host.dir.scratch() / "c";
  config.session.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
  config.session.release = "test";
  config.session.min_backoff = std::chrono::milliseconds(50);
  config.session.workspace_root = host_root.string();
  config.mirror_directory = host.dir.scratch() / "m";
  return config;
}

void TestRemoteProjectReopensWithTheTableItSaved() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  WriteFile(host_root / "lib/util.h", "#pragma once\n");
  remote::RemoteProject::Config config = ProjectOn(host, host_root);
  {
    remote::RemoteProject project(config, {});
    std::string error;
    Expect(project.Open(&error), "the project opens: " + error);
    Await([&] {
                 project.engine().Flush();
                 return project.engine().status().synced_once();
               },
          [&] { return "it syncs: " + project.engine().status().error; });
    WriteFile(project.tree() / "main.c", "int edited;\n");
  }
  config.session.ssh = {"/bin/false"};
  remote::RemoteProject offline(config, {});
  std::string error;
  Expect(offline.Open(&error), "it reopens with the host out of reach: " + error);
  Await([&] { return !offline.engine().loading(); },
        "the table loads without the host");
  using ContentState = remote::MirrorSyncEngine::ContentState;
  const remote::MirrorSyncEngine::Status status = offline.engine().status();
  Expect(status.files == 2 && status.absent == 0 && status.error.empty(),
         "the saved table is back, counted: " + std::to_string(status.files) + " files, " + status.error);
  Expect(offline.engine().StateOf("lib/util.h") == ContentState::Current &&
             offline.engine().StateOf("main.c") == ContentState::Current &&
             offline.engine().StateOf("nope.c") == ContentState::Unknown,
         "and answers for each file");
}

void TestAFileMadeHereWhileTheLinkWasDownIsSentWhenItIsBack() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  WriteFile(host_root / ".gitignore", "*.o\n");
  RequireGitCommandSuccess(host_root, {"init", "-q"}, "the host's folder is a repository");
  remote::RemoteProject project(ProjectOn(host, host_root), {});
  std::string error;
  Expect(project.Open(&error), "the project opens: " + error);
  const auto passes = [&] { return project.engine().status().passes_completed; };
  Await([&] {
               project.engine().Flush();
               return passes() > 0;
             },
        "it syncs");
  using State = remote::RemoteHostSession::State;
  project.session().Disconnect();
  Await([&] { return project.session().status().state == State::Disconnected; }, "the link is down");

  WriteFile(project.tree() / "lib/made-here.txt", "by a build tool\n");
  WriteFile(project.tree() / "main.o", "ignored\n");
  WriteFile(project.tree() / "lib/.gitignore", "/cache/\n");
  WriteFile(project.tree() / "lib/cache/index.txt", "ignored by a rule made here\n");
  WriteFile(project.tree() / "bin/tool.txt", "in no rule of git\n");
  WriteFile(project.tree() / "both.txt", "made here\n");
  WriteFile(host_root / "both.txt", "made there\n");
  const std::uint64_t before = passes();
  project.session().Connect();
  Await([&] {
               project.engine().Flush();
               return passes() > before && !project.engine().status().Busy();
             },
        "it syncs again");

  std::error_code ignored;
  Expect(std::filesystem::exists(host_root / "lib/made-here.txt", ignored) &&
             ReadFile(host_root / "lib/made-here.txt") == "by a build tool\n",
         "a file made here meanwhile is on the host");
  Expect(ReadFile(host_root / "both.txt") == "made there\n" && ReadFile(project.tree() / "both.txt") == "made here\n",
         "one made on both sides overwrites neither");
  Expect(project.engine().status().conflicts == 1, "and is a conflict");
  Expect(std::filesystem::exists(host_root / "bin/tool.txt", ignored), "a folder only microide's own lists leave out is sent");
  for (const char* ignored_file : {"main.o", "lib/cache/index.txt"}) {
    Expect(std::filesystem::exists(project.tree() / ignored_file, ignored) &&
               !std::filesystem::exists(host_root / ignored_file, ignored),
           std::string(ignored_file) + ", which git ignores, stays here and is not sent");
  }
}

void TestASecondWindowOpensTheMirrorOnlyOnceTheFirstCloses() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const remote::RemoteProject::Config config = ProjectOn(host, host_root);
  auto first = std::make_unique<remote::RemoteProject>(config, nullptr);
  std::string error;
  Expect(first->Open(&error), "the first window opens the project: " + error);
  Await([&] { return first->engine().status().synced_once(); },
        "and syncs");
  const std::filesystem::path in_flight = config.mirror_directory / "meta" / "incoming" / "pull-in-flight";
  WriteFile(in_flight, "half a fetch");
  {
    remote::RemoteProject second(config, nullptr);
    Expect(!second.Open(&error) && error == remote::RemoteProject::kOpenInAnotherWindow,
           "a second window is refused and told why: '" + error + "'");
  }
  Expect(ReadFile(in_flight) == "half a fetch", "it left the first window's fetch alone");
  first.reset();
  remote::RemoteProject second(config, nullptr);
  error.clear();
  Expect(second.Open(&error), "once the first window closes, the second opens it: " + error);
}

void TestACrashedWindowLeavesNoLockOnTheMirror() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const remote::RemoteProject::Config config = ProjectOn(host, host_root);
  int held[2];
  Expect(::pipe2(held, O_CLOEXEC) == 0, "a pipe");
  const pid_t window = ::fork();
  if (window == 0) {
    remote::MirrorLock lock(config.mirror_directory / "meta");
    std::string error;
    const char taken = lock.Take(&error) == remote::MirrorLock::Result::Held ? 'y' : 'n';
    (void)!::write(held[1], &taken, 1);
    ::pause();
    ::_exit(0);
  }
  ::close(held[1]);
  char taken = 'n';
  const bool answered = ::read(held[0], &taken, 1) == 1;
  ::close(held[0]);
  std::string error;
  bool refused = false;
  {
    remote::RemoteProject second(config, nullptr);
    refused = !second.Open(&error) && error == remote::RemoteProject::kOpenInAnotherWindow;
  }
  ::kill(window, SIGKILL);
  ::waitpid(window, nullptr, 0);
  Expect(answered && taken == 'y', "the other window's process holds the mirror");
  Expect(refused, "while it lives the project is refused: '" + error + "'");
  remote::RemoteProject after(config, nullptr);
  error.clear();
  Expect(after.Open(&error), "killed, it leaves no lock behind: " + error);
}

std::filesystem::path SshThatWaitsWhile(const FakeSshHost& host, const std::filesystem::path& hold) {
  std::string fake_ssh;
  for (const std::string& word : host.SshArgv()) {
    fake_ssh += (fake_ssh.empty() ? "" : " ") + word;
  }
  const std::filesystem::path ssh = host.dir.scratch() / "held-ssh";
  WriteFile(ssh, "#!/bin/sh\n: > '" + hold.string() + ".waiting'\nwhile [ -e '" + hold.string() + "' ]; do sleep 0.02; done\nexec " + fake_ssh + " \"$@\"\n");
  std::filesystem::permissions(ssh, std::filesystem::perms::owner_all);
  return ssh;
}

void TestReleasingTheMirrorDoesNotWaitForAHungConnect() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int main(void) { return 0; }\n");
  const std::filesystem::path hold = host.dir.scratch() / "hold";
  WriteFile(hold, "");
  const remote::RemoteProject::Config config = ProjectOn(host, host_root);
  remote::RemoteProject::Config hung = config;
  hung.session.ssh = {SshThatWaitsWhile(host, hold).string()};
  hung.session.master_probe_timeout = std::chrono::hours(1);
  hung.session.master_check_timeout = std::chrono::hours(1);
  hung.session.master_start_timeout = std::chrono::hours(1);
  auto first = std::make_unique<remote::RemoteProject>(hung, nullptr);
  std::string error;
  Expect(first->Open(&error), "the first window opens the project: " + error);
  Await([&] { return std::filesystem::exists(hold.string() + ".waiting"); },
        "its ssh hangs");
  first->session().Disconnect();
  first->ReleaseMirror();
  {
    remote::RemoteProject second(config, nullptr);
    Expect(second.Open(&error), "another window opens it while the first one's ssh still hangs: " + error);
  }
  std::filesystem::remove(hold);
  first.reset();
}

void TestReleasingTheMirrorKeepsASaveASilentHostNeverTook() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  const remote::RemoteProject::Config config = ProjectOn(host, host_root);
  remote::RemoteProject::Config patient = config;
  patient.session.heartbeat.max_missed = 1'000'000;
  auto first = std::make_unique<remote::RemoteProject>(patient, nullptr);
  std::string error;
  Expect(first->Open(&error), "the project opens: " + error);
  Await([&] { return first->engine().status().synced_once(); },
        "and syncs");
  const std::optional<remote::ServerStatus> status = first->session().connection()->client()->Status(&error);
  const pid_t server = static_cast<pid_t>(status.has_value() ? status->pid.value_or(0) : 0);
  Expect(server > 0, "the server's pid is known: " + error);
  ::kill(server, SIGSTOP);
  const CounterDelta sent(util::PerfCounterId::RemoteFramesSent);
  const bool saved = first->locality().write_gate->WriteText(first->tree() / "main.c", "int y;\n", project::WriteExpectation::Anything()).ok;
  Expect(saved, "a save lands locally");
  Await([&] { return sent() > 0; }, "its push is on its way when the mirror is let go");
  first->ReleaseMirror();
  ::kill(server, SIGCONT);
  first.reset();
  remote::RemoteProject again(config, nullptr);
  Expect(again.Open(&error), "it opens again: " + error);
  Await([&] { return ReadFile(host_root / "main.c") == "int y;\n"; },
        [&] { return "and sends the save: '" + ReadFile(host_root / "main.c") + "'"; });
}

void TestAReopenTouchesTheTableOnlyOnceTheOldOwnerLetGo() {
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "app";
  WriteFile(host_root / "main.c", "int x;\n");
  remote::RemoteProject::Config config = ProjectOn(host, host_root);
  std::string error;
  {
    remote::RemoteProject first(config, nullptr);
    Expect(first.Open(&error), "the project opens: " + error);
    Await([&] { return first.engine().status().synced_once(); },
          "and syncs");
  }
  const std::filesystem::path meta = config.mirror_directory / "meta";
  const auto table = [&] {
    std::string bytes;
    for (const std::filesystem::path& file : {meta / "state", meta / "state.log"}) {
      bytes += std::filesystem::exists(file) ? ReadFile(file) : "none";
      bytes += '\n';
    }
    return bytes;
  };
  const std::string saved = table();
  auto lock = std::make_shared<remote::MirrorLock>(meta);
  Expect(lock->Take(&error) == remote::MirrorLock::Result::Held, "the closing project still holds the mirror: " + error);
  std::optional<std::promise<void>> old_owner(std::in_place);
  remote::RemoteProject::Config reopened_config = config;
  reopened_config.predecessor = {.lock = lock, .released = old_owner->get_future().share()};
  auto reopened = std::make_unique<remote::RemoteProject>(reopened_config, nullptr);
  reopened_config.predecessor = {};
  Expect(reopened->Open(&error), "the same window opens it again at once: " + error);
  lock->Release();
  Expect(reopened->locality().write_gate->WriteText(reopened->tree() / "main.c", "int y;\n", project::WriteExpectation::Anything()).ok, "a save lands");
  Await([&] { return reopened->session().status().state == remote::RemoteHostSession::State::Ready; },
        "it is connected");
  Expect(reopened->engine().loading() && table() == saved, "while the old owner lives, it neither loads nor saves the table");
  Expect(ReadFile(host_root / "main.c") == "int x;\n", "nor pushes");
  {
    remote::RemoteProject other_window(config, nullptr);
    Expect(!other_window.Open(&error) && error == remote::RemoteProject::kOpenInAnotherWindow,
           "another window is refused during the handover: '" + error + "'");
  }
  old_owner.reset();
  Await([&] { return ReadFile(host_root / "main.c") == "int y;\n"; },
        "an old owner that ended without a word does not hold it for good: the save goes out");
  reopened.reset();
  remote::RemoteProject other_window(config, nullptr);
  Expect(other_window.Open(&error), "and the other window opens it when it tries again: " + error);
}

void TestRemoteProjectBenchFirstSync() {
  if (std::getenv("MICROIDE_BENCH_REMOTE") == nullptr) {
    return;
  }
  FakeSshHost host;
  const std::filesystem::path host_root = host.home / "src" / "microide";
  const std::filesystem::path repo = TestRoot().parent_path();
  std::filesystem::create_directories(host_root);
  for (const char* part : {"src", "tests"}) {
    std::filesystem::copy(repo / part, host_root / part, std::filesystem::copy_options::recursive);
  }
  std::size_t files = 0;
  std::uintmax_t bytes = 0;
  const auto an_hour_ago = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  for (const auto& entry : std::filesystem::recursive_directory_iterator(host_root)) {
    if (entry.is_regular_file()) {
      ++files;
      bytes += entry.file_size();
      std::filesystem::last_write_time(entry.path(), an_hour_ago);
    }
  }
  remote::RemoteProject::Config config;
  config.session.target = *remote::ParseRemoteHostTarget("dev@bench-host", nullptr);
  config.session.ssh = host.SshArgv();
  config.session.control_dir = host.dir.scratch() / "c";
  config.session.server_binary = [](std::string_view) { return std::filesystem::path(ServerBinary()); };
  config.session.release = "test";
  config.session.workspace_root = host_root.string();
  config.mirror_directory = host.dir.scratch() / "m";
  const auto sync_once = [&]() -> long long {
    const auto start = std::chrono::steady_clock::now();
    remote::RemoteProject project(config, {});
    std::string error;
    Expect(project.Open(&error), "opens: " + error);
    Await([&] { return project.engine().status().synced_once(); },
          [&] { return "synced: " + project.engine().status().error; });
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
        .count();
  };
  const long long cold = sync_once();
  std::this_thread::sleep_for(std::chrono::milliseconds(2100));
  const long long warm = sync_once();
  std::fprintf(stderr,
               "bench: %zu files, %.1f MiB: first sync %lld ms (connect + install + manifest + "
               "pulls), reopen %lld ms\n",
               files, static_cast<double>(bytes) / (1024.0 * 1024.0), cold, warm);
}

}

void RegisterRemoteProjectTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteProject/OpensAMirrorOverSsh", TestRemoteProjectOpensAMirrorOverSsh);
  AddTest(tests, "RemoteProject/ReopensWithTheTableItSaved", TestRemoteProjectReopensWithTheTableItSaved);
  AddTest(tests, "RemoteProject/AFileMadeHereWhileTheLinkWasDownIsSentWhenItIsBack",
          TestAFileMadeHereWhileTheLinkWasDownIsSentWhenItIsBack);
  AddTest(tests, "RemoteProject/ASecondWindowOpensTheMirrorOnlyOnceTheFirstCloses",
          TestASecondWindowOpensTheMirrorOnlyOnceTheFirstCloses);
  AddTest(tests, "RemoteProject/ReleasingTheMirrorDoesNotWaitForAHungConnect",
          TestReleasingTheMirrorDoesNotWaitForAHungConnect);
  AddTest(tests, "RemoteProject/ReleasingTheMirrorKeepsASaveASilentHostNeverTook",
          TestReleasingTheMirrorKeepsASaveASilentHostNeverTook);
  AddTest(tests, "RemoteProject/AReopenTouchesTheTableOnlyOnceTheOldOwnerLetGo",
          TestAReopenTouchesTheTableOnlyOnceTheOldOwnerLetGo);
  AddTest(tests, "RemoteProject/ACrashedWindowLeavesNoLockOnTheMirror", TestACrashedWindowLeavesNoLockOnTheMirror);
  AddTest(tests, "RemoteProject/BenchFirstSync", TestRemoteProjectBenchFirstSync);
}

}
