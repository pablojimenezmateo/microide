#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/KernelArchitectureRules.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

namespace {

void RunMirrorEngineMutexRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  const auto engine = root / "src/project/remote/MirrorSyncEngine.cpp";
  Expect(!CheckMirrorEngineHoldsItsMutexOverNoBlockingWork(root).missing_targets.empty(),
         "a tree without the engine must report a missing target");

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
            "  session_->Disconnect(std::move(reason));\n"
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
            "  session_->Disconnect(std::move(reason));\n"
            "}\n");
  Expect(CheckNotesSyncLinkHoldsItsMutexOverNoBlockingWork(root).violations.size() == 2,
         "an engine flush and a session call under the mutex must both be flagged");
  WriteFile(link, "void L::Refuse() { session_->Disconnect(); }\n");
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

}

void RunRemoteRuleFixtures() {
  RunMirrorEngineMutexRuleFixtures();
  RunRemoteProjectLoadRuleFixtures();
  RunNotesSyncRuleFixtures();
}
}
