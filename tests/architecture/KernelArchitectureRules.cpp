#include "architecture/KernelArchitectureRules.h"
#include "architecture/CommentArchitectureRules.h"
#include "architecture/PerfArchitectureRules.h"
#include "architecture/InputGeometryArchitectureRules.h"

#include "architecture/LanguageHazardArchitectureRules.h"
#include "architecture/SourcePattern.h"
#include "architecture/WorkspaceCoordinatorArchitectureRules.h"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {

namespace {

constexpr std::array<std::string_view, 7> kKernelDirectories = {
    "util/", "platform/", "project/", "compare/", "persistence/", "terminal/", "server/",
};

bool IsKernelDirectory(std::string_view relative) {
  for (const std::string_view dir : kKernelDirectories) {
    if (relative.starts_with(dir)) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> ReadKernelSourceList(const std::filesystem::path& repo_root) {
  std::vector<std::string> sources;
  const std::string text = ReadText(repo_root / "CMakeLists.txt");
  const std::size_t begin = text.find("set(MICROIDE_KERNEL_SOURCES");
  if (begin == std::string::npos) {
    return sources;
  }
  const std::size_t end = text.find("\n)", begin);
  const SourcePattern source_line(R"(^\s*src/([^\s#)]+\.cpp)\s*$)", SourcePattern::Option::Multiline);
  const std::string body = text.substr(begin, end == std::string::npos ? std::string::npos
                                                                      : end - begin);
  for (SourceMatchIterator it(body.begin(), body.end(), source_line), last; it != last; ++it) {
    sources.push_back((*it)[1].str());
  }
  return sources;
}

bool IsSourceExtension(const std::filesystem::path& path) {
  const std::string ext = path.extension().string();
  return ext == ".h" || ext == ".hpp" || ext == ".cpp" || ext == ".inc";
}

}

RuleResult CheckKernelStaysFreeOfTheWindowingLibrary(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the kernel does not reach the windowing library";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }

  const SourcePattern local_include(R"RX(#\s*include\s*"([^"]+)")RX");
  const SourcePattern sdl_include(R"(#\s*include\s*<SDL3/[^>]+>)");
  const SourcePattern sdl_token(R"(\bSDL_[A-Za-z0-9_]+|\bUint(?:8|16|32|64)\b|\bSint(?:8|16|32|64)\b)");

  struct FileFacts {
    std::filesystem::path path;
    bool names_sdl = false;
    std::vector<std::string> includes;
  };
  std::map<std::string, FileFacts, std::less<>> files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file() || !IsSourceExtension(entry.path())) {
      continue;
    }
    const std::string key = std::filesystem::relative(entry.path(), src_dir).generic_string();
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    const auto code_match = [&](const SourcePattern& pattern) {
      for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
        const std::size_t pos = static_cast<std::size_t>(it->position());
        if (pos >= is_code.size() || is_code[pos]) {
          return true;
        }
      }
      return false;
    };
    FileFacts facts;
    facts.path = entry.path();
    facts.names_sdl = code_match(sdl_include) || code_match(sdl_token);
    for (SourceMatchIterator it(text.begin(), text.end(), local_include), end; it != end; ++it) {
      const std::size_t pos = static_cast<std::size_t>(it->position());
      if (pos < is_code.size() && !is_code[pos]) {
        continue;
      }
      facts.includes.push_back((*it)[1].str());
    }
    files.emplace(key, std::move(facts));
  }
  if (files.empty()) {
    result.missing_targets.push_back(Violation{
        .path = src_dir,
        .line = 1,
        .message = "found no source files to scan; the kernel layering rule is blind",
    });
    return result;
  }

  std::map<std::string, int, std::less<>> memo;
  std::map<std::string, std::string, std::less<>> taint_via;
  std::function<bool(const std::string&)> taints = [&](const std::string& key) -> bool {
    const auto it = files.find(key);
    if (it == files.end()) {
      return false;
    }
    if (it->second.names_sdl) {
      return true;
    }
    const auto cached = memo.find(key);
    if (cached != memo.end()) {
      if (cached->second == -1) {
        return false;
      }
      return cached->second == 1;
    }
    memo[key] = -1;
    for (const std::string& next : it->second.includes) {
      if (taints(next)) {
        taint_via[key] = next;
        memo[key] = 1;
        return true;
      }
    }
    memo[key] = 0;
    return false;
  };

  std::set<std::string, std::less<>> roots;
  const std::vector<std::string> cmake_kernel_sources = ReadKernelSourceList(repo_root);
  if (cmake_kernel_sources.empty()) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "CMakeLists.txt",
        .line = 1,
        .message = "could not read set(MICROIDE_KERNEL_SOURCES ...); the kernel layering "
                   "rule would fall back to directories and silently stop covering the "
                   "kernel files that live outside them",
    });
  }
  for (const std::string& source : cmake_kernel_sources) {
    if (files.contains(source)) {
      roots.insert(source);
    } else {
      result.missing_targets.push_back(Violation{
          .path = repo_root / "CMakeLists.txt",
          .line = 1,
          .message = "MICROIDE_KERNEL_SOURCES names src/" + source +
                     ", which does not exist; the build and this rule disagree about what "
                     "the kernel is",
      });
    }
  }
  for (const auto& [key, unused_facts] : files) {
    if (IsKernelDirectory(key)) {
      roots.insert(key);
    }
  }

  for (const std::string& key : roots) {
    const FileFacts& facts = files.find(key)->second;
    for (const std::string& included : facts.includes) {
      if (!files.contains(included) && included != "stb_image.h") {
        result.missing_targets.push_back(Violation{
            .path = facts.path,
            .line = 1,
            .message = "includes \"" + included +
                       "\", which resolves to nothing under src/; the kernel layering rule "
                       "cannot follow it and would pass this file vacuously",
        });
      }
    }
    if (!taints(key)) {
      continue;
    }
    std::string route;
    for (std::string step = key;;) {
      const auto next = taint_via.find(step);
      if (next == taint_via.end()) {
        break;
      }
      route += " -> ";
      route += next->second;
      step = next->second;
    }
    result.violations.push_back(Violation{
        .path = facts.path,
        .line = 1,
        .message = "kernel file reaches SDL" +
                   (route.empty() ? std::string(" directly") : route) +
                   "; the kernel must run in a process with no window (convert at the "
                   "shell boundary — util::Rgba8/util::KeyModifiers via render/SdlConvert.h, "
                   "util::WakeChannel via app/SdlWaker.h, util::Log for notices)",
    });
  }
  return result;
}

RuleResult CheckServerIncludesOnlyTheKernel(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "microide-server includes only the kernel";
  result.hard_fail = true;
  const std::filesystem::path server_dir = repo_root / "src" / "server";
  if (!RequireRuleTarget(result, server_dir)) {
    return result;
  }
  const SourcePattern local_include(R"RX(#\s*include\s*"([^"]+)")RX");
  std::size_t scanned = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(server_dir)) {
    if (!entry.is_regular_file() || !IsSourceExtension(entry.path())) {
      continue;
    }
    ++scanned;
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (SourceMatchIterator it(text.begin(), text.end(), local_include), end; it != end; ++it) {
      const std::size_t pos = static_cast<std::size_t>(it->position());
      if (pos < is_code.size() && !is_code[pos]) {
        continue;
      }
      const std::string included = (*it)[1].str();
      if (IsKernelDirectory(included)) {
        continue;
      }
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = static_cast<std::size_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(pos), '\n')) + 1,
          .message = "includes \"" + included +
                     "\", outside the kernel; the server links microide_kernel only",
      });
    }
  }
  if (scanned == 0) {
    result.missing_targets.push_back(Violation{
        .path = server_dir,
        .line = 1,
        .message = "found no server sources; this rule is scanning nothing",
    });
  }
  return result;
}

RuleResult CheckEverySpawnGoesThroughAProcessLauncher(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "every spawn goes through a ProcessLauncher";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }

  static constexpr std::array<const char*, 5> kExemptSuffixes = {
      "src/platform/ProcessLauncher.cpp", "src/platform/ProcessLauncher.h",
      "src/platform/Subprocess.cpp",      "src/platform/Subprocess.h",
      "src/platform/AsyncSubprocess.cpp",
  };
  static constexpr std::string_view kLauncherSuffix = "src/platform/ProcessLauncher.cpp";
  const SourcePattern run_subprocess(R"(\bRunSubprocess\s*\()");
  const SourcePattern async_start(R"(\.Start\s*\()");
  const SourcePattern async_type(R"(\bAsyncSubprocess\b)");
  const SourcePattern resolve_argv(R"(\bResolveArgv\s*\()");
  bool saw_any_primitive = false;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file() || !IsSourceExtension(entry.path())) {
      continue;
    }
    const std::string generic = entry.path().generic_string();
    bool exempt = false;
    for (const char* suffix : kExemptSuffixes) {
      if (generic.ends_with(suffix)) {
        exempt = true;
        break;
      }
    }
    const std::string text = ReadText(entry.path());
    if (exempt) {
      if (generic.ends_with(kLauncherSuffix) && CodeMaskedPatternAppears(text, run_subprocess)) {
        saw_any_primitive = true;
      }
      continue;
    }
    if (text.find("RunSubprocess") != std::string::npos) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, run_subprocess,
          "spawns must go through a platform::ProcessLauncher (LocalProcessLauncher() "
          "when the spawn must never follow the project, and say why), not "
          "platform::RunSubprocess directly");
    }
    if (text.find("AsyncSubprocess") != std::string::npos &&
        Search(text, async_type) && Search(text, async_start) &&
        !Search(text, resolve_argv)) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = 1,
          .message = "starts an AsyncSubprocess without resolving its argv through a "
                     "platform::ProcessLauncher; a language server or debug adapter "
                     "started on the wrong machine reports line numbers for a file "
                     "nobody is looking at",
      });
    }
  }
  if (!saw_any_primitive) {
    result.missing_targets.push_back(Violation{
        .path = src_dir / "platform" / "ProcessLauncher.cpp",
        .line = 1,
        .message = "found no RunSubprocess call in ProcessLauncher.cpp itself; this "
                   "rule is scanning for a call form the tree no longer uses",
    });
  }
  return result;
}

RuleResult CheckEveryUserSaveRunsTheSamePreparation(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "every user-initiated save runs the same preparation";
  result.hard_fail = true;

  static constexpr std::array<const char*, 1> kProgrammaticSaveFiles = {
      "src/workspace/services/WorkspaceEditService.cpp",
  };
  const SourcePattern viewport_save(R"([Vv]iewport(_)?\s*(\.|->)\s*Save\s*\()");
  const SourcePattern prepares(R"(prepare_editor_view_for_save|PrepareEditorViewportForSave)");

  bool saw_any_save = false;
  for (const char* rel : kProgrammaticSaveFiles) {
    if (!RequireRuleTarget(result, repo_root / rel)) {
      continue;
    }
  }
  for (const auto& entry :
       std::filesystem::recursive_directory_iterator(repo_root / "src")) {
    if (!entry.is_regular_file() || !IsSourceExtension(entry.path())) {
      continue;
    }
    const std::string generic = entry.path().generic_string();
    const std::string text = ReadText(entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    bool calls_save = false;
    for (SourceMatchIterator it(text.begin(), text.end(), viewport_save), end; it != end; ++it) {
      const std::size_t pos = static_cast<std::size_t>(it->position());
      if (pos >= is_code.size() || is_code[pos]) {
        calls_save = true;
        break;
      }
    }
    if (!calls_save) {
      continue;
    }
    saw_any_save = true;
    bool programmatic = false;
    for (const char* rel : kProgrammaticSaveFiles) {
      if (generic.ends_with(rel)) {
        programmatic = true;
        break;
      }
    }
    if (programmatic || Search(text, prepares)) {
      continue;
    }
    result.violations.push_back(Violation{
        .path = entry.path(),
        .line = 1,
        .message = "calls TextViewport::Save() without naming the shared preparation "
                   "(prepare_editor_view_for_save / PrepareEditorViewportForSave), and is "
                   "not one of the documented programmatic saves. A user-initiated save "
                   "must run the same save participants and "
                   "format-on-save, and refuse the same disk conflicts, wherever it was "
                   "triggered from",
    });
  }
  if (!saw_any_save) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "src",
        .line = 1,
        .message = "found no TextViewport::Save() call at all; this rule is scanning for a "
                   "call form the tree no longer uses",
    });
  }
  return result;
}

RuleResult CheckProjectWritesGoThroughTheWriteGate(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "project-tree writes go through the write gate";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }

  static constexpr std::array<const char*, 3> kGatedDirectories = {
      "workspace/", "plugin/", "editor/",
  };
  static constexpr std::array<const char*, 1> kWritersOutsideTheGate = {
      "workspace/control/ControlChannelService.cpp",
  };
  const SourcePattern raw_write(
      R"(\bWriteTextFileAtomically\s*\(|\bstd::ofstream\s+\w+\s*\()");
  static constexpr std::string_view kNamesTheLocalGateToReplaceIt = "workspace/shell/WorkspaceShellProjects.cpp";
  const SourcePattern local_gate(R"(\bLocalFileWriteGate\s*\()");
  const SourcePattern raw_tree_primitive(
      R"(\b(?:MovePathToTrashFolder|MovePathNoOverwrite|RemovePath|CopyPath)\s*\()");
  const SourcePattern raw_fs_mutation(
      R"(\b(?:std::filesystem|fs)::(?:rename|remove|remove_all|create_directory|create_directories)\s*\()");
  static constexpr std::array<const char*, 3> kTreeActingDirectories = {
      "workspace/coordinators/", "workspace/lsp/", "workspace/git/",
  };

  bool saw_gate_call = false;
  bool saw_tree_primitive = false;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file() || !IsSourceExtension(entry.path())) {
      continue;
    }
    const std::string key = std::filesystem::relative(entry.path(), src_dir).generic_string();
    const std::string text = ReadText(entry.path());
    if (key.starts_with("project/FileWriteGate")) {
      if (Search(text, raw_write)) {
        saw_gate_call = true;
      }
      continue;
    }
    if (key.starts_with("project/LocalTreeOps")) {
      if (CodeMaskedPatternAppears(text, raw_tree_primitive)) {
        saw_tree_primitive = true;
      }
      continue;
    }
    bool gated_layer = false;
    for (const std::string_view dir : kGatedDirectories) {
      if (key.starts_with(dir)) {
        gated_layer = true;
        break;
      }
    }
    if (!gated_layer) {
      continue;
    }
    bool outside_the_gate = false;
    for (const std::string_view exempt : kWritersOutsideTheGate) {
      if (key == exempt) {
        outside_the_gate = true;
        break;
      }
    }
    if (outside_the_gate) {
      continue;
    }
    if (text.find("WriteTextFileAtomically") != std::string::npos ||
        text.find("ofstream") != std::string::npos) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, raw_write,
          "a write that replaces a file in a project tree must go through "
          "project::FileWriteGate, not util::WriteTextFileAtomically directly — the gate "
          "is what captures the post-write signature and what a remote project replaces");
    }
    if (key.starts_with("workspace/") && key != kNamesTheLocalGateToReplaceIt &&
        text.find("LocalFileWriteGate") != std::string::npos) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, local_gate,
          "workspace code writes through the project's write_gate() or LocalProjectWriteGate(), never "
          "LocalFileWriteGate(): that one skips the lock and the notice a synced tree needs");
    }
    if (text.find("Path(") != std::string::npos || text.find("Path (") != std::string::npos ||
        text.find("PathToTrash") != std::string::npos ||
        text.find("PathNoOverwrite") != std::string::npos) {
      AppendCodeMaskRegexViolations(
          result, entry.path(), text, raw_tree_primitive,
          "a create/rename/delete/trash in a project tree goes through "
          "FileWriteGate::ApplyTreeOps (the project's write_gate()), not a platform "
          "primitive — the gate is the one journal, and what a remote project replaces");
    }
    for (const std::string_view dir : kTreeActingDirectories) {
      if (key.starts_with(dir)) {
        AppendCodeMaskRegexViolations(
            result, entry.path(), text, raw_fs_mutation,
            "this directory acts on the project tree: a create/rename/remove goes through "
            "FileWriteGate::ApplyTreeOps (the project's write_gate()), not std::filesystem");
        break;
      }
    }
  }
  if (!saw_tree_primitive) {
    result.missing_targets.push_back(Violation{
        .path = src_dir / "project" / "LocalTreeOps.cpp",
        .line = 1,
        .message = "the local tree operations no longer call a platform move primitive; "
                   "the tree half of this rule is scanning for a call form the tree no "
                   "longer uses (repoint it)",
    });
  }
  if (!saw_gate_call) {
    result.missing_targets.push_back(Violation{
        .path = src_dir / "project" / "FileWriteGate.cpp",
        .line = 1,
        .message = "the gate no longer calls WriteTextFileAtomically; either the primitive "
                   "was renamed (repoint this rule) or the gate stopped writing — either "
                   "way the rule is scanning for a call form the tree no longer uses",
    });
  }
  return result;
}

RuleResult CheckGitLayerDoesNotChooseLocality(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the git layer takes its launcher, it does not choose one";
  result.hard_fail = true;
  const std::filesystem::path project_dir = repo_root / "src" / "project";
  if (!RequireRuleTarget(result, project_dir)) {
    return result;
  }

  const SourcePattern local_launcher(R"(\bLocalProcessLauncher\s*\()");
  const SourcePattern repository_from_launcher(
      R"(\bGitRepository\s+\w+\s*\(\s*\w[\w.]*\s*,\s*\*?\w+)");
  bool saw_repository_construction = false;
  for (const auto& entry : std::filesystem::directory_iterator(project_dir)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("Git") && !name.starts_with("Commit") &&
        !name.starts_with("PatchApply")) {
      continue;
    }
    const std::string text = ReadText(entry.path());
    if (CodeMaskedPatternAppears(text, repository_from_launcher)) {
      saw_repository_construction = true;
    }
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, local_launcher,
        "the git layer must take the launcher from its caller (the project's, via "
        "ProjectWorkspaceState::launcher()), not construct LocalProcessLauncher() "
        "itself — a remote project's git would silently run on this machine");
  }
  if (!saw_repository_construction) {
    result.missing_targets.push_back(Violation{
        .path = project_dir,
        .line = 1,
        .message = "no src/project/Git*/Commit*/PatchApply* .cpp constructs a GitRepository "
                   "any more; the git layer moved or was renamed and this rule scans nothing "
                   "(repoint it)",
    });
  }
  return result;
}

RuleResult CheckGitMetadataIsAskedOfTheHost(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a .git probe asks the project's GitMetadataSource, not this machine";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }
  const SourcePattern probe(R"(\b(HasGitMarker|ResolveGitDirectory)\s*\()");
  constexpr std::string_view kAllowed[] = {
      "project/GitCommandUtil.cpp",
      "project/GitCommandUtil.h",
      "project/GitMetadataSource.cpp",
      "project/GitRepositoryMetadataTracker.cpp",
  };
  bool saw_local_source_probe = false;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    const std::string extension = entry.path().extension().string();
    if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h")) {
      continue;
    }
    const std::string key = entry.path().lexically_relative(src_dir).generic_string();
    const std::string text = ReadText(entry.path());
    if (key == "project/GitMetadataSource.cpp") {
      saw_local_source_probe = CodeMaskedPatternAppears(text, probe);
    }
    if (std::find(std::begin(kAllowed), std::end(kAllowed), key) != std::end(kAllowed)) {
      continue;
    }
    AppendCodeMaskRegexViolations(
        result, entry.path(), text, probe,
        "ask project::GitMetadataFor(launcher) -- the host's .git -- instead of statting "
        "one under the root on this machine: a remote project's root is a mirror with no "
        ".git, so a local probe answers 'not a repository' and git is never asked");
  }
  if (!saw_local_source_probe) {
    result.missing_targets.push_back(Violation{
        .path = src_dir / "project" / "GitMetadataSource.cpp",
        .line = 1,
        .message = "the local metadata source no longer calls HasGitMarker/ResolveGitDirectory; "
                   "the primitives were renamed or moved and this rule scans for a call form "
                   "the tree no longer uses (repoint it)",
    });
  }
  return result;
}

RuleResult CheckWorkersOutliveNothingTheyWrite(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a worker pool is declared after the mailbox it posts into";
  result.hard_fail = true;
  const std::filesystem::path src_dir = repo_root / "src";
  if (!RequireRuleTarget(result, src_dir)) {
    return result;
  }
  const SourcePattern executor(R"(^\s*util::TaskExecutor\s+\w+\s*[{;=])");
  const SourcePattern mailbox(R"(^\s*util::MainThreadMailbox\s+\w+\s*[{;=])");
  bool saw_pair = false;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".h") {
      continue;
    }
    const std::string text = ReadRuleTarget(result, entry.path());
    if (text.find("TaskExecutor") == std::string::npos || text.find("MainThreadMailbox") == std::string::npos) {
      continue;
    }
    std::size_t first_executor = 0;
    std::size_t last_mailbox = 0;
    std::size_t line_number = 0;
    std::size_t begin = 0;
    while (begin <= text.size()) {
      const std::size_t end = std::min(text.find('\n', begin), text.size());
      const std::string line = text.substr(begin, end - begin);
      ++line_number;
      if (first_executor == 0 && Search(line, executor)) {
        first_executor = line_number;
      }
      if (Search(line, mailbox)) {
        last_mailbox = line_number;
      }
      begin = end + 1;
    }
    if (first_executor != 0 && last_mailbox != 0) {
      saw_pair = true;
      if (first_executor < last_mailbox) {
        result.violations.push_back(Violation{
            .path = entry.path(),
            .line = first_executor,
            .message = "util::TaskExecutor declared before the util::MainThreadMailbox on line " +
                       std::to_string(last_mailbox) +
                       ": it is destroyed after it, so a job finishing during teardown posts into a "
                       "destroyed mailbox. Declare the executor last."});
      }
    }
  }
  if (!saw_pair) {
    result.missing_targets.push_back(Violation{
        .path = src_dir,
        .line = 0,
        .message = "no header declares both a util::TaskExecutor and a util::MainThreadMailbox member; "
                   "the rule scans nothing (FileReadService and SaveFormatterService both do)"});
  }
  return result;
}

const std::vector<NamedRule>& KernelArchitectureRuleList() {
  static const std::vector<NamedRule> rules = {
      {"CheckKernelStaysFreeOfTheWindowingLibrary", CheckKernelStaysFreeOfTheWindowingLibrary},
      {"CheckServerIncludesOnlyTheKernel", CheckServerIncludesOnlyTheKernel},
      {"CheckEverySpawnGoesThroughAProcessLauncher", CheckEverySpawnGoesThroughAProcessLauncher},
      {"CheckWorkersOutliveNothingTheyWrite", CheckWorkersOutliveNothingTheyWrite},
      {"CheckGitLayerDoesNotChooseLocality", CheckGitLayerDoesNotChooseLocality},
      {"CheckGitMetadataIsAskedOfTheHost", CheckGitMetadataIsAskedOfTheHost},
      {"CheckEveryUserSaveRunsTheSamePreparation", CheckEveryUserSaveRunsTheSamePreparation},
      {"CheckProjectWritesGoThroughTheWriteGate", CheckProjectWritesGoThroughTheWriteGate},
      {"CheckMirrorEngineHoldsItsMutexOverNoBlockingWork", CheckMirrorEngineHoldsItsMutexOverNoBlockingWork},
      {"CheckRemoteProjectLoadsItsMirrorOnTheEngine", CheckRemoteProjectLoadsItsMirrorOnTheEngine},
      {"CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork", CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork},
      {"CheckNotesSyncServiceReachesSyncOnlyThroughItsLink", CheckNotesSyncServiceReachesSyncOnlyThroughItsLink},
      {"CheckThePhoneCallsOnlyItsListedMethods", CheckThePhoneCallsOnlyItsListedMethods},
      {"CheckWorkerRunUnitsReadNoEnvironment", CheckWorkerRunUnitsReadNoEnvironment},
      {"CheckTraceFlagsAreReadAtStartup", CheckTraceFlagsAreReadAtStartup},
      {"CheckJniCallsThatCanThrowAreChecked", CheckJniCallsThatCanThrowAreChecked},
      {"CheckJniHandsTextOverWithItsLength", CheckJniHandsTextOverWithItsLength},
      {"CheckRangeForDoesNotSubscriptATemporary", CheckRangeForDoesNotSubscriptATemporary},
      {"CheckRelativeClimbOutTestsTheFirstComponent", CheckRelativeClimbOutTestsTheFirstComponent},
      {"CheckWaitFailureMessagesAreLazy", CheckWaitFailureMessagesAreLazy},
      {"CheckEditorMetricsNameTheirStickyBand", CheckEditorMetricsNameTheirStickyBand},
      {"CheckTabSurfacesLayOutInTheFocusedPane", CheckTabSurfacesLayOutInTheFocusedPane},
      {"CheckClosedContentHoldsOnlyInertBuffers", CheckClosedContentHoldsOnlyInertBuffers},
      {"CheckNoCommentsInSources", CheckNoCommentsInSources},
      {"CheckEveryGatedPerfScenarioHasABaseline", CheckEveryGatedPerfScenarioHasABaseline},
  };
  return rules;
}

}
