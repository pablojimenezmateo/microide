#include "TestRunner.h"
#include "TestSupport.h"

#include "perf/AllocationCounter.h"
#include "project/NotesLibrary.h"
#include "workspace/services/NotesSyncService.h"

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;

void TestIsInNotesAllocatesNothingOnNormalPaths() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  const std::filesystem::path root = notes::NotesRoot();
  const std::array<std::filesystem::path, 4> paths = {
      temp.path() / "project" / "src" / "main.cpp",
      root / "General" / "plan.md",
      root / "Work" / "Clients" / "notes.md",
      root.parent_path() / "notes-old" / "general" / "plan.md",
  };
  int in_notes = 0;
  int notes_found = 0;
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  for (int round = 0; round < 64; ++round) {
    for (const std::filesystem::path& path : paths) {
      in_notes += notes::IsInNotes(path) ? 1 : 0;
      notes_found += notes::IsNote(path) ? 1 : 0;
    }
  }
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0,
         "IsInNotes and IsNote on a normal path allocate nothing, got " + std::to_string(delta.allocations));
#endif
  Expect(in_notes == 64 * 2 && notes_found == 64 * 2, "the two notes are recognised and the two other paths are not");
}

void TestNoteFolderOfRejectsAProjectFileWithoutAllocating() {
  TemporaryDirectory temp;
  ScopedEnvVar data_home("XDG_DATA_HOME", (temp.path() / "data").string());
  const std::filesystem::path source = temp.path() / "project" / "src" / "main.cpp";
  (void)notes::NotesRoot();
  bool any = false;
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  for (int round = 0; round < 64; ++round) {
    any = any || notes::NoteFolderOf(source).has_value();
  }
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0,
         "NoteFolderOf rejecting a project file allocates nothing, got " + std::to_string(delta.allocations));
#endif
  Expect(!any, "a project file is never a note");
}

void TestAskingAboutSyncCopiesAllocatesNothingWithoutAny() {
  workspace::NotesSyncService sync({});
  const std::filesystem::path source = "/home/someone/projects/an-ordinary-project/src/main.cpp";
  bool any = false;
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
#endif
  for (int round = 0; round < 64; ++round) {
    any = any || sync.WantsAttention(source);
    sync.Seen(source);
  }
#if MICROIDE_PERF_HARNESS_BUILD
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0,
         "a file opened or listed with no copy kept costs sync nothing, got " + std::to_string(delta.allocations));
#endif
  Expect(!any, "without a kept copy no file wants attention");
}

}

void RegisterNotesScopeAllocationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesScope/IsInNotesAllocatesNothingOnNormalPaths", TestIsInNotesAllocatesNothingOnNormalPaths);
  AddTest(tests, "NotesScope/NoteFolderOfRejectsAProjectFileWithoutAllocating",
          TestNoteFolderOfRejectsAProjectFileWithoutAllocating);
  AddTest(tests, "NotesScope/AskingAboutSyncCopiesAllocatesNothingWithoutAny",
          TestAskingAboutSyncCopiesAllocatesNothingWithoutAny);
}

}
