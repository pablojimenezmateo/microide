#include "architecture/KernelArchitectureRules.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests::architecture {

namespace {

std::vector<std::pair<std::size_t, std::size_t>> MutexScopes(const std::string& text, const std::vector<bool>& is_code) {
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
  return held;
}

bool Inside(const std::vector<std::pair<std::size_t, std::size_t>>& scopes, std::size_t at) {
  return std::any_of(scopes.begin(), scopes.end(),
                     [at](const auto& scope) { return at > scope.first && at < scope.second; });
}

}

RuleResult CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the mirror engine writes its table under its mutex and holds it over no file, host or queue work";
  result.hard_fail = true;
  const std::filesystem::path engine = repo_root / "src/project/remote/MirrorSyncEngine.cpp";
  if (!RequireRuleTarget(result, engine)) {
    return result;
  }
  const std::string text = ReadRuleTarget(result, engine);
  const std::vector<std::pair<std::size_t, std::size_t>> held = MutexScopes(text, BuildCodeMask(text));
  const auto under_the_mutex = [&](std::size_t at) { return Inside(held, at); };
  static constexpr std::array<std::string_view, 25> kBlocking = {
      "store_.CheckLocal(",     "store_.RecordLocal(",  "store_.Save",        "store_.WritePulledHint(",
      "store_.Load(",           "HashFileContent(",     "ReadTreeFile(",      "WriteTreeFile(",
      "CopyFileIntoTree(",      "DeleteTreeEntry(",     "SetAsideTreeEntry(", "RestoreTreeEntry(",
      "MakeTreeSymlink(",       "MakeTreeDirectory(",   "SyncTreeFilesystem(", "std::filesystem::",
      "ReadTextFile(",          "WriteTextFileAtomically(", "workspace_.",    "objects_.",
      "queue_.",                "callbacks_.",          "Changed()",          "PathLock(",
      "store_.TakeLocalIfItIsTheHosts(",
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


RuleResult CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the notes sync link holds its mutex over no session, engine, file or callback call";
  result.hard_fail = true;
  const std::filesystem::path link = repo_root / "src/project/remote/NotesSyncLink.cpp";
  if (!RequireRuleTarget(result, link)) {
    return result;
  }
  const std::string text = ReadRuleTarget(result, link);
  const std::vector<std::pair<std::size_t, std::size_t>> held = MutexScopes(text, BuildCodeMask(text));
  static constexpr std::array<std::string_view, 11> kBlocking = {
      "session_->",   "engine->engine->", "workspace_->",   "std::filesystem::", "MirrorStore",   "HubRecord(",
      "callbacks_.",  "Changed()",        "worker_.",       "job()",             "PushWaiting(",
  };
  for (const std::string_view blocking : kBlocking) {
    for (const std::size_t at : FindCodeLiteralOccurrences(text, blocking)) {
      if (Inside(held, at)) {
        result.violations.push_back(Violation{
            .path = link,
            .line = LineNumberAt(text, at),
            .message = std::string(blocking) +
                       " runs while mutex_ is held: the shell thread takes that mutex to queue a save and to "
                       "read the status line, so the window waits for this. Copy what is needed under the lock "
                       "and call after it."});
      }
    }
  }
  if (held.empty()) {
    result.missing_targets.push_back(Violation{
        .path = link, .line = 0, .message = "NotesSyncLink.cpp no longer locks mutex_; the rule scans nothing"});
  }
  return result;
}

RuleResult CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the notes sync service takes operations, not the shell, and reaches the hub only through its link";
  result.hard_fail = true;
  bool calls_the_link = false;
  for (const std::string_view name : {std::string_view("NotesSyncService.h"), std::string_view("NotesSyncService.cpp")}) {
    const std::filesystem::path service = repo_root / "src/workspace/services" / name;
    if (!RequireRuleTarget(result, service)) {
      return result;
    }
    const std::string text = ReadRuleTarget(result, service);
    calls_the_link = calls_the_link || !FindCodeLiteralOccurrences(text, "link_->").empty();
    static constexpr std::array<std::string_view, 6> kReaches = {
        "WorkspaceShell", "MirrorSyncEngine", "MirrorStore", "RemoteWorkspace", "RemoteHostSession", "Flush",
    };
    for (const std::string_view reach : kReaches) {
      for (const std::size_t at : FindCodeLiteralOccurrences(text, reach)) {
        result.violations.push_back(Violation{
            .path = service,
            .line = LineNumberAt(text, at),
            .message = std::string(reach) +
                       " in the notes sync service: it runs on the shell thread, so the session, engine and "
                       "store stay behind NotesSyncLink, whose worker does their blocking work, and the shell "
                       "reaches the service through Operations."});
      }
    }
  }
  if (!calls_the_link) {
    result.missing_targets.push_back(Violation{
        .path = repo_root / "src/workspace/services/NotesSyncService.cpp",
        .line = 0,
        .message = "NotesSyncService no longer calls link_->; the rule guards nothing"});
  }
  return result;
}
}
