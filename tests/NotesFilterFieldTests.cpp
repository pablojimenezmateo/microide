#include "TestRunner.h"
#include "TestSupport.h"
#include "WorkspaceShellEventHelpers.h"
#include "support/FlowFixture.h"
#include "project/NotesLibrary.h"
#include "util/JsonValue.h"
#include "workspace/SidebarMetrics.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/services/NotesService.h"

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using microide::workspace::NotesService;
using microide::workspace::TextInputSurface;
using Access = microide::workspace::WorkspaceShell::TestAccess;

struct NotesFilterFixture {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [](const std::filesystem::path& root) {
                     const std::filesystem::path folder = NotesService::FolderOf(
                         notes::Scope{.kind = notes::ScopeKind::Project,
                                      .project_key = workspace::ProjectStateDirectoryName(root)});
                     WriteFile(folder / "roadmap.md", "x");
                     WriteFile(folder / "plan.md", "x");
                     WriteFile(NotesService::FolderOf(notes::Scope{}) / "ideas.md", "y");
                   }};

  NotesFilterFixture() {
    Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
    Access::SettleFileWrites(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  }

  SDL_FRect Field() { return workspace::NotesFilterRect(Access::CurrentLayout(flow.shell).sidebar); }
  TextInputSurface Surface() { return Access::CurrentTextInputSurface(flow.shell); }
  std::vector<std::string> Rows() {
    std::vector<std::string> rows;
    for (const plugin::PluginHost::SidebarItem& item : Access::PluginSidebarItems(flow.shell)) {
      rows.push_back(item.label);
    }
    return rows;
  }
  workspace::RenderInvalidation Key(SDL_Keycode key) { return Settled(DispatchEvents(flow.shell, {KeyDownEvent(key)})); }
  workspace::RenderInvalidation Type(const char* text) {
    return Settled(DispatchEvents(flow.shell, {TextInputEvent(text)}));
  }
  workspace::RenderInvalidation Settled(workspace::RenderInvalidation redraw) {
    Access::FlushPendingFileReads(flow.shell);
    redraw.Merge(flow.shell.ConsumePendingRenderInvalidation());
    return redraw;
  }
};

std::vector<std::string> PickedNotes(workspace::WorkspaceShell& shell) {
  std::vector<std::string> names;
  for (const workspace::QuickPickItem& item : Access::QuickPick(shell).matches) {
    names.push_back(item.primary_label);
  }
  std::ranges::sort(names);
  return names;
}

void TestBangInQuickOpenFindsNotesAndEnterOpensOne() {
  NotesFilterFixture fixture;
  (void)fixture.Settled(DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_P, SDL_KMOD_CTRL)}));
  fixture.flow.ExpectFresh(fixture.Type("!road"), "typing !road in Go to File");
  const workspace::QuickPickState& picker = Access::QuickPick(fixture.flow.shell);
  Expect(picker.kind == workspace::QuickPickKind::Note && PickedNotes(fixture.flow.shell) ==
                                                              std::vector<std::string>{"roadmap"},
         "! turns Quick Open into Go to Note, and the text after it finds the note");
  Expect(!picker.matches.empty() && picker.matches.front().secondary_label == "project",
         "the row names the place the note is in");
  (void)fixture.Key(SDLK_RETURN);
  Expect(Access::ActiveEditor(fixture.flow.shell).path().filename() == "roadmap.md", "Enter opens the note");
}

void TestTheNotePickerAndTheSidebarFilterNeverMoveEachOther() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("plan");
  const std::vector<std::string> filtered = fixture.Rows();
  Expect(filtered == std::vector<std::string>{"project", "plan"}, "the sidebar filter lists its match");
  (void)fixture.Settled(DispatchEvents(fixture.flow.shell, {KeyDownEvent(SDLK_P, SDL_KMOD_CTRL)}));
  (void)fixture.Type("!");
  Expect(Access::QuickPick(fixture.flow.shell).query.text() == "!" &&
             PickedNotes(fixture.flow.shell) == std::vector<std::string>{"ideas", "plan", "roadmap"},
         "Go to Note starts from its own empty query, not the sidebar's, and lists this project's notes: query '" +
             Access::QuickPick(fixture.flow.shell).query.text() + "', " +
             std::to_string(PickedNotes(fixture.flow.shell).size()) + " notes, " +
             std::to_string(static_cast<int>(Access::QuickPick(fixture.flow.shell).kind)) + " kind");
  (void)fixture.Type("road");
  Expect(PickedNotes(fixture.flow.shell) == std::vector<std::string>{"roadmap"}, "it finds by what is typed in it");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "plan" && fixture.Rows() == filtered,
         "and never moves the sidebar filter or its rows");
  Access::Notes(fixture.flow.shell).SetFilter("ideas");
  Access::FlushPendingFileReads(fixture.flow.shell);
  Expect(PickedNotes(fixture.flow.shell) == std::vector<std::string>{"roadmap"} &&
             Access::QuickPick(fixture.flow.shell).query.text() == "!road",
         "the sidebar filter changing never moves the picker");
  (void)fixture.Key(SDLK_ESCAPE);
  Expect(Access::Notes(fixture.flow.shell).Filter() == "ideas", "closing the picker leaves the filter as it was");
}

void TestClickingTheFieldFiltersAsYouType() {
  NotesFilterFixture fixture;
  Expect(fixture.Rows().size() == 5, "both sections list every note");
  fixture.flow.ExpectFresh(fixture.flow.Click(fixture.Field()), "focusing the field");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "a click on the field gives it the keyboard");
  fixture.flow.ExpectFresh(fixture.Type("road"), "typing in the field");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "the typed text filters the place");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "roadmap"},
         "only the matching note shows, under the one section that has a match");
}

void TestEscapeClearsTheFieldThenLeavesIt() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("plan");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_ESCAPE), "the first Escape");
  Expect(Access::Notes(fixture.flow.shell).Filter().empty() && fixture.Rows().size() == 5,
         "the first Escape clears the filter and restores the lists");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "and keeps the keyboard in the field");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_ESCAPE), "the second Escape");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "the second Escape leaves the field");
  Expect(Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Sidebar,
         "for the list");
}

void TestDownLeavesTheFieldAndUpOnTheFirstRowReturns() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("road");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_DOWN), "Down from the field");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "Down moves into the list");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "and keeps the filter");
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 0);
  fixture.flow.ExpectFresh(fixture.Key(SDLK_UP), "Up on the first row");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "Up on the first row returns to the field");
}

void TestClickingARowLeavesTheField() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("road");
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  Expect(rows.size() > 1, "rows are shown");
  fixture.flow.ExpectFresh(fixture.flow.Click(rows[1]), "clicking a row");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "a click on a row takes the keyboard from the field");
  (void)fixture.Type("x");
  Expect(Access::Notes(fixture.flow.shell).Filter() == "road", "so typing no longer edits the filter");
}

void TestANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder() {
  NotesFilterFixture fixture;
  const std::filesystem::path other =
      NotesService::FolderOf(notes::Scope{.kind = notes::ScopeKind::Project, .project_key = "server-1a2b"}) /
      "deploy.md";
  WriteFile(other, "steps to ship\n");
  const std::filesystem::path root = Access::CurrentProjectState(fixture.flow.shell).root;
  (void)fixture.flow.Click(fixture.Field());
  fixture.flow.ExpectFresh(fixture.Type("ship"), "typing a filter that matches another project's note");
  Expect(fixture.Rows() == std::vector<std::string>{"Other projects", "deploy"},
         "the other project's note is listed under its own section");
  const plugin::PluginHost::SidebarItem& row = Access::PluginSidebarItems(fixture.flow.shell)[1];
  Expect(row.detail == "server \xC2\xB7 steps to ship", "labelled with its project and the line: " + row.detail);
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, 1);
  Expect(Access::OpenSelectedPluginSidebarItem(fixture.flow.shell), "the row opens");
  Access::SettleFileWrites(fixture.flow.shell);
  Expect(Access::CurrentProjectState(fixture.flow.shell).root == root, "the current project stays open");
  Expect(Access::ActiveEditor(fixture.flow.shell).path() == other, "the note is a tab of the current project");
  Access::ActiveEditor(fixture.flow.shell).MoveCursorTo(0, 0);
  Expect(Access::HandleTextInput(fixture.flow.shell, "first, "), "typing in the note");
  Access::MaybeAutosaveDirtyTabs(fixture.flow.shell, false);
  Access::SettleFileWrites(fixture.flow.shell);
  Expect(ReadFile(other) == "first, steps to ship\n", "the note writes to its own project's folder");
  Expect(!std::filesystem::exists(NotesService::FolderOf(*Access::Notes(fixture.flow.shell).CurrentProjectScope()) /
                                  "deploy.md"),
         "and never to the current project's");
}

void TestTheUiQueryNamesTheFilterField() {
  NotesFilterFixture fixture;
  const auto field = [&fixture]() -> std::optional<util::JsonValue> {
    const util::JsonValue ui = Access::ControlUi(fixture.flow.shell);
    for (const util::JsonValue& element : ui["elements"].AsArray()) {
      if (element["name"].AsString() == "field:notes/filter") {
        return element;
      }
    }
    return std::nullopt;
  };
  const std::optional<SDL_FRect> rect = fixture.flow.ElementRect("field:notes/filter");
  const SDL_FRect drawn = fixture.Field();
  Expect(rect.has_value() && static_cast<int>(rect->x) == static_cast<int>(drawn.x) &&
             static_cast<int>(rect->y) == static_cast<int>(drawn.y) &&
             static_cast<int>(rect->w) == static_cast<int>(drawn.w),
         "the ui query names the Notes filter where it is drawn");
  Expect(!(*field())["active"].AsBool(), "not active before it is clicked");
  Expect(Access::CursorKindAtIsText(fixture.flow.shell, rect->x + rect->w / 2.0f, rect->y + rect->h / 2.0f),
         "the pointer over the filter is the text cursor, as over every other field");
  (void)fixture.flow.Click(*rect);
  (void)fixture.Type("road");
  const std::optional<util::JsonValue> typed = field();
  Expect(typed.has_value() && (*typed)["label"].AsString() == "road" && (*typed)["active"].AsBool(),
         "it carries the typed text, and is active while it has the keyboard");
}

void TestACutNoteNameShowsWholeInATooltip() {
  constexpr std::string_view kLong = "the-quarterly-planning-notes-for-the-infrastructure-migration";
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  FlowFixture flow{"main.c", "int main;\n", [kLong](const std::filesystem::path&) {
                     const std::filesystem::path general = NotesService::FolderOf(notes::Scope{});
                     WriteFile(general / (std::string(kLong) + ".md"), "steps to ship\n");
                     WriteFile(general / "ideas.md", "y");
                   }};
  Expect(Access::ExecuteCommandLine(flow.shell, "sidebar-show notes"), "the Notes place shows");
  const auto settle = [&flow] {
    Access::SettleFileWrites(flow.shell);
    Access::FlushPendingFileReads(flow.shell);
    flow.shell.Render(flow.canvas.renderer(), flow.width, flow.height);
    (void)flow.shell.ConsumePendingRenderInvalidation();
  };
  settle();
  const auto tooltip_over = [&](std::string_view label) {
    const auto& items = Access::PluginSidebarItems(flow.shell);
    const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(flow.shell);
    for (std::size_t index = 0; index < items.size() && index < rows.size(); ++index) {
      if (items[index].label == label) {
        Access::SetMousePositionForTest(flow.shell, rows[index].x + rows[index].w * 0.5f,
                                        rows[index].y + rows[index].h * 0.5f);
        return Access::HoveredTooltipLabel(flow.shell);
      }
    }
    Expect(false, "the row " + std::string(label) + " is shown");
    return std::string();
  };
  Expect(tooltip_over(kLong) == kLong, "a cut note name shows whole in a tooltip: " + tooltip_over(kLong));
  Expect(tooltip_over("ideas").empty(), "a name that fits has no tooltip");

  {
    const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(flow.shell);
    const SDL_FRect& first = rows.back();
    SDL_Event down = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, first.x + 4.0f, first.y + first.h * 0.5f);
    SDL_Event up = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, first.x + 4.0f, first.y + first.h * 0.5f);
    down.button.button = SDL_BUTTON_RIGHT;
    up.button.button = SDL_BUTTON_RIGHT;
    (void)DispatchEvents(flow.shell, {down, up});
    settle();
    Expect(Access::TreeContextMenuTarget(flow.shell) != workspace::TreeContextTargetKind::None,
           "a right click opens a row's menu");
    Expect(tooltip_over(kLong) != kLong, "no row tooltip while a context menu is open");
    (void)DispatchEvents(flow.shell, {KeyDownEvent(SDLK_ESCAPE)});
    settle();
  }
  Access::SetTransientDragTarget(flow.shell, workspace::DragTarget::SidebarScrollbar);
  Expect(tooltip_over(kLong).empty(), "no row tooltip while a drag is active");
  Access::SetTransientDragTarget(flow.shell, workspace::DragTarget::None);

  (void)flow.Click(workspace::NotesFilterRect(Access::CurrentLayout(flow.shell).sidebar));
  (void)DispatchEvents(flow.shell, {TextInputEvent("ship")});
  settle();
  Expect(!Access::PluginSidebarItems(flow.shell).empty() &&
             Access::PluginSidebarItems(flow.shell).back().detail == "steps to ship",
         "the filter lists the note with its matching line");
  Expect(tooltip_over(kLong).empty(),
         "a row with a match line wraps its name whole over its lines, so nothing is cut and no tooltip shows");
}

void TestTheListStartsUnderTheField() {
  NotesFilterFixture fixture;
  const SDL_FRect field = fixture.Field();
  const std::vector<SDL_FRect> rows = Access::PreparedSidebarListRowRects(fixture.flow.shell);
  Expect(!rows.empty() && rows.front().y >= field.y + field.h, "the first row sits under the field");
}


void TestEnterInTheFieldOpensTheFirstMatch() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("zzz");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_RETURN), "Enter with nothing listed");
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "Enter does nothing when no note is listed");
  (void)fixture.Key(SDLK_ESCAPE);
  Expect(fixture.Surface() == TextInputSurface::NotesFilter, "Escape clears the field and stays in it");
  (void)fixture.Type("a");
  Expect(fixture.Rows() == std::vector<std::string>{"project", "plan", "roadmap", "General", "ideas"},
         "the filter lists the project's notes first");
  fixture.flow.ExpectFresh(fixture.Key(SDLK_RETURN), "Enter in the field");
  Access::SettleFileWrites(fixture.flow.shell);
  const std::filesystem::path root = Access::CurrentProjectState(fixture.flow.shell).root;
  const std::filesystem::path plan =
      NotesService::FolderOf(notes::Scope{.kind = notes::ScopeKind::Project,
                                          .project_key = workspace::ProjectStateDirectoryName(root)}) /
      "plan.md";
  Expect(Access::ActiveEditor(fixture.flow.shell).path() == plan, "Enter opens the first note listed");
  Expect(Access::CurrentProjectState(fixture.flow.shell).surface.focus == workspace::FocusTarget::Editor,
         "and gives the editor the keyboard");
}

void TestEnterInAnEmptyFieldMovesIntoTheList() {
  NotesFilterFixture fixture;
  (void)fixture.flow.Click(fixture.Field());
  fixture.flow.ExpectFresh(fixture.Key(SDLK_RETURN), "Enter in an empty field");
  Expect(fixture.Surface() != TextInputSurface::NotesFilter, "Enter in an empty field moves into the list");
  Expect(Access::ActiveEditor(fixture.flow.shell).path().filename() == "main.c", "and opens nothing");
}

void TestClearingTheFilterReselectsTheOpenNoteAndEverySection() {
  NotesFilterFixture fixture;
  const std::filesystem::path root = Access::CurrentProjectState(fixture.flow.shell).root;
  const std::filesystem::path roadmap =
      NotesService::FolderOf(notes::Scope{.kind = notes::ScopeKind::Project,
                                          .project_key = workspace::ProjectStateDirectoryName(root)}) /
      "roadmap.md";
  const auto present = [&fixture] {
    (void)fixture.Settled({});
    fixture.flow.shell.Render(fixture.flow.canvas.renderer(), fixture.flow.width, fixture.flow.height);
    Access::OnFramePresented(fixture.flow.shell);
  };
  const auto selected = [&fixture] {
    const auto& items = Access::PluginSidebarItems(fixture.flow.shell);
    const std::size_t index = Access::PluginSidebarSelectedIndex(fixture.flow.shell);
    return index < items.size() ? items[index].label : std::string();
  };
  Expect(Access::OpenFileInNewTab(fixture.flow.shell, roadmap), "roadmap opens");
  present();
  Expect(selected() == "roadmap", "the open note's row is selected");
  Expect(Access::ExecuteCommandLine(fixture.flow.shell, "sidebar-show notes"), "the place keeps showing");
  (void)fixture.flow.Click(fixture.Field());
  (void)fixture.Type("ide");
  present();
  Expect(fixture.Rows() == std::vector<std::string>{"General", "ideas"},
         "a section with no match is not listed under a filter");
  (void)fixture.Key(SDLK_ESCAPE);
  present();
  Expect(fixture.Rows().size() == 5, "clearing the filter lists every section again");
  Expect(selected() == "roadmap", "and selects the open note's row again: " + selected());
}

void TestAContentMatchShowsItsLineUnderTheName() {
  NotesFilterFixture fixture;
  const std::filesystem::path general = NotesService::FolderOf(notes::Scope{});
  WriteFile(general / "todo.md",
            "a long line of a runbook that goes on and on before the content match has the word zebra and then "
            "keeps going for quite a while longer so that it would fill four lines of a narrow sidebar\n");
  Access::Notes(fixture.flow.shell).MarkListingStale();
  fixture.flow.ExpectFresh(fixture.flow.Click(fixture.Field()), "a click in the field");
  fixture.flow.ExpectFresh(fixture.Type("zebra"), "a filter that matches a note's content");
  Expect(fixture.Rows() == std::vector<std::string>{"General", "todo"}, "General lists todo");
  const auto& list = Access::PreparedSidebarList(fixture.flow.shell);
  const std::string_view text(list.text);
  float name_y = -1.0f;
  bool match_shown = false;
  std::size_t match_lines = 0;
  std::optional<SDL_FRect> last_match_line;
  for (const auto& line : list.lines) {
    const std::string_view shown = text.substr(line.at, line.length);
    if (!line.secondary && shown == "todo") {
      name_y = line.slot.y;
    }
    if (line.secondary && name_y >= 0.0f && line.slot.y > name_y) {
      ++match_lines;
      last_match_line = line.slot;
      match_shown = match_shown || shown.find("zebra") != std::string_view::npos;
    }
  }
  Expect(name_y >= 0.0f && match_shown,
         "the matched text is painted on a line under the note's name at the default sidebar width");
  Expect(match_lines <= 2, "a match takes at most two lines: " + std::to_string(match_lines));
  fixture.flow.ExpectFresh(fixture.Settled(fixture.flow.Click(*last_match_line)), "a click on the match line");
  Expect(Access::ActiveEditor(fixture.flow.shell).path() == general / "todo.md",
         "a click on the match line opens the note");
  const std::size_t rows = Access::PluginSidebarItems(fixture.flow.shell).size();
  Access::SetPluginSidebarSelectedIndex(fixture.flow.shell, rows - 1);
  fixture.flow.ExpectFresh(fixture.Key(SDLK_DOWN), "Down on the last row");
  Expect(Access::PluginSidebarSelectedIndex(fixture.flow.shell) == rows - 1,
         "the match line is part of the note's row, not a row of its own");
}
}

void RegisterNotesFilterFieldTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesFilterField/ClickingTheFieldFiltersAsYouType", TestClickingTheFieldFiltersAsYouType);
  AddTest(tests, "NotesFinder/BangInQuickOpenFindsNotesAndEnterOpensOne", TestBangInQuickOpenFindsNotesAndEnterOpensOne);
  AddTest(tests, "NotesFinder/TheNotePickerAndTheSidebarFilterNeverMoveEachOther",
          TestTheNotePickerAndTheSidebarFilterNeverMoveEachOther);
  AddTest(tests, "NotesFilterField/EscapeClearsTheFieldThenLeavesIt", TestEscapeClearsTheFieldThenLeavesIt);
  AddTest(tests, "NotesFilterField/DownLeavesTheFieldAndUpOnTheFirstRowReturns",
          TestDownLeavesTheFieldAndUpOnTheFirstRowReturns);
  AddTest(tests, "NotesFilterField/TheListStartsUnderTheField", TestTheListStartsUnderTheField);
  AddTest(tests, "NotesFilterField/TheUiQueryNamesTheFilterField", TestTheUiQueryNamesTheFilterField);
  AddTest(tests, "NotesFilterField/ACutNoteNameShowsWholeInATooltip", TestACutNoteNameShowsWholeInATooltip);
  AddTest(tests, "NotesFilterField/ClickingARowLeavesTheField", TestClickingARowLeavesTheField);
  AddTest(tests, "NotesFilterField/EnterInTheFieldOpensTheFirstMatch", TestEnterInTheFieldOpensTheFirstMatch);
  AddTest(tests, "NotesFilterField/EnterInAnEmptyFieldMovesIntoTheList", TestEnterInAnEmptyFieldMovesIntoTheList);
  AddTest(tests, "NotesFilterField/AContentMatchShowsItsLineUnderTheName", TestAContentMatchShowsItsLineUnderTheName);
  AddTest(tests, "NotesFilterField/ClearingTheFilterReselectsTheOpenNoteAndEverySection",
          TestClearingTheFilterReselectsTheOpenNoteAndEverySection);
  AddTest(tests, "NotesOtherProjects/ANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder",
          TestANoteFromAnotherProjectOpensHereAndWritesToItsOwnFolder);
}

}
