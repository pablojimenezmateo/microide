#include "architecture/KernelArchitectureRules.h"
#include "architecture/SourcePattern.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>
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
  static constexpr std::array<std::string_view, 26> kBlocking = {
      "store_.CheckLocal(",     "store_.RecordLocal(",  "store_.Save",        "store_.WritePulledHint(",
      "store_.Load(",           "HashFileContent(",     "ReadTreeFile(",      "WriteTreeFile(",
      "CopyFileIntoTree(",      "DeleteTreeEntry(",     "SetAsideTreeEntry(", "RestoreTreeEntry(",
      "MakeTreeSymlink(",       "MakeTreeDirectory(",   "SyncTreeFilesystem(", "std::filesystem::",
      "ReadTextFile(",          "WriteTextFileAtomically(", "workspace_.",    "objects_.",
      "queue_.",                "callbacks_.",          "Changed()",          "PathLock(",
      "store_.TakeLocalIfItIsTheHosts(", "recently_deleted_.",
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
  static constexpr std::array<std::string_view, 5> kUnitsHandedTheWriter = {
      "src/project/remote/MirrorPusher.cpp", "src/project/remote/MirrorDeleter.cpp",
      "src/project/remote/MirrorConflictSettler.cpp", "src/project/remote/MirrorPuller.cpp",
      "src/project/remote/MirrorTreeOps.cpp"};
  for (const std::string_view unit : kUnitsHandedTheWriter) {
    const std::filesystem::path unit_path = repo_root / unit;
    if (!RequireRuleTarget(result, unit_path)) {
      continue;
    }
    const std::string unit_text = ReadRuleTarget(result, unit_path);
    for (const std::string_view write : kTableWrites) {
      for (const std::size_t at : FindCodeLiteralOccurrences(unit_text, write)) {
        result.violations.push_back(Violation{
            .path = unit_path,
            .line = LineNumberAt(unit_text, at),
            .message = std::string(write) +
                       " in a unit the engine runs: the engine is the table's one writer, so the unit writes "
                       "through the writer it was handed (put_entry, erase_entry)."});
      }
    }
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
  if (FindCodeLiteralOccurrences(text, "engine_->LoadStore(").empty()) {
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
  static constexpr std::array<std::string_view, 12> kBlocking = {
      "hub_->",      "connect_hub(",   "engine->engine->", "workspace_->",   "std::filesystem::", "MirrorStore",   "HubRecord(",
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
    static constexpr std::array<std::string_view, 7> kReaches = {
        "WorkspaceShell", "MirrorSyncEngine", "MirrorStore", "RemoteWorkspace", "RemoteHostSession", "Flush",
        "NotesHubConnection",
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

RuleResult CheckThePhoneCallsOnlyItsListedMethods(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "every method the phone's terminal code sends is in kMobileProfileMethods, named by its constant";
  result.hard_fail = true;
  const std::filesystem::path protocol = repo_root / "src/project/remote/RemoteProtocol.h";
  const std::filesystem::path channel = repo_root / "src/project/remote/RemoteTerminalChannel.cpp";
  if (!RequireRuleTarget(result, protocol) || !RequireRuleTarget(result, channel)) {
    return result;
  }
  const std::string header = ReadRuleTarget(result, protocol);
  const std::size_t list_at = header.find("kMobileProfileMethods{");
  const std::size_t list_end = list_at == std::string::npos ? std::string::npos : header.find('}', list_at);
  if (list_end == std::string::npos) {
    result.missing_targets.push_back(Violation{
        .path = protocol, .line = 0, .message = "RemoteProtocol.h no longer lists kMobileProfileMethods{...}"});
    return result;
  }
  static const SourcePattern kConstant(R"(method::(k[A-Za-z]+))");
  std::set<std::string> listed;
  const std::string list = header.substr(list_at, list_end - list_at);
  for (auto it = SourceMatchIterator(list.begin(), list.end(), kConstant); it != SourceMatchIterator(); ++it) {
    listed.insert((*it)[1].str());
  }
  std::vector<std::filesystem::path> callers = {channel};
  const std::filesystem::path mobile = repo_root / "src/mobile";
  if (std::filesystem::is_directory(mobile)) {
    for (const auto& entry : std::filesystem::directory_iterator(mobile)) {
      if (entry.path().extension() == ".cpp") {
        callers.push_back(entry.path());
      }
    }
  }
  static const SourcePattern kLiteralMethod(R"((Notify|Request)\(\s*")");
  std::size_t named = 0;
  for (const std::filesystem::path& caller : callers) {
    const std::string text = ReadRuleTarget(result, caller);
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (auto it = SourceMatchIterator(text.begin(), text.end(), kConstant); it != SourceMatchIterator(); ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      if (!is_code[at]) {
        continue;
      }
      ++named;
      if (!listed.contains((*it)[1].str())) {
        result.violations.push_back(Violation{
            .path = caller,
            .line = LineNumberAt(text, at),
            .message = "method::" + (*it)[1].str() +
                       " is sent by the phone's terminal code but is not in kMobileProfileMethods: the server "
                       "turns it away from a phone. List it (and re-record the phone's session) or do not send it."});
      }
    }
    for (auto it = SourceMatchIterator(text.begin(), text.end(), kLiteralMethod); it != SourceMatchIterator(); ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      if (is_code[at]) {
        result.violations.push_back(Violation{
            .path = caller,
            .line = LineNumberAt(text, at),
            .message = "a method named by a string literal escapes the kMobileProfileMethods check; name it by "
                       "its method:: constant"});
      }
    }
  }
  if (listed.empty() || named == 0) {
    result.missing_targets.push_back(Violation{
        .path = channel,
        .line = 0,
        .message = "no method:: constant was found in kMobileProfileMethods or in the phone's terminal code; the "
                   "rule checks nothing"});
  }
  return result;
}
namespace {

bool IsIdentifierCharacter(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

bool IsACallWithOneArgument(const std::string& text, std::size_t name_at, std::size_t open_paren) {
  if (name_at > 0 && IsIdentifierCharacter(text[name_at - 1])) {
    return false;
  }
  std::size_t depth = 0;
  std::size_t commas = 0;
  std::size_t close = std::string::npos;
  for (std::size_t i = open_paren; i < text.size(); ++i) {
    if (text[i] == '(' || text[i] == '{') {
      ++depth;
    } else if (text[i] == ')' || text[i] == '}') {
      if (--depth == 0) {
        close = i;
        break;
      }
    } else if (text[i] == ',' && depth == 1) {
      ++commas;
    }
  }
  if (close == std::string::npos || commas != 0) {
    return false;
  }
  const std::size_t after = text.find_first_not_of(" \n", close + 1);
  return after == std::string::npos || text[after] != '{';
}

}

RuleResult CheckWorkerRunUnitsReadNoEnvironment(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the units that run on workers are handed their folders and flags and read no environment";
  result.hard_fail = true;
  static constexpr std::array<std::string_view, 33> kWorkerRunUnits = {
      "src/project/remote/HostListing.cpp",
      "src/plugin/PluginHostLuaApi.inc",
      "src/plugin/PluginProcessInterop.cpp",
      "src/platform/SubprocessSandbox.cpp",
      "src/plugin/PluginLifecycleLoadInterop.cpp",
      "src/plugin/LuaRuntime.cpp",
      "src/project/remote/MirrorTreeOps.cpp",
      "src/project/remote/HostCopies.cpp",
      "src/project/remote/MirrorPuller.cpp",
      "src/project/remote/RemoteHostSession.cpp",
      "src/project/LocalTreeOps.cpp",
      "src/project/remote/MirrorTrace.cpp",
      "src/project/remote/MirrorKindChange.cpp",
      "src/project/remote/MirrorReconcile.cpp",
      "src/project/remote/HeldDeletes.cpp",
      "src/project/remote/MirrorWriteGate.cpp",
      "src/project/remote/RemoteWorkspace.cpp",
      "src/project/remote/RemoteConnection.cpp",
      "src/project/NoteChanges.cpp",           "src/project/NoteHistory.cpp",
      "src/project/NoteHistoryGate.cpp",       "src/project/NoteReminderFiles.cpp",
      "src/project/NoteReminders.cpp",         "src/project/NotesLibrary.cpp",
      "src/project/NotesSyncPolicy.cpp",       "src/project/remote/NotesSyncLink.cpp",
      "src/project/remote/NotesHubConnection.cpp", "src/project/remote/NotesHubRecord.cpp",
      "src/project/remote/MirrorSyncEngine.cpp",   "src/project/remote/MirrorPusher.cpp",
      "src/project/remote/RecentlyDeleted.cpp",    "src/project/remote/MirrorDeleter.cpp",
      "src/project/remote/MirrorConflictSettler.cpp",
  };
  static constexpr std::array<std::string_view, 9> kEnvironmentReads = {
      "getenv(",               "NotesRoot()",          "SystemTrashFolder(", "MoveToTrash(",
      "ResolveUserDirectory(", "ResolveAppDirectory(", "EnvironmentPath(",   "LocateServerBinaries(",
      "FlagEnabled(",
  };
  struct Allowed {
    std::string_view unit;
    std::string_view read;
    std::size_t times;
  };
  static constexpr std::array<Allowed, 3> kResolvedOnTheCallersThread = {{
      {"src/project/NotesLibrary.cpp", "getenv(", 2},
      {"src/project/NotesLibrary.cpp", "NotesRoot()", 5},
      {"src/project/NotesLibrary.cpp", "ResolveAppDirectory(", 1},
  }};
  static constexpr std::array<std::string_view, 4> kRootReadingOverloads = {"IsNote(", "NoteFolderOf(",
                                                                            "NotesFolderOf(", "IsInNotes("};
  for (const std::string_view unit : kWorkerRunUnits) {
    const std::filesystem::path path = repo_root / unit;
    if (!RequireRuleTarget(result, path)) {
      continue;
    }
    const std::string text = ReadRuleTarget(result, path);
    for (const std::string_view read : kEnvironmentReads) {
      const std::vector<std::size_t> found = FindCodeLiteralOccurrences(text, read);
      const auto allowance = std::find_if(kResolvedOnTheCallersThread.begin(), kResolvedOnTheCallersThread.end(),
                                          [&](const Allowed& allowed) { return allowed.unit == unit && allowed.read == read; });
      const std::size_t allowed = allowance != kResolvedOnTheCallersThread.end() ? allowance->times : 0;
      if (found.size() > allowed) {
        result.violations.push_back(Violation{
            .path = path,
            .line = LineNumberAt(text, found[allowed]),
            .message = std::string(read) +
                       " in a unit that runs on a worker: the environment is the shell thread's to read. "
                       "Resolve it once where the session starts and pass it down."});
      } else if (found.size() < allowed) {
        result.violations.push_back(Violation{
            .path = path,
            .line = 0,
            .message = std::string(read) + " is allowed " + std::to_string(allowed) + " times here and is found " +
                       std::to_string(found.size()) + " times: lower the allowance."});
      }
    }
    for (const std::string_view overload : kRootReadingOverloads) {
      for (const std::size_t at : FindCodeLiteralOccurrences(text, overload)) {
        if (IsACallWithOneArgument(text, at, at + overload.size() - 1)) {
          result.violations.push_back(Violation{
              .path = path,
              .line = LineNumberAt(text, at),
              .message = std::string(overload) +
                         "path) asks the environment for the notes root; a unit that runs on a worker passes "
                         "the root it was handed."});
        }
      }
    }
  }
  return result;
}

RuleResult CheckTraceFlagsAreReadAtStartup(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a trace flag is a value of util/TraceFlags.h, read once before main";
  result.hard_fail = true;
  const std::filesystem::path flags = repo_root / "src/util/TraceFlags.h";
  if (!RequireRuleTarget(result, flags)) {
    return result;
  }
  if (FindCodeLiteralOccurrences(ReadRuleTarget(result, flags), "inline const bool").empty()) {
    result.missing_targets.push_back(
        Violation{.path = flags, .line = 1, .message = "the flags header reads no flag: the rule would pass on nothing."});
  }
  for (const auto& entry : std::filesystem::recursive_directory_iterator(repo_root / "src")) {
    const std::string extension = entry.path().extension().string();
    if (!entry.is_regular_file() || (extension != ".cpp" && extension != ".h" && extension != ".inc")) {
      continue;
    }
    const std::string name = entry.path().filename().string();
    if (name == "TraceFlags.h" || name == "PerformanceTrace.h" || name == "PerformanceTrace.cpp") {
      continue;
    }
    const std::string text = ReadRuleTarget(result, entry.path());
    for (const std::size_t at : FindCodeLiteralOccurrences(text, "PerformanceTrace::FlagEnabled(")) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, at),
          .message = "a trace flag read where it is used is read on whichever thread gets there first; add it to "
                     "util/TraceFlags.h, which reads every flag once before main."});
    }
  }
  return result;
}

RuleResult CheckJniCallsThatCanThrowAreChecked(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a JNI call that can leave an exception pending is checked before the next JNI call";
  result.hard_fail = true;
  const std::filesystem::path mobile = repo_root / "src/mobile";
  if (!RequireRuleTarget(result, mobile / "JniBridge.cpp")) {
    return result;
  }
  static const SourcePattern kCanThrow(
      R"(env->(FindClass|GetMethodID|GetStaticMethodID|NewObject|NewByteArray|NewStringUTF|NewString|NewDirectByteBuffer|Call[A-Za-z]+Method)\()");
  std::size_t calls = 0;
  for (const auto& entry : std::filesystem::directory_iterator(mobile)) {
    const std::string name = entry.path().filename().string();
    if (!name.starts_with("Jni")) {
      continue;
    }
    const std::string text = ReadRuleTarget(result, entry.path());
    const std::vector<bool> is_code = BuildCodeMask(text);
    for (auto it = SourceMatchIterator(text.begin(), text.end(), kCanThrow); it != SourceMatchIterator(); ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      if (!is_code[at]) {
        continue;
      }
      ++calls;
      const std::size_t before = text.find_last_of(";{}", at);
      const std::size_t statement_at = text.find_first_not_of(" \n", before == std::string::npos ? 0 : before + 1);
      const std::string_view statement = std::string_view(text).substr(statement_at, at - statement_at);
      const std::size_t statement_end = text.find(';', at);
      const std::size_t next_end = statement_end == std::string::npos ? std::string::npos : text.find(';', statement_end + 1);
      const bool is_checked_next = next_end != std::string::npos &&
                                   std::string_view(text).substr(statement_end, next_end - statement_end).find("Failed(env)") !=
                                       std::string_view::npos;
      if (statement.starts_with("return ") || statement.find("Checked(env, ") != std::string_view::npos || is_checked_next) {
        continue;
      }
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, at),
          .message = "env->" + (*it)[1].str() +
                     " can leave a Java exception pending, and any JNI call made while one is pending is undefined "
                     "behaviour. Wrap it in Checked(env, ...), test Failed(env) in the next statement, or return its "
                     "result to Java at once."});
    }
  }
  if (calls == 0) {
    result.missing_targets.push_back(Violation{
        .path = mobile / "JniBridge.cpp", .line = 0, .message = "no JNI call that can throw was found; the rule checks nothing"});
  }
  return result;
}

RuleResult CheckJniHandsTextOverWithItsLength(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "the JNI layer hands Java text to the bridge with its length, never as a C string";
  result.hard_fail = true;
  const std::filesystem::path mobile = repo_root / "src/mobile";
  const std::filesystem::path header = mobile / "MobileBridge.h";
  if (!RequireRuleTarget(result, header) || !RequireRuleTarget(result, mobile / "JniBridge.cpp")) {
    return result;
  }
  const std::string api = ReadRuleTarget(result, header);
  for (const std::size_t at : FindCodeLiteralOccurrences(api, "const char* ")) {
    const std::size_t line_end = api.find('\n', at);
    if (api.substr(at, line_end - at).find("bytes") == std::string::npos &&
        api.substr(at, line_end - at).find("MiText(") == std::string::npos) {
      result.violations.push_back(Violation{
          .path = header,
          .line = LineNumberAt(api, at),
          .message = "a text the bridge takes is a MiText, which carries its length: a C string ends at the first "
                     "U+0000 of what the user typed or pasted"});
    }
  }
  if (api.find("} MiText;") == std::string::npos) {
    result.missing_targets.push_back(
        Violation{.path = header, .line = 0, .message = "MobileBridge.h no longer defines MiText; the rule guards nothing"});
  }
  for (const auto& entry : std::filesystem::directory_iterator(mobile)) {
    if (!entry.path().filename().string().starts_with("Jni")) {
      continue;
    }
    const std::string text = ReadRuleTarget(result, entry.path());
    for (const std::size_t at : FindCodeLiteralOccurrences(text, ".c_str()")) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = LineNumberAt(text, at),
          .message = "c_str() cuts Java text at its first U+0000; pass the std::string, which becomes a MiText"});
    }
  }
  return result;
}

}
