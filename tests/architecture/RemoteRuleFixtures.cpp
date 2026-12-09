#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/KernelArchitectureRules.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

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

}
