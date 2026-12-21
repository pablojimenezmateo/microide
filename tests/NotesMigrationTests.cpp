#include "TestRunner.h"
#include "TestSupport.h"

#include "project/NotesMigration.h"
#include "util/CrashPoint.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using notes::LegacyFolderMove;

constexpr std::string_view kTaskflowKey = "taskflow-16cda35a3934521a";
constexpr std::string_view kServerKey = "server-0f3a5b7c9d1e2f40";

std::map<std::string, std::string> FilesUnder(const std::filesystem::path& root) {
  std::map<std::string, std::string> files;
  std::error_code error;
  for (auto it = std::filesystem::recursive_directory_iterator(root, error);
       !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
    if (it->is_regular_file()) {
      files.emplace(std::filesystem::relative(it->path(), root).generic_string(), ReadFile(it->path()));
    }
  }
  return files;
}

std::string NoLabel(std::string_view) { return {}; }

struct LegacyNotes {
  TemporaryDirectory temp;
  std::filesystem::path root = temp.path() / "notes";

  LegacyNotes() {
    WriteFile(root / "general" / "ideas.md", "ideas\n");
    WriteFile(root / "general" / "attachments" / "diagram.png", "png");
    WriteFile(root / "projects" / std::string(kTaskflowKey) / "plan.md", "plan\n");
    WriteFile(root / "projects" / std::string(kTaskflowKey) / "notes.md", "quick\n");
    WriteFile(root / "projects" / std::string(kServerKey) / "deploy.md", "deploy\n");
  }

  std::vector<LegacyFolderMove> Plan(const notes::ProjectLabelOfKey& label_of_key = NoLabel) const {
    return notes::PlanLegacyMigration(root, label_of_key);
  }
};

std::map<std::string, std::string> Migrated() {
  return {{"General/attachments/diagram.png", "png"}, {"General/ideas.md", "ideas\n"},
          {"server/deploy.md", "deploy\n"},           {"taskflow/notes.md", "quick\n"},
          {"taskflow/plan.md", "plan\n"}};
}

void TestProjectKeysAreANamePlusSixteenHexDigits() {
  Expect(notes::IsLegacyProjectKey(kTaskflowKey), "a state key is recognised");
  Expect(notes::IsLegacyProjectKey("my-app-0123456789abcdef"), "a name with dashes is fine");
  Expect(!notes::IsLegacyProjectKey("taskflow-16cda35a3934521"), "fifteen digits are not a key");
  Expect(!notes::IsLegacyProjectKey("taskflow-16CDA35A3934521A"), "upper-case hex is not a key");
  Expect(!notes::IsLegacyProjectKey("-16cda35a3934521a"), "a key has a name");
  Expect(!notes::IsLegacyProjectKey("Clients"), "a user's folder is not a key");
  Expect(notes::LegacyProjectKeyName(kTaskflowKey) == "taskflow", "the name part drops the hash");
  Expect(notes::LegacyProjectKeyName("my-app-0123456789abcdef") == "my-app", "only the last dash starts the hash");
}

void TestTheOldLayoutIsRecognised() {
  LegacyNotes legacy;
  Expect(notes::HasLegacyLayout(legacy.root), "general/ and keyed projects/ are the old layout");
  std::filesystem::remove_all(legacy.root / "general");
  Expect(notes::HasLegacyLayout(legacy.root), "keyed projects/ alone is the old layout");
  TemporaryDirectory other;
  WriteFile(other.path() / "general" / "x.md", "x");
  Expect(notes::HasLegacyLayout(other.path()), "general/ alone is the old layout");
  TemporaryDirectory empty;
  Expect(!notes::HasLegacyLayout(empty.path()), "an empty notes folder is not");
  Expect(!notes::HasLegacyLayout(empty.path() / "missing"), "a missing notes folder is not");
}

void TestAUserFolderNamedProjectsIsLeftAlone() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  WriteFile(root / "projects" / "Clients" / "acme.md", "acme\n");
  WriteFile(root / "projects" / std::string(kTaskflowKey) / "plan.md", "plan\n");
  Expect(!notes::HasLegacyLayout(root), "projects/ with a folder that is not a key is the user's");
  std::filesystem::remove_all(root / "projects" / std::string(kTaskflowKey));
  std::filesystem::create_directories(root / "projects" / "empty");
  Expect(!notes::HasLegacyLayout(root), "and so is one without any key");
  const auto before = FilesUnder(root);
  Expect(notes::PlanLegacyMigration(root, NoLabel).empty(), "nothing is planned for it");
  Expect(FilesUnder(root) == before, "and nothing moves");
}

void TestTwoProjectsAndGeneral() {
  LegacyNotes legacy;
  const std::vector<LegacyFolderMove> plan = legacy.Plan();
  const std::vector<LegacyFolderMove> expected = {
      {.from = "general", .to = "General"},
      {.from = "projects/" + std::string(kServerKey), .to = "server"},
      {.from = "projects/" + std::string(kTaskflowKey), .to = "taskflow"},
  };
  Expect(plan == expected, [&] { return "general, then each key by its name; got " + std::to_string(plan.size()); });
  const notes::LegacyMigrationOutcome outcome = notes::ApplyLegacyMigration(legacy.root, plan);
  Expect(outcome.complete && !outcome.error && outcome.left_behind.empty(), "the migration completes");
  Expect(FilesUnder(legacy.root) == Migrated(), "every note and attachment is at its new path with its bytes");
  Expect(!std::filesystem::exists(legacy.root / "projects") && !std::filesystem::exists(legacy.root / "general"),
         "no projects or general folder remains");
  Expect(!notes::HasLegacyLayout(legacy.root), "and the old layout is gone");
}

void TestARecentProjectNamesItsFolder() {
  LegacyNotes legacy;
  const std::vector<LegacyFolderMove> plan = legacy.Plan([](std::string_view key) {
    return key == kTaskflowKey ? std::string("TaskFlow") : std::string();
  });
  Expect(std::ranges::find(plan, LegacyFolderMove{.from = "projects/" + std::string(kTaskflowKey), .to = "TaskFlow"}) !=
             plan.end(),
         "the recent project's name names the folder");
  Expect(std::ranges::find(plan, LegacyFolderMove{.from = "projects/" + std::string(kServerKey), .to = "server"}) !=
             plan.end(),
         "without one the key's name part does");
}

void TestTwoCheckoutsOfOneProject() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  WriteFile(root / "projects" / "microide-0000000000000001" / "a.md", "a");
  WriteFile(root / "projects" / "microide-0000000000000002" / "b.md", "b");
  WriteFile(root / "microide 2.md", "a root note takes a name too");
  const std::vector<LegacyFolderMove> plan = notes::PlanLegacyMigration(root, NoLabel);
  Expect(plan.size() == 2 && plan[0].to == "microide" && plan[1].to == "microide 3",
         [&] { return "a taken name gets the smallest free number: " + (plan.size() == 2 ? plan[1].to : ""); });
}

void TestALabelThatIsNoFolderNameIsMadeOne() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  WriteFile(root / "projects" / "a-0000000000000001" / "a.md", "a");
  WriteFile(root / "projects" / "b-0000000000000002" / "b.md", "b");
  WriteFile(root / "projects" / "c-0000000000000003" / "c.md", "c");
  WriteFile(root / "projects" / "d-0000000000000004" / "d.md", "d");
  const std::map<std::string, std::string, std::less<>> labels = {
      {"a-0000000000000001", "host:/srv/app"},
      {"b-0000000000000002", ".dotted"},
      {"c-0000000000000003", "attachments"},
      {"d-0000000000000004", std::string("tab\there")},
  };
  const std::vector<LegacyFolderMove> plan = notes::PlanLegacyMigration(root, [&](std::string_view key) {
    const auto it = labels.find(key);
    return it != labels.end() ? it->second : std::string();
  });
  std::vector<std::string> names;
  for (const LegacyFolderMove& move : plan) {
    names.push_back(move.to);
    Expect(notes::IsSafeLegacyMove(move), "every planned move is a safe one: " + move.to);
  }
  Expect(names == std::vector<std::string>{"host:-srv-app", "dotted", "attachments 2", "tab-here"},
         [&] { return "labels become valid folder names; got " + std::to_string(names.size()); });
}

struct FailAtStep {
  static inline std::atomic<int> countdown{0};
  static int Hook(const char* site, std::string_view) {
    if (std::string_view(site) != "notes.migration-step") {
      return 0;
    }
    return countdown.fetch_sub(1) == 1 ? EIO : 0;
  }
};

void TestAMigrationInterruptedAfterAnyStepCompletesOnTheNextStart() {
  for (int step = 1;; ++step) {
    LegacyNotes legacy;
    const std::vector<LegacyFolderMove> plan = legacy.Plan();
    FailAtStep::countdown = step;
    util::SetCrashPointHook(&FailAtStep::Hook);
    const notes::LegacyMigrationOutcome interrupted = notes::ApplyLegacyMigration(legacy.root, plan);
    util::SetCrashPointHook(nullptr);
    if (interrupted.complete) {
      Expect(step > static_cast<int>(plan.size()), "every step was interrupted once before a run completed");
      break;
    }
    std::map<std::string, std::string> all_bytes;
    for (const auto& [path, bytes] : FilesUnder(legacy.root)) {
      all_bytes.emplace(std::filesystem::path(path).filename().string() + "@" + bytes, bytes);
    }
    Expect(all_bytes.size() == Migrated().size(), "no note is lost mid-migration at step " + std::to_string(step));
    const notes::LegacyMigrationOutcome resumed = notes::ApplyLegacyMigration(legacy.root, plan);
    Expect(resumed.complete && resumed.left_behind.empty(),
           "the same plan completes on the next start after step " + std::to_string(step));
    Expect(FilesUnder(legacy.root) == Migrated(),
           "and ends exactly as an uninterrupted run after step " + std::to_string(step));
  }
}

void TestAFolderInTheWayIsLeftBehindNotMerged() {
  LegacyNotes legacy;
  const std::vector<LegacyFolderMove> plan = legacy.Plan();
  WriteFile(legacy.root / "taskflow" / "mine.md", "made between the plan and the move\n");
  const notes::LegacyMigrationOutcome outcome = notes::ApplyLegacyMigration(legacy.root, plan);
  Expect(!outcome.complete && outcome.left_behind == std::vector<std::string>{"projects/" + std::string(kTaskflowKey)},
         "a move onto an existing folder is not made and is reported");
  Expect(ReadFile(legacy.root / "projects" / std::string(kTaskflowKey) / "plan.md") == "plan\n" &&
             ReadFile(legacy.root / "taskflow" / "mine.md") == "made between the plan and the move\n",
         "both folders keep their notes");
}

void TestPathsUnderAMovedFolderMapToTheirNewPlace() {
  const std::vector<LegacyFolderMove> moves = {
      {.from = "general", .to = "General"},
      {.from = "projects/" + std::string(kTaskflowKey), .to = "taskflow"},
  };
  Expect(notes::MapLegacyRelativePath("general/ideas.md", moves) == std::optional<std::string>("General/ideas.md"),
         "a General note maps");
  Expect(notes::MapLegacyRelativePath("projects/" + std::string(kTaskflowKey) + "/plan.md", moves) ==
             std::optional<std::string>("taskflow/plan.md"),
         "a project note maps");
  Expect(!notes::MapLegacyRelativePath("generalities/x.md", moves).has_value(), "a prefix of a name is no match");
  Expect(!notes::MapLegacyRelativePath("General/ideas.md", moves).has_value(), "a new path maps to nothing");
  const std::filesystem::path root = "/home/u/.local/share/microide/notes";
  Expect(notes::MapLegacyNotePath(root / "general" / "ideas.md", root, moves) ==
             std::optional<std::filesystem::path>(root / "General" / "ideas.md"),
         "an absolute path maps under the root");
  Expect(!notes::MapLegacyNotePath("/home/u/src/general/x.md", root, moves).has_value(),
         "a path outside the root maps to nothing");
  Expect(!notes::IsSafeLegacyMove({.from = "../x", .to = "x"}) && !notes::IsSafeLegacyMove({.from = "general", .to = "/x"}) &&
             !notes::IsSafeLegacyMove({.from = "general", .to = "a/b"}) &&
             !notes::IsSafeLegacyMove({.from = "general", .to = ".x"}) &&
             !notes::IsSafeLegacyMove({.from = "projects/a/b", .to = "x"}),
         "a move that leaves the root, nests or hides is not safe");
}

}

void RegisterNotesMigrationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesMigration/ProjectKeysAreANamePlusSixteenHexDigits",
          TestProjectKeysAreANamePlusSixteenHexDigits);
  AddTest(tests, "NotesMigration/TheOldLayoutIsRecognised", TestTheOldLayoutIsRecognised);
  AddTest(tests, "NotesMigration/AUserFolderNamedProjectsIsLeftAlone", TestAUserFolderNamedProjectsIsLeftAlone);
  AddTest(tests, "NotesMigration/TwoProjectsAndGeneral", TestTwoProjectsAndGeneral);
  AddTest(tests, "NotesMigration/ARecentProjectNamesItsFolder", TestARecentProjectNamesItsFolder);
  AddTest(tests, "NotesMigration/TwoCheckoutsOfOneProject", TestTwoCheckoutsOfOneProject);
  AddTest(tests, "NotesMigration/ALabelThatIsNoFolderNameIsMadeOne", TestALabelThatIsNoFolderNameIsMadeOne);
  AddTest(tests, "NotesMigration/AMigrationInterruptedAfterAnyStepCompletesOnTheNextStart",
          TestAMigrationInterruptedAfterAnyStepCompletesOnTheNextStart);
  AddTest(tests, "NotesMigration/AFolderInTheWayIsLeftBehindNotMerged", TestAFolderInTheWayIsLeftBehindNotMerged);
  AddTest(tests, "NotesMigration/PathsUnderAMovedFolderMapToTheirNewPlace",
          TestPathsUnderAMovedFolderMapToTheirNewPlace);
}

}
