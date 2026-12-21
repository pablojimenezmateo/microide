#include "TestSupport.h"

#include "plugin/PluginHost.h"
#include "workspace/registries/ViewKeyBindings.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/services/ShortcutsViewService.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::BuildShortcutRows;
using microide::workspace::ResolveKeybindings;
using microide::workspace::ShortcutRow;
using microide::workspace::ShortcutRowMatches;
using microide::workspace::ShortcutsViewService;

std::vector<ShortcutRow> BuiltinRows() {
  return BuildShortcutRows(ResolveKeybindings(std::vector<microide::plugin::PluginHost::ContributedKeybinding>{}));
}

bool HasRow(const std::vector<ShortcutRow>& rows, std::string_view label, std::string_view chord,
            std::string_view when) {
  return std::any_of(rows.begin(), rows.end(), [&](const ShortcutRow& row) {
    return row.label == label && row.chord == chord && row.when == when;
  });
}

void TestViewSingleKeyBindingsBecomeRows() {
  const std::vector<ShortcutRow> rows = BuiltinRows();
  for (const microide::workspace::ViewKeyBinding& view_key : microide::workspace::kViewKeyBindings) {
    Expect(HasRow(rows, view_key.label, view_key.chord, view_key.when),
           "every view key should be a row: " + std::string(view_key.label) + " " + std::string(view_key.chord));
  }
  Expect(HasRow(rows, "Rename…", "F2", "Files view focused"), "F2 renames in the Files view");
  Expect(HasRow(rows, "Run Test", "R", "Tests view focused"), "R runs the selected test in the Tests view");
  for (const auto& [label, chord] : {std::pair{"Open Note", "Enter"}, std::pair{"Rename Note or Folder\u2026", "F2"},
                                     std::pair{"Delete Note or Folder", "Delete"},
                                     std::pair{"Go to the Filter from the First Row", "Up"}}) {
    Expect(HasRow(rows, label, chord, "Notes view focused"), std::string("the Notes view lists ") + chord);
  }
  Expect(HasRow(rows, "Open Row Menu", "Shift+F10", "Sidebar list focused") &&
             HasRow(rows, "Open Row Menu", "Menu", "Sidebar list focused"),
         "the row menu keys serve every sidebar list, in words that fit the When column");
  Expect(HasRow(rows, "Open the First Match", "Enter", "Notes filter focused"), "Enter in the Notes filter is listed");
  Expect(std::is_sorted(rows.begin(), rows.end(),
                        [](const ShortcutRow& a, const ShortcutRow& b) { return a.label < b.label; }),
         "rows are listed by command");
}

void TestBoundCommandsShowTheirChordAndContext() {
  const std::vector<ShortcutRow> rows = BuiltinRows();
  const auto save = std::find_if(rows.begin(), rows.end(), [](const ShortcutRow& row) { return row.chord == "Ctrl+S"; });
  Expect(save != rows.end() && !save->label.empty(), "Ctrl+S is listed under its command's label");
  Expect(std::any_of(rows.begin(), rows.end(),
                     [](const ShortcutRow& row) { return row.chord == "Ctrl+Shift+B" && row.label == "Quick Note"; }),
         "Quick Note's chord is listed");
  Expect(HasRow(rows, "Toggle Task", "Alt+X", "Editor focused"), "Toggle Task's chord is listed for the editor");
  Expect(std::none_of(rows.begin(), rows.end(), [](const ShortcutRow& row) { return row.chord.empty(); }),
         "every row carries a chord");
  Expect(std::any_of(rows.begin(), rows.end(), [](const ShortcutRow& row) { return row.when == "Editor focused"; }),
         "editor bindings say where they apply");
}

void TestCtrlKListsTheBindingsThatStartWithCtrlK() {
  ShortcutsViewService view;
  view.RebuildRows(BuiltinRows());
  view.Open();
  view.QueryEditor().SetText("ctrl+k");
  view.SyncQueryFromEditor();
  Expect(!view.Matches().empty(), "ctrl+k should list the Ctrl+K bindings");
  for (const std::size_t index : view.Matches()) {
    const ShortcutRow& row = view.Rows()[index];
    const bool chord_starts = row.chord == "Ctrl+K" || row.chord.starts_with("Ctrl+K ");
    const bool text_match = row.label.find("ctrl+k") != std::string::npos || row.when.find("ctrl+k") != std::string::npos;
    Expect(chord_starts || text_match, "ctrl+k matched a row that does not start with Ctrl+K: " + row.chord);
  }
  const auto& rows = view.Rows();
  const std::size_t ctrl_k_rows = static_cast<std::size_t>(std::count_if(rows.begin(), rows.end(), [](const ShortcutRow& row) {
    return row.chord == "Ctrl+K" || row.chord.starts_with("Ctrl+K ");
  }));
  Expect(view.Matches().size() == ctrl_k_rows, "ctrl+k lists every binding that starts with Ctrl+K");
}

void TestPlacesAreNamedAsTheViewMenuNamesThem() {
  const std::vector<ShortcutRow> rows = BuiltinRows();
  for (const microide::workspace::MenuItemSpec& place : microide::workspace::WorkspacePlaceMenuItems()) {
    const std::string view_id(place.args[0]);
    Expect(std::none_of(rows.begin(), rows.end(),
                        [&](const ShortcutRow& row) { return row.label.ends_with("(" + view_id + ")"); }),
           "no row names a place by its id: " + view_id);
    if (place.accelerator.empty()) {
      continue;
    }
    const auto row = std::find_if(rows.begin(), rows.end(),
                                  [&](const ShortcutRow& candidate) { return candidate.chord == place.accelerator; });
    Expect(row != rows.end() && row->label.ends_with("(" + std::string(place.label) + ")"),
           "the " + std::string(place.accelerator) + " row names its place as the View menu does: " +
               (row != rows.end() ? row->label : std::string("no row")));
  }
}

void TestChordFilterRespectsKeyBoundaries() {
  const ShortcutRow ctrl_k{.label = "A", .chord = "Ctrl+K Ctrl+T", .when = ""};
  const ShortcutRow ctrl_kp{.label = "B", .chord = "Ctrl+Kp", .when = ""};
  const ShortcutRow ctrl_f12{.label = "C", .chord = "Ctrl+F12", .when = ""};
  const ShortcutRow ctrl_f1{.label = "D", .chord = "Ctrl+F1", .when = ""};
  Expect(ShortcutRowMatches(ctrl_k, "ctrl+k"), "ctrl+k matches the Ctrl+K chord");
  Expect(ShortcutRowMatches(ctrl_k, "CTRL+K CTRL+"), "a chord prefix matches case-insensitively");
  Expect(!ShortcutRowMatches(ctrl_kp, "ctrl+k"), "ctrl+k does not match a longer key name");
  Expect(!ShortcutRowMatches(ctrl_f12, "ctrl+f1"), "ctrl+f1 does not match Ctrl+F12");
  Expect(ShortcutRowMatches(ctrl_f1, "ctrl+f1"), "ctrl+f1 matches Ctrl+F1");
  Expect(ShortcutRowMatches(ctrl_kp, "ctrl+"), "a query ending in a separator matches every key after it");
  Expect(!ShortcutRowMatches(ctrl_k, "t"), "the chord matches only from its start");
}

void TestFilterMatchesLabelAndContext() {
  const ShortcutRow rename{.label = "Rename…", .chord = "F2", .when = "Files view focused"};
  Expect(ShortcutRowMatches(rename, "rename"), "the label matches case-insensitively");
  Expect(ShortcutRowMatches(rename, "files view"), "the when-context matches");
  Expect(ShortcutRowMatches(rename, "f2"), "the chord matches");
  Expect(!ShortcutRowMatches(rename, "terminal"), "an unrelated word does not match");
}

void TestSelectionFollowsTheVisibleWindow() {
  ShortcutsViewService view;
  view.RebuildRows(BuiltinRows());
  view.Open();
  view.SetVisibleRows(5);
  view.MoveSelection(7);
  Expect(view.Selected() == 7 && view.Scroll() == 3, "moving below the window scrolls it to keep the selection shown");
  view.MoveSelection(-6);
  Expect(view.Selected() == 1 && view.Scroll() == 1, "moving above the window scrolls it back");
  view.QueryEditor().SetText("rename");
  view.SyncQueryFromEditor();
  Expect(view.Selected() == 0 && view.Scroll() == 0, "a new filter starts at its first match");
}

}

void RegisterShortcutsViewServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ShortcutsView/ViewSingleKeyBindingsBecomeRows", TestViewSingleKeyBindingsBecomeRows);
  AddTest(tests, "ShortcutsView/BoundCommandsShowTheirChordAndContext", TestBoundCommandsShowTheirChordAndContext);
  AddTest(tests, "ShortcutsView/CtrlKListsTheBindingsThatStartWithCtrlK", TestCtrlKListsTheBindingsThatStartWithCtrlK);
  AddTest(tests, "ShortcutsView/ChordFilterRespectsKeyBoundaries", TestChordFilterRespectsKeyBoundaries);
  AddTest(tests, "ShortcutsView/FilterMatchesLabelAndContext", TestFilterMatchesLabelAndContext);
  AddTest(tests, "ShortcutsView/SelectionFollowsTheVisibleWindow", TestSelectionFollowsTheVisibleWindow);
  AddTest(tests, "ShortcutsView/PlacesAreNamedAsTheViewMenuNamesThem", TestPlacesAreNamedAsTheViewMenuNamesThem);
}

}
