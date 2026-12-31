#include "TestSupport.h"
#include "RemoteServerTestSupport.h"
#include "TerminalSessionTestAccess.h"

#include "platform/Subprocess.h"
#include "platform/UnixSocket.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteServerClient.h"
#include "project/remote/RemoteServerPaths.h"
#include "project/remote/RemoteTerminalChannel.h"
#include "project/remote/ServerStatusText.h"
#include "server/HostActivity.h"
#include "server/ProcessActivity.h"
#include "terminal/TerminalSession.h"
#include "util/JsonValue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <csignal>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace remote = project::remote;
using server::HostActivity;
using server::ProcessActivity;
using terminal::TerminalSession;

std::shared_ptr<remote::RemoteServerClient> ConnectWithRoot(const ShortServerDir& dir,
                                                            const std::filesystem::path& root) {
  auto client = remote::RemoteServerClient::Create();
  const int fd = platform::ConnectUnixSocket(remote::ServerSocketPath(dir.path()));
  std::string error;
  Expect(fd >= 0 && client->ConnectFds(fd, fd, remote::HelloRequest{.release = "test", .root = root.string()},
                                       &error),
         "the client connects: " + error);
  return client;
}

remote::ServerStatus Parse(std::string_view text) {
  const std::optional<util::JsonValue> json = util::ParseJson(text);
  Expect(json.has_value(), "test JSON parses");
  return remote::ServerStatusFromJson(json.value_or(util::JsonValue(nullptr)));
}

void TestStatLineParsesAroundAHostileComm() {
  const std::string line =
      "4242 (a) b (c) R 17 4242 4242 0 -1 4194304 10 0 0 0 150 50 7 3 20 0 1 0 98765 1000 321 1 2 3\n";
  const std::optional<ProcessActivity::Stat> stat = ProcessActivity::ParseStat(line);
  Expect(stat.has_value(), "the line parses");
  Expect(stat.has_value() && stat->pid == 4242 && stat->ppid == 17, "pid and ppid");
  Expect(stat.has_value() && stat->own_ticks == 200 && stat->ticks == 210,
         "own ticks are utime+stime; the tree's add the reaped children's");
  Expect(stat.has_value() && stat->start_time == 98765 && stat->rss_pages == 321, "start time and rss");
  Expect(!ProcessActivity::ParseStat("").has_value(), "nothing read");
  Expect(!ProcessActivity::ParseStat("4242 (sh R 1 2 3").has_value(), "no closing parenthesis");
  Expect(!ProcessActivity::ParseStat("4242 (sh) R 1 2").has_value(), "truncated before rss");
  Expect(!ProcessActivity::ParseStat("x (sh) R 1 4242 4242 0 -1 0 0 0 0 0 1 1 0 0 20 0 1 0 5 1 2").has_value(),
         "a pid that is not a number");
  Expect(!ProcessActivity::ParseStat("7 (sh) R 1 4242 4242 0 -1 0 0 0 0 0 x 1 0 0 20 0 1 0 5 1 2").has_value(),
         "a tick count that is not a number");
}

void TestMeasureSumsSubtreesAndTakesDeltas() {
  using Stat = ProcessActivity::Stat;
  ProcessActivity activity;
  const auto t0 = std::chrono::steady_clock::time_point{} + std::chrono::seconds(100);
  std::vector<Stat> table = {
      {.pid = 10, .ppid = 1, .ticks = 100, .own_ticks = 100, .start_time = 5, .rss_pages = 10},
      {.pid = 11, .ppid = 10, .ticks = 50, .own_ticks = 50, .start_time = 6, .rss_pages = 20},
      {.pid = 12, .ppid = 11, .ticks = 25, .own_ticks = 25, .start_time = 7, .rss_pages = 30},
      {.pid = 20, .ppid = 1, .ticks = 0, .own_ticks = 0, .start_time = 8, .rss_pages = 1},
  };
  const std::vector<ProcessActivity::Root> roots = {{.pid = 10}, {.pid = 10, .subtree = false}, {.pid = 99}};
  std::vector<ProcessActivity::Figures> first = activity.Measure(table, roots, t0, 100, 4096);
  Expect(first.size() == 3, "one figure per root");
  Expect(first[0].rss_bytes == 60 * 4096 && first[0].cpu_permille == -1,
         "the subtree's memory, and no CPU share on the first sample");
  Expect(first[2].rss_bytes == -1, "a pid that is not there reports nothing");
  table[2].ticks += 100;
  std::vector<ProcessActivity::Figures> second =
      activity.Measure(table, roots, t0 + std::chrono::seconds(2), 100, 4096);
  Expect(second[0].cpu_permille == 500, "half a core: " + std::to_string(second[0].cpu_permille));
  Expect(second[1].cpu_permille == 0, "the pid alone did not move: " + std::to_string(second[1].cpu_permille));
  table[0].start_time = 999;
  std::vector<ProcessActivity::Figures> reused =
      activity.Measure(table, std::vector<ProcessActivity::Root>{{.pid = 10}}, t0 + std::chrono::seconds(4), 100, 4096);
  Expect(reused[0].cpu_permille == -1, "a reused pid has no previous sample");
  table[2].ticks = 0;
  std::vector<ProcessActivity::Figures> dropped =
      activity.Measure(table, std::vector<ProcessActivity::Root>{{.pid = 10}}, t0 + std::chrono::seconds(6), 100, 4096);
  Expect(dropped[0].cpu_permille == 0, "a sum that stepped back reads as idle");
  std::vector<Stat> loop = {{.pid = 30, .ppid = 31, .rss_pages = 1}, {.pid = 31, .ppid = 30, .rss_pages = 1}};
  Expect(activity.Measure(loop, std::vector<ProcessActivity::Root>{{.pid = 30}}, t0, 100, 4096)[0].rss_bytes == 2 * 4096,
         "each process counted once");
}

void TestHostFiguresComeFromProcStatAndMeminfo() {
  const std::optional<HostActivity::CpuTimes> times =
      HostActivity::ParseCpuTimes("cpu  100 20 30 800 40 5 5 0 7 9\ncpu0 1 2 3 4 5 6 7 8 9 10\n");
  Expect(times.has_value() && times->total == 1000 && times->busy == 160,
         "idle and iowait are not busy; guest time is already in user");
  Expect(HostActivity::ParseCpuTimes("cpu  1 2 3 4\n").has_value(), "an old kernel's four columns");
  Expect(!HostActivity::ParseCpuTimes("").has_value() && !HostActivity::ParseCpuTimes("cpu0 1 2 3 4\n").has_value() &&
             !HostActivity::ParseCpuTimes("cpu  1 2 3\n").has_value() &&
             !HostActivity::ParseCpuTimes("cpu  1 x 3 4\n").has_value() &&
             !HostActivity::ParseCpuTimes("cpu  1 -2 3 4\n").has_value(),
         "nothing read, a per-CPU line, no idle column or a column that is not a count");

  HostActivity activity;
  Expect(activity.Measure(HostActivity::CpuTimes{.busy = 100, .total = 1000}) == -1, "no share on the first sample");
  Expect(activity.Measure(HostActivity::CpuTimes{.busy = 150, .total = 1200}) == 250, "a quarter of every CPU");
  Expect(activity.Measure(HostActivity::CpuTimes{.busy = 350, .total = 1400}) == 1000, "all of them");
  Expect(activity.Measure(HostActivity::CpuTimes{.busy = 350, .total = 1400}) == -1, "no time passed: not reported");
  Expect(activity.Measure(std::nullopt) == -1 &&
             activity.Measure(HostActivity::CpuTimes{.busy = 400, .total = 1500}) == -1,
         "a sample that could not be read leaves nothing to compare the next with");
  Expect(activity.Measure(HostActivity::CpuTimes{.busy = 300, .total = 1600}) == -1,
         "counters that stepped back are not a share");

  const HostActivity::Memory memory = HostActivity::ParseMemory(
      "MemTotal:       16000000 kB\nMemFree:          100000 kB\nMemAvailable:    4000000 kB\nBuffers: 1 kB\n");
  Expect(memory.total_bytes == std::int64_t{16000000} * 1024 && memory.available_bytes == std::int64_t{4000000} * 1024,
         "total and available, in bytes");
  Expect(HostActivity::ParseMemory("MemTotal: 16000000 kB\n").total_bytes == -1 &&
             HostActivity::ParseMemory("MemTotal: 1000 kB\nMemAvailable: 2000 kB\n").total_bytes == -1 &&
             HostActivity::ParseMemory("MemTotal: lots kB\nMemAvailable: 1 kB\n").total_bytes == -1 &&
             HostActivity::ParseMemory("MemTotal: 1000 pages\nMemAvailable: 1 kB\n").total_bytes == -1,
         "one figure without the other, more available than there is, or another unit: not reported");

  const HostActivity::Figures live = activity.Sample();
  Expect(live.cpus > 0 && live.memory.total_bytes > 0 && live.memory.available_bytes > 0,
         "this machine's CPUs and memory");

  TemporaryDirectory scratch;
  const std::filesystem::path deep = scratch.path() / "a" / "b";
  std::filesystem::create_directories(deep);
  const std::string mount = HostActivity::MountPoint(deep.string());
  struct stat at_mount {};
  struct stat at_deep {};
  Expect(!mount.empty() && deep.string().starts_with(mount) && ::stat(mount.c_str(), &at_mount) == 0 &&
             ::stat(deep.c_str(), &at_deep) == 0 && at_mount.st_dev == at_deep.st_dev,
         "a mount point above the directory, on its filesystem: " + mount);
  if (mount != "/") {
    struct stat above {};
    Expect(::stat(std::filesystem::path(mount).parent_path().c_str(), &above) == 0 && above.st_dev != at_mount.st_dev,
           "and the topmost such directory: " + mount);
  }
  Expect(HostActivity::MountPoint("/") == "/" && HostActivity::MountPoint("").empty() &&
             HostActivity::MountPoint("relative").empty() &&
             HostActivity::MountPoint((scratch.path() / "gone").string()).empty(),
         "the root is its own; nothing for a path that is not there");
}

char ProcessState(pid_t pid) {
  std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  std::getline(stat, line);
  const std::size_t close = line.rfind(')');
  return close != std::string::npos && close + 2 < line.size() ? line[close + 2] : '\0';
}

bool TreeAtRest(pid_t pid) {
  const std::string task = "/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid);
  std::ifstream children(task + "/children");
  if (ProcessState(pid) != 'S') {
    return false;
  }
  for (pid_t child = 0; children >> child;) {
    if (ProcessState(child) != 'S') {
      return false;
    }
  }
  return true;
}

std::vector<std::string> ChildCommands(pid_t pid) {
  const std::string task = "/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid);
  std::ifstream children(task + "/children");
  std::vector<std::string> comms;
  for (pid_t child = 0; children >> child;) {
    std::ifstream comm("/proc/" + std::to_string(child) + "/comm");
    std::string name;
    std::getline(comm, name);
    comms.push_back(name);
  }
  std::sort(comms.begin(), comms.end());
  return comms;
}

void TestSampleSeesARealChildTree() {
  const pid_t tree = ::fork();
  if (tree == 0) {
    ::setpgid(0, 0);
    ::execl("/bin/sh", "sh", "-c", "sleep 30 & sleep 30 & wait", static_cast<char*>(nullptr));
    ::_exit(127);
  }
  const pid_t busy = ::fork();
  if (busy == 0) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    volatile unsigned long spin = 0;
    while (std::chrono::steady_clock::now() < end) {
      spin = spin + 1;
    }
    ::_exit(0);
  }
  ProcessActivity activity;
  const std::vector<ProcessActivity::Root> roots = {{.pid = tree}, {.pid = tree, .subtree = false}, {.pid = busy}};
  Expect(WaitUntil([&] {
                     return ChildCommands(tree) == std::vector<std::string>{"sleep", "sleep"} && TreeAtRest(tree);
                   },
                   std::chrono::seconds(10), std::chrono::milliseconds(20)),
         "the shell has started both sleeps, and all three are asleep");
  const std::vector<ProcessActivity::Figures> first = activity.Sample(roots);
  Expect(first[0].rss_bytes > first[1].rss_bytes && first[1].rss_bytes > 0,
         "the shell's tree holds more than the shell");
  Expect(first[2].cpu_permille == -1 || first[2].cpu_permille >= 0, "a figure or not reported");
  {
    std::vector<ProcessActivity::Stat> everything;
    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
      const std::string name = entry.path().filename().string();
      if (name.empty() || name[0] < '1' || name[0] > '9') {
        continue;
      }
      std::ifstream file(entry.path() / "stat");
      std::string line;
      if (std::getline(file, line)) {
        if (const auto stat = ProcessActivity::ParseStat(line); stat.has_value()) {
          everything.push_back(*stat);
        }
      }
    }
    ProcessActivity walked;
    const std::vector<ProcessActivity::Figures> whole =
        walked.Measure(everything, roots, std::chrono::steady_clock::now(), 100, ::sysconf(_SC_PAGESIZE));
    const std::vector<ProcessActivity::Figures> trees = ProcessActivity().Sample(roots);
    Expect(whole[0].rss_bytes > whole[1].rss_bytes && trees[0].rss_bytes > trees[1].rss_bytes,
           "both see the shell's children: " + std::to_string(whole[0].rss_bytes) + "/" +
               std::to_string(whole[1].rss_bytes) + " " + std::to_string(trees[0].rss_bytes) + "/" +
               std::to_string(trees[1].rss_bytes));
    const auto close = [](std::int64_t a, std::int64_t b) { return std::abs(a - b) <= 64 * 4096; };
    Expect(close(whole[0].rss_bytes, trees[0].rss_bytes),
           "the tree read down the children files is the tree a full walk finds: " +
               std::to_string(whole[0].rss_bytes) + " vs " + std::to_string(trees[0].rss_bytes));
  }
  const auto busy_ticks = [busy] {
    std::ifstream file("/proc/" + std::to_string(busy) + "/stat");
    std::string line;
    std::getline(file, line);
    const auto stat = ProcessActivity::ParseStat(line);
    return stat.has_value() ? stat->own_ticks : 0;
  };
  ProcessActivity fresh;
  const std::uint64_t ticks_before = busy_ticks();
  const auto wall_before = std::chrono::steady_clock::now();
  Expect(fresh.Sample(roots)[2].cpu_permille == -1, "no share on a pid's first sample");
  std::this_thread::sleep_for(std::chrono::seconds(1));
  const std::vector<ProcessActivity::Figures> second = fresh.Sample(roots);
  const std::uint64_t ticks_after = busy_ticks();
  const double wall_ms = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - wall_before)
                             .count();
  const double kernel_permille = static_cast<double>(ticks_after - ticks_before) * 1000.0 /
                                 static_cast<double>(::sysconf(_SC_CLK_TCK)) * 1000.0 / wall_ms;
  const double slack = 2.0 * 1000.0 / static_cast<double>(::sysconf(_SC_CLK_TCK)) * 1000.0 / wall_ms;
  Expect(second[2].cpu_permille > 0 &&
             second[2].cpu_permille <= kernel_permille * 1.1 + slack &&
             second[2].cpu_permille >= kernel_permille * 0.8 - slack,
         "the busy loop's share is the CPU the kernel gave it: sampled " +
             std::to_string(second[2].cpu_permille) + " permille, kernel " +
             std::to_string(static_cast<int>(kernel_permille)) + " over " +
             std::to_string(static_cast<int>(wall_ms)) + " ms");
  ::kill(-tree, SIGKILL);
  ::kill(busy, SIGKILL);
  ::waitpid(tree, nullptr, 0);
  ::waitpid(busy, nullptr, 0);
}

void TestStatusListsTerminalsAndProcessesAcrossRoots() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root_a = dir.scratch() / "a";
  const std::filesystem::path root_b = dir.scratch() / "b";
  std::filesystem::create_directories(root_a);
  std::filesystem::create_directories(root_b);

  auto a = ConnectWithRoot(dir, root_a);
  TerminalSession shell;
  TerminalSessionTestAccess::Reset(shell, 24, 80);
  auto channel = remote::RemoteTerminalChannel::Open(
      a, terminal::HostTerminalSource::OpenRequest{.root = root_a, .working_directory = root_a, .shell = {"sh"}}, shell,
      [](const std::filesystem::path& path) { return path; });
  Expect(channel != nullptr, "the terminal opens");
  TerminalSessionTestAccess::EnterHostMode(shell, channel);
  Expect(WaitUntil([&] { return channel->handle() != 0; }, std::chrono::seconds(10)), "it is answered");

  int kept_pid = -1;
  std::uint64_t kept_handle = 0;
  {
    auto b = ConnectWithRoot(dir, root_b);
    const remote::RemoteServerClient::Spawned spawned =
        b->Spawn({"sleep", "120"}, root_b, {}, true, {});
    if (spawned.handle == 0) {
      Expect(false, "spawned: " + spawned.error);
      return;
    }
    kept_handle = spawned.handle;
    kept_pid = spawned.pid;
    b->peer().Fail("link dropped");
  }

  auto observer = ConnectWithRoot(dir, root_a);
  std::string error;
  std::optional<remote::ServerStatus> status;
  Expect(WaitUntil(
             [&] {
               status = observer->Status(&error);
               if (!status.has_value() || !status->processes.has_value() || !status->terminals.has_value() ||
                   status->terminals->rows.empty() || !status->terminals->rows.front().pid.has_value()) {
                 return false;
               }
               for (const remote::ServerProcess& process : *status->processes) {
                 if (process.handle == kept_handle && process.detached_for.has_value()) {
                   return true;
                 }
               }
               return false;
             },
             std::chrono::seconds(10)),
         [&] { return "the kept process is listed as detached, the terminal with its shell: " + error; });
  const remote::ServerProcess* kept = nullptr;
  for (const remote::ServerProcess& process : *status->processes) {
    if (process.handle == kept_handle) {
      kept = &process;
    }
  }
  Expect(kept != nullptr && kept->root == root_b.string() && kept->kept && kept->pid == kept_pid &&
             kept->cwd == root_b.string() && !kept->exited,
         "under its spawning root, kept, with its pid and directory");
  Expect(kept != nullptr && kept->argv.size() == 2 && kept->argv[0] == "sleep",
         "with the argv it was spawned with");
  Expect(kept != nullptr && !kept->figures.rss_bytes.has_value(), "no figures without `activity`");
  Expect(status->terminals.has_value() && status->terminals->rows.size() == 1 &&
             status->terminals->rows.front().root == root_a.string() && status->terminals->rows.front().pid.has_value() &&
             status->terminals->rows.front().scrollback_lines.has_value(),
         "the terminal, with its shell's pid and its line count");
  bool counted = false;
  for (const remote::ServerWorkspace& workspace : status->workspaces) {
    if (workspace.root == root_a.string()) {
      counted = workspace.terminals == 1 && workspace.processes == 0 && workspace.clients == 2;
    }
  }
  Expect(counted, "the workspace's counts come from the rows");
  Expect(status->uptime.has_value() && status->pid.has_value() && !status->server.rss_bytes.has_value(),
         "the server's uptime, and no figures");
  Expect(status->host == remote::ServerHost{} && !status->workspaces.empty() &&
             status->workspaces.front().disk_total.value_or(0) > 0 && status->workspaces.front().disk_mount.empty(),
         "no host figures and no mount point without `activity`; the disk's size is always there");

  (void)observer->Status(&error, true);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  status = observer->Status(&error, true);
  Expect(status.has_value() && status->server.rss_bytes.value_or(0) > 0 && status->server.cpu_permille.has_value(),
         "the server's own memory and share");
  Expect(status->host.cpus.value_or(0) > 0 && status->host.cpu_permille.has_value() &&
             status->host.memory_total.value_or(0) > 0 && status->host.memory_available.has_value(),
         "the host's CPUs, their share since the previous sample, and its memory");
  for (const remote::ServerWorkspace& workspace : status->workspaces) {
    Expect(!workspace.disk_mount.empty() && workspace.root.starts_with(workspace.disk_mount),
           "each workspace's filesystem is named by its mount point: " + workspace.root + " on '" +
               workspace.disk_mount + "'");
  }
  Expect(remote::DistinctDisks(*status).size() == 1, "two workspaces on one filesystem are one disk");
  for (const remote::ServerProcess& process : status->processes.value_or(std::vector<remote::ServerProcess>{})) {
    if (process.handle == kept_handle) {
      Expect(process.figures.rss_bytes.value_or(0) > 0 && process.figures.cpu_permille.has_value(),
             "the kept process's memory and share");
    }
  }
  Expect(status->terminals.has_value() && !status->terminals->rows.empty() &&
             status->terminals->rows.front().figures.rss_bytes.value_or(0) > 0,
         "the terminal's shell tree's memory");

  Expect(status->terminals.has_value() && !status->terminals->rows.empty() &&
             status->terminals->rows.front().command.empty(),
         "an idle shell has nothing in its foreground but itself: no command");

  for (const char c : std::string_view("sleep 30")) {
    TerminalSession::KeyPress press;
    press.key = TerminalSession::KeyPress::Key::Char;
    press.codepoint = static_cast<unsigned char>(c);
    (void)shell.SendKeyPress(press);
  }
  TerminalSession::KeyPress enter;
  enter.key = TerminalSession::KeyPress::Key::Enter;
  (void)shell.SendKeyPress(enter);
  Expect(WaitUntil(
             [&] {
               status = observer->Status(&error, true);
               return status.has_value() && status->terminals.has_value() && !status->terminals->rows.empty() &&
                      status->terminals->rows.front().command == "sleep";
             },
             std::chrono::seconds(10)),
         [&] { return "a terminal running `sleep 30` says so: '" +
             (status.has_value() && status->terminals.has_value() && !status->terminals->rows.empty()
                  ? status->terminals->rows.front().command
                  : std::string("?")) +
             "'"; });

  const std::string table = remote::FormatServerStatusTable(*status);
  Expect(table.find(root_b.string()) != std::string::npos && table.find("sleep 120") != std::string::npos &&
             table.find("kept ") != std::string::npos && table.find("terminal #") != std::string::npos &&
             table.find("(sleep)") != std::string::npos,
         "the table lists the terminal and the kept process:\n" + table);

  util::JsonObject end;
  end["handle"] = util::JsonValue(static_cast<std::int64_t>(kept_handle));
  observer->peer().Notify(remote::method::kProcEnd, util::JsonValue(std::move(end)));
  Expect(WaitUntil([&] { return ::kill(kept_pid, 0) != 0; }, std::chrono::seconds(10)), "the process ends");
  Expect(WaitUntil(
             [&] {
               status = observer->Status(&error);
               return status.has_value() && status->processes.has_value() && status->processes->empty();
             },
             std::chrono::seconds(10)),
         "and is forgotten");
  shell.Stop();
}

void TestActivitySubscriptionPushesOnlyWhileSubscribed() {
  ShortServerDir dir;
  StartServer(dir);
  const std::filesystem::path root = dir.scratch() / "r";
  std::filesystem::create_directories(root);
  auto client = ConnectWithRoot(dir, root);
  std::atomic<int> pushes{0};
  std::string error;
  const std::optional<remote::ServerStatus> now =
      client->SubscribeActivity([&](const remote::ServerStatus&) { ++pushes; }, &error);
  Expect(now.has_value() && now->server.rss_bytes.has_value() && now->activity_subscribers == 1,
         "the reply is the status with activity: " + error);
  Expect(WaitUntil([&] { return pushes.load() >= 2; }, std::chrono::seconds(15)), "pushes arrive every interval");
  client->UnsubscribeActivity();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const int settled = pushes.load();
  std::this_thread::sleep_for(kServerSampleInterval * 2 + std::chrono::milliseconds(500));
  Expect(pushes.load() == settled, "no push after the last unsubscribe");
  std::optional<remote::ServerStatus> status = client->Status(&error);
  Expect(status.has_value() && status->activity_subscribers == 0, "and the server holds no subscriber");

  {
    auto gone = ConnectWithRoot(dir, root);
    Expect(gone->SubscribeActivity([](const remote::ServerStatus&) {}, &error).has_value(), "subscribed");
    gone->peer().Fail("link dropped");
  }
  Expect(WaitUntil(
             [&] {
               status = client->Status(&error);
               return status.has_value() && status->activity_subscribers == 0;
             },
             std::chrono::seconds(10)),
         "a subscriber whose connection closed is dropped");
}

void TestDecoderTrustsNoActivityField() {
  const remote::ServerStatus status = Parse(R"({
    "release": "2.1", "pid": 77,
    "server": {"uptime_ms": 5000, "rss_bytes": "lots", "cpu_permille": -1, "activity_subscribers": 2},
    "workspaces": [
      {"root": "/srv/p", "clients": 1, "terminals": 1, "processes": 99999999999999999, "files": 12,
       "hashed": -3, "watch": "telepathy"},
      {"root": 5}
    ],
    "terminals": [
      {"handle": 3, "root": "/srv/p", "clients": 0, "pid": -4, "scrollback_lines": 100,
       "rss_bytes": 4096, "cpu_permille": 250}
    ],
    "processes": [
      {"handle": 9, "root": "/srv/p", "argv": ["clangd", "--log=error"], "pid": 1234, "kept": true,
       "detached_ms": 720000, "buffered_bytes": 10, "rss_bytes": 1048576, "cpu_permille": 3},
      {"handle": 10, "root": "/srv/p", "argv": ["x", 7]},
      {"handle": 11, "root": "/srv/p", "argv": "x"},
      {"handle": -1, "root": "/srv/p", "argv": []},
      {"handle": 12, "root": "/srv/p", "argv": [], "pid": 99999999999, "rss_bytes": -5, "cpu_permille": 1e9}
    ]
  })");
  Expect(status.release == "2.1" && status.pid == 77, "release and pid");
  Expect(status.uptime == std::chrono::milliseconds(5000) && !status.server.rss_bytes.has_value() &&
             !status.server.cpu_permille.has_value() && status.activity_subscribers == 2,
         "a mistyped figure and the first sample's -1 read as not reported");
  Expect(status.workspaces.size() == 1, "a workspace with no root is dropped");
  Expect(status.workspaces.front().files == std::optional<std::size_t>(12) &&
             !status.workspaces.front().hashed.has_value() && status.workspaces.front().processes == 0 &&
             status.workspaces.front().watch.empty(),
         "out-of-range counts and an unknown watch mode read as not reported");
  Expect(status.terminals.has_value() && status.terminals->rows.size() == 1 && !status.terminals->rows.front().pid.has_value() &&
             status.terminals->rows.front().figures.cpu_permille == 250,
         "a negative pid is not a pid; the figures are kept");
  Expect(status.processes.has_value() && status.processes->size() == 2, "rows with bad argv or handle are dropped");
  const remote::ServerProcess& clangd = status.processes->front();
  Expect(clangd.kept && clangd.detached_for == std::chrono::milliseconds(720000) &&
             clangd.figures.rss_bytes == 1048576 && clangd.argv.size() == 2,
         "a kept process with its age and memory");
  const remote::ServerProcess& odd = status.processes->back();
  Expect(!odd.pid.has_value() && !odd.figures.rss_bytes.has_value() && !odd.figures.cpu_permille.has_value(),
         "an absurd pid, a negative size and a non-integer share read as not reported");
  Expect(!Parse(R"({"processes": 3})").processes.has_value(), "an older server's count is not a listing");

  const remote::ServerHost host = Parse(R"({"host": {"cpus": 16, "cpu_permille": 230,
      "memory_total": 64000000000, "memory_available": 16000000000}})").host;
  Expect(host.cpus == 16 && host.cpu_permille == 230 && host.memory_total == 64000000000 &&
             host.memory_available == 16000000000,
         "the host's figures");
  const remote::ServerHost hostile = Parse(R"({"host": {"cpus": 0, "cpu_permille": 1001,
      "memory_total": 1000, "memory_available": 2000}})").host;
  Expect(hostile == remote::ServerHost{},
         "no CPUs, a share over the whole machine and more memory available than there is read as not reported");
  Expect(Parse(R"({"host": {"memory_total": 1000}})").host == remote::ServerHost{} &&
             Parse(R"({"host": [16]})").host == remote::ServerHost{} && Parse("{}").host == remote::ServerHost{},
         "half a memory figure, a mistyped block or an older server's none");
  const remote::ServerStatus mounted = Parse(R"({"workspaces": [
      {"root": "/srv/p", "clients": 1, "disk_free": 10, "disk_total": 100, "disk_mount": "/srv"},
      {"root": "/srv/q", "clients": 1, "disk_free": 12, "disk_total": 100, "disk_mount": "/srv"},
      {"root": "/data/r", "clients": 1, "disk_free": 50, "disk_total": 200, "disk_mount": "/data"},
      {"root": "/odd", "clients": 1, "disk_free": 300, "disk_total": 200, "disk_mount": "/odd"},
      {"root": "/none", "clients": 1, "disk_mount": 7}]})");
  const std::vector<remote::ServerDisk> disks = remote::DistinctDisks(mounted);
  Expect(disks.size() == 2 && disks[0].workspace->root == "/srv/p" && disks[1].workspace->disk_mount == "/data" &&
             disks[0].total == 100 && disks[0].free == 10,
         "one disk per mount point, in workspace order; a row with no sane size is none");
  Expect(mounted.workspaces.back().disk_mount.empty(), "a mount point that is not text is not reported");
}

void TestStatusTableAndFigureWords() {
  Expect(remote::FormatCpuShare(std::nullopt) == remote::kNotReported, "not reported");
  Expect(remote::FormatCpuShare(32) == "3.2%" && remote::FormatCpuShare(999) == "99.9%" &&
             remote::FormatCpuShare(1500) == "150%" && remote::FormatCpuShare(16000) == "1600%",
         "per mille of a core, whole percents once it is more than one");
  constexpr std::int64_t kGb = std::int64_t{1} << 30;
  Expect(remote::FormatBytesOf(36 * kGb + kGb / 5, 61 * kGb + 2 * kGb / 5) == "36.2 / 61.4 GB" &&
             remote::FormatBytesOf(858 * kGb, 935 * kGb) == "858 / 935 GB" &&
             remote::FormatBytesOf(1536 * kGb, 2048 * kGb) == "1.5 / 2.0 TB" &&
             remote::FormatBytesOf(std::int64_t{300} << 20, std::int64_t{900} << 20) == "300 / 900 MB",
         "a used share in the whole's unit, with a decimal while it is short");
  Expect(remote::FormatFigureColumns(remote::ActivityFigures{.rss_bytes = 12 << 20, .cpu_permille = 755}) ==
                 "75.5%   12 MB" &&
             remote::FormatFigureColumns(remote::ActivityFigures{.rss_bytes = std::int64_t{180} << 20}) ==
                 "    \xe2\x80\xa6  180 MB" &&
             remote::FormatFigureColumns(remote::ActivityFigures{}).empty(),
         "figures in two right-aligned columns; a first sample's share is a placeholder, no figures are nothing");
  const auto pid_column = [](const char* cwd) {
    remote::ServerStatus status;
    status.terminals = remote::ServerTerminals{
        .rows = {remote::ServerTerminal{.handle = 1, .root = "/repo", .cwd = cwd, .command = {}, .pid = 7}}};
    const std::string table = remote::FormatServerStatusTable(status);
    const std::size_t line = table.find("terminal #1");
    return remote::DisplayColumns(std::string_view(table).substr(line, table.find("pid 7") - line));
  };
  Expect(pid_column("/repo/a\xc3\xb1o") == pid_column("/repo/ano"), "the table's columns line up under any name");
  Expect(remote::PadLeft("\xe2\x80\xa6", 3) == "  \xe2\x80\xa6" && remote::PadRight("a\xc2\xb7", 4) == "a\xc2\xb7  " &&
             remote::PadLeft("wide", 2) == "wide",
         "padding counts characters, not bytes");
  const remote::ServerHost host{.cpus = 16, .cpu_permille = 234, .memory_total = 64 * kGb, .memory_available = 16 * kGb};
  Expect(remote::FormatHostCpu(host) == "23% \xc2\xb7 16 cores" &&
             remote::FormatHostCpu(remote::ServerHost{.cpus = 1}) == "1 core" &&
             remote::FormatHostCpu(remote::ServerHost{}).empty(),
         "the host's share of all its CPUs: " + remote::FormatHostCpu(host));
  Expect(remote::FormatHostFigures(host) == "CPU 23% \xc2\xb7 16 cores \xc2\xb7 memory 48.0 / 64.0 GB" &&
             remote::FormatHostFigures(remote::ServerHost{}).empty(),
         "the host's line: " + remote::FormatHostFigures(host));
  using remote::Pressure;
  Expect(remote::CpuPressure(remote::ServerHost{.cpu_permille = 599}) == Pressure::Normal &&
             remote::CpuPressure(remote::ServerHost{.cpu_permille = 600}) == Pressure::High &&
             remote::CpuPressure(remote::ServerHost{.cpu_permille = 900}) == Pressure::Critical &&
             remote::CpuPressure(remote::ServerHost{}) == Pressure::Normal,
         "a host's CPU is high from three fifths busy and critical from nine tenths");
  Expect(remote::MemoryPressure(host) == Pressure::Normal &&
             remote::MemoryPressure(remote::ServerHost{.memory_total = 64 * kGb, .memory_available = 15 * kGb}) ==
                 Pressure::High &&
             remote::MemoryPressure(remote::ServerHost{.memory_total = 64 * kGb, .memory_available = 6 * kGb}) ==
                 Pressure::Critical &&
             remote::MemoryPressure(remote::ServerHost{}) == Pressure::Normal,
         "under a tenth of the memory available is low");
  Expect(remote::FormatBytes(41 * 1024 * 1024) == "41 MB" && remote::FormatBytes(820 * 1024) == "820 KB" &&
             remote::FormatBytes(std::int64_t{3} << 30) == "3.0 GB",
         "bytes");
  Expect(remote::FormatAge(std::chrono::seconds(12)) == "12 s" && remote::FormatAge(std::chrono::minutes(12)) == "12 min" &&
             remote::FormatAge(std::chrono::minutes(185)) == "3 h 5 min" &&
             remote::FormatAge(std::chrono::hours(52)) == "2 d 4 h",
         "ages");
  Expect(remote::ProcessDisplayName({"/usr/bin/clangd", "--background-index"}) == "clangd --background-index",
         "the program's directory is dropped");
  Expect(remote::ProcessDisplayName({"x", std::string(100, 'a')}, 10).size() < 16, "long names are cut");
  Expect(remote::TerminalPlace("/srv/p", "/srv/p") == "." && remote::TerminalPlace("/srv/p/src", "/srv/p") == "src" &&
             remote::TerminalPlace("/srv/pp", "/srv/p") == "/srv/pp" && remote::TerminalPlace("", "/srv/p").empty(),
         "a terminal's place against its root");
  const remote::ServerStatus status = Parse(R"({
    "release": "2.1", "pid": 77, "server": {"uptime_ms": 7200000, "rss_bytes": 8388608, "cpu_permille": 4},
    "host": {"cpus": 8, "cpu_permille": 120, "memory_total": 17179869184, "memory_available": 8589934592},
    "workspaces": [{"root": "/srv/p", "clients": 1, "terminals": 1, "processes": 1, "files": 1520, "watch": "native",
                    "disk_free": 227633266688, "disk_total": 1000000000000}],
    "terminals": [{"handle": 3, "root": "/srv/p", "cwd": "/srv/p/sub", "clients": 2, "pid": 4242,
                   "rss_bytes": 42991616, "cpu_permille": 32}],
    "processes": [{"handle": 9, "root": "/srv/p", "argv": ["clangd"], "pid": 4300, "kept": true, "detached_ms": 720000,
                   "rss_bytes": 188743680, "cpu_permille": 0},
                  {"handle": 4, "root": "/srv/gone", "argv": ["make", "-j8"], "pid": 5000}]
  })");
  const std::string table = remote::FormatServerStatusTable(status);
  const std::string expected =
      "microide-server 2.1 \xc2\xb7 pid 77 \xc2\xb7 up 2 h \xc2\xb7 0.4% \xc2\xb7 8 MB\n"
      "host \xc2\xb7 CPU 12% \xc2\xb7 8 cores \xc2\xb7 memory 8.0 / 16.0 GB\n"
      "\n"
      "/srv/p \xc2\xb7 1 client \xc2\xb7 1520 files \xc2\xb7 watch native \xc2\xb7 212.0 GB free\n"
      "    terminal #3 sub                         pid 4242    2 clients           3.2% \xc2\xb7 41 MB\n"
      "    clangd                                  pid 4300    kept 12 min         0.0% \xc2\xb7 180 MB\n"
      "\n"
      "/srv/gone \xc2\xb7 not open\n"
      "    make -j8                                pid 5000    running             \xe2\x80\xa6 \xc2\xb7 \xe2\x80\xa6\n";
  Expect(table == expected, "the table:\n" + table + "\nexpected:\n" + expected);

  const std::string hostile = remote::FormatServerStatusTable(Parse(R"({
    "terminals": [{"handle": 1, "root": "/srv/\u001b]0;t\u0007", "cwd": "/srv/x\u009b2J", "command": "a\nb", "pid": 1}],
    "processes": [{"handle": 2, "root": "/srv/\u001b]0;t\u0007", "argv": ["sh", "-c", "\u001b[2Jecho\r\u007f"], "pid": 2}]
  })"));
  Expect(hostile.find_first_of("\x1b\x07\r\x7f") == std::string::npos && hostile.find("\xc2\x9b") == std::string::npos &&
             hostile.find("a\nb") == std::string::npos,
         "a name sends the terminal that prints the table no control character:\n" + hostile);

  const auto disk = [](std::string_view fields) {
    return Parse("{\"workspaces\": [{\"root\": \"/srv/p\", \"clients\": 1" + std::string(fields) + "}]}")
        .workspaces.front();
  };
  Expect(remote::FormatWorkspaceFigures(disk(R"(, "disk_free": 3328599654, "disk_total": 1000000000000)")) ==
             "1 client \xc2\xb7 low disk: 3.1 GB free",
         "under 10 GB of a large disk reads low");
  Expect(!remote::DiskIsLow(disk(R"(, "disk_free": 3328599654, "disk_total": 21474836480)")),
         "3 GB of a 20 GB disk is over a tenth of it");
  Expect(remote::DiskIsLow(disk(R"(, "disk_free": 1073741824, "disk_total": 21474836480)")),
         "1 GB of a 20 GB disk is not");
  Expect(remote::DiskPressure(disk(R"(, "disk_free": 322122547200, "disk_total": 1003948441600)")) ==
                 remote::Pressure::Normal &&
             remote::DiskPressure(disk(R"(, "disk_free": 82463372083, "disk_total": 1003948441600)")) ==
                 remote::Pressure::High &&
             remote::DiskPressure(disk(R"(, "disk_free": 1073741824, "disk_total": 21474836480)")) ==
                 remote::Pressure::Critical &&
             remote::DiskPressure(disk("")) == remote::Pressure::Normal,
         "a disk is high under a fifth free and critical when low");
  Expect(remote::FormatWorkspaceFigures(disk("")) == "1 client" &&
             remote::FormatWorkspaceFigures(disk(R"(, "disk_free": -5, "disk_total": "big")")) == "1 client",
         "an older server's row, or a hostile one, shows no disk figure");
}

}

void RegisterRemoteHostActivityTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RemoteHostActivity/StatLineParsesAroundAHostileComm", TestStatLineParsesAroundAHostileComm);
  AddTest(tests, "RemoteHostActivity/MeasureSumsSubtreesAndTakesDeltas", TestMeasureSumsSubtreesAndTakesDeltas);
  AddTest(tests, "RemoteHostActivity/SampleSeesARealChildTree", TestSampleSeesARealChildTree);
  AddTest(tests, "RemoteHostActivity/HostFiguresComeFromProcStatAndMeminfo", TestHostFiguresComeFromProcStatAndMeminfo);
  AddTest(tests, "RemoteHostActivity/StatusListsTerminalsAndProcessesAcrossRoots",
          TestStatusListsTerminalsAndProcessesAcrossRoots);
  AddTest(tests, "RemoteHostActivity/SubscriptionPushesOnlyWhileSubscribed",
          TestActivitySubscriptionPushesOnlyWhileSubscribed);
  AddTest(tests, "RemoteHostActivity/DecoderTrustsNoActivityField", TestDecoderTrustsNoActivityField);
  AddTest(tests, "RemoteHostActivity/StatusTableAndFigureWords", TestStatusTableAndFigureWords);
}

}
