#include "TestSupport.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "project/LocalTreeOps.h"
#include "util/CrashPoint.h"
#include "util/CrashPointControl.h"
#include "util/DurableFile.h"
#include "util/Parse.h"
#include "util/TextFileIO.h"

namespace microide::tests {

namespace {

constexpr std::string_view kHelperFlag = "--local-write-fault-client";

constexpr std::string_view kLinksRefused = "+links-refused";
constexpr std::string_view kExchangeRefused = "+exchange-refused";
constexpr std::string_view kLinkingAsideSite = "tree-op.linking-aside";
constexpr std::string_view kExchangingSite = "tree-op.exchanging";

std::atomic<std::size_t> g_steps{0};
std::atomic<std::size_t> g_kill_at{std::numeric_limits<std::size_t>::max()};
std::atomic<bool> g_refuse_links{false};
std::atomic<bool> g_refuse_exchange{false};
std::atomic<std::size_t> g_links_refused{0};

int KillAtStep(const char* site, std::string_view ) {
  if (g_steps.fetch_add(1) == g_kill_at.load()) {
    ::raise(SIGKILL);
  }
  if (g_refuse_links.load() && std::string_view(site) == kLinkingAsideSite) {
    g_links_refused.fetch_add(1);
    return EPERM;
  }
  if (g_refuse_exchange.load() && std::string_view(site) == kExchangingSite) {
    return EINVAL;
  }
  return 0;
}

std::string ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

struct HelperRun {
  bool killed = false;
  int exit_code = -1;
  std::size_t steps = 0;
  std::size_t links_refused = 0;
};

HelperRun RunHelper(const std::filesystem::path& target, const std::filesystem::path& content_file,
                    std::string_view mode, std::size_t kill_at) {
  int out[2];
  if (::pipe2(out, O_CLOEXEC) != 0) {
    return {};
  }
  const pid_t pid = ::fork();
  if (pid == 0) {
    ::dup2(out[1], STDOUT_FILENO);
    const std::string self = std::filesystem::read_symlink("/proc/self/exe").string();
    const std::string kill = std::to_string(kill_at);
    const std::string target_text = target.string();
    const std::string content_text = content_file.string();
    const std::string mode_text(mode);
    ::execl(self.c_str(), self.c_str(), std::string(kHelperFlag).c_str(), target_text.c_str(),
            content_text.c_str(), mode_text.c_str(), kill.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(out[1]);
  std::string printed;
  char buffer[64];
  for (ssize_t n; (n = ::read(out[0], buffer, sizeof(buffer))) > 0;) {
    printed.append(buffer, static_cast<std::size_t>(n));
  }
  ::close(out[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  HelperRun run;
  run.killed = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
  run.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  const std::size_t line_end = printed.find('\n');
  if (const auto steps = util::ParseSize(printed.substr(0, line_end)); steps.has_value()) {
    run.steps = *steps;
  }
  if (line_end != std::string::npos) {
    const std::string rest = printed.substr(line_end + 1);
    if (const auto refused = util::ParseSize(rest.substr(0, rest.find('\n'))); refused.has_value()) {
      run.links_refused = *refused;
    }
  }
  return run;
}

struct Case {
  std::string name;
  std::optional<std::string> old_content;
  std::string new_content;
  bool through_symlink = false;
};

void RunCase(const Case& c) {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "project";
  std::filesystem::create_directories(dir);
  const std::filesystem::path content = temp.path() / "new-content";
  WriteFile(content, c.new_content);
  const auto reset = [&]() -> std::filesystem::path {
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    std::filesystem::create_directories(dir);
    const std::filesystem::path real = dir / "file.txt";
    if (c.old_content.has_value()) {
      WriteFile(real, *c.old_content);
    }
    if (c.through_symlink) {
      std::filesystem::create_symlink("file.txt", dir / "link.txt");
      return dir / "link.txt";
    }
    return real;
  };
  const std::string_view mode = c.old_content.has_value() ? "replace" : "create";
  const HelperRun clean = RunHelper(reset(), content, mode, std::numeric_limits<std::size_t>::max());
  Expect(clean.exit_code == 0 && clean.steps > 0,
         c.name + ": an undisturbed write succeeds and passes crash points (" + std::to_string(clean.steps) + ")");
  Expect(ReadAll(dir / "file.txt") == c.new_content, c.name + ": an undisturbed write leaves the new bytes");
  for (std::size_t step = 0; step < clean.steps; ++step) {
    const std::filesystem::path target = reset();
    const HelperRun run = RunHelper(target, content, mode, step);
    Expect(run.killed, c.name + ": the helper is killed at step " + std::to_string(step));
    std::error_code error;
    const bool exists = std::filesystem::exists(dir / "file.txt", error);
    const std::string now = exists ? ReadAll(dir / "file.txt") : std::string();
    const bool old_bytes = c.old_content.has_value() ? exists && now == *c.old_content : !exists;
    const bool new_bytes = exists && now == c.new_content;
    Expect(old_bytes || new_bytes, c.name + ": a kill at step " + std::to_string(step) + " of " +
                                       std::to_string(clean.steps) + " left " +
                                       (exists ? std::to_string(now.size()) + " bytes" : std::string("no file")) +
                                       ", neither the old content nor the new");
    if (c.through_symlink) {
      Expect(std::filesystem::is_symlink(target, error),
             c.name + ": the link survives a kill at step " + std::to_string(step));
    }
  }
}

void TestEveryCrashPointOfASaveLeavesTheOldOrTheNewFile() {
  std::string large;
  for (int i = 0; i < 40000; ++i) {
    large += "line " + std::to_string(i) + " of a large file\n";
  }
  for (const Case& c : std::vector<Case>{
           {"replace", std::string("old content\n"), "new content, longer than the old\n"},
           {"replace with a shorter file", std::string("a much longer old content\n"), "short\n"},
           {"replace a large file", std::string("old\n"), large},
           {"create", std::nullopt, "a new file's first save\n"},
           {"replace through a symlink", std::string("old through the link\n"), "new through the link\n", true},
       }) {
    RunCase(c);
  }
}

void TestEveryInjectedWriteFailureLeavesTheOldFile() {
  util::CrashPointControl::Install();
  for (const std::string_view site : {"durable.writing", "durable.fsyncing", "durable.renaming"}) {
    for (const auto& [name, code] : std::vector<std::pair<std::string_view, int>>{
             {"ENOSPC", ENOSPC}, {"EIO", EIO}, {"EROFS", EROFS}, {"EXDEV", EXDEV}}) {
      for (const bool create : {false, true}) {
        TemporaryDirectory dir;
        const std::filesystem::path target = dir.path() / "saved.txt";
        if (!create) {
          WriteFile(target, "old content\n");
        }
        const std::string what = std::string(name) + " at " + std::string(site) + (create ? " (create)" : "");
        std::string arm_error;
        Expect(util::CrashPointControl::Arm("fail=" + std::string(name) + ":" + std::string(site), &arm_error),
               "the rule arms: " + arm_error);
        std::error_code error;
        const bool ok = util::WriteTextFileAtomically(
            target, "new content\n", &error, create ? util::WriteTarget::CreateNew : util::WriteTarget::Replace);
        util::CrashPointControl::Disarm();
        Expect(!ok && error.value() == code, what + " fails the save with that error: " + error.message());
        Expect(create ? !std::filesystem::exists(target) : ReadAll(target) == "old content\n",
               what + " leaves the file as it was");
        std::size_t entries = 0;
        for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(dir.path())) {
          ++entries;
        }
        Expect(entries == (create ? 0u : 1u), what + " leaves no staging file behind");
      }
    }
  }
  util::SetCrashPointHook(nullptr);
}

struct TreeCase {
  std::string name;
  std::string mode;
};

void SetUpTree(const std::filesystem::path& dir, std::string_view mode) {
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  std::filesystem::create_directories(dir);
  if (mode == "tree-rename-dir") {
    WriteFile(dir / "from" / "inner.txt", "moved in\n");
    WriteFile(dir / "to" / "inner.txt", "old inner\n");
    WriteFile(dir / "to" / "only-old.txt", "only in the old folder\n");
    return;
  }
  WriteFile(dir / "from.txt", "the renamed file\n");
  WriteFile(dir / "to.txt", "the overwritten file\n");
}

bool ApplyTreeMode(const std::filesystem::path& dir, std::string_view mode) {
  using TreeOp = project::FileWriteGate::TreeOp;
  TreeOp op;
  op.overwrite = true;
  if (mode == "tree-create-over") {
    op.kind = TreeOp::Kind::CreateFile;
    op.path = dir / "to.txt";
  } else {
    op.kind = TreeOp::Kind::Rename;
    op.path = dir / (mode == "tree-rename-dir" ? "from" : "from.txt");
    op.new_path = dir / (mode == "tree-rename-dir" ? "to" : "to.txt");
  }
  return project::ApplyLocalTreeOps(std::span<const TreeOp>(&op, 1)).ok;
}

std::string DescribeTree(const std::filesystem::path& dir) {
  std::string out;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
    out += " " + entry.path().lexically_relative(dir).string();
    if (entry.is_regular_file()) {
      out += "=" + ReadAll(entry.path()).substr(0, 24);
    }
  }
  return out;
}

std::optional<std::string> ContentAt(const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) {
    return std::nullopt;
  }
  return ReadAll(path);
}

struct Refused {
  bool links = false;
  bool exchange = false;
};

bool OldFolderIsSetAside(const std::filesystem::path& dir) {
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (util::IsTemporaryStagingFilename(entry.path().filename().string()) &&
        ContentAt(entry.path() / "inner.txt") == "old inner\n" &&
        ContentAt(entry.path() / "only-old.txt").has_value()) {
      return true;
    }
  }
  return false;
}

std::string TreeStateProblem(const std::filesystem::path& dir, std::string_view mode, Refused refused) {
  if (mode == "tree-rename-dir") {
    const auto at_to = ContentAt(dir / "to" / "inner.txt");
    const auto at_from = ContentAt(dir / "from" / "inner.txt");
    const bool old_state = at_to == "old inner\n" && ContentAt(dir / "to" / "only-old.txt").has_value() &&
                           at_from == "moved in\n";
    const bool new_state = at_to == "moved in\n" && !ContentAt(dir / "to" / "only-old.txt").has_value() &&
                           !std::filesystem::exists(dir / "from");
    const bool swapped = !refused.exchange && at_to == "moved in\n" &&
                         !ContentAt(dir / "to" / "only-old.txt").has_value() && at_from == "old inner\n" &&
                         ContentAt(dir / "from" / "only-old.txt").has_value();
    const bool set_aside = refused.exchange && !std::filesystem::exists(dir / "to") && at_from == "moved in\n" &&
                           OldFolderIsSetAside(dir);
    return old_state || new_state || swapped || set_aside
               ? std::string()
               : "the folder is neither the old one, the moved one, the moved one with the old one under the "
                 "source's name, nor (no exchange: no filesystem call replaces a folder that holds files) the "
                 "old one whole under its staging name";
  }
  const auto at_to = ContentAt(dir / "to.txt");
  if (mode == "tree-create-over") {
    return at_to == "the overwritten file\n" || at_to == "" ? std::string()
                                                           : "to.txt is neither its old bytes nor the new empty file";
  }
  const auto at_from = ContentAt(dir / "from.txt");
  const bool old_state = at_to == "the overwritten file\n" && at_from == "the renamed file\n";
  const bool new_state = at_to == "the renamed file\n" && !at_from.has_value();
  const bool swapped = refused.links && !refused.exchange && at_to == "the renamed file\n" &&
                       at_from == "the overwritten file\n";
  return old_state || new_state || swapped
             ? std::string()
             : "neither the old pair, the renamed file, nor (links refused, exchanged) the renamed file with the "
               "old one under the source's name";
}

void TestEveryCrashPointOfAnOverwritingTreeOpLeavesTheOldOrTheNewTree() {
  for (const Refused refused : {Refused{}, Refused{.links = true}, Refused{.links = true, .exchange = true}}) {
    for (const TreeCase& c : std::vector<TreeCase>{{"rename a file over a file", "tree-rename-file"},
                                                   {"rename a folder over a folder", "tree-rename-dir"},
                                                   {"create a file over a file", "tree-create-over"}}) {
      const std::string name = c.name + (refused.links ? " (hard links refused)" : "") +
                               (refused.exchange ? " (exchange refused)" : "");
      const std::string mode = c.mode + (refused.links ? std::string(kLinksRefused) : std::string()) +
                               (refused.exchange ? std::string(kExchangeRefused) : std::string());
      TemporaryDirectory temp;
      const std::filesystem::path dir = temp.path() / "project";
      const std::filesystem::path unused = temp.path() / "unused";
      WriteFile(unused, "");
      SetUpTree(dir, c.mode);
      const HelperRun clean = RunHelper(dir, unused, mode, std::numeric_limits<std::size_t>::max());
      Expect(clean.exit_code == 0 && clean.steps > 0,
             name + ": an undisturbed op succeeds and passes crash points (" + std::to_string(clean.steps) + ")");
      Expect(TreeStateProblem(dir, c.mode, refused).empty(),
             name + ": an undisturbed op leaves the new tree:" + DescribeTree(dir));
      const bool links_a_file = c.mode != "tree-rename-dir";
      Expect((clean.links_refused > 0) == (refused.links && links_a_file),
             name + ": hard links were refused " + std::to_string(clean.links_refused) + " times");
      for (std::size_t step = 0; step < clean.steps; ++step) {
        SetUpTree(dir, c.mode);
        const HelperRun run = RunHelper(dir, unused, mode, step);
        Expect(run.killed, name + ": the helper is killed at step " + std::to_string(step));
        const std::string problem = TreeStateProblem(dir, c.mode, refused);
        Expect(problem.empty(), name + ": a kill at step " + std::to_string(step) + " of " +
                                    std::to_string(clean.steps) + " left " + problem + ":" + DescribeTree(dir));
      }
    }
  }
}

}

bool IsLocalWriteFaultClient(int argc, char** argv) { return argc > 1 && std::string_view(argv[1]) == kHelperFlag; }

int RunLocalWriteFaultClient(int argc, char** argv) {
  if (argc != 6) {
    return 2;
  }
  const std::filesystem::path target = argv[2];
  const std::string content = ReadAll(argv[3]);
  const std::string_view mode = argv[4];
  const auto kill_at = util::ParseSize(argv[5]);
  if (!kill_at.has_value()) {
    return 2;
  }
  g_kill_at.store(*kill_at);
  util::SetCrashPointHook(&KillAtStep);
  if (mode.starts_with("tree-")) {
    g_refuse_links.store(mode.find(kLinksRefused) != std::string_view::npos);
    g_refuse_exchange.store(mode.find(kExchangeRefused) != std::string_view::npos);
    const bool applied = ApplyTreeMode(target, mode.substr(0, mode.find('+')));
    util::SetCrashPointHook(nullptr);
    std::printf("%zu\n%zu\n", g_steps.load(), g_links_refused.load());
    std::fflush(stdout);
    return applied ? 0 : 1;
  }
  std::error_code error;
  const bool ok = util::WriteTextFileAtomically(
      target, content, &error, mode == "create" ? util::WriteTarget::CreateNew : util::WriteTarget::Replace);
  util::SetCrashPointHook(nullptr);
  std::printf("%zu\n", g_steps.load());
  std::fflush(stdout);
  return ok ? 0 : 1;
}

void RegisterLocalWriteFaultMatrixTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LocalWriteFaultMatrix/EveryCrashPointOfASaveLeavesTheOldOrTheNewFile",
          TestEveryCrashPointOfASaveLeavesTheOldOrTheNewFile);
  AddTest(tests, "LocalWriteFaultMatrix/EveryCrashPointOfAnOverwritingTreeOpLeavesTheOldOrTheNewTree",
          TestEveryCrashPointOfAnOverwritingTreeOpLeavesTheOldOrTheNewTree);
  AddTest(tests, "LocalWriteFaultMatrix/EveryInjectedWriteFailureLeavesTheOldFile",
          TestEveryInjectedWriteFailureLeavesTheOldFile);
}

}
