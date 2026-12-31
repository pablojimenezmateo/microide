#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/KernelArchitectureRules.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {

namespace {

void RunMirrorEngineMutexRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto engine = root / "src/project/remote/MirrorSyncEngine.cpp";
  Expect(!CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "a tree without the engine must report a missing target");

  const std::vector<std::filesystem::path> units = {root / "src/project/remote/MirrorPusher.cpp",
                                                    root / "src/project/remote/MirrorDeleter.cpp",
                                                    root / "src/project/remote/MirrorConflictSettler.cpp",
                                                    root / "src/project/remote/MirrorPuller.cpp",
                                                    root / "src/project/remote/MirrorTreeOps.cpp"};
  const std::string through_the_writer =
      "void U::Record() { engine_.put_entry(path, entry); engine_.erase_entry(gone); objects_.Put(hash, content); }\n";
  for (const std::filesystem::path& unit : units) {
    WriteFile(unit, through_the_writer);
  }

  const std::string door =
      "void E::PutEntry(std::string_view path, Entry entry) {\n"
      "  std::lock_guard lock(mutex_);\n"
      "  store_.Put(path, std::move(entry));\n"
      "}\n";
  WriteFile(engine,
            door +
                "void E::Pull() {\n"
                "  Entry entry = *store_.Find(path);\n"
                "  (void)store_.CheckLocal(path, entry);\n"
                "  {\n"
                "    std::lock_guard lock(mutex_);\n"
                "    status_.error.clear();\n"
                "  }\n"
                "  Changed();\n"
                "}\n");
  Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.empty() &&
             CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "file work before the lock and a callback after its block must pass");

  WriteFile(engine,
            door +
                "void E::Pull() {\n"
                "  std::lock_guard lock(mutex_);\n"
                "  Entry entry = *store_.Find(path);\n"
                "  if (ready) {\n"
                "    (void)store_.CheckLocal(path, entry);\n"
                "  }\n"
                "  Changed();\n"
                "}\n");
  Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.size() == 2,
         "a stat and a callback under the mutex, nested or not, must both be flagged");

  WriteFile(engine, door + "void E::Forget() { store_.Erase(path); }\n");
  Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.size() == 1,
         "a table write outside the mutex must be flagged");

  WriteFile(engine, door);
  for (const std::filesystem::path& unit : units) {
    const std::string name = unit.filename().string();
    WriteFile(unit, "void U::Record() { store_.Put(path, entry); }\n");
    Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.size() == 1,
           "a unit the engine runs that writes the table itself must be flagged: " + name);
    WriteFile(unit, "void U::Forget() { store_.Erase(path); }\n");
    Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.size() == 1,
           "a unit the engine runs that erases from the table itself must be flagged: " + name);
    std::filesystem::remove(unit);
    Expect(!CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
           "a tree without the unit must report a missing target: " + name);
    WriteFile(unit, through_the_writer);
    Expect(CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).violations.empty() &&
               CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
           "a unit that writes through the writer it was handed must pass: " + name);
  }

  WriteFile(engine, "void E::Status() { std::lock_guard lock(mutex_); }\n");
  Expect(!CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "an engine that no longer writes the table through the store's doors must report a missing target");
}

void RunRemoteProjectLoadRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto project = root / "src/project/remote/RemoteProject.cpp";
  Expect(!CheckRemoteProjectLoadsItsMirrorOnTheEngine(root).missing_targets.empty(),
         "a tree without the project must report a missing target");

  WriteFile(project,
            "bool RemoteProject::Open(std::string* error) {\n"
            "  if (!store_->EnsureDirectories(error)) { return false; }\n"
            "  engine_->LoadStore();\n"
            "  return true;\n"
            "}\n");
  Expect(CheckRemoteProjectLoadsItsMirrorOnTheEngine(root).violations.empty() &&
             CheckRemoteProjectLoadsItsMirrorOnTheEngine(root).missing_targets.empty(),
         "a project that leaves the load to its engine must pass");

  WriteFile(project,
            "bool RemoteProject::Open(std::string* error) {\n"
            "  if (!store_->Open(error)) { return false; }\n"
            "  engine_->LoadStore();\n"
            "  return true;\n"
            "}\n");
  Expect(CheckRemoteProjectLoadsItsMirrorOnTheEngine(root).violations.size() == 1,
         "a project that opens its store on the caller must be flagged");

  WriteFile(project, "bool RemoteProject::Open(std::string*) { return true; }\n");
  Expect(!CheckRemoteProjectLoadsItsMirrorOnTheEngine(root).missing_targets.empty(),
         "a project that no longer asks the engine to load must report a missing target");
}


void RunNotesSyncRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto link = root / "src/project/remote/NotesSyncLink.cpp";
  Expect(!CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "a tree without the link must report a missing target");
  WriteFile(link,
            "void L::Refuse(std::string reason) {\n"
            "  {\n"
            "    std::lock_guard lock(mutex_);\n"
            "    refusal_ = reason;\n"
            "  }\n"
            "  hub_->Disconnect();\n"
            "}\n");
  Expect(CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).violations.empty() &&
             CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "a session call after the locked block must pass");
  WriteFile(link,
            "void L::Refuse(std::string reason) {\n"
            "  std::lock_guard lock(mutex_);\n"
            "  refusal_ = reason;\n"
            "  if (const std::shared_ptr<Engine> engine = engine_) {\n"
            "    engine->engine->Flush();\n"
            "  }\n"
            "  hub_ = config_.connect_hub(Listener());\n"
            "  hub_->Disconnect();\n"
            "}\n");
  Expect(CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).violations.size() == 3,
         "an engine flush, making the hub connection and a call on it under the mutex must each be flagged");
  WriteFile(link, "void L::Refuse() { hub_->Disconnect(); }\n");
  Expect(!CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "a link that no longer locks must report a missing target");

  const auto header = root / "src/workspace/services/NotesSyncService.h";
  const auto service = root / "src/workspace/services/NotesSyncService.cpp";
  Expect(!CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(root).missing_targets.empty(),
         "a tree without the service must report a missing target");
  WriteFile(header, "class NotesSyncService { explicit NotesSyncService(Operations operations); };\n");
  WriteFile(service, "void NotesSyncService::SyncNow() { if (link_ != nullptr) { link_->SyncNow(); } }\n");
  Expect(CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(root).violations.empty() &&
             CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(root).missing_targets.empty(),
         "a service built from operations that calls its link must pass");
  WriteFile(header, "class NotesSyncService { explicit NotesSyncService(WorkspaceShell& shell); };\n");
  WriteFile(service,
            "void NotesSyncService::SyncNow() {\n"
            "  link_->SyncNow();\n"
            "  engine_->Flush();\n"
            "}\n");
  Expect(CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(root).violations.size() == 2,
         "a service taking the shell and a flush on the shell thread must both be flagged");
  WriteFile(header, "class NotesSyncService {};\n");
  WriteFile(service, "void NotesSyncService::SyncNow() {}\n");
  Expect(!CheckNotesSyncServiceReachesSyncOnlyThroughItsLink(root).missing_targets.empty(),
         "a service that no longer calls its link must report a missing target");
}

void RunPhoneMethodListRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto protocol = root / "src/project/remote/RemoteProtocol.h";
  const auto channel = root / "src/project/remote/RemoteTerminalChannel.cpp";
  const auto bridge = root / "src/mobile/TerminalBridge.cpp";
  Expect(!CheckThePhoneCallsOnlyItsListedMethods(root).missing_targets.empty(),
         "a tree without the protocol header or the channel must report a missing target");
  WriteFile(protocol,
            "inline constexpr std::array<std::string_view, 2> kMobileProfileMethods{\n"
            "    method::kTermAttach, method::kTermAck};\n");
  WriteFile(channel,
            "void C::Ack() { client_->peer().Notify(method::kTermAck, params); }\n"
            "void C::Attach() { client_->peer().Request(method::kTermAttach, params, lane, done); }\n");
  WriteFile(bridge, "void B::Draw() {}\n");
  Expect(CheckThePhoneCallsOnlyItsListedMethods(root).violations.empty() &&
             CheckThePhoneCallsOnlyItsListedMethods(root).missing_targets.empty(),
         "a channel that sends only listed methods must pass");

  WriteFile(channel,
            "void C::Ack() { client_->peer().Notify(method::kTermAck, params); }\n"
            "void C::History() { client_->peer().Request(method::kTermScrollback, params, lane, done); }\n");
  Expect(CheckThePhoneCallsOnlyItsListedMethods(root).violations.size() == 1,
         "an unlisted method sent by the channel must be flagged");

  WriteFile(channel, "void C::Ack() { client_->peer().Notify(method::kTermAck, params); }\n");
  WriteFile(bridge, "void B::Spawn() { client->peer().Request(\"proc/spawn\", params, lane, done); }\n");
  Expect(CheckThePhoneCallsOnlyItsListedMethods(root).violations.size() == 1,
         "a method named by a literal in the phone's code must be flagged");

  WriteFile(bridge, "void B::Draw() {}\n");
  WriteFile(protocol, "inline constexpr std::array<std::string_view, 0> kDesktopMethods{};\n");
  Expect(!CheckThePhoneCallsOnlyItsListedMethods(root).missing_targets.empty(),
         "a header without kMobileProfileMethods must report a missing target");
}

}

void RunWorkerRunUnitsRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  Expect(!CheckWorkerRunUnitsReadNoEnvironment(root).missing_targets.empty(),
         "a tree without the notes units must report missing targets");
  for (const std::string_view unit :
       {"src/project/NoteChanges.cpp", "src/project/NoteHistory.cpp", "src/project/NoteHistoryGate.cpp",
        "src/project/NoteReminderFiles.cpp", "src/project/NoteReminders.cpp", "src/project/NotesSyncPolicy.cpp",
        "src/project/remote/NotesSyncLink.cpp", "src/project/remote/NotesHubConnection.cpp",
        "src/project/remote/NotesHubRecord.cpp", "src/project/remote/MirrorPusher.cpp",
        "src/project/remote/RecentlyDeleted.cpp", "src/project/remote/MirrorDeleter.cpp",
        "src/project/remote/MirrorConflictSettler.cpp",
        "src/project/remote/MirrorPuller.cpp",
        "src/project/remote/MirrorTreeOps.cpp",
        "src/project/remote/HostCopies.cpp",
        "src/plugin/PluginHostLuaApi.inc",
        "src/plugin/PluginProcessInterop.cpp",
        "src/platform/SubprocessSandbox.cpp",
        "src/project/remote/HostListing.cpp",
        "src/plugin/PluginLifecycleLoadInterop.cpp",
        "src/plugin/LuaRuntime.cpp",
        "src/project/remote/RemoteHostSession.cpp",
        "src/project/LocalTreeOps.cpp",
        "src/project/remote/MirrorTrace.cpp",
        "src/project/remote/MirrorKindChange.cpp",
        "src/project/remote/MirrorReconcile.cpp",
        "src/project/remote/HeldDeletes.cpp",
        "src/project/remote/MirrorWriteGate.cpp",
        "src/project/remote/RemoteWorkspace.cpp",
        "src/project/remote/RemoteConnection.cpp"}) {
    WriteFile(root / unit, "void F(const P& root, const P& path) { (void)notes::IsNote(path, root); }\n");
  }
  const auto library = root / "src/project/NotesLibrary.cpp";
  const auto engine = root / "src/project/remote/MirrorSyncEngine.cpp";
  const auto gate = root / "src/project/NoteHistoryGate.cpp";
  const std::string library_text =
      "const P& NotesRoot() {\n"
      "  const char* a = std::getenv(\"XDG_DATA_HOME\");\n"
      "  const char* b = std::getenv(\"HOME\");\n"
      "  return Memo(a, b, platform::ResolveAppDirectory(kind, \"microide\"));\n"
      "}\n"
      "bool IsInNotes(const P& path) {\n  return Within(path, NotesRoot());\n}\n"
      "bool IsNote(const P& path) { return IsNote(path, NotesRoot()); }\n"
      "O NoteFolderOf(const P& note) { return NoteFolderOf(note, NotesRoot()); }\n"
      "O NotesFolderOf(const P& folder) {\n  return NotesFolderOf(folder, NotesRoot());\n}\n"
      "R TrashNote(const P& trash, const P& note) { return platform::MovePathToTrashFolder(trash, note, note); }\n";
  const std::string engine_text = "void E::Trash() { Move(options_.policy.trash, item); }\n";
  WriteFile(library, library_text);
  WriteFile(engine, engine_text);
  const auto check = [&root] { return CheckWorkerRunUnitsReadNoEnvironment(root); };
  Expect(check().violations.empty() && check().missing_targets.empty(),
         "units handed their folders and the root's own definition must pass");

  WriteFile(gate, "R G::WriteText(const P& path) { const P root = notes::NotesRoot(); return Keep(root, path); }\n");
  Expect(check().violations.size() == 1, "a worker-run unit that asks for the notes root must be flagged");
  WriteFile(gate, "R G::WriteText(const P& path) { return notes::IsNote(path) ? Keep(path) : R{}; }\n");
  Expect(check().violations.size() == 1, "the overload that reads the root for itself must be flagged");
  WriteFile(gate, "R G::WriteText(const P& path) { return Keep(notes_root_, path); }\n");

  const auto session = root / "src/project/remote/RemoteHostSession.cpp";
  WriteFile(session, "P S::Binary(std::string_view arch) { return platform::ResolveBundledServerBinary(platform::LocateServerBinaries(), arch); }\n");
  Expect(check().violations.size() == 1, "a session that looks for the server binary's override on its thread must be flagged");
  WriteFile(session, "void S::Trace() { if (util::PerformanceTrace::FlagEnabled(\"MICROIDE_TRACE_X\")) { Log(); } }\n");
  Expect(check().violations.size() == 1, "a trace flag read where it is used must be flagged");
  WriteFile(session, "P S::Binary(std::string_view arch) { return config_.server_binary(arch); }\n");

  WriteFile(library, library_text + "R TrashNote(const P& note) { return gate.ApplyTreeOp(project::MoveToTrash(note)); }\n");
  Expect(check().violations.size() == 1, "a trash move that resolves the trash folder on the worker must be flagged");
  WriteFile(library, library_text + "bool Worker(const P& path) {\n  return Within(path, NotesRoot());\n}\n");
  Expect(check().violations.size() == 1, "one more read of the root than the library's own must be flagged");
  WriteFile(library, library_text);

  WriteFile(engine, "void E::Trash() { Move(platform::SystemTrashFolder(), item); }\n");
  Expect(check().violations.size() == 1, "an engine that resolves the trash folder on its queue must be flagged");
  WriteFile(engine, engine_text);
  WriteFile(library, "const P& NotesRoot() { return Memo(std::getenv(\"XDG_DATA_HOME\")); }\n");
  Expect(check().violations.size() == 3, "an allowance that is no longer used must be lowered");
  WriteFile(library, library_text);
  Expect(check().violations.empty(), "the restored tree must pass");
}

void RunTraceFlagRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  std::filesystem::create_directories(root / "src");
  Expect(!CheckTraceFlagsAreReadAtStartup(root).missing_targets.empty(),
         "a tree without the flags header must report a missing target");
  const auto flags = root / "src/util/TraceFlags.h";
  WriteFile(flags, "inline const bool kX = PerformanceTrace::FlagEnabled(\"MICROIDE_TRACE_X\");\n");
  WriteFile(root / "src/util/PerformanceTrace.cpp", "bool PerformanceTrace::FlagEnabled(const char* name) { return Read(name); }\n");
  WriteFile(root / "src/project/Trace.h", "inline bool XEnabled() { return util::trace_flags::kX; }\n");
  Expect(CheckTraceFlagsAreReadAtStartup(root).violations.empty() &&
             CheckTraceFlagsAreReadAtStartup(root).missing_targets.empty(),
         "flags read in the header and used by value must pass");
  WriteFile(root / "src/project/Trace.h",
            "inline bool XEnabled() {\n  static const bool enabled = util::PerformanceTrace::FlagEnabled(\"MICROIDE_TRACE_X\");\n"
            "  return enabled;\n}\n");
  Expect(CheckTraceFlagsAreReadAtStartup(root).violations.size() == 1,
         "a flag read on first use, on whichever thread that is, must be flagged");
  WriteFile(root / "src/project/Trace.h", "inline bool XEnabled() { return util::trace_flags::kX; }\n");
  WriteFile(flags, "bool X();\n");
  Expect(!CheckTraceFlagsAreReadAtStartup(root).missing_targets.empty(),
         "a flags header that reads no flag must report a missing target");
}

void RunJniCallsRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto bridge = root / "src/mobile/JniBridge.cpp";
  Expect(!CheckJniCallsThatCanThrowAreChecked(root).missing_targets.empty(),
         "a tree without the JNI bridge must report a missing target");
  WriteFile(bridge,
            "jobject NewCipher(JNIEnv* env) {\n"
            "  jclass cipher_class = Checked(env, env->FindClass(\"javax/crypto/Cipher\"));\n"
            "  jmethodID init = cipher_class != nullptr\n"
            "                       ? Checked(env, env->GetMethodID(cipher_class, \"init\", \"()V\"))\n"
            "                       : nullptr;\n"
            "  env->CallVoidMethod(cipher_class, init);\n"
            "  if (Failed(env)) {\n"
            "    return nullptr;\n"
            "  }\n"
            "  return env->NewStringUTF(\"done\");\n"
            "}\n");
  Expect(CheckJniCallsThatCanThrowAreChecked(root).violations.empty() &&
             CheckJniCallsThatCanThrowAreChecked(root).missing_targets.empty(),
         "calls that are checked, tested in the next statement or returned to Java must pass");

  WriteFile(bridge,
            "jobject NewCipher(JNIEnv* env) {\n"
            "  jclass cipher_class = env->FindClass(\"javax/crypto/Cipher\");\n"
            "  jmethodID init = env->GetMethodID(cipher_class, \"init\", \"()V\");\n"
            "  env->CallVoidMethod(cipher_class, init);\n"
            "  jbyteArray plain = env->NewByteArray(4);\n"
            "  return Checked(env, env->CallObjectMethod(cipher_class, init, plain));\n"
            "}\n");
  Expect(CheckJniCallsThatCanThrowAreChecked(root).violations.size() == 4,
         "an unchecked FindClass, GetMethodID, CallVoidMethod and NewByteArray must each be flagged");

  WriteFile(root / "src/mobile/JniTerminal.cpp", "jlong Open(JNIEnv* env) { jclass c = env->FindClass(\"a/B\"); return 0; }\n");
  Expect(CheckJniCallsThatCanThrowAreChecked(root).violations.size() == 5,
         "every Jni source of the bridge is read, not only the first");

  WriteFile(root / "src/mobile/JniTerminal.cpp", "jlong Open(JNIEnv*) { return 0; }\n");
  WriteFile(bridge, "jint Size(JNIEnv* env, jbyteArray bytes) { return env->GetArrayLength(bytes); }\n");
  Expect(!CheckJniCallsThatCanThrowAreChecked(root).missing_targets.empty(),
         "a bridge with no call that can throw must report that the rule checks nothing");
}

void RunJniTextRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto header = root / "src/mobile/MobileBridge.h";
  const auto bridge = root / "src/mobile/JniBridge.cpp";
  Expect(!CheckJniHandsTextOverWithItsLength(root).missing_targets.empty(),
         "a tree without the bridge's header must report a missing target");
  const std::string text_type =
      "typedef struct MiText {\n  const char* bytes;\n  size_t size;\n"
      "  MiText(const char* text) : bytes(text), size(0) {}\n} MiText;\n";
  WriteFile(header, text_type + "char* mi_notes_create(MiNotes* notes, MiText folder, MiText name);\n");
  WriteFile(bridge, "jstring Create(JNIEnv* env, jstring name) { return Answer(env, mi_notes_create(Utf8(env, name))); }\n");
  Expect(CheckJniHandsTextOverWithItsLength(root).violations.empty() &&
             CheckJniHandsTextOverWithItsLength(root).missing_targets.empty(),
         "an API of MiText called with whole strings must pass");

  WriteFile(header, text_type + "char* mi_notes_create(MiNotes* notes, const char* folder, MiText name);\n");
  Expect(CheckJniHandsTextOverWithItsLength(root).violations.size() == 1, "a C string parameter must be flagged");

  WriteFile(header, text_type);
  WriteFile(bridge, "jstring Create(JNIEnv* env, jstring name) { return Answer(env, mi_notes_create(Utf8(env, name).c_str())); }\n");
  Expect(CheckJniHandsTextOverWithItsLength(root).violations.size() == 1, "a c_str() in the JNI layer must be flagged");

  WriteFile(bridge, "jstring Create(JNIEnv* env, jstring name) { return nullptr; }\n");
  WriteFile(header, "char* mi_hosts_list(void);\n");
  Expect(!CheckJniHandsTextOverWithItsLength(root).missing_targets.empty(),
         "a header without MiText must report that the rule guards nothing");
}

void RunRemoteRuleFixtures() {
  RunTraceFlagRuleFixtures();
  RunWorkerRunUnitsRuleFixtures();
  RunMirrorEngineMutexRuleFixtures();
  RunRemoteProjectLoadRuleFixtures();
  RunNotesSyncRuleFixtures();
  RunPhoneMethodListRuleFixtures();
  RunJniCallsRuleFixtures();
  RunJniTextRuleFixtures();
}
}
