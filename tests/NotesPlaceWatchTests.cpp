#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "util/PerformanceCounters.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using Access = microide::workspace::WorkspaceShell::TestAccess;

std::filesystem::path NotesFolder(std::string_view folder) { return notes::FolderPath(notes::NotesRoot(), folder); }

struct NotesWatchFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow;

  explicit NotesWatchFixture(bool any_notes)
      : flow("main.c", "int main;\n", [any_notes](const std::filesystem::path&) {
          if (any_notes) {
            WriteFile(NotesFolder("Work") / "plan.md", "x");
            WriteFile(NotesFolder("General") / "ideas.md", "y");
          }
        }) {
    Notes().Expand("Work");
  }

  NotesService& Notes() { return Access::Notes(flow.shell); }

  void Present() {
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
    Access::OnFramePresented(flow.shell);
    Access::SettleFileWrites(flow.shell);
  }
  void Show(std::string_view view) {
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show " + std::string(view)), "the place shows");
    Present();
  }
  bool Listed(std::string_view name) {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    return std::ranges::any_of(items, [name](const auto& item) { return item.label == name; });
  }
  bool ListedWithin(std::string_view name, bool wanted) {
    return WaitUntil(
        [&] {
          Present();
          return Listed(name) == wanted;
        },
        std::chrono::seconds(5), std::chrono::milliseconds(10));
  }
  void FocusGained() {
    SDL_Event gained{};
    gained.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
    (void)flow.shell.HandleEvent(gained);
    Present();
  }
};

void TestANoteWrittenByAnotherProgramAppears() {
  NotesWatchFixture fixture(true);
  fixture.Show("notes");
  Expect(fixture.Notes().Listings().WatchesNatively(), "the listed folders are watched natively");
  Expect(fixture.Notes().Listings().WatchedFolders() == std::vector<std::filesystem::path>{NotesFolder(""), NotesFolder("Work")},
         "the root and the expanded folder are watched, and the collapsed one is not");
  WriteFile(NotesFolder("Work") / "imported.md", "from elsewhere");
  Expect(fixture.ListedWithin("imported", true), "a note another program writes appears without a user action");
  std::filesystem::rename(NotesFolder("Work") / "imported.md", NotesFolder("Work") / "renamed.md");
  Expect(fixture.ListedWithin("renamed", true) && !fixture.Listed("imported"), "a rename by another program shows");
  std::filesystem::remove(NotesFolder("Work") / "plan.md");
  Expect(fixture.ListedWithin("plan", false), "a note another program removes leaves the list");
  std::filesystem::create_directories(NotesFolder("Later"));
  Expect(fixture.ListedWithin("Later", true), "so does a folder another program creates");
  std::filesystem::rename(NotesFolder("General"), NotesFolder("Personal"));
  Expect(fixture.ListedWithin("Personal", true) && !fixture.Listed("General"), "and a folder it renames");
}

void TestHidingThePlaceClearsTheWatcher() {
  NotesWatchFixture fixture(true);
  fixture.Show("notes");
  Expect(!fixture.Notes().Listings().WatchedFolders().empty(), "the place watches while it shows");
  fixture.Show("tree");
  Expect(fixture.Notes().Listings().WatchedFolders().empty(), "hiding the place leaves no watch on the notes folders");
  const std::uint64_t listings = util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  WriteFile(NotesFolder("Work") / "unseen.md", "x");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  fixture.Present();
  Expect(util::ReadPerformanceCounter(util::PerfCounterId::NotesFolderListings) == listings,
         "a change while the place is hidden reads no folder");
  fixture.Show("notes");
  Expect(fixture.Listed("unseen"), "showing the place again reads the change");
}

void TestWithoutANativeWatchFocusGainRefreshesAndNothingPolls() {
  NotesWatchFixture fixture(false);
  fixture.Show("tree");
  const bool idle_timer_hidden = fixture.flow.shell.NextAnimationDelayMs().has_value();
  fixture.Show("notes");
  Expect(!fixture.Notes().Listings().WatchesNatively(), "a notes folder that does not exist cannot be watched natively");
  Expect(fixture.flow.shell.NextAnimationDelayMs().has_value() == idle_timer_hidden,
         "the place asks for no timer on its own behalf");
  WriteFile(NotesFolder("") / "imported.md", "x");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  fixture.Present();
  Expect(!fixture.Listed("imported"), "nothing polls the folder");
  fixture.FocusGained();
  Expect(fixture.Listed("imported"), "regaining the window's focus reads the listed folders");
  Expect(fixture.Notes().Listings().WatchesNatively(), "and watches the folder now that it exists");
}

void TestCreatingTheFirstNoteStartsTheNativeWatch() {
  NotesWatchFixture fixture(false);
  fixture.Show("notes");
  Expect(!fixture.Notes().Listings().WatchesNatively(), "the notes folder does not exist yet");
  Expect(fixture.Notes().CreateNote("", "first") == notes::NameRefusal::None, "the first note is created");
  fixture.Present();
  Expect(fixture.Notes().Listings().WatchesNatively(), "creating the folder starts the native watch");
  WriteFile(NotesFolder("") / "imported.md", "x");
  Expect(fixture.ListedWithin("imported", true), "so another program's note appears");
}

}

void RegisterNotesPlaceWatchTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesPlaceWatch/ANoteWrittenByAnotherProgramAppears", TestANoteWrittenByAnotherProgramAppears);
  AddTest(tests, "NotesPlaceWatch/HidingThePlaceClearsTheWatcher", TestHidingThePlaceClearsTheWatcher);
  AddTest(tests, "NotesPlaceWatch/WithoutANativeWatchFocusGainRefreshesAndNothingPolls",
          TestWithoutANativeWatchFocusGainRefreshesAndNothingPolls);
  AddTest(tests, "NotesPlaceWatch/CreatingTheFirstNoteStartsTheNativeWatch",
          TestCreatingTheFirstNoteStartsTheNativeWatch);
}

}
