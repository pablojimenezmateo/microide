#include "architecture/WorkspaceFileSizeArchitectureRules.h"

#include "architecture/ArchitectureFileScanner.h"
#include "architecture/SourcePattern.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>

namespace microide::tests::architecture {

RuleResult CheckWorkspaceShellCompanionTuCount(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "WorkspaceShell*.cpp translation-unit count";
  result.hard_fail = true;
  constexpr std::size_t kCap = 45;
  std::size_t count = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (name.starts_with("WorkspaceShell")) {
      ++count;
    }
  }
  if (count > kCap) {
    result.violations.push_back(Violation{
        .path = repo_root / "src/workspace",
        .line = 1,
        .message = "WorkspaceShell*.cpp companion count " + std::to_string(count) +
                   " exceeds cap " + std::to_string(kCap) +
                   "; land new shell-adjacent behavior on a service instead of a new "
                   "WorkspaceShell*.cpp file, then lower the cap when migrations succeed "
                   "(see dev-docs/project/known-tech-debt.md item #16)",
    });
  }
  return result;
}

RuleResult CheckCoordinatorTuSize(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "workspace coordinator translation unit size";
  result.hard_fail = true;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("Workspace") || name.find("Coordinator") == std::string::npos) {
      continue;
    }
    const std::size_t lines = CountCodeLinesInFile(entry.path());
    if (lines > 900) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = 1,
          .message = "workspace coordinator translation units should stay at or below 900 "
                     "code lines (comments and blank lines excluded)",
      });
    }
  }
  return result;
}

RuleResult CheckDebugTuSize(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "debug translation unit size";
  result.hard_fail = true;
  constexpr std::size_t kCap = 530;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(repo_root / "src/workspace")) {
    if (!entry.is_regular_file() || entry.path().extension() != ".cpp") {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("Debug") && !name.starts_with("WorkspaceDap")) {
      continue;
    }
    const std::size_t lines = CountCodeLinesInFile(entry.path());
    if (lines > kCap) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = 1,
          .message = "debug subsystem translation units should stay at or below " +
                     std::to_string(kCap) +
                     " code lines (comments and blank lines excluded); split a cohesive "
                     "cluster into a companion TU (e.g. DebugServiceCallbacks.cpp) instead "
                     "of raising the cap",
      });
    }
  }
  return result;
}

RuleResult CheckSplitPendingFilesRatchetDown(const std::filesystem::path& repo_root) {
  struct Capped {
    std::string_view path;
    std::size_t cap;
  };
  constexpr std::array kCapped{
      Capped{.path = "src/workspace/services/NotesService.cpp", .cap = 934},
      Capped{.path = "src/project/remote/MirrorSyncEngine.cpp", .cap = 2466},
  };
  RuleResult result;
  result.label = "files waiting on a split stay at or under their ratcheting cap";
  result.hard_fail = true;
  for (const Capped& capped : kCapped) {
    RuleResult one = CheckShellFileSize(repo_root, capped.path, capped.cap);
    for (Violation& violation : one.violations) {
      violation.message += "; move a job into its own unit instead of raising the cap (MirrorSyncEngine: TD-481), and lower the cap when the file shrinks";
      result.violations.push_back(std::move(violation));
    }
    std::ranges::move(one.missing_targets, std::back_inserter(result.missing_targets));
  }
  return result;
}

}
