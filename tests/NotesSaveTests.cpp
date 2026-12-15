#include "TestSupport.h"
#include "TestSupportSdl.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "project/FileWriteGate.h"
#include "project/NotesLibrary.h"
#include "support/SoftwareCanvas.h"
#include "util/JsonValue.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests {
namespace {

using microide::workspace::WorkspaceShell;
using TA = WorkspaceShell::TestAccess;

class SwitchableGate final : public project::FileWriteGate {
 public:
  bool fail = false;
  int writes = 0;

  Result WriteText(const std::filesystem::path& path, std::string_view text, Signature signature,
                   util::WriteTarget target) override {
    ++writes;
    if (fail) {
      return Result{.ok = false, .error = std::make_error_code(std::errc::read_only_file_system)};
    }
    return project::LocalFileWriteGate().WriteText(path, text, signature, target);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return project::LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    project::LocalFileWriteGate().DisposeStaged(staged);
  }
};

struct NotesFixture {
  static constexpr int kWidth = 1280;
  static constexpr int kHeight = 720;

  TemporaryDirectory temp_dir;
  ScopedEnvVar data_home{"XDG_DATA_HOME", (temp_dir.path() / "data").string()};
  std::filesystem::path root = temp_dir.path() / "project";
  std::filesystem::path source = root / "main.cpp";
  std::filesystem::path note = project::notes::NotePath(
      project::notes::ScopeFolder(project::notes::NotesRoot(), project::notes::Scope{}), "plan");
  WorkspaceShell shell;

  NotesFixture() {
    EnsureDummySdlVideoInitialized();
    WriteFile(source, "int main;\n");
    WriteFile(note, "first\n");
    Expect(TA::OpenProjectTab(shell, root, false, false), "the project opens");
    TA::SetWindowSize(shell, kWidth, kHeight);
    Expect(TA::SetSettingValue(shell, "editor.autosave", "off"), "autosave is off");
  }

  std::size_t OpenTab(const std::filesystem::path& path) {
    Expect(TA::OpenFileInNewTab(shell, path), "open " + path.filename().string());
    return TA::GroupActiveTabIndex(shell, 0);
  }

  void TypeAtStart(std::string_view text) {
    TA::ActiveEditor(shell).MoveCursorTo(0, 0);
    Expect(TA::HandleTextInput(shell, std::string(text)), "the typing is accepted");
  }

  const workspace::TabEntry& Tab(std::size_t index) { return TA::OpenTabs(shell)[index]; }

  std::size_t UnsavedTabs() {
    std::size_t count = 0;
    for (const workspace::TabEntry& tab : TA::OpenTabs(shell)) {
      count += workspace::TabCountsAsUnsaved(tab) ? 1 : 0;
    }
    return count;
  }

  bool UiShowsADirtyElement(std::string_view kind) {
    SoftwareCanvas canvas(kWidth, kHeight);
    TA::NoteLayoutInputsChanged(shell);
    shell.Render(canvas.renderer(), kWidth, kHeight);
    (void)shell.ConsumePendingRenderInvalidation();
    const util::JsonValue ui = TA::ControlQuery(shell, "ui");
    for (const util::JsonValue& element : ui["elements"].AsArray()) {
      if (element["kind"].AsString() == kind && element.HasKey("dirty") && element["dirty"].AsBool()) {
        return true;
      }
    }
    return false;
  }

  bool ProjectTabDirty() {
    const auto tab = TA::VisibleProjectTab(shell, 0);
    Expect(tab.has_value(), "the project's tab is laid out");
    return tab.has_value() && tab->dirty;
  }

  std::size_t NoteFailureToasts() {
    std::size_t count = 0;
    for (const auto& toast : TA::ActiveNotifications(shell)) {
      count += toast.key == workspace::TabCoordinator::NoteWriteFailureKey(note) ? 1 : 0;
    }
    return count;
  }
};

void TestAModifiedNoteIsNotUnsavedWorkButAModifiedSourceIs() {
  NotesFixture fixture;
  const std::size_t note_tab = fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("x");
  Expect(workspace::TabEntryIsDirty(fixture.Tab(note_tab)), "the note's buffer differs from its file");
  Expect(!workspace::TabCountsAsUnsaved(fixture.Tab(note_tab)), "but the note is not unsaved work");
  Expect(fixture.UnsavedTabs() == 0, "no tab is listed as unsaved");
  Expect(!fixture.UiShowsADirtyElement("tab"), "the note's tab shows no dirty dot");
  Expect(!fixture.ProjectTabDirty(), "and the project's tab shows none");

  const std::size_t source_tab = fixture.OpenTab(fixture.source);
  fixture.TypeAtStart("y");
  Expect(workspace::TabCountsAsUnsaved(fixture.Tab(source_tab)), "a modified source file is unsaved work");
  Expect(fixture.UnsavedTabs() == 1, "and it alone is listed as unsaved");
  Expect(fixture.UiShowsADirtyElement("tab"), "its tab shows the dirty dot");
  Expect(fixture.ProjectTabDirty(), "and so does the project's tab");
}

void TestANoteSavesItselfWithAutosaveOff() {
  NotesFixture fixture;
  const std::size_t source_tab = fixture.OpenTab(fixture.source);
  TA::MaybeArmAutosaveTimer(fixture.shell);
  fixture.TypeAtStart("y");
  TA::MaybeArmAutosaveTimer(fixture.shell);
  Expect(!TA::AutosaveArmed(fixture.shell), "typing in a source file with autosave off arms nothing");

  fixture.OpenTab(fixture.note);
  TA::MaybeArmAutosaveTimer(fixture.shell);
  fixture.TypeAtStart("call the bank ");
  TA::MaybeArmAutosaveTimer(fixture.shell);
  Expect(TA::AutosaveArmed(fixture.shell), "typing in a note arms the autosave");

  TA::ActivateTab(fixture.shell, source_tab);
  TA::MaybeArmAutosaveTimer(fixture.shell);
  Expect(TA::AutosaveArmed(fixture.shell), "switching to the source file keeps the note's autosave armed");

  TA::MaybeAutosaveDirtyTabs(fixture.shell, false);
  TA::SettleFileWrites(fixture.shell);
  Expect(ReadFile(fixture.note) == "call the bank first\n", "the note's file holds the typed text");
  Expect(workspace::TabCountsAsUnsaved(fixture.Tab(source_tab)) && ReadFile(fixture.source) == "int main;\n",
         "the source file is still unsaved and untouched");
}

void TestAFileInTheNotesThatIsNotANoteIsAnOrdinaryFile() {
  for (const std::string_view relative : {"attachments/clip.txt", "notes.md.txt", "old/x.md"}) {
    NotesFixture fixture;
    const std::string name(relative);
    const std::filesystem::path file = fixture.note.parent_path() / relative;
    WriteFile(file, "first\n");
    Expect(TA::SetSettingValue(fixture.shell, "editor.wrap", "off"), "the editor does not wrap");
    Expect(TA::SetSettingValue(fixture.shell, "editor.save.trim_trailing_whitespace", "true"), "trimming is on");
    const std::size_t tab = fixture.OpenTab(file);
    Expect(TA::TabDisplayTitle(fixture.shell, tab) == file.filename().string(),
           name + " keeps its whole file name: " + TA::TabDisplayTitle(fixture.shell, tab));
    Expect(!TA::ActiveEditor(fixture.shell).soft_wrap(), name + " follows the editor's wrap setting");
    fixture.TypeAtStart("typed  \n");
    TA::MaybeArmAutosaveTimer(fixture.shell);
    Expect(!TA::AutosaveArmed(fixture.shell), name + " does not save itself with autosave off");
    Expect(workspace::TabCountsAsUnsaved(fixture.Tab(tab)), name + " is unsaved work");
    Expect(fixture.UiShowsADirtyElement("tab"), name + "'s tab shows the unsaved dot");
    TA::RequestCloseTab(fixture.shell, tab);
    Expect(TA::DirtyPromptVisible(fixture.shell), "closing " + name + " asks first");
    Expect(ReadFile(file) == "first\n", name + " is untouched while the question is open");
    TA::ConfirmDirtyPrompt(fixture.shell, 0);
    Expect(ReadFile(file) == "typed\nfirst\n", name + " saved from the question gets the save-time fixes: " + ReadFile(file));
  }
}

void TestANoteIsWrittenAsTypedEvenWithSaveTransforms() {
  NotesFixture fixture;
  Expect(TA::SetSettingValue(fixture.shell, "editor.save.trim_trailing_whitespace", "true"), "trimming is on");
  const std::size_t note_tab = fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("line break  \n");
  Expect(TA::SaveTabDeferred(fixture.shell, note_tab), "an explicit save of the note");
  Expect(ReadFile(fixture.note) == "line break  \nfirst\n", "keeps the trailing spaces Markdown reads as a break");
}

void TestClosingAModifiedNoteWritesItWithoutAPrompt() {
  NotesFixture fixture;
  const std::size_t note_tab = fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("closed ");
  TA::RequestCloseTab(fixture.shell, note_tab);
  Expect(!TA::DirtyPromptVisible(fixture.shell), "closing the note asks nothing");
  TA::SettleFileWrites(fixture.shell);
  Expect(ReadFile(fixture.note) == "closed first\n", "the file holds the typed text");
  for (const workspace::TabEntry& tab : TA::OpenTabs(fixture.shell)) {
    Expect(tab.path != fixture.note, "and the note's tab is closed");
  }
}

void TestSwitchingProjectsWritesTheNoteFirst() {
  NotesFixture fixture;
  const std::filesystem::path other = fixture.temp_dir.path() / "other";
  WriteFile(other / "b.txt", "b\n");
  fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("switched ");
  Expect(TA::OpenProjectTab(fixture.shell, other, false, false), "another project opens and becomes current");
  Expect(ReadFile(fixture.note) == "switched first\n", "the note was written before the project was left");
  Expect(TA::SwitchProject(fixture.shell, 0), "switching back");
  Expect(!TA::ActiveEditor(fixture.shell).dirty(), "finds the note's buffer matching its file");
}

void TestClosingTheProjectWritesTheNoteWithoutAPrompt() {
  NotesFixture fixture;
  fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("project closed ");
  TA::RequestCloseProject(fixture.shell, 0);
  Expect(!TA::DirtyPromptVisible(fixture.shell), "closing the project asks nothing");
  Expect(ReadFile(fixture.note) == "project closed first\n", "the file holds the typed text");
}

void TestQuittingWritesTheNoteWithoutAPrompt() {
  NotesFixture fixture;
  fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("quit ");
  fixture.shell.RequestQuit();
  Expect(!TA::DirtyPromptVisible(fixture.shell), "quitting asks nothing");
  Expect(fixture.shell.ConsumeQuitRequested(), "the quit goes ahead");
  Expect(ReadFile(fixture.note) == "quit first\n", "the file holds the typed text");
}

void TestAFailedNoteWriteIsReportedOnceAndMakesTheNoteUnsavedUntilAWriteLands() {
  SwitchableGate gate;
  NotesFixture fixture;
  gate.fail = true;
  TA::SetProjectWriteGate(fixture.shell, gate);
  const std::size_t note_tab = fixture.OpenTab(fixture.note);
  fixture.TypeAtStart("a");
  TA::MaybeAutosaveDirtyTabs(fixture.shell, false);
  TA::SettleFileWrites(fixture.shell);
  Expect(gate.writes == 1, "the autosave tried to write the note");
  Expect(fixture.NoteFailureToasts() == 1, "one notification names the note");
  Expect(workspace::TabCountsAsUnsaved(fixture.Tab(note_tab)), "the note is now unsaved work");
  Expect(fixture.UiShowsADirtyElement("tab"), "its tab shows the dirty dot");

  fixture.TypeAtStart("b");
  TA::MaybeAutosaveDirtyTabs(fixture.shell, false);
  TA::SettleFileWrites(fixture.shell);
  Expect(gate.writes == 2 && fixture.NoteFailureToasts() == 1, "a second failed write adds no notification");

  TA::RequestCloseTab(fixture.shell, note_tab);
  Expect(TA::DirtyPromptVisible(fixture.shell), "closing the note now asks before discarding");
  TA::ConfirmDirtyPrompt(fixture.shell, 2);
  Expect(!TA::DirtyPromptVisible(fixture.shell) && TA::OpenTabs(fixture.shell).size() > note_tab, "cancelling keeps the tab");

  gate.fail = false;
  TA::MaybeAutosaveDirtyTabs(fixture.shell, false);
  TA::SettleFileWrites(fixture.shell);
  Expect(ReadFile(fixture.note) == "bafirst\n", "the next write lands the text");
  Expect(fixture.NoteFailureToasts() == 0, "and takes the notification away");
  Expect(!workspace::TabCountsAsUnsaved(fixture.Tab(note_tab)) && !fixture.UiShowsADirtyElement("tab"),
         "and the dirty dot");
  fixture.TypeAtStart("c");
  TA::RequestCloseTab(fixture.shell, note_tab);
  Expect(!TA::DirtyPromptVisible(fixture.shell), "and closing asks nothing again");
}

}

void RegisterNotesSaveTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesSave/AModifiedNoteIsNotUnsavedWorkButAModifiedSourceIs",
          TestAModifiedNoteIsNotUnsavedWorkButAModifiedSourceIs);
  AddTest(tests, "NotesSave/ANoteSavesItselfWithAutosaveOff", TestANoteSavesItselfWithAutosaveOff);
  AddTest(tests, "NotesSave/AFileInTheNotesThatIsNotANoteIsAnOrdinaryFile",
          TestAFileInTheNotesThatIsNotANoteIsAnOrdinaryFile);
  AddTest(tests, "NotesSave/ANoteIsWrittenAsTypedEvenWithSaveTransforms",
          TestANoteIsWrittenAsTypedEvenWithSaveTransforms);
  AddTest(tests, "NotesSave/ClosingAModifiedNoteWritesItWithoutAPrompt",
          TestClosingAModifiedNoteWritesItWithoutAPrompt);
  AddTest(tests, "NotesSave/SwitchingProjectsWritesTheNoteFirst", TestSwitchingProjectsWritesTheNoteFirst);
  AddTest(tests, "NotesSave/ClosingTheProjectWritesTheNoteWithoutAPrompt",
          TestClosingTheProjectWritesTheNoteWithoutAPrompt);
  AddTest(tests, "NotesSave/QuittingWritesTheNoteWithoutAPrompt", TestQuittingWritesTheNoteWithoutAPrompt);
  AddTest(tests, "NotesSave/AFailedNoteWriteIsReportedOnceAndMakesTheNoteUnsavedUntilAWriteLands",
          TestAFailedNoteWriteIsReportedOnceAndMakesTheNoteUnsavedUntilAWriteLands);
}

}
