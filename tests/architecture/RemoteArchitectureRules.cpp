#include "architecture/KernelArchitectureRules.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests::architecture {

RuleResult CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the mirror engine writes its table under its mutex and holds it over no file, host or queue work";
  result.hard_fail = true;
  const std::filesystem::path engine = repo_root / "src/project/remote/MirrorSyncEngine.cpp";
  if (!RequireRuleTarget(result, engine)) {
    return result;
  }
  const std::string text = ReadRuleTarget(result, engine);
  const std::vector<bool> is_code = BuildCodeMask(text);
  std::vector<std::pair<std::size_t, std::size_t>> held;
  for (const std::size_t at : FindCodeLiteralOccurrences(text, "lock(mutex_)")) {
    std::size_t end = text.size();
    std::size_t depth = 0;
    for (std::size_t i = at; i < text.size(); ++i) {
      if (!is_code[i]) {
        continue;
      }
      if (text[i] == '{') {
        ++depth;
      } else if (text[i] == '}') {
        if (depth == 0) {
          end = i;
          break;
        }
        --depth;
      }
    }
    held.emplace_back(at, end);
  }
  const auto under_the_mutex = [&](std::size_t at) {
    return std::any_of(held.begin(), held.end(),
                       [at](const auto& scope) { return at > scope.first && at < scope.second; });
  };
  static constexpr std::array<std::string_view, 24> kBlocking = {
      "store_.CheckLocal(",     "store_.RecordLocal(",  "store_.Save",        "store_.WritePulledHint(",
      "store_.Load(",           "HashFileContent(",     "ReadTreeFile(",      "WriteTreeFile(",
      "CopyFileIntoTree(",      "DeleteTreeEntry(",     "SetAsideTreeEntry(", "RestoreTreeEntry(",
      "MakeTreeSymlink(",       "MakeTreeDirectory(",   "SyncTreeFilesystem(", "std::filesystem::",
      "ReadTextFile(",          "WriteTextFileAtomically(", "workspace_.",    "objects_.",
      "queue_.",                "callbacks_.",          "Changed()",          "PathLock(",
  };
  for (const std::string_view blocking : kBlocking) {
    for (const std::size_t at : FindCodeLiteralOccurrences(text, blocking)) {
      if (under_the_mutex(at)) {
        result.violations.push_back(Violation{
            .path = engine,
            .line = LineNumberAt(text, at),
            .message = std::string(blocking) +
                       " runs while mutex_ is held: the shell thread reads the engine under that mutex, so "
                       "it waits for this. Work on a copy of the entry, then PutEntry / EraseEntry."});
      }
    }
  }
  static constexpr std::array<std::string_view, 3> kTableWrites = {"store_.Put(", "store_.Erase(",
                                                                   "store_.Adopt("};
  bool saw_write = false;
  for (const std::string_view write : kTableWrites) {
    for (const std::size_t at : FindCodeLiteralOccurrences(text, write)) {
      saw_write = true;
      if (!under_the_mutex(at)) {
        result.violations.push_back(Violation{
            .path = engine,
            .line = LineNumberAt(text, at),
            .message = std::string(write) +
                       " outside mutex_: the shell thread reads the table under that mutex, so every write "
                       "to it takes it (PutEntry / EraseEntry)."});
      }
    }
  }
  if (held.empty() || !saw_write) {
    result.missing_targets.push_back(Violation{
        .path = engine,
        .line = 0,
        .message = "MirrorSyncEngine.cpp no longer locks mutex_ or no longer writes the table through "
                   "store_.Put / store_.Erase / store_.Adopt; the rule scans nothing"});
  }
  return result;
}

RuleResult CheckRemoteProjectLoadsItsMirrorOnTheEngine(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a remote project's mirror table is loaded by its engine's queue, never by the thread that opens it";
  result.hard_fail = true;
  const std::filesystem::path project = repo_root / "src/project/remote/RemoteProject.cpp";
  if (!RequireRuleTarget(result, project)) {
    return result;
  }
  const std::string text = ReadRuleTarget(result, project);
  for (const std::string_view on_the_caller : {std::string_view("store_->Open("), std::string_view("store_->Load(")}) {
    for (const std::size_t at : FindCodeLiteralOccurrences(text, on_the_caller)) {
      result.violations.push_back(Violation{
          .path = project,
          .line = LineNumberAt(text, at),
          .message = std::string(on_the_caller) +
                     " reads and decodes the whole mirror table on the thread that opens the project, "
                     "which is the shell's: a tree-sized mirror stalls the window. engine_->LoadStore() "
                     "loads it on the engine's queue."});
    }
  }
  if (FindCodeLiteralOccurrences(text, "engine_->LoadStore()").empty()) {
    result.missing_targets.push_back(Violation{
        .path = project,
        .line = 0,
        .message = "RemoteProject.cpp no longer calls engine_->LoadStore(); the rule guards nothing"});
  }
  return result;
}

}
