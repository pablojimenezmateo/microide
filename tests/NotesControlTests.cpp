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
                     const std::filesystem::path general = NotesService::FolderOf(notes::Scope{});
                     WriteFile(general / "plan.md", "y");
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

void TestTheUiQueryNamesEachRowUnderItsSection() {
  NotesControlFixture fixture;
  const util::JsonValue ui = Access::ControlUi(fixture.flow.shell);
  Expect(ui["sidebar"]["view"].AsString() == "notes", "the sidebar reports the Notes place");
  Expect(fixture.Rows() == std::vector<std::string>{"notes/project", "notes/project/No notes yet.", "notes/General",
                                                    "notes/General/plan"},
         "each row is named under its section: " + [&] {
           std::string all;
           for (const std::string& row : fixture.Rows()) {
             all += row + " | ";
           }
           return all;
         }());
  const std::optional<util::JsonValue> note = fixture.Element("row", "notes/General/plan");
  Expect(note.has_value() && (*note)["rect"].IsArray(), "a note row carries the rect a driver clicks");
}

void TestTheHeaderButtonIsNamedByItsCommand() {
  NotesControlFixture fixture;
  const std::optional<util::JsonValue> button = fixture.Element("button", "toolbar/notes-new");
  Expect(button.has_value() && (*button)["label"].AsString() == "New Note",
         "the header's New Note is named by the command it runs");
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

void TestTheSameNameInBothSectionsGivesTwoNames() {
  NotesControlFixture fixture;
  Expect(Access::Notes(fixture.flow.shell).CreateNote(*Access::Notes(fixture.flow.shell).CurrentProjectScope(),
                                                      "plan") == notes::NameRefusal::None,
         "a project note named like a General one is created");
  Access::SettleFileWrites(fixture.flow.shell);
  fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
  Expect(fixture.Element("row", "notes/project/plan").has_value() &&
             fixture.Element("row", "notes/General/plan").has_value(),
         "two notes of one name are two elements");
}

}

void RegisterNotesControlTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesControl/TheUiQueryNamesEachRowUnderItsSection", TestTheUiQueryNamesEachRowUnderItsSection);
  AddTest(tests, "NotesControl/TheHeaderButtonIsNamedByItsCommand", TestTheHeaderButtonIsNamedByItsCommand);
  AddTest(tests, "NotesControl/AToolbarActionWithoutACommandIsNamedByItsLabel",
          TestAToolbarActionWithoutACommandIsNamedByItsLabel);
  AddTest(tests, "NotesControl/TheSameNameInBothSectionsGivesTwoNames", TestTheSameNameInBothSectionsGivesTwoNames);
}

}
