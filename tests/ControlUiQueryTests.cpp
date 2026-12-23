#include "util/Sha256.h"
#include "TestSupport.h"
#include "TestSupportSdl.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "WorkspaceShellEventHelpers.h"
#include "support/ProjectSearchWait.h"
#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "util/JsonValue.h"
#include "workspace/control/ControlInvariantsQuery.h"
#include "workspace/control/ControlProtocol.h"
#include "workspace/control/ControlSpec.h"
#include "util/StringUtil.h"
#include "workspace/control/ControlUiQuery.h"
#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::tests {
namespace {

using microide::workspace::ControlUiElements;
using microide::workspace::WorkspaceShell;
using TestAccess = microide::workspace::WorkspaceShell::TestAccess;

struct UiElement {
  std::string name;
  SDL_FRect rect{};
  std::optional<bool> active;
  std::optional<bool> selected;
};

std::vector<UiElement> Elements(const util::JsonValue& ui) {
  std::vector<UiElement> out;
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    UiElement element;
    element.name = entry["name"].AsString();
    const auto& rect = entry["rect"].AsArray();
    element.rect = SDL_FRect{static_cast<float>(rect[0].AsInt()), static_cast<float>(rect[1].AsInt()),
                             static_cast<float>(rect[2].AsInt()), static_cast<float>(rect[3].AsInt())};
    if (entry.HasKey("active")) {
      element.active = entry["active"].AsBool();
    }
    if (entry.HasKey("selected")) {
      element.selected = entry["selected"].AsBool();
    }
    out.push_back(std::move(element));
  }
  return out;
}

std::optional<UiElement> Find(const util::JsonValue& ui, std::string_view name) {
  for (UiElement& element : Elements(ui)) {
    if (element.name == name) {
      return element;
    }
  }
  return std::nullopt;
}

void ExpectElement(const util::JsonValue& ui, std::string_view name) {
  Expect(Find(ui, name).has_value(), "the ui query should name " + std::string(name));
}

struct UiFixture {
  static constexpr int kWidth = 1280;
  static constexpr int kHeight = 720;

  UiFixture() {
    EnsureDummySdlVideoInitialized();
    root = temp_dir.path() / "project";
    WriteFile(root / "alpha.cpp", "int alpha = 1;\n");
    WriteFile(root / "beta.cpp", "int beta = 2;\n");
    WriteFile(root / "src" / "gamma.cpp", "int gamma = 3;\n");
    Expect(TestAccess::OpenProjectTab(shell, root, false, false), "the ui fixture should open its project");
    Expect(WaitForFileIndexSize(shell, 3, std::chrono::seconds(10)), "the ui fixture's project should be indexed");
    TestAccess::SetWindowSize(shell, kWidth, kHeight);
    TestAccess::OpenSingleEditorTab(shell, root / "alpha.cpp");
    TestAccess::OpenFileInNewTab(shell, root / "beta.cpp");
    TestAccess::ShowTreeSidebar(shell);
    TestAccess::NoteLayoutInputsChanged(shell);
    shell.Render(canvas.renderer(), kWidth, kHeight);
    (void)shell.ConsumePendingRenderInvalidation();
  }

  void ClickCenter(const UiElement& element) {
    const float x = element.rect.x + element.rect.w / 2.0f;
    const float y = element.rect.y + element.rect.h / 2.0f;
    (void)DispatchEvents(shell, {MouseMotionEvent(x, y),
                                 MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                 MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)});
    shell.Render(canvas.renderer(), kWidth, kHeight);
    (void)shell.ConsumePendingRenderInvalidation();
  }

  TemporaryDirectory temp_dir;
  std::filesystem::path root;
  WorkspaceShell shell;
  SoftwareCanvas canvas{kWidth, kHeight};
};

void TestUiQueryClipsCompareContextButtonsToTheSurface() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  const std::filesystem::path source = root / "long.txt";
  std::string before;
  std::string after;
  for (int line = 0; line < 1200; ++line) {
    const std::string text = "line " + std::to_string(line) + "\n";
    before += text;
    after += line % 25 == 0 ? "changed " + text : text;
  }
  WriteFile(source, before);
  InitializeGitRepo(root);
  CommitAll(root, "Add long file", "long file");
  WriteFile(source, after);

  WorkspaceShell shell;
  Expect(TestAccess::OpenProjectTab(shell, root, false, false), "the project opens");
  TestAccess::SetWindowSize(shell, UiFixture::kWidth, UiFixture::kHeight);
  Expect(TestAccess::OpenWorkingTreeComparison(shell, source, "HEAD", "HEAD"), "the comparison opens");
  SoftwareCanvas canvas(UiFixture::kWidth, UiFixture::kHeight);
  int checked = 0;
  for (int scroll = 0; scroll < 40; ++scroll) {
    TestAccess::ActiveCompare(shell).scroll_row = scroll;
    shell.Render(canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
    (void)shell.ConsumePendingRenderInvalidation();
    const util::JsonValue ui = TestAccess::ControlUi(shell);
    const auto& surface_array = ui["surfaces"]["editorSurface"].AsArray();
    const float top = static_cast<float>(surface_array[1].AsInt());
    const float bottom = top + static_cast<float>(surface_array[3].AsInt());
    for (const UiElement& element : Elements(ui)) {
      if (!element.name.starts_with("button:compare/context-")) {
        continue;
      }
      ++checked;
      Expect(element.rect.y >= top - 1.0f && element.rect.y + element.rect.h <= bottom + 1.0f,
             element.name + " at scroll " + std::to_string(scroll) + " stays on the editor surface");
    }
  }
  Expect(checked > 0, "the fixture shows collapsed-context buttons");
}

void TestUiQueryHoldsAnElementsLabelToABoundedSize() {
  std::string huge;
  for (int i = 0; i < 300000; ++i) {
    huge += "\xC3\xA9";
  }
  workspace::ControlUiElements elements;
  workspace::AddControlUiElement(elements, workspace::control_ui_kind::kRow, "search/long-line.txt:1",
                                 SDL_FRect{0.0f, 0.0f, 100.0f, 20.0f}, huge);
  const std::string& label = elements.front().label;
  Expect(label.size() <= workspace::kMaxControlUiTextBytes,
         "soak 558195272304: a 600 KB label (a long line shown in a row) is held to the cap, not " +
             std::to_string(label.size()) + " bytes -- a few such rows took the ui reply over the channel's "
             "8 MB cap, and every later ui query failed");
  Expect(label.size() > workspace::kMaxControlUiTextBytes / 2 && label.ends_with("\xE2\x80\xA6"),
         "it keeps the label's start and says it was cut");
  Expect((util::Utf8CodepointCount(label) - 1) * 2 + 3 == label.size(),
         "it is cut on a character boundary");
}

void TestUiQueryIsRegistered() {
  bool found = false;
  for (const std::string_view verb : workspace::ControlQueryVerbs()) {
    found = found || verb == "ui";
  }
  Expect(found, "`ui` should be a control query verb");
}

void TestUiQueryReportsWhetherTheWindowHasTheFocus() {
  UiFixture fixture;
  Expect(TestAccess::ControlUi(fixture.shell)["window"]["focused"].AsBool(), "a fresh window has the focus");
  SDL_Event event{};
  event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  (void)fixture.shell.HandleEvent(event);
  Expect(!TestAccess::ControlUi(fixture.shell)["window"]["focused"].AsBool(), "after losing it, not");
  event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  (void)fixture.shell.HandleEvent(event);
  Expect(TestAccess::ControlUi(fixture.shell)["window"]["focused"].AsBool(), "and it comes back");
}

void TestUiQueryNamesTheWorkspaceChrome() {
  UiFixture fixture;
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  Expect(ui["window"]["width"].AsInt() == UiFixture::kWidth, "the ui query should report the window");
  Expect(ui["focus"].AsString() == "sidebar",
         "the ui query should report the focus target (the tree, just shown): " +
             ui["focus"].AsString());
  Expect(ui["sidebar"]["visible"].AsBool() && ui["sidebar"]["view"].AsString() == "tree",
         "the ui query should report the sidebar view");
  Expect(!ui["menu"]["open"].AsBool(), "no menu should be open");
  Expect(ui["modal"].IsNull(), "no modal should be up");
  Expect(ui["surfaces"]["editorSurface"].IsArray(), "the ui query should report surface rects");
  for (const std::string_view name :
       {"menu:File", "menu:Edit", "menu:Help", "tab:0/alpha.cpp", "tab:0/beta.cpp",
        "sidebar-view:tree", "sidebar-view:search", "row:tree/alpha.cpp", "row:tree/src",
        "button:toolbar/tree-collapse-all", "status:line-column", "divider:sidebar"}) {
    ExpectElement(ui, name);
  }
  const auto beta = Find(ui, "tab:0/beta.cpp");
  Expect(beta.has_value() && beta->active == true, "the active tab should be marked active");
}

void TestUiQueryCursorFollowsWhatAClickDoes() {
  UiFixture fixture;
  const auto cursor_of = [](const util::JsonValue& ui, std::string_view name) -> std::string {
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      if (entry["name"].AsString() == name) {
        return entry.HasKey("cursor") ? entry["cursor"].AsString() : "<none>";
      }
    }
    return "<absent>";
  };
  const auto file = Find(TestAccess::ControlUi(fixture.shell), "menu:File");
  Expect(file.has_value(), "the File menu should be on the bar");
  Expect(cursor_of(TestAccess::ControlUi(fixture.shell), "menu:File") == "pointer", "a menu shows the hand");
  fixture.ClickCenter(*file);
  const util::JsonValue open = TestAccess::ControlUi(fixture.shell);
  std::size_t enabled = 0;
  std::size_t dimmed = 0;
  for (const util::JsonValue& entry : open["elements"].AsArray()) {
    if (entry["kind"].AsString() != "menu-item") {
      continue;
    }
    const bool on = entry["enabled"].AsBool();
    (on ? enabled : dimmed) += 1;
    Expect(entry["cursor"].AsString() == (on ? "pointer" : "default"),
           entry["name"].AsString() + (on ? " takes a click: the hand" : " is dimmed: the arrow") +
               ", not " + entry["cursor"].AsString());
  }
  Expect(enabled > 0 && dimmed > 0, "the File menu, nothing unsaved and nothing closed, has rows of both kinds: " +
                                          std::to_string(enabled) + " enabled, " + std::to_string(dimmed) + " dimmed");
  Expect(SendKeyDown(fixture.shell, SDLK_ESCAPE, SDL_KMOD_NONE), "Escape closes the menu");

  TestAccess::EnsureTerminalTab(fixture.shell);
  TestAccess::SetFocusPanel(fixture.shell);
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "terminal-find x"), "the terminal's find bar opens");
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  const util::JsonValue find = TestAccess::ControlUi(fixture.shell);
  for (const std::string_view name :
       {"button:terminal-find/match-case", "button:terminal-find/whole-word",
        "button:terminal-find/previous", "button:terminal-find/next", "button:terminal-find/close"}) {
    Expect(cursor_of(find, name) == "pointer",
           std::string(name) + " is a button over the transcript: " + cursor_of(find, name));
  }
  Expect(cursor_of(find, "field:terminal-find/query") == "text", "the find query is a text field");
}

void TestUiQueryReportsTheWindowScale() {
  UiFixture fixture;
  auto state = fixture.shell.CurrentWindowPresentationState().value_or(WorkspaceShell::WindowPresentationState{});
  state.window_per_unit = SDL_FPoint{1.5f, 1.25f};
  fixture.shell.SetWindowPresentationState(state);
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  const auto& scale = ui["window"]["scale"].AsArray();
  Expect(scale.size() == 2 && scale[0].AsDouble() == 1.5 && scale[1].AsDouble() == 1.25,
         "the ui query should report window coordinates per layout unit");
}

void TestUiQueryHitsWhatItNames() {
  UiFixture fixture;
  const auto edit = Find(TestAccess::ControlUi(fixture.shell), "menu:Edit");
  Expect(edit.has_value(), "the Edit menu should be on the bar");
  fixture.ClickCenter(*edit);
  Expect(TestAccess::ActiveMenuId(fixture.shell) == WorkspaceShell::MenuId::Edit &&
             TestAccess::MenuBarOpen(fixture.shell),
         "a click at the center of menu:Edit should open the Edit menu");
  const util::JsonValue open = TestAccess::ControlUi(fixture.shell);
  Expect(open["menu"]["open"].AsBool() && open["menu"]["menu"].AsString() == "Edit",
         "the ui query should report the open menu");
  ExpectElement(open, "menu-item:Edit/Undo");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_ESCAPE)});

  const auto alpha_tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
  Expect(alpha_tab.has_value() && alpha_tab->active == false, "alpha.cpp should be an inactive tab");
  fixture.ClickCenter(*alpha_tab);
  const auto after_tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
  Expect(after_tab.has_value() && after_tab->active == true,
         "a click at the center of a tab should activate that tab");

  const auto row = Find(TestAccess::ControlUi(fixture.shell), "row:tree/beta.cpp");
  Expect(row.has_value() && row->selected == false, "beta.cpp should be an unselected tree row");
  fixture.ClickCenter(*row);
  const auto after_row = Find(TestAccess::ControlUi(fixture.shell), "row:tree/beta.cpp");
  Expect(after_row.has_value() && after_row->selected == true,
         "a click at the center of a tree row should select that row");
}

void TestUiQueryReportsTheModal() {
  UiFixture fixture;
  TestAccess::OpenSettingsTab(fixture.shell);
  const util::JsonValue with_settings = TestAccess::ControlUi(fixture.shell);
  Expect(with_settings["modal"].AsString().empty(), "the Settings tab is not a modal");
  bool filter_listed = false;
  for (const util::JsonValue& element : with_settings["elements"].AsArray()) {
    filter_listed = filter_listed || element["name"].AsString() == "field:settings/filter";
  }
  Expect(filter_listed, "the ui query lists the Settings tab's filter");
  TestAccess::OpenAboutPrompt(fixture.shell);
  Expect(TestAccess::ControlUi(fixture.shell)["modal"].AsString() == "prompt",
         "the ui query should report About as the prompt modal");
}

void TestAMaximizedPanelHidesTheToolTabsBehindIt() {
  for (const bool settings : {true, false}) {
    UiFixture fixture;
    Expect(TestAccess::ExecuteAction(fixture.shell, WorkspaceShell::ActionId::TerminalToggle, {}),
           "the terminal panel opens");
    if (settings) {
      TestAccess::OpenSettingsTab(fixture.shell);
    } else {
      TestAccess::OpenShortcutsTab(fixture.shell);
    }
    const std::string prefix = settings ? "settings/" : "shortcuts/";
    const auto lists_the_tool = [&] {
      fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
      for (const UiElement& element : Elements(TestAccess::ControlUi(fixture.shell))) {
        if (element.name.find(prefix) != std::string::npos) {
          return true;
        }
      }
      return false;
    };
    Expect(lists_the_tool(), "the ui query lists the " + prefix + " tab while the panel is not maximized");
    Expect(TestAccess::ExecuteAction(fixture.shell, WorkspaceShell::ActionId::PanelToggleMaximized, {}),
           "Maximize Panel is accepted");
    Expect(TestAccess::PanelMaximized(fixture.shell), "the panel is maximized");
    Expect(!lists_the_tool(), "a maximized panel leaves no " + prefix + " element under it");
  }
}

void TestUiQueryNamesTheShortcutsTab() {
  UiFixture fixture;
  TestAccess::OpenShortcutsTab(fixture.shell);
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  const auto filter = Find(TestAccess::ControlUi(fixture.shell), "field:shortcuts/filter");
  Expect(filter.has_value(), "the ui query lists the Keyboard Shortcuts filter");
  (void)DispatchEvents(fixture.shell, {TextInputEvent("rename")});
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  const auto label_of = [&](std::string_view name) -> std::optional<std::string> {
    for (const util::JsonValue& element : ui["elements"].AsArray()) {
      if (element["name"].AsString() == name) {
        return element["label"].AsString();
      }
    }
    return std::nullopt;
  };
  Expect(label_of("field:shortcuts/filter") == "rename", "the filter element carries the query typed");
  Expect(label_of("row:shortcut/Rename…/F2") == "Files view focused",
         "filtering rename lists F2 in the Files view as a row");
  Expect(ui["modal"].AsString().empty(), "the Keyboard Shortcuts tab is not a modal");
}

void TestUiQueryIsReadOnly() {
  UiFixture fixture;
  const std::string first = util::SerializeJson(TestAccess::ControlUi(fixture.shell));
  const std::string second = util::SerializeJson(TestAccess::ControlUi(fixture.shell));
  Expect(first == second, "repeated ui queries with no input between should be identical");
  Expect(!fixture.shell.ConsumePendingRenderInvalidation().HasAnyRedraw(),
         "answering the ui query should not request a redraw");
}

void TestTypingInTheTreeNavigates() {
  UiFixture fixture;
  TestAccess::SetFocusSidebar(fixture.shell);
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_B)});
  const auto beta = Find(TestAccess::ControlUi(fixture.shell), "row:tree/beta.cpp");
  Expect(beta.has_value() && beta->selected == true, "typing b should select beta.cpp");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_D)});
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  Expect(!ui["overlay"]["visible"].AsBool(), "d in the tree should not open the compare picker");
  Expect(Find(ui, "row:tree/beta.cpp")->selected == true, "and with no row starting with d, the selection stays");
}

void TestUiNamesAreMadeUnique() {
  ControlUiElements elements;
  workspace::AddControlUiElement(elements, "tab", "0/main.cpp", SDL_FRect{0, 0, 10, 10});
  workspace::AddControlUiElement(elements, "tab", "0/util.cpp", SDL_FRect{10, 0, 10, 10});
  workspace::AddControlUiElement(elements, "tab", "0/main.cpp", SDL_FRect{20, 0, 10, 10});
  workspace::AddControlUiElement(elements, "tab", "0/main.cpp", SDL_FRect{30, 0, 10, 10});
  workspace::MakeControlUiNamesUnique(elements);
  Expect(elements[0].name == "tab:0/main.cpp" && elements[1].name == "tab:0/util.cpp" &&
             elements[2].name == "tab:0/main.cpp#2" && elements[3].name == "tab:0/main.cpp#3",
         "later elements sharing a name should get #2, #3 suffixes in visual order");
}

void TestBufferQueryReportsTextCaretsAndFolds() {
  UiFixture fixture;
  WriteFile(fixture.root / "fold.cpp", "int f() {\n  return 1;\n}\nint g;\n");
  TestAccess::OpenFileInNewTab(fixture.shell, fixture.root / "fold.cpp");
  TestAccess::SetFocusEditor(fixture.shell);
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_END, SDL_KMOD_SHIFT)});
  util::JsonValue buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(buffer["available"].AsBool() && buffer["kind"].AsString() == "editor",
         "the buffer query should describe the active editor");
  Expect(buffer["text"].AsString() == "int f() {\n  return 1;\n}\nint g;\n",
         "the buffer query should report the text: " + buffer["text"].AsString());
  Expect(buffer["selectedText"].AsString() == "int f() {",
         "Shift+End should select the first line: " + buffer["selectedText"].AsString());
  const util::JsonValue& primary = buffer["cursors"][std::size_t{0}];
  Expect(primary["line"].AsInt() == 1 && primary["column"].AsInt() == 10 &&
             primary["anchorColumn"].AsInt() == 1 && !primary["empty"].AsBool(),
         "the primary caret should carry its anchor");
  (void)DispatchEvents(fixture.shell,
                       {KeyDownEvent(SDLK_DOWN, static_cast<SDL_Keymod>(SDL_KMOD_CTRL | SDL_KMOD_ALT))});
  buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(buffer["cursors"].AsArray().size() == 2,
         "Ctrl+Alt+Down should add a second caret the query reports");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "fold-all"), "fold-all should run");
  buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(!buffer["folded"].AsArray().empty() &&
             buffer["folded"][std::size_t{0}][std::size_t{0}].AsInt() == 1,
         "fold-all should leave the query reporting the fold at line 1");
}

void TestBufferQuerySaysASaveIsPendingUntilItLands() {
  UiFixture fixture;
  WriteFile(fixture.root / "pending.txt", "one");
  TestAccess::OpenFileInNewTab(fixture.shell, fixture.root / "pending.txt");
  TestAccess::SetFocusEditor(fixture.shell);
  Expect(TestAccess::HandleTextInput(fixture.shell, "x"), "the edit should be accepted");
  util::JsonValue edited = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(!edited["savePending"].AsBool(), "an edited buffer nobody saved has no save pending");
  Expect(edited["undoDepth"].AsInt() == 1 && edited["redoDepth"].AsInt() == 0,
         "one edit is one entry to undo and none to redo");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "undo"), "undo should run");
  edited = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(edited["undoDepth"].AsInt() == 0 && edited["redoDepth"].AsInt() == 1,
         "the undone edit moved to the redo side");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "redo"), "redo should run");

  Expect(TestAccess::BeginSaveTab(fixture.shell, TestAccess::ActiveTabIndex(fixture.shell)), "the save should begin");
  util::JsonValue buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(buffer["savePending"].AsBool(), "a save that has not landed is pending");
  Expect(buffer["text"].AsString() == "xone", "the pending save's newline fix is not in the text yet");

  TestAccess::SettleFileWrites(fixture.shell);
  buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(!buffer["savePending"].AsBool(), "a landed save is not pending");
  Expect(buffer["text"].AsString() == "xone\n", "the landed save brought its newline fix: " + buffer["text"].AsString());
}

void TestUiQueryNamesWhereTypedTextGoes() {
  UiFixture fixture;
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "open alpha.cpp").ok, "a file opens");
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "focus editor").ok, "the editor takes the keys");
  util::JsonValue ui = TestAccess::ControlQuery(fixture.shell, "ui");
  Expect(ui["textInput"].AsString() == "editor", "typed text goes to the editor: " + ui["textInput"].AsString());
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "command-palette list").ok, "the palette opens");
  ui = TestAccess::ControlQuery(fixture.shell, "ui");
  Expect(ui["textInput"].AsString() == "command-palette" && ui["focus"].AsString() == "overlay",
         "and then to the palette: " + ui["textInput"].AsString());
}

void TestOpeningAFileUnderTheCommandPaletteDismissesIt() {
  UiFixture fixture;
  WriteFile(fixture.root / "other.cpp", "int other;\n");
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "command-palette list").ok, "the palette opens");
  util::JsonValue ui = TestAccess::ControlQuery(fixture.shell, "ui");
  Expect(ui["overlay"]["visible"].AsBool() && ui["focus"].AsString() == "overlay",
         "the palette is shown and has the focus: " + ui["focus"].AsString());
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "type x").ok, "typing into the palette");
  ui = TestAccess::ControlQuery(fixture.shell, "ui");
  Expect(ui["overlay"]["visible"].AsBool() && ui["focus"].AsString() == "overlay", "typing keeps it up");
  Expect(TestAccess::ExecuteControlCommand(fixture.shell, "open other.cpp").ok, "a file opens under it");
  ui = TestAccess::ControlQuery(fixture.shell, "ui");
  Expect(!ui["overlay"]["visible"].AsBool() || ui["focus"].AsString() == "overlay",
         "a shown overlay keeps the focus; focus=" + ui["focus"].AsString() +
             " overlay visible=" + (ui["overlay"]["visible"].AsBool() ? "yes" : "no"));
  Expect(ui["focus"].AsString() == "editor" && !ui["overlay"]["visible"].AsBool(),
         "the opened file has the focus and the palette is gone");
}

void TestStatusQueryCountsOutstandingLspRequests() {
  UiFixture fixture;
  util::JsonValue status = TestAccess::ControlQuery(fixture.shell, "status");
  Expect(status["lspRequestsInFlight"].IsInt() && status["lspRequestsInFlight"].AsInt() == 0,
         "status should report no outstanding language-server request");
  const workspace::LspRequestTicket first = TestAccess::BeginTrackedLspRequest(fixture.shell);
  const workspace::LspRequestTicket second = TestAccess::BeginTrackedLspRequest(fixture.shell);
  status = TestAccess::ControlQuery(fixture.shell, "status");
  Expect(status["lspRequestsInFlight"].IsInt() && status["lspRequestsInFlight"].AsInt() == 2,
         "status should count the outstanding language-server requests");
  Expect(status["dapRequestsInFlight"].IsInt() && status["dapRequestsInFlight"].AsInt() == 0,
         "status should report no outstanding debug-adapter request without a debug session");
  Expect(status["dapPendingByAdapter"].IsObject() && status["dapPendingByAdapter"].AsObject().empty(),
         "status should hold no adapter's requests without a debug session");
  Expect(status["dapOldestPendingMs"].IsObject() && status["dapOldestPendingMs"].AsObject().empty(),
         "nor the age of one");
}

void TestStatusQueryCountsWhatEachServerStillHolds() {
  UiFixture fixture;
  auto stub = std::make_unique<workspace::LspClient>();
  stub->EnableTestStubMode();
  stub->SetTestWorkspaceSymbolHandler(
      [](std::string, workspace::LspClient::WorkspaceSymbolCallback answer) { answer({}); });
  workspace::LspClient& server = *stub;
  TestAccess::LspManagerForTesting(fixture.shell).InstallTestClientForTesting("qachaos", std::move(stub));
  server.RequestWorkspaceSymbolAsync(
      "x", [](workspace::LspResult<std::vector<workspace::LspClient::WorkspaceSymbol>>) {});
  util::JsonValue status = TestAccess::ControlQuery(fixture.shell, "status");
  Expect(status["lspPendingByServer"]["qachaos"].IsInt() && status["lspPendingByServer"]["qachaos"].AsInt() == 1,
         "status should count the request the server still holds under the server's key");
  TestAccess::ConsumeLspCallbacks(fixture.shell);
  status = TestAccess::ControlQuery(fixture.shell, "status");
  Expect(status["lspPendingByServer"]["qachaos"].AsInt() == 0, "an answered request is held no more");
}

void TestDocumentsQueryHashesWhatASaveWritesForABufferMadeOpaque() {
  UiFixture fixture;
  const std::filesystem::path path = fixture.root / "crlf.txt";
  WriteFile(path, "one\r\ntwo\r\n");
  TestAccess::OpenFileInNewTab(fixture.shell, path);
  TestAccess::FlushPendingFileReads(fixture.shell);
  Expect(TestAccess::ActiveEditor(fixture.shell).path() == path, "the file is the active editor");
  TestAccess::ActiveEditor(fixture.shell).InsertText("\x80");
  Expect(TestAccess::ActiveEditor(fixture.shell).EncodingLabel() == "Bytes", "the edit makes the buffer opaque");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "save"), "save should run");
  const std::string disk = util::ReadTextFile(path).value_or("");
  Expect(disk.find("\r\n") != std::string::npos, "the save kept the file's CRLF endings");
  std::size_t seen = 0;
  const util::JsonValue documents = TestAccess::ControlQuery(fixture.shell, "documents");
  for (const util::JsonValue& doc : documents.AsArray()) {
    if (doc["path"].AsString().ends_with("crlf.txt")) {
      ++seen;
      Expect(!doc["dirty"].AsBool(), "the saved buffer is clean");
      Expect(doc["sha256"].AsString() == util::Sha256Hex(disk),
             "and its digest is the file's: " + std::to_string(doc["bytes"].AsInt()) + " bytes against " +
                 std::to_string(disk.size()));
    }
  }
  Expect(seen == 1, "the query lists the document once");
}

void TestDocumentsQueryHashesWhatASaveWrites() {
  UiFixture fixture;
  const std::string crlf = "\xEF\xBB\xBFone\r\ntwo\r\n";
  WriteFile(fixture.root / "crlf.txt", crlf);
  TestAccess::OpenFileInNewTab(fixture.shell, fixture.root / "crlf.txt");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "split-right"), "split-right should run");
  util::JsonValue documents = TestAccess::ControlQuery(fixture.shell, "documents");
  std::size_t seen = 0;
  for (const util::JsonValue& doc : documents.AsArray()) {
    if (doc["path"].AsString().ends_with("crlf.txt")) {
      ++seen;
      Expect(!doc["dirty"].AsBool(), "a freshly opened file is clean");
      Expect(doc["sha256"].AsString() == util::Sha256Hex(crlf),
             "a clean document's digest is its file's: the BOM and the CRLF endings included");
      Expect(doc["bytes"].AsInt() == static_cast<std::int64_t>(crlf.size()), "the byte count is the file's");
    }
  }
  Expect(seen == 1, "a document shown in two panes is listed once (" + std::to_string(seen) + ")");
  {
    const std::string path = (fixture.root / "crlf.txt").generic_string();
    util::JsonObject args;
    args["content"] = util::JsonValue(path);
    const util::JsonValue with_content =
        TestAccess::ControlQueryWithArgs(fixture.shell, "documents", util::JsonValue(std::move(args)));
    std::string expected_hex;
    for (const unsigned char byte : crlf) {
      static constexpr char kHex[] = "0123456789abcdef";
      expected_hex.push_back(kHex[byte >> 4]);
      expected_hex.push_back(kHex[byte & 0x0f]);
    }
    bool found = false;
    for (const util::JsonValue& doc : with_content.AsArray()) {
      if (doc["path"].AsString() == path) {
        found = doc.HasKey("contentHex") && doc["contentHex"].AsString() == expected_hex;
      } else {
        Expect(!doc.HasKey("contentHex"), "only the asked-for document carries its bytes");
      }
    }
    Expect(found, "the asked-for document carries its save bytes as hex, BOM and CRLF included");
    for (const util::JsonValue& doc : documents.AsArray()) {
      Expect(!doc.HasKey("contentHex"), "a plain documents query carries no bytes");
    }
  }
  TestAccess::SetFocusEditor(fixture.shell);
  (void)DispatchEvents(fixture.shell, {TextInputEvent("x")});
  documents = TestAccess::ControlQuery(fixture.shell, "documents");
  for (const util::JsonValue& doc : documents.AsArray()) {
    if (doc["path"].AsString().ends_with("crlf.txt")) {
      Expect(doc["dirty"].AsBool(), "typing makes it dirty");
      Expect(doc["sha256"].AsString() == util::Sha256Hex("\xEF\xBB\xBFxone\r\ntwo\r\n"),
             "the digest follows the edit: " + doc["sha256"].AsString());
    }
  }
}

void TestMemoryQueryAccountsEachOpenViewOnce() {
  UiFixture fixture;
  WriteFile(fixture.root / "big.txt", std::string(64 * 1024, 'x') + "\n");
  TestAccess::OpenFileInNewTab(fixture.shell, fixture.root / "big.txt");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "type \"y\""), "an edit, for an undo entry");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "split-right"), "a second view of the same buffer");
  const util::JsonValue memory = TestAccess::ControlQuery(fixture.shell, "memory");
  std::int64_t views = 0;
  std::int64_t text = 0;
  std::int64_t undo = 0;
  std::int64_t document = -1;
  for (const util::JsonValue& view : memory["views"].AsArray()) {
    if (!view["path"].AsString().ends_with("big.txt")) {
      continue;
    }
    ++views;
    text += view["textBytes"].AsInt();
    undo += view["undoHistory"].AsInt();
    Expect(document < 0 || document == view["document"].AsInt(), "two views of one buffer share its document number");
    document = view["document"].AsInt();
  }
  Expect(views == 2, "both views of the buffer are listed: " + std::to_string(views));
  Expect(text >= 64 * 1024 && text < 2 * 64 * 1024,
         "the buffer's text is counted once, not once per view: " + std::to_string(text));
  Expect(undo > 0, "the edit's undo history is accounted: " + std::to_string(undo));
  Expect(memory["totals"]["textBytes"].AsInt() >= text && memory["totals"]["undoHistory"].AsInt() >= undo,
         "the totals carry what the rows do");
}

void TestMemoryQueryAccountsADiffsTables() {
  UiFixture fixture;
  std::string left;
  std::string right;
  for (int line = 0; line < 2000; ++line) {
    left += "line " + std::to_string(line) + " of the left side\n";
    right += "line " + std::to_string(line) + (line % 50 == 0 ? " changed on the right\n" : " of the left side\n");
  }
  WriteFile(fixture.root / "left.txt", left);
  WriteFile(fixture.root / "right.txt", right);
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "compare-files left.txt right.txt"), "the diff opens");
  const util::JsonValue memory = TestAccess::ControlQuery(fixture.shell, "memory");
  std::int64_t diff = 0;
  for (const util::JsonValue& view : memory["views"].AsArray()) {
    if (view["kind"].AsString() == "compare-right") {
      diff = view["diff"].AsInt();
    } else {
      Expect(view["diff"].AsInt() == 0, "only a diff tab has a diff's tables");
    }
  }
  Expect(diff > static_cast<std::int64_t>(left.size()),
         "a diff accounts its left text and its row tables: " + std::to_string(diff));
  Expect(memory["totals"]["diff"].AsInt() == diff, "and the totals carry it");
}

void TestASpecStatesTheWholeBreakpointOverASavedOne() {
  UiFixture fixture;
  WriteFile(fixture.root / "main.cpp", "one\ntwo\n");
  TestAccess::SetSettingValue(fixture.shell, "debug.enabled", "true");
  for (const std::string_view command :
       {"breakpoint-function-add process", "breakpoint-function-condition process old", "breakpoint-function-toggle process",
        "breakpoint-set main.cpp 2 old", "breakpoint-disable main.cpp 2"}) {
    Expect(TestAccess::ExecuteControlCommand(fixture.shell, std::string(command)).ok, "the saved breakpoints are set up");
  }
  const workspace::ControlSpec spec = workspace::ParseControlSpec(
      R"({"breakpoints": [{"file": "main.cpp", "line": 2}], "functionBreakpoints": [{"name": "process", "enabled": false}]})");
  for (const std::string& command : workspace::ControlSpecToCommands(spec, fixture.root)) {
    Expect(TestAccess::ExecuteControlCommand(fixture.shell, command).ok, "each command of the spec runs: " + command);
  }

  const util::JsonValue function = TestAccess::ControlQuery(fixture.shell, "function-breakpoints").AsArray().at(0);
  Expect(!function["enabled"].AsBool(true), "a breakpoint the spec disables ends disabled, saved as disabled or not");
  Expect(!function.HasKey("condition"), "and without a condition the spec does not name");
  const util::JsonValue line = TestAccess::ControlQuery(fixture.shell, "breakpoints").AsArray().at(0)["breakpoints"].AsArray().at(0);
  Expect(line["enabled"].AsBool(false) && !line.HasKey("condition"), "a line breakpoint is what the spec says too");
}

void TestDocumentsQueryHashesADocumentOncePerContent() {
  UiFixture fixture;
  WriteFile(fixture.root / "big.txt", std::string(64 * 1024, 'x') + "\n");
  TestAccess::OpenFileInNewTab(fixture.shell, fixture.root / "big.txt");
  const auto digest_of = [&](std::string_view suffix) {
    const util::JsonValue documents = TestAccess::ControlQuery(fixture.shell, "documents");
    for (const util::JsonValue& doc : documents.AsArray()) {
      if (doc["path"].AsString().ends_with(suffix)) {
        return doc["sha256"].AsString() + ":" + std::to_string(doc["bytes"].AsInt());
      }
    }
    return std::string("missing");
  };
  const std::string first = digest_of("big.txt");
  const std::size_t hashed = TestAccess::ControlDocumentDigestsComputed(fixture.shell);
  Expect(hashed > 0 && first != "missing",
         "the first answer hashes the document: " + std::to_string(hashed) + " computed, digest " + first);
  Expect(digest_of("big.txt") == first && digest_of("big.txt") == first, "the same content has the same digest");
  Expect(TestAccess::ControlDocumentDigestsComputed(fixture.shell) == hashed,
         "and is not serialised and hashed again for each answer: the data oracle asks every few steps, and a "
         "50 MB buffer cost seconds of the shell thread each time (" +
             std::to_string(TestAccess::ControlDocumentDigestsComputed(fixture.shell) - hashed) + " more)");

  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "type \"y\""), "an edit");
  const std::string edited = digest_of("big.txt");
  Expect(edited != first && edited.ends_with(":" + std::to_string(64 * 1024 + 2)), "an edit changes the digest");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "undo"), "the edit undone");
  Expect(digest_of("big.txt") == first, "and the digest of the content it returns to is the first one");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "line-ending crlf"), "the line ending changed");
  Expect(digest_of("big.txt") != first, "what a save would write changed with the line ending");
}

void TestDocumentsQueryListsAFileOpenOnlyInADiff() {
  UiFixture fixture;
  const std::filesystem::path path = fixture.root / "crlf.txt";
  const std::string crlf = "\xEF\xBB\xBFone\r\ntwo\r\n";
  WriteFile(path, "\xEF\xBB\xBFone\r\n");
  InitializeGitRepo(fixture.root);
  CommitAll(fixture.root, "Add the fixture", "fixture");
  WriteFile(path, crlf);
  Expect(TestAccess::OpenWorkingTreeComparison(fixture.shell, path, "HEAD", "HEAD"), "the working-tree diff opens");
  const auto rows = [&] {
    std::vector<util::JsonValue> found;
    const util::JsonValue documents = TestAccess::ControlQuery(fixture.shell, "documents");
    for (const util::JsonValue& doc : documents.AsArray()) {
      if (doc["path"].AsString().ends_with("crlf.txt")) {
        found.push_back(doc);
      }
    }
    return found;
  };
  std::vector<util::JsonValue> listed = rows();
  Expect(listed.size() == 1, "the diff's file is a document (" + std::to_string(listed.size()) + " rows)");
  if (listed.size() != 1) {
    return;
  }
  Expect(listed[0]["surface"].AsString() == "compare", "listed as a diff's side");
  Expect(!listed[0]["dirty"].AsBool() && listed[0]["sha256"].AsString() == util::Sha256Hex(crlf),
         "clean, and its digest is the file's: the BOM and the CRLF endings included");
  TestAccess::ActiveCompare(fixture.shell).right_viewport.MoveCursorTo(0, 0);
  Expect(TestAccess::HandleTextInput(fixture.shell, "x"), "a letter typed into the editable side");
  listed = rows();
  Expect(listed.size() == 1 && listed[0]["dirty"].AsBool() &&
             listed[0]["sha256"].AsString() == util::Sha256Hex("\xEF\xBB\xBFxone\r\ntwo\r\n"),
         "typing makes it dirty, and the digest follows the edit");
  TestAccess::OpenFileInNewTab(fixture.shell, path);
  listed = rows();
  Expect(listed.size() == 1, "still one row with an editor tab on the file (" + std::to_string(listed.size()) + ")");
  Expect(listed.size() == 1 && listed[0]["surface"].AsString() == "editor" && listed[0]["dirty"].AsBool(),
         "the editor tab's, holding the same unsaved text");
}

void TestDocumentsQueryListsATypedMergeResult() {
  UiFixture fixture;
  const std::filesystem::path base = fixture.root / "base.txt";
  const std::filesystem::path incoming = fixture.root / "incoming.txt";
  const std::filesystem::path current = fixture.root / "current.txt";
  const std::filesystem::path output = fixture.root / "result.txt";
  WriteFile(base, "zero\none\ntwo\n");
  WriteFile(incoming, "zero\none incoming\ntwo\n");
  WriteFile(current, "zero\none current\ntwo\n");
  WriteFile(output, "zero\none\ntwo\n");
  Expect(TestAccess::OpenMergeEditor(fixture.shell, base, incoming, current, output), "the merge opens");
  const auto rows = [&] {
    std::vector<util::JsonValue> found;
    const util::JsonValue documents = TestAccess::ControlQuery(fixture.shell, "documents");
    for (const util::JsonValue& doc : documents.AsArray()) {
      if (doc["path"].AsString().ends_with("result.txt")) {
        found.push_back(doc);
      }
    }
    return found;
  };
  TestAccess::ActiveMerge(fixture.shell).result_viewport.SetDirty(false);
  Expect(rows().empty(), "a clean merge result is not listed");
  TestAccess::ActiveMerge(fixture.shell).result_viewport.MoveCursorTo(0, 0);
  Expect(TestAccess::HandleTextInput(fixture.shell, "typed "), "typing into the result");
  const auto listed = rows();
  Expect(listed.size() == 1 && listed[0]["surface"].AsString() == "merge" && listed[0]["dirty"].AsBool() &&
             listed[0]["sha256"].AsString() ==
                 util::Sha256Hex(TestAccess::ActiveMerge(fixture.shell).result_viewport.SerializeDocumentText()),
         "a typed one is, with the digest of its text");
}

void TestDebugPaneRowHoverRepaintsTheRowItLights() {
  UiFixture fixture;
  TestAccess::SetSettingValue(fixture.shell, "debug.enabled", "true");
  TestAccess::ToggleBreakpointForTest(fixture.shell, fixture.root / "alpha.cpp", 0);
  TestAccess::ToggleBreakpointForTest(fixture.shell, fixture.root / "beta.cpp", 0);
  TestAccess::FocusDebugPaneBreakpoints(fixture.shell);
  TestAccess::NoteLayoutInputsChanged(fixture.shell);
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  std::vector<UiElement> rows;
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    if (entry["name"].AsString().starts_with("debug-row:breakpoints/")) {
      if (const auto row = Find(ui, entry["name"].AsString()); row.has_value()) {
        rows.push_back(*row);
      }
    }
  }
  Expect(rows.size() >= 2, "two breakpoint rows are listed (" + std::to_string(rows.size()) + ")");
  const auto expect_fresh = [&](float x, float y, const std::string& what) {
    const auto diff = PaintAndDiffWithFullRepaint(fixture.shell, fixture.canvas, UiFixture::kWidth,
                                                  UiFixture::kHeight,
                                                  DispatchEvents(fixture.shell, {MouseMotionEvent(x, y)}));
    Expect(diff.identical(), what + " paints what a full repaint paints; " + DescribePixelDiff(diff));
  };
  for (const UiElement& row : rows) {
    const float x = row.rect.x + row.rect.w / 2.0f;
    for (const float y : {row.rect.y + 0.5f, row.rect.y + row.rect.h - 0.5f}) {
      expect_fresh(x, y, "the pointer at y " + std::to_string(y) + " on " + row.name);
      expect_fresh(200.0f, 300.0f, "the pointer leaving " + row.name);
    }
  }
}

void TestAFieldBehindAConfirmationDialogTakesNoClick() {
  UiFixture fixture;
  TestAccess::EnsureTerminalTab(fixture.shell);
  TestAccess::SetFocusPanel(fixture.shell);
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "terminal-find a long query to scroll"),
         "the terminal's find bar opens");
  TestAccess::TerminalFind(fixture.shell).SetFocused(false);
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  const auto field = Find(TestAccess::ControlUi(fixture.shell), "field:terminal-find/query");
  Expect(field.has_value(), "the find bar's query field is on screen");
  if (!field.has_value()) {
    return;
  }
  TestAccess::PrepareDeletePrompt(fixture.shell, fixture.root / "alpha.cpp");
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  const float x = field->rect.x + field->rect.w / 2.0f;
  const float y = field->rect.y + field->rect.h / 2.0f;
  const auto diff = PaintAndDiffWithFullRepaint(
      fixture.shell, fixture.canvas, UiFixture::kWidth, UiFixture::kHeight,
      DispatchEvents(fixture.shell, {MouseMotionEvent(x, y),
                                     MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y),
                                     MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_UP, x, y)}));
  Expect(!TestAccess::TerminalFind(fixture.shell).focused(),
         "the find bar behind the dialog is not focused by the click");
  Expect(diff.identical(), "and the frame is what a full repaint paints; " + DescribePixelDiff(diff));
}

void TestEveryListedQueryVerbIsAnswered() {
  UiFixture fixture;
  const util::JsonValue surface = TestAccess::ControlQuery(fixture.shell, "surface");
  const auto& verbs = surface["queries"].AsArray();
  Expect(verbs.size() == workspace::ControlQueryVerbs().size(), "the surface lists every query verb");
  for (const util::JsonValue& verb : verbs) {
    std::string error;
    (void)TestAccess::ControlQueryWithError(fixture.shell, verb.AsString(), &error);
    Expect(!error.starts_with("unknown query"), "the listed query verb " + verb.AsString() + " is answered");
  }
  Expect(surface["menus"]["Edit"].AsArray().size() > 5, "the surface lists the Edit menu's items");
  Expect(!surface["contextMenus"]["file"].AsArray().empty(), "the surface lists the tree's file context menu");
  Expect(surface["sidebarViews"].AsArray().size() >= 3, "the surface lists the sidebar views");
  Expect(surface["commands"].AsArray().size() > 200, "the surface lists the command catalogue");
}

void TestInvariantsQueryHoldsAndNamesBrokenRules() {
  UiFixture fixture;
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "split-right"), "split-right should run");
  const util::JsonValue held = TestAccess::ControlQuery(fixture.shell, "invariants");
  Expect(held["ok"].AsBool() && held["violations"].AsArray().empty(),
         "a live workspace breaks no rule: " + util::SerializeJson(held));
  Expect(held["checked"]["groups"].AsInt() == 2, "the query counts the groups it checked");

  const auto rules = [](const workspace::ProjectWorkspaceState& project) {
    std::string out;
    for (const workspace::WorkspaceInvariantViolation& violation :
         workspace::CheckWorkspaceInvariants(project).violations) {
      out += violation.rule + ";";
    }
    return out;
  };
  workspace::ProjectWorkspaceState project;
  Expect(rules(project).empty(), "a fresh project state breaks no rule, got: " + rules(project));

  project.focused_group_index = 3;
  Expect(rules(project) == "groups;", "a focused group that does not exist is named, got: " + rules(project));
  project.focused_group_index = 0;

  project.editor_groups.emplace_back();
  Expect(rules(project) == "groups;",
         "a group the split tree has no leaf for is named, got: " + rules(project));
  project.editor_groups.pop_back();

  for (int i = 0; i < 2; ++i) {
    workspace::TabEntry tab;
    tab.title = "Untitled-1";
    tab.untitled_number = 1;
    tab.editor_state.emplace();
    project.editor_groups[0].open_tabs.push_back(std::move(tab));
  }
  Expect(rules(project) == "untitled;",
         "two different buffers under one Untitled number are named, got: " + rules(project));
  const std::string named = workspace::CheckWorkspaceInvariants(project).violations.front().detail;
  Expect(named.find("group 0 tab 1 'Untitled-1'") != std::string::npos,
         "a violation names its tab with the title in quotes, got: " + named);
  project.editor_groups[0].open_tabs[1].untitled_number = 2;
  Expect(rules(project).empty(), "two buffers with a number each break no rule, got: " + rules(project));

  project.editor_groups[0].active_tab_index = 9;
  Expect(rules(project) == "tabs;", "an active tab past the strip's end is named, got: " + rules(project));
  project.editor_groups[0].active_tab_index = 0;

  project.editor_groups[0].open_tabs[0].kind = workspace::TabEntry::Kind::Compare;
  Expect(rules(project) == "tabs;", "a compare tab with no compare state is named, got: " + rules(project));
  project.editor_groups[0].open_tabs[0].kind = workspace::TabEntry::Kind::Editor;

  workspace::ProjectWorkspaceState shared;
  shared.editor_groups[0].open_tabs.resize(2);
  for (std::size_t i = 0; i < 2; ++i) {
    workspace::TabEntry& tab = shared.editor_groups[0].open_tabs[i];
    tab.title = "notes.txt";
    tab.path = "/tmp/notes.txt";
    tab.editor_state.emplace();
  }
  editor::TextViewport& behind = shared.editor_groups[0].open_tabs[1].editor_state->viewport;
  behind.LoadContent("one\ntwo three\nfour\n", "/tmp/notes.txt");
  behind.MoveCursorTo(1, 9);
  editor::TextViewport& front = shared.editor_groups[0].open_tabs[0].editor_state->viewport;
  front = behind;
  front.MoveCursorTo(1, 0);
  front.MoveCursorTo(1, 9, true);
  front.Backspace();
  Expect(rules(shared).empty(),
         "a view behind another whose edit moved its document breaks no rule, got: " + rules(shared));
  shared.editor_groups[0].open_tabs.erase(shared.editor_groups[0].open_tabs.begin());
  editor::TextViewport& alone = shared.editor_groups[0].open_tabs[0].editor_state->viewport;
  Expect(alone.CaretsLagDocument(), "the view behind still lags the edit of the closed one");
  Expect(rules(shared).empty(),
         "nor once the view that edited has closed (soak 8cc3fd5f5a87), got: " + rules(shared));
  alone.ReconcileCaretsWithDocument();
  Expect(rules(shared).empty(), "and none once it reconciled, got: " + rules(shared));

  workspace::ProjectWorkspaceState twice;
  twice.editor_groups[0].open_tabs.resize(2);
  for (workspace::TabEntry& tab : twice.editor_groups[0].open_tabs) {
    tab.title = "notes.txt";
    tab.path = "/tmp/notes.txt";
    tab.editor_state.emplace();
    tab.editor_state->viewport.LoadContent("one\n", "/tmp/notes.txt");
  }
  Expect(rules(twice) == "buffers;",
         "two buffers of one file are named, got: " + rules(twice));
  const std::string second = workspace::CheckWorkspaceInvariants(twice).violations.front().detail;
  Expect(second.find("group 0 tab 1 'notes.txt' is a second buffer of the file group 0 tab 0 'notes.txt' holds") !=
             std::string::npos,
         "the violation names both tabs, got: " + second);
  twice.editor_groups[0].open_tabs[1].editor_state->content =
      workspace::TabEntry::EditorTabState::Content::Loading;
  Expect(rules(twice).empty(), "a tab still loading holds no buffer, got: " + rules(twice));
  workspace::TabEntry& other = twice.editor_groups[0].open_tabs[1];
  other.kind = workspace::TabEntry::Kind::Compare;
  other.editor_state.reset();
  other.compare.emplace();
  other.compare->right_viewport.LoadContent("one\n", "/tmp/notes.txt");
  Expect(rules(twice).empty(), "a read-only compare side holds no buffer, got: " + rules(twice));
  other.compare->right_editable = true;
  Expect(rules(twice) == "buffers;",
         "an editable compare side that is not the tab's buffer is named, got: " + rules(twice));
  other.compare->right_viewport = twice.editor_groups[0].open_tabs[0].editor_state->viewport;
  Expect(rules(twice).empty(), "and one that shares it breaks no rule, got: " + rules(twice));
}

void TestUiQueryNamesOverlayRows() {
  UiFixture fixture;
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "files"), "files should open the finder");
  TestAccess::SetFileFinderQuery(fixture.shell, "gamma");
  util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  Expect(ui["overlay"]["query"].AsString() == "gamma", "the ui query should report the overlay query");
  Expect(ui["overlay"]["count"].AsInt() == 1, "one file should match gamma");
  const util::JsonValue& index = ui["overlay"]["index"];
  Expect(index["files"].AsInt() == 3 && !index["truncated"].AsBool() &&
             index["root"].AsString() == fixture.root.string() && index["version"].AsInt() > 0,
         "the ui query should report the finder's index: " + util::SerializeJson(index));
  const auto row = Find(ui, "overlay-row:src/gamma.cpp");
  Expect(row.has_value() && row->selected == true, "the match should be a selected overlay row");
  fixture.ClickCenter(*row);
  Expect(TestAccess::ControlUi(fixture.shell)["overlay"]["visible"].AsBool() == false,
         "clicking the row should run it and close the finder");
  Expect(Find(TestAccess::ControlUi(fixture.shell), "tab:0/gamma.cpp").has_value(),
         "clicking the row should open gamma.cpp");
}

void TestUiQueryNamesPromptButtons() {
  UiFixture fixture;
  TestAccess::ActiveEditor(fixture.shell).InsertText("x");
  TestAccess::RequestCloseTab(fixture.shell, 1);
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  Expect(ui["modal"].AsString() == "unsaved-prompt", "closing a dirty tab should raise the unsaved prompt");
  Expect(ui["prompt"]["kind"].AsString() == "unsaved", "the prompt block should say which prompt");
  bool found_cancel = false;
  for (const UiElement& element : Elements(ui)) {
    found_cancel = found_cancel || element.name == "button:prompt/Cancel";
  }
  Expect(found_cancel, "the unsaved prompt should name its Cancel button");
  fixture.ClickCenter(*Find(ui, "button:prompt/Cancel"));
  Expect(TestAccess::ControlUi(fixture.shell)["modal"].IsNull(), "Cancel should dismiss the prompt");
}

void TestUiQueryNamesSettingsRows() {
  UiFixture fixture;
  TestAccess::OpenSettingsTab(fixture.shell);
  TestAccess::SetSettingsOverlayQueryAndRefresh(fixture.shell, "soft tabs");
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  ExpectElement(ui, "field:settings/filter");
  std::optional<UiElement> checkbox;
  std::string id;
  for (const UiElement& element : Elements(ui)) {
    if (!checkbox && element.name.starts_with("button:setting/") && element.name.ends_with("/checkbox")) {
      checkbox = element;
      id = element.name.substr(std::string_view("button:setting/").size());
      id.resize(id.size() - std::string_view("/checkbox").size());
    }
  }
  Expect(checkbox.has_value(), "the Settings overlay should name a checkbox control");
  if (!checkbox) {
    return;
  }
  const auto before = TestAccess::GetSettingValue(fixture.shell, id);
  fixture.ClickCenter(*checkbox);
  const auto after = TestAccess::GetSettingValue(fixture.shell, id);
  Expect(before != after, "clicking " + checkbox->name + " should toggle " + id);
}

void TestUiQueryReportsTheSelectedSettingScrolledOutOfView() {
  UiFixture fixture;
  TestAccess::OpenSettingsTab(fixture.shell);
  int category = 0;
  while (category < 64) {
    TestAccess::SetSettingsOverlayCategory(fixture.shell, category);
    if (TestAccess::SettingsOverlayMaxScroll(fixture.shell) > 0) {
      break;
    }
    ++category;
  }
  Expect(TestAccess::SettingsOverlayMaxScroll(fixture.shell) > 0, "a Settings category is taller than its pane");
  TestAccess::SetSettingsOverlaySelectedRow(fixture.shell, 0);
  TestAccess::SetSettingsOverlayScrollRow(fixture.shell, 0);
  std::string shown_id;
  for (const UiElement& element : Elements(TestAccess::ControlUi(fixture.shell))) {
    if (element.name.starts_with("setting:") && element.selected.value_or(false)) {
      shown_id = element.name.substr(std::string_view("setting:").size());
    }
  }
  Expect(!shown_id.empty(), "the first row is drawn selected");

  TestAccess::SetSettingsOverlayScrollRow(fixture.shell, TestAccess::SettingsOverlayMaxScroll(fixture.shell));
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  bool drawn = false;
  for (const UiElement& element : Elements(ui)) {
    drawn = drawn || element.name == "setting:" + shown_id;
  }
  Expect(!drawn, "scrolled to the end, the selected row is out of view");
  Expect(ui.HasKey("settings") && ui["settings"]["selected"].IsString() &&
             ui["settings"]["selected"].AsString() == shown_id,
         "the reply still names the selected setting, which a key would change: the soak's driver missed "
         "control.enabled selected out of view and a key switched its channel off (soak e02c374fd3ee)");
}

void TestUiQueryNamesASettingsRowTallerThanThePane() {
  UiFixture fixture;
  TestAccess::OpenSettingsTab(fixture.shell);
  TestAccess::SetSettingsOverlayQueryAndRefresh(fixture.shell, "project.files_exclude");
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  std::optional<UiElement> row;
  for (const UiElement& element : Elements(ui)) {
    if (element.name == "setting:project.files_exclude") {
      row = element;
    }
  }
  Expect(row.has_value(), "the filtered Settings pane should show project.files_exclude");
  if (!row) {
    return;
  }
  Expect(row->rect.h > 0.0f && row->rect.y + row->rect.h <= static_cast<float>(UiFixture::kHeight),
         "the row is reported as drawn, inside the window");
}

void TestUiQueryReportsTheLastAction() {
  UiFixture fixture;
  const std::int64_t before = TestAccess::ControlUi(fixture.shell)["actions"]["dispatched"].AsInt();
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_B, SDL_KMOD_CTRL)});
  const util::JsonValue actions = TestAccess::ControlUi(fixture.shell)["actions"];
  Expect(actions["dispatched"].AsInt() == before + 1, "Ctrl+B should dispatch one action");
  Expect(actions["last"].AsString() == "sidebar-toggle" && actions["source"].AsString() == "shortcut",
         "the receipt should name sidebar-toggle from a shortcut, got " + actions["last"].AsString() +
             " from " + actions["source"].AsString());
}

void TestActionCountsCountEveryRun() {
  UiFixture fixture;
  const auto count = [&](const char* command) {
    const util::JsonValue counts = TestAccess::ControlQuery(fixture.shell, "action-counts");
    return counts["commands"].HasKey(command) ? counts["commands"][command].AsInt() : 0;
  };
  const std::int64_t before = count("sidebar-toggle");
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_B, SDL_KMOD_CTRL)});
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "sidebar-toggle"), "sidebar-toggle should run");
  Expect(count("sidebar-toggle") == before + 2,
         "a key and a control command should each count once: " + std::to_string(count("sidebar-toggle") - before));
  Expect(count("about") == 0, "a command that never ran is not listed");
  const util::JsonValue counts = TestAccess::ControlQuery(fixture.shell, "action-counts");
  Expect(counts["dispatched"].AsInt() >= 2 && counts["plugins"].IsObject(),
         "action-counts should carry the dispatch total and the plugin commands");
}

void TestInjectedInputLeavesTheReceiptToWhatItRan() {
  UiFixture fixture;
  const std::int64_t before = TestAccess::ControlUi(fixture.shell)["actions"]["dispatched"].AsInt();
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "key ctrl+b"), "key ctrl+b should run");
  util::JsonValue actions = TestAccess::ControlUi(fixture.shell)["actions"];
  Expect(actions["dispatched"].AsInt() == before + 1 && actions["last"].AsString() == "sidebar-toggle" &&
             actions["source"].AsString() == "shortcut",
         "`key ctrl+b` should leave one receipt, sidebar-toggle from a shortcut: " +
             std::to_string(actions["dispatched"].AsInt() - before) + " x " + actions["last"].AsString());
  TestAccess::SetFocusEditor(fixture.shell);
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "key x"), "key x should run");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer move 600 400"), "pointer move should run");
  actions = TestAccess::ControlUi(fixture.shell)["actions"];
  Expect(actions["dispatched"].AsInt() == before + 1,
         "typing a letter and moving the pointer run no action: " +
             std::to_string(actions["dispatched"].AsInt() - before) + " x " + actions["last"].AsString());
}

void TestPointerRunsATreeContextMenuRow() {
  UiFixture fixture;
  const auto center = [](const UiElement& element) {
    return std::to_string(element.rect.x + element.rect.w / 2.0f) + " " +
           std::to_string(element.rect.y + element.rect.h / 2.0f);
  };
  const auto row = Find(TestAccess::ControlUi(fixture.shell), "row:tree/alpha.cpp");
  Expect(row.has_value(), "alpha.cpp should be a tree row");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer click " + center(*row) + " right"),
         "right-click the row");
  const util::JsonValue menu = TestAccess::ControlUi(fixture.shell);
  std::optional<UiElement> split;
  for (const UiElement& element : Elements(menu)) {
    if (element.name == "menu-item:context/Split Right") {
      split = element;
    }
  }
  Expect(split.has_value(), "the tree context menu should offer Split Right");
  if (!split.has_value()) {
    return;
  }
  const std::int64_t before = menu["actions"]["dispatched"].AsInt();
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer click " + center(*split)), "click Split Right");
  const util::JsonValue actions = TestAccess::ControlUi(fixture.shell)["actions"];
  Expect(actions["dispatched"].AsInt() == before + 1 && actions["last"].AsString() == "split-right",
         "the row should run split-right: " + std::to_string(actions["dispatched"].AsInt() - before) + " x " +
             actions["last"].AsString());
}

void TestPointerDropOpensTheFile() {
  UiFixture fixture;
  Expect(TestAccess::ExecuteCommandLine(fixture.shell,
                                        "pointer drop 700 300 \"" + (fixture.root / "src" / "gamma.cpp").string() + "\""),
         "pointer drop should run");
  Expect(Find(TestAccess::ControlUi(fixture.shell), "tab:0/gamma.cpp").has_value(),
         "dropping gamma.cpp should open it in a tab");
  Expect(!TestAccess::ExecuteCommandLine(fixture.shell, "pointer drop 700 300"), "a drop needs a path");
}

void TestUiQueryNamesTheDebugPane() {
  UiFixture fixture;
  TestAccess::SetSettingValue(fixture.shell, "debug.enabled", "true");
  TestAccess::ToggleBreakpointForTest(fixture.shell, fixture.root / "alpha.cpp", 0);
  TestAccess::FocusDebugPaneBreakpoints(fixture.shell);
  TestAccess::NoteLayoutInputsChanged(fixture.shell);
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();

  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  const auto breakpoints_section = Find(ui, "debug-section:breakpoints");
  Expect(breakpoints_section.has_value() && breakpoints_section->active == true,
         "the ui query should name the expanded debug-section:breakpoints");
  std::optional<UiElement> row;
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    if (entry["name"].AsString().starts_with("debug-row:breakpoints/") &&
        entry["label"].AsString().find("alpha.cpp") != std::string::npos) {
      row = Find(ui, entry["name"].AsString());
    }
  }
  Expect(row.has_value(), "the ui query should name the alpha.cpp breakpoint row");

  if (row) {
    fixture.ClickCenter(*row);
    const auto tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
    Expect(tab.has_value() && tab->active == true,
           "a click on the named breakpoint row should go to alpha.cpp");
  }
  const auto watch_section = Find(TestAccess::ControlUi(fixture.shell), "debug-section:watch");
  Expect(watch_section.has_value(), "the ui query should name debug-section:watch");
  if (watch_section) {
    Expect(watch_section->active == false, "Watch starts collapsed");
    fixture.ClickCenter(*watch_section);
    const auto after = Find(TestAccess::ControlUi(fixture.shell), "debug-section:watch");
    Expect(after.has_value() && after->active == true,
           "a click on the collapsed debug-section:watch should expand Watch");
  }
}

void TestUiQueryNamesToasts() {
  UiFixture fixture;
  (void)DispatchEvents(fixture.shell, {KeyDownEvent(SDLK_F8, SDL_KMOD_NONE)});
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  const auto toast = Find(TestAccess::ControlUi(fixture.shell), "notification:0");
  Expect(toast.has_value(), "the ui query should name the toast F8 raised");
  if (toast) {
    fixture.ClickCenter(*toast);
    Expect(!Find(TestAccess::ControlUi(fixture.shell), "notification:0").has_value(),
           "a click on the toast should dismiss it");
  }
}

void TestLargeEditorFontKeepsTheChromeSize() {
  UiFixture fixture;
  const float chrome_line = TestAccess::ChromeTextLineHeight(fixture.shell);
  const float editor_line = TestAccess::TextLineHeight(fixture.shell);
  Expect(TestAccess::LiveTextBackendCount(fixture.shell) == 1,
         "the default fonts should share one text backend, live: " +
             std::to_string(TestAccess::LiveTextBackendCount(fixture.shell)));
  Expect(TestAccess::SetSettingValue(fixture.shell, "editor.font_size", "24"), "set the editor font size");
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  (void)fixture.shell.ConsumePendingRenderInvalidation();
  Expect(TestAccess::LiveTextBackendCount(fixture.shell) == 2,
         "a different editor size takes a backend of its own");
  Expect(TestAccess::TextLineHeight(fixture.shell) > editor_line * 1.5f,
         "the editor font grows: " + std::to_string(TestAccess::TextLineHeight(fixture.shell)));
  Expect(TestAccess::ChromeTextLineHeight(fixture.shell) == chrome_line,
         "the chrome font keeps its size: " + std::to_string(TestAccess::ChromeTextLineHeight(fixture.shell)) +
             " (was " + std::to_string(chrome_line) + ")");
  const util::JsonValue ui = TestAccess::ControlUi(fixture.shell);
  const auto row = Find(ui, "row:tree/alpha.cpp");
  Expect(row.has_value() && TestAccess::ChromeTextLineHeight(fixture.shell) <= row->rect.h + 1.0f,
         "a tree row still fits its text");
  const util::JsonValue& pane = ui["editors"][std::size_t{0}];
  Expect(pane["lineHeight"].AsDouble() > static_cast<double>(editor_line) * 1.5,
         "the ui query reports the editor's own line height");
  TestAccess::SetFocusEditor(fixture.shell);
  const double x = pane["textX"].AsDouble() + 5.3 * pane["charWidth"].AsDouble();
  const double y = pane["firstLineY"].AsDouble() + 0.5 * pane["lineHeight"].AsDouble();
  Expect(TestAccess::ExecuteCommandLine(fixture.shell,
                                        "pointer click " + std::to_string(x) + " " + std::to_string(y)),
         "click the editor text");
  const util::JsonValue buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  const util::JsonValue& caret = buffer["cursors"][std::size_t{0}];
  Expect(caret["line"].AsInt() == 1 && caret["column"].AsInt() == 6,
         "the click lands where the editor font put column 6: line " +
             std::to_string(caret["line"].AsInt()) + " column " + std::to_string(caret["column"].AsInt()));
  Expect(TestAccess::SetSettingValue(fixture.shell, "editor.font_size", "13"), "restore the editor font size");
  fixture.shell.Render(fixture.canvas.renderer(), UiFixture::kWidth, UiFixture::kHeight);
  Expect(TestAccess::LiveTextBackendCount(fixture.shell) == 1 &&
             TestAccess::TextLineHeight(fixture.shell) == editor_line,
         "back at the chrome's size the editor shares the chrome's backend again");
}

void TestInjectedInputRepaintsWhatItChanged() {
  UiFixture fixture;
  const auto alpha_tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
  Expect(alpha_tab.has_value() && alpha_tab->active == false, "alpha.cpp should be an inactive tab");
  const std::string x = std::to_string(alpha_tab->rect.x + alpha_tab->rect.w / 2.0f);
  const std::string y = std::to_string(alpha_tab->rect.y + alpha_tab->rect.h / 2.0f);
  for (const std::string& line : {"pointer click " + x + " " + y, std::string("key ctrl+end"),
                                  std::string("key z")}) {
    Expect(TestAccess::ExecuteCommandLine(fixture.shell, line), "should run: " + line);
    const workspace::RenderInvalidation redraw = fixture.shell.ConsumePendingRenderInvalidation();
    const render::PixelDiffResult diff = PaintAndDiffWithFullRepaint(
        fixture.shell, fixture.canvas, UiFixture::kWidth, UiFixture::kHeight, redraw,
        [&] { TestAccess::HoldCaretLit(fixture.shell); });
    Expect(diff.count == 0, line + " should repaint what it changed: " + DescribePixelDiff(diff));
  }
}

void TestKeyCommandTypesPrintableKeys() {
  UiFixture fixture;
  TestAccess::SetFocusEditor(fixture.shell);
  for (const char* line : {"key ctrl+end", "key y", "key shift+n", "key space", "key ctrl+a"}) {
    Expect(TestAccess::ExecuteCommandLine(fixture.shell, line), std::string("should run: ") + line);
  }
  const util::JsonValue buffer = TestAccess::ControlQuery(fixture.shell, "buffer");
  Expect(buffer["text"].AsString() == "int beta = 2;\nyN ",
         "printable keys should type, shifted and plain, and a chord should not: " +
             buffer["text"].AsString());
}

void TestPointerCommandClicksWhatTheUiNames() {
  UiFixture fixture;
  const auto center = [](const UiElement& element) {
    return std::to_string(element.rect.x + element.rect.w / 2.0f) + " " +
           std::to_string(element.rect.y + element.rect.h / 2.0f);
  };
  const auto edit = Find(TestAccess::ControlUi(fixture.shell), "menu:Edit");
  Expect(edit.has_value(), "the Edit menu should be on the bar");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer click " + center(*edit)),
         "pointer click should run");
  Expect(TestAccess::ActiveMenuId(fixture.shell) == WorkspaceShell::MenuId::Edit &&
             TestAccess::MenuBarOpen(fixture.shell),
         "pointer click at menu:Edit should open the Edit menu");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "key escape"), "key escape should run");
  Expect(!TestAccess::MenuBarOpen(fixture.shell), "key escape should close the menu");

  const auto alpha_tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
  Expect(alpha_tab.has_value() && alpha_tab->active == false, "alpha.cpp should be an inactive tab");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer click " + center(*alpha_tab)),
         "pointer click on a tab should run");
  const auto after = Find(TestAccess::ControlUi(fixture.shell), "tab:0/alpha.cpp");
  Expect(after.has_value() && after->active == true, "pointer click on a tab should activate it");

  const auto beta_tab = Find(TestAccess::ControlUi(fixture.shell), "tab:0/beta.cpp");
  Expect(beta_tab.has_value(), "beta.cpp should still have a tab");
  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer click " + center(*beta_tab) + " middle"),
         "pointer middle click should run");
  Expect(!Find(TestAccess::ControlUi(fixture.shell), "tab:0/beta.cpp").has_value(),
         "a middle click on a tab should close it");

  Expect(TestAccess::ExecuteCommandLine(fixture.shell, "pointer ctrl+shift+move 10 10"),
         "a modifier prefix should parse");
  Expect(SDL_GetModState() == SDL_KMOD_NONE, "pointer should release the modifiers it held");

  for (const char* bad : {"pointer", "pointer click 1", "pointer fling 1 1", "pointer click x 1",
                          "pointer click 1 1 fourth", "pointer click 1 1 left 9", "pointer wheel 1 1 0",
                          "pointer hyper+click 1 1"}) {
    Expect(!TestAccess::ExecuteCommandLine(fixture.shell, bad), std::string("should reject: ") + bad);
  }
}

}

void RegisterControlUiQueryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ControlUiQuery/NamesToasts", TestUiQueryNamesToasts);
  AddTest(tests, "ControlUi/AMaximizedPanelHidesTheToolTabsBehindIt", TestAMaximizedPanelHidesTheToolTabsBehindIt);
  AddTest(tests, "ControlUiQuery/NamesTheShortcutsTab", TestUiQueryNamesTheShortcutsTab);
  AddTest(tests, "ControlUiQuery/HoldsAnElementsLabelToABoundedSize", TestUiQueryHoldsAnElementsLabelToABoundedSize);
  AddTest(tests, "ControlUiQuery/IsRegistered", TestUiQueryIsRegistered);
  AddTest(tests, "ControlUiQuery/ReportsWhetherTheWindowHasTheFocus", TestUiQueryReportsWhetherTheWindowHasTheFocus);
  AddTest(tests, "ControlUiQuery/ClipsCompareContextButtonsToTheSurface",
          TestUiQueryClipsCompareContextButtonsToTheSurface);
  AddTest(tests, "ControlUiQuery/ReportsTheWindowScale", TestUiQueryReportsTheWindowScale);
  AddTest(tests, "ControlUiQuery/NamesTheDebugPane", TestUiQueryNamesTheDebugPane);
  AddTest(tests, "ControlUiQuery/NamesTheWorkspaceChrome", TestUiQueryNamesTheWorkspaceChrome);
  AddTest(tests, "ControlUiQuery/HitsWhatItNames", TestUiQueryHitsWhatItNames);
  AddTest(tests, "ControlUiQuery/CursorFollowsWhatAClickDoes", TestUiQueryCursorFollowsWhatAClickDoes);
  AddTest(tests, "ControlUiQuery/IsReadOnly", TestUiQueryIsReadOnly);
  AddTest(tests, "ControlUiQuery/ReportsTheModal", TestUiQueryReportsTheModal);
  AddTest(tests, "ControlUiQuery/TypingInTheTreeNavigates", TestTypingInTheTreeNavigates);
  AddTest(tests, "ControlUiQuery/NamesAreMadeUnique", TestUiNamesAreMadeUnique);
  AddTest(tests, "ControlUiQuery/BufferSaysASaveIsPendingUntilItLands", TestBufferQuerySaysASaveIsPendingUntilItLands);
  AddTest(tests, "ControlUiQuery/BufferReportsTextCaretsAndFolds",
          TestBufferQueryReportsTextCaretsAndFolds);
  AddTest(tests, "ControlUiQuery/NamesWhereTypedTextGoes", TestUiQueryNamesWhereTypedTextGoes);
  AddTest(tests, "ControlUiQuery/OpeningAFileUnderTheCommandPaletteDismissesIt",
          TestOpeningAFileUnderTheCommandPaletteDismissesIt);
  AddTest(tests, "ControlUiQuery/StatusCountsOutstandingLspRequests",
          TestStatusQueryCountsOutstandingLspRequests);
  AddTest(tests, "ControlUiQuery/StatusCountsWhatEachServerStillHolds",
          TestStatusQueryCountsWhatEachServerStillHolds);
  AddTest(tests, "ControlUiQuery/NamesOverlayRows", TestUiQueryNamesOverlayRows);
  AddTest(tests, "ControlUiQuery/NamesPromptButtons", TestUiQueryNamesPromptButtons);
  AddTest(tests, "ControlUiQuery/NamesSettingsRows", TestUiQueryNamesSettingsRows);
  AddTest(tests, "ControlUiQuery/ReportsTheSelectedSettingScrolledOutOfView",
          TestUiQueryReportsTheSelectedSettingScrolledOutOfView);
  AddTest(tests, "ControlUiQuery/NamesASettingsRowTallerThanThePane",
          TestUiQueryNamesASettingsRowTallerThanThePane);
  AddTest(tests, "ControlUiQuery/ReportsTheLastAction", TestUiQueryReportsTheLastAction);
  AddTest(tests, "ControlUiQuery/ActionCountsCountEveryRun", TestActionCountsCountEveryRun);
  AddTest(tests, "ControlUiQuery/PointerDropOpensTheFile", TestPointerDropOpensTheFile);
  AddTest(tests, "ControlUiQuery/PointerRunsATreeContextMenuRow", TestPointerRunsATreeContextMenuRow);
  AddTest(tests, "ControlUiQuery/InjectedInputLeavesTheReceiptToWhatItRan",
          TestInjectedInputLeavesTheReceiptToWhatItRan);
  AddTest(tests, "ControlUiQuery/KeyCommandTypesPrintableKeys", TestKeyCommandTypesPrintableKeys);
  AddTest(tests, "ControlUiQuery/LargeEditorFontKeepsTheChromeSize", TestLargeEditorFontKeepsTheChromeSize);
  AddTest(tests, "ControlUiQuery/EveryListedQueryVerbIsAnswered", TestEveryListedQueryVerbIsAnswered);
  AddTest(tests, "ControlUiQuery/InvariantsQueryHoldsAndNamesBrokenRules",
          TestInvariantsQueryHoldsAndNamesBrokenRules);
  AddTest(tests, "ControlUiQuery/DocumentsQueryHashesWhatASaveWrites", TestDocumentsQueryHashesWhatASaveWrites);
  AddTest(tests, "ControlUiQuery/MemoryQueryAccountsEachOpenViewOnce", TestMemoryQueryAccountsEachOpenViewOnce);
  AddTest(tests, "ControlUiQuery/MemoryQueryAccountsADiffsTables", TestMemoryQueryAccountsADiffsTables);
  AddTest(tests, "ControlUiQuery/ASpecStatesTheWholeBreakpointOverASavedOne",
          TestASpecStatesTheWholeBreakpointOverASavedOne);
  AddTest(tests, "ControlUiQuery/DocumentsQueryHashesADocumentOncePerContent",
          TestDocumentsQueryHashesADocumentOncePerContent);
  AddTest(tests, "ControlUiQuery/DocumentsQueryListsAFileOpenOnlyInADiff", TestDocumentsQueryListsAFileOpenOnlyInADiff);
  AddTest(tests, "ControlUiQuery/DocumentsQueryListsATypedMergeResult", TestDocumentsQueryListsATypedMergeResult);
  AddTest(tests, "ControlUiQuery/AFieldBehindAConfirmationDialogTakesNoClick",
          TestAFieldBehindAConfirmationDialogTakesNoClick);
  AddTest(tests, "ControlUiQuery/DebugPaneRowHoverRepaintsTheRowItLights",
          TestDebugPaneRowHoverRepaintsTheRowItLights);
  AddTest(tests, "ControlUiQuery/DocumentsQueryHashesWhatASaveWritesForABufferMadeOpaque",
          TestDocumentsQueryHashesWhatASaveWritesForABufferMadeOpaque);
  AddTest(tests, "ControlUiQuery/InjectedInputRepaintsWhatItChanged", TestInjectedInputRepaintsWhatItChanged);
  AddTest(tests, "ControlUiQuery/PointerCommandClicksWhatTheUiNames",
          TestPointerCommandClicksWhatTheUiNames);
}

}
