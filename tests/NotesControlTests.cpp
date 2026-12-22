#include "TestRunner.h"
#include "TestSupport.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "util/JsonValue.h"
#include "workspace/ToolbarLayout.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/control/ControlUiQuery.h"
#include "workspace/services/NotesService.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using Access = microide::workspace::WorkspaceShell::TestAccess;

struct NotesControlFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path&) {
                     WriteFile(notes::FolderPath(notes::NotesRoot(), "General") / "plan.md", "y");
                     WriteFile(notes::FolderPath(notes::NotesRoot(), "Work/Clients") / "acme.md", "z");
                     WriteFile(notes::NotesRoot() / "notes.md", "q");
                   }};

  NotesControlFixture() {
    const auto shown = Access::ExecuteControlCommand(flow.shell, "sidebar-show notes");
    Expect(shown.ok, "the control channel shows the Notes place: " + shown.error);
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
  }

  std::optional<util::JsonValue> Element(std::string_view kind, std::string_view name) {
    const util::JsonValue ui = Access::ControlUi(flow.shell);
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      if (entry["name"].AsString() == std::string(kind) + ":" + std::string(name)) {
        return entry;
      }
    }
    return std::nullopt;
  }
  std::vector<std::string> Rows() {
    std::vector<std::string> rows;
    const util::JsonValue ui = Access::ControlUi(flow.shell);
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      if (entry["name"].AsString().starts_with("row:")) {
        rows.push_back(entry["name"].AsString().substr(4));
      }
    }
    return rows;
  }
};

void TestTheUiQueryNamesEachRowByItsPath() {
  NotesControlFixture fixture;
  const util::JsonValue ui = Access::ControlUi(fixture.flow.shell);
  Expect(ui["sidebar"]["view"].AsString() == "notes", "the sidebar reports the Notes place");
  Access::Notes(fixture.flow.shell).Expand("General");
  Access::Notes(fixture.flow.shell).Expand("Work/Clients");
  Access::Notes(fixture.flow.shell).Listings().MarkStale();
  (void)Access::ExecuteControlCommand(fixture.flow.shell, "sidebar-show notes");
  Access::SettleFileWrites(fixture.flow.shell);
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  Expect(fixture.Rows() == std::vector<std::string>{"notes/General", "notes/General/plan", "notes/Work",
                                                    "notes/Work/Clients", "notes/Work/Clients/acme", "notes/notes"},
         "each row is named by its path in the notes folder: " + [&] {
           std::string all;
           for (const std::string& row : fixture.Rows()) {
             all += row + " | ";
           }
           return all;
         }());
  const std::optional<util::JsonValue> note = fixture.Element("row", "notes/General/plan");
  Expect(note.has_value() && (*note)["rect"].IsArray(), "a note row carries the rect a driver clicks");
}

void TestEachEmptyFolderLineIsNamedUnderItsFolder() {
  NotesControlFixture fixture;
  std::filesystem::create_directories(notes::FolderPath(notes::NotesRoot(), "Empty"));
  std::filesystem::create_directories(notes::FolderPath(notes::NotesRoot(), "Work/Empty"));
  Access::Notes(fixture.flow.shell).Expand("Empty");
  Access::Notes(fixture.flow.shell).Expand("Work/Empty");
  Access::Notes(fixture.flow.shell).Listings().MarkStale();
  (void)Access::ExecuteControlCommand(fixture.flow.shell, "sidebar-show notes");
  for (int round = 0; round < 3; ++round) {
    fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
    Access::SettleFileWrites(fixture.flow.shell);
  }
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  Expect(fixture.Element("row", "notes/Empty/No notes yet.").has_value() &&
             fixture.Element("row", "notes/Work/Empty/No notes yet.").has_value(),
         "two empty folders' lines are two elements, each under its folder");
}

void TestTheHeadersPlusIsLabelledByWhatItMakes() {
  NotesControlFixture fixture;
  const std::optional<util::JsonValue> button = fixture.Element("button", "toolbar/more");
  Expect(button.has_value() && (*button)["label"].AsString() == "New Note or Folder",
         "the header's + is the header's menu button, labelled by what it makes");
}

void TestAToolbarActionWithoutACommandIsNamedByItsLabel() {
  const workspace::ToolbarItem items[] = {
      workspace::ToolbarItem{.action = workspace::ActionId::CompareHead, .label = "Compare"}};
  workspace::ToolbarLayout toolbar;
  toolbar.placed.push_back(workspace::PlacedToolbarItem{.item = 0, .rect = SDL_FRect{0, 0, 10, 10}});
  workspace::ControlUiElements out;
  workspace::AddToolbarControlUiElements(out, "toolbar/", toolbar, items);
  Expect(out.size() == 1 && out[0].name == "button:toolbar/Compare",
         "an action without a command is named by its label, never by an empty command: " +
             (out.empty() ? std::string() : out[0].name));
}

void TestTheSameNameInTwoFoldersGivesTwoNames() {
  NotesControlFixture fixture;
  Expect(Access::Notes(fixture.flow.shell).CreateNote("", "plan") == notes::NameRefusal::None,
         "a root note named like a General one is created");
  Access::Notes(fixture.flow.shell).Expand("General");
  (void)Access::ExecuteControlCommand(fixture.flow.shell, "sidebar-show notes");
  for (int round = 0; round < 3; ++round) {
    fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
    Access::SettleFileWrites(fixture.flow.shell);
  }
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  Expect(fixture.Element("row", "notes/plan").has_value() &&
             fixture.Element("row", "notes/General/plan").has_value(),
         "two notes of one name are two elements");
}

}

void RegisterNotesControlTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesControl/TheUiQueryNamesEachRowByItsPath", TestTheUiQueryNamesEachRowByItsPath);
  AddTest(tests, "NotesControl/TheHeadersPlusIsLabelledByWhatItMakes", TestTheHeadersPlusIsLabelledByWhatItMakes);
  AddTest(tests, "NotesControl/EachEmptyFolderLineIsNamedUnderItsFolder", TestEachEmptyFolderLineIsNamedUnderItsFolder);
  AddTest(tests, "NotesControl/AToolbarActionWithoutACommandIsNamedByItsLabel",
          TestAToolbarActionWithoutACommandIsNamedByItsLabel);
  AddTest(tests, "NotesControl/TheSameNameInTwoFoldersGivesTwoNames", TestTheSameNameInTwoFoldersGivesTwoNames);
}

}
