#include "TestSupport.h"

#include "editor/TextViewport.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "project/FileWriteGate.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::project::FileWriteGate;
using microide::project::LocalFileWriteGate;

void ForceDistinctModificationTime(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::last_write_time(
      path, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2), error);
}

void TestLocalGateWritesAndReportsTheSignature() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "note.txt";

  const FileWriteGate::Result created =
      LocalFileWriteGate().WriteText(file, "one\n", project::WriteExpectation::Anything(), FileWriteGate::Signature::Capture);
  Expect(created.ok, "the gate writes a file that did not exist");
  Expect(ReadFile(file) == "one\n", "the gate writes the text it was given");
  Expect(created.signature.exists, "the returned signature describes an existing file");
  Expect(created.signature.SameStatAs(util::StatFileSignature(file)),
         "the gate's signature matches the file it just wrote");

  const FileWriteGate::Result replaced =
      LocalFileWriteGate().WriteText(file, "two two\n", project::WriteExpectation::Anything(), FileWriteGate::Signature::Capture);
  Expect(replaced.ok && ReadFile(file) == "two two\n", "the gate replaces existing contents");
  Expect(!replaced.signature.SameContentAs(created.signature),
         "a write that changed the file reports a different signature");
}

void TestLocalGateReportsFailureWithoutTouchingTheFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path directory = temp_dir.path() / "not-a-file";
  std::filesystem::create_directories(directory);

  const FileWriteGate::Result result =
      LocalFileWriteGate().WriteText(directory, "x\n", project::WriteExpectation::Anything(), FileWriteGate::Signature::Capture);
  Expect(!result.ok, "writing over a directory must fail");
  Expect(!result.signature.exists,
         "a failed write reports no signature: the caller's existing one still describes "
         "what is on disk");
  Expect(std::filesystem::is_directory(directory), "the failed write left the path alone");
}

void TestEditorSaveRecordsTheGatesSignature() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "buffer.txt";
  WriteFile(file, "original\n");

  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  viewport.InsertText("edited ");
  Expect(viewport.dirty(), "the buffer is dirty before saving");
  Expect(viewport.Save(microide::project::LocalFileWriteGate()), "the save succeeds through the gate");

  Expect(ReadFile(file) == "edited original\n", "the save wrote through the gate");
  Expect(!viewport.dirty(), "a saved buffer is clean");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::None,
         "the signature recorded from the gate matches the file on disk, so the very "
         "next conflict check does not report the save as an external change");
}

void TestASaveWhereNoFileWasNeverReplacesOneThatAppeared() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path original = temp_dir.path() / "original.txt";
  const std::filesystem::path file = temp_dir.path() / "new.txt";
  WriteFile(original, "mine\n");
  editor::TextViewport viewport;
  Expect(viewport.OpenFile(original), "the fixture opens");
  viewport.RebindToPath(file);
  WriteFile(file, "theirs\n");
  std::error_code error;
  project::FileWriteGate& gate = LocalFileWriteGate();
  Expect(!viewport.Save(gate, &error), "the save is refused");
  Expect(error == std::errc::file_exists, "because a file appeared there: " + error.message());
  Expect(ReadFile(file) == "theirs\n", "and that file is untouched");

  std::filesystem::remove(file);
  Expect(viewport.Save(gate, &error), "with the name free again, it saves: " + error.message());
  Expect(ReadFile(file) == "mine\n", "and creates the file: '" + ReadFile(file) + "'");
  Expect(ReadFile(original) == "mine\n", "the original is left as it was");
  viewport.InsertText("more ");
  Expect(viewport.Save(gate, &error), "the next save replaces its own file: " + error.message());
}

void TestIdenticalRewriteIsNotADiskConflict() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "touched.txt";
  WriteFile(file, "same bytes\n");

  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::None,
         "an untouched file is not a conflict");

  WriteFile(file, "same bytes\n");
  ForceDistinctModificationTime(file);
  Expect(!util::StatFileSignature(file).SameStatAs(viewport.disk_signature()),
         "the fixture must actually move the stat, or this test proves nothing");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::None,
         "a byte-identical rewrite is not a disk conflict");

  Expect(util::StatFileSignature(file).SameStatAs(viewport.disk_signature()),
         "a confirmed-unchanged file is re-baselined to the new stat");
}

void TestSameTickRewriteIsStillADiskConflict() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "racy.txt";
  WriteFile(file, "same bytes\n");
  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  const auto opened_mtime = std::filesystem::last_write_time(file);
  WriteFile(file, "SAME BYTES\n");
  std::filesystem::last_write_time(file, opened_mtime);
  Expect(util::StatFileSignature(file).SameStatAs(viewport.disk_signature()),
         "the fixture leaves the stat exactly as it was, or this test proves nothing");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::Changed,
         "a same-tick, same-size rewrite is still a conflict");
}

void TestAReadThatRacedAWriterIsNotTheFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "streamed.txt";
  std::string whole;
  for (int i = 0; i < 2000; ++i) {
    whole += std::to_string(i) + " the quick brown fox\n";
  }
  WriteFile(file, whole);
  std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) - std::chrono::seconds(30));
  editor::TextViewport viewport;
  Expect(viewport.AdoptFileContent(file, whole.substr(0, whole.size() / 2)), "the prefix the read got loads");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::Changed,
         "the file on disk is not what the buffer read: it changed");
}

void TestRealEditIsStillADiskConflict() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "edited.txt";
  WriteFile(file, "same bytes\n");

  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  WriteFile(file, "SAME BYTES\n");
  ForceDistinctModificationTime(file);
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::Changed,
         "a same-length content change is still a conflict");

  WriteFile(file, "much longer content than before\n");
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::Changed,
         "a different-length change is still a conflict");
}

void TestSaveRecordsContentSoTheNextCheckIsClean() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "saved.txt";
  WriteFile(file, "before\n");

  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  viewport.InsertText("after ");
  Expect(viewport.Save(microide::project::LocalFileWriteGate()), "the save succeeds");
  Expect(viewport.disk_signature().has_content_hash,
         "a save records the content it wrote, not just a stat");

  WriteFile(file, ReadFile(file));
  ForceDistinctModificationTime(file);
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::None,
         "the hash recorded by the save answers the next identical rewrite too");
}

void TestIdenticalRewriteIsNotAConflictForADirtyBuffer() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "dirty.txt";
  WriteFile(file, "same bytes\n");

  editor::TextViewport viewport;
  Expect(viewport.OpenFile(file), "the fixture file opens");
  viewport.InsertText("unsaved edit ");
  Expect(viewport.dirty(), "the buffer differs from the file, which is the point");

  WriteFile(file, "same bytes\n");
  ForceDistinctModificationTime(file);
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::None,
         "a byte-identical rewrite is not a conflict even though the dirty buffer "
         "differs from the file");

  WriteFile(file, "SAME BYTES\n");
  ForceDistinctModificationTime(file);
  Expect(viewport.DetectDiskConflict() == editor::TextViewport::DiskConflict::Changed,
         "a real external edit still conflicts with a dirty buffer");
}

void TestGateSkipsTheSignatureStatByDefault() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "bulk.txt";

  const FileWriteGate::Result written = LocalFileWriteGate().WriteText(file, "bulk\n", project::WriteExpectation::Anything());
  Expect(written.ok && ReadFile(file) == "bulk\n", "the write still happens");
  Expect(!written.signature.exists,
         "a caller that did not ask for the signature does not pay for the stat");
}

class RecordingGate final : public FileWriteGate {
 public:
  std::vector<std::filesystem::path> writes;
  Result WriteText(const std::filesystem::path& path, std::string_view text, const project::WriteExpectation& expect,
                   Signature signature) override {
    writes.push_back(path);
    return LocalFileWriteGate().WriteText(path, text, expect, signature);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    LocalFileWriteGate().DisposeStaged(staged);
  }
};

void TestAnEditorSaveGoesThroughTheProjectsGateEvenAfterAReload() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  WriteFile(file, "one\n");

  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  RecordingGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  Expect(TA::SaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "save it");
  Expect(gate.writes.size() == 1 && gate.writes.front() == file,
         "the save went through the project's gate");

  WriteFile(file, "changed on disk\n");
  TA::ReloadCleanEditorTabsForPath(shell, file);
  Expect(TA::ActiveEditor(shell).lines().LineView(0) == "changed on disk",
         "the clean buffer was reloaded — its viewport replaced");
  Expect(TA::HandleTextInput(shell, "y"), "edit again");
  Expect(TA::SaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "save again");
  Expect(gate.writes.size() == 2,
         "and the save after the reload still went through the project's gate");
}

class HeldGate final : public FileWriteGate {
 public:
  std::promise<void> entered;
  std::promise<void> release;
  Result WriteText(const std::filesystem::path& path, std::string_view text, const project::WriteExpectation& expect,
                   Signature signature) override {
    entered.set_value();
    release.get_future().wait();
    return LocalFileWriteGate().WriteText(path, text, expect, signature);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    LocalFileWriteGate().DisposeStaged(staged);
  }
};

enum class TabMeanwhile { Shown, Behind, Closed };

void ExpectALateSaveLeavesAnUnseenChangeAlone(TabMeanwhile tab) {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  const std::filesystem::path other = root / "other.txt";
  WriteFile(file, "one\n");
  WriteFile(other, "other\n");

  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  HeldGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "mine "), "edit it");
  const std::size_t saved_tab = TA::GroupActiveTabIndex(shell, 0);
  Expect(TA::BeginSaveTab(shell, saved_tab), "the save passes its check and starts");
  gate.entered.get_future().wait();
  WriteFile(file, "written by someone else\n");
  if (tab == TabMeanwhile::Behind) {
    Expect(TA::OpenFileInNewTab(shell, other), "another file is opened over it");
  } else if (tab == TabMeanwhile::Closed) {
    TA::CloseTabDuringItsSave(shell, saved_tab);
  }
  gate.release.set_value();
  TA::SettleFileWrites(shell);

  Expect(ReadFile(file) == "written by someone else\n", "the late write leaves the change alone: " + ReadFile(file));
  if (tab == TabMeanwhile::Closed) {
    Expect(std::ranges::any_of(TA::ActiveNotifications(shell),
                               [](const auto& shown) { return shown.message.find("changed on disk") != std::string::npos; }),
           "with the tab gone, a notice says that the save did not happen");
    return;
  }
  Expect(TA::HasExternalChangeBanner(shell, file), "the banner says that the file changed");
  if (tab == TabMeanwhile::Behind) {
    (void)TA::OpenFile(shell, file);
  }
  Expect(TA::ActiveEditor(shell).dirty() && TA::ActiveEditor(shell).lines().LineView(0) == "mine one",
         "and the edit is still in the buffer, unsaved");
}

void TestALateSaveLeavesAnUnseenChangeAlone() {
  ExpectALateSaveLeavesAnUnseenChangeAlone(TabMeanwhile::Shown);
  ExpectALateSaveLeavesAnUnseenChangeAlone(TabMeanwhile::Behind);
  ExpectALateSaveLeavesAnUnseenChangeAlone(TabMeanwhile::Closed);
}

void TestKeepingMyEditsCoversOnlyTheChangeThatWasShown() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  WriteFile(file, "one\n");
  HeldGate gate;
  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "mine "), "edit it");
  const std::size_t tab = TA::GroupActiveTabIndex(shell, 0);

  WriteFile(file, "first change\n");
  Expect(!TA::SaveTab(shell, tab) && TA::HasExternalChangeBanner(shell, file), "the save is refused for the first change");
  TA::EditorBannerKeepMyEdits(shell, file);
  Expect(TA::BeginSaveTab(shell, tab), "kept over it, the save starts");
  gate.entered.get_future().wait();
  WriteFile(file, "second change, longer\n");
  gate.release.set_value();
  TA::SettleFileWrites(shell);

  Expect(ReadFile(file) == "second change, longer\n", "the second change is not replaced: " + ReadFile(file));
  Expect(TA::HasExternalChangeBanner(shell, file) && TA::ActiveEditor(shell).dirty(),
         "the banner is back and the edit is still unsaved");

  TA::SetProjectWriteGate(shell, LocalFileWriteGate());
  Expect(!TA::SaveTab(shell, tab), "saving again without an answer is refused too");
  TA::EditorBannerKeepMyEdits(shell, file);
  Expect(TA::SaveTab(shell, tab) && ReadFile(file) == "mine one\n", "kept over the second change, it is saved");
}

void TestSeenContentIsWrittenOverAndUnseenIsNot() {
  using project::WriteExpectation;
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "a.txt";
  const std::filesystem::path link = temp_dir.path() / "link.txt";
  FileWriteGate& gate = LocalFileWriteGate();
  const auto capture = FileWriteGate::Signature::Capture;
  const util::FileSignature one = gate.WriteText(file, "one\n", WriteExpectation::NoFile(), capture).signature;
  std::filesystem::create_symlink(file, link);

  WriteFile(file, "one\n");
  ForceDistinctModificationTime(file);
  const FileWriteGate::Result touched = gate.WriteText(file, "two\n", WriteExpectation::Seen({one}), capture);
  Expect(touched.ok, "a touched file that still holds the seen bytes is written over: " + touched.error.message());

  WriteFile(file, "six\n");
  ForceDistinctModificationTime(file);
  const FileWriteGate::Result through_link =
      gate.WriteText(link, "ten\n", WriteExpectation::Seen({touched.signature}), capture);
  Expect(!through_link.ok && through_link.error == project::ChangedUnseenError() && ReadFile(file) == "six\n",
         "other bytes of the same size are not, through a link either");
  Expect(!gate.WriteText(file, "ten\n", WriteExpectation::NoFile()).ok && ReadFile(file) == "six\n",
         "a new file never replaces one");
  Expect(gate.WriteText(file, "ten\n", WriteExpectation::Anything()).ok && ReadFile(file) == "ten\n",
         "a writer that says Anything replaces it");
  std::filesystem::remove(file);
  Expect(gate.WriteText(file, "back\n", WriteExpectation::Seen({one})).ok && ReadFile(file) == "back\n",
         "a file that is gone is made again");
}

void TestThePersistenceQueryCountsAnEditorSaveUntilItsWriteLands() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  WriteFile(file, "one\n");

  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  HeldGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  const auto in_flight = [&shell] { return TA::ControlQuery(shell, "persistence")["fileWritesInFlight"].AsInt(); };
  TA::SettleFileWrites(shell);
  Expect(in_flight() == 0, "nothing is being written before the save, once the start's own file work has landed");
  Expect(TA::BeginSaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "the save starts");
  gate.entered.get_future().wait();
  Expect(in_flight() == 1, "the save counts while the write thread is still inside it");
  gate.release.set_value();
  TA::SettleFileWrites(shell);
  Expect(in_flight() == 0, "and no longer once the write has landed");
  Expect(ReadFile(file) == "xone\n", "the save wrote the edit, got: " + ReadFile(file));
}

class CountingHeldGate final : public FileWriteGate {
 public:
  std::atomic<int> writes{0};
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  Result WriteText(const std::filesystem::path& path, std::string_view text, const project::WriteExpectation& expect,
                   Signature signature) override {
    writes.fetch_add(1);
    released.wait();
    return LocalFileWriteGate().WriteText(path, text, expect, signature);
  }
  TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override {
    return LocalFileWriteGate().ApplyTreeOps(ops);
  }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override {
    LocalFileWriteGate().DisposeStaged(staged);
  }
};

void TestAskingToSaveARevisionAlreadyBeingWrittenWaitsForThatWrite() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  WriteFile(file, "one\n");

  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  CountingHeldGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  const std::size_t tab = TA::GroupActiveTabIndex(shell, 0);
  Expect(TA::BeginSaveTab(shell, tab), "the save starts");
  for (int again = 0; again < 3; ++again) {
    Expect(TA::BeginSaveTab(shell, tab), "asking again while it is written is not a failure");
  }
  gate.release.set_value();
  TA::SettleFileWrites(shell);
  Expect(gate.writes.load() == 1,
         "the unchanged revision is written once, not once per request; writes: " +
             std::to_string(gate.writes.load()));
  Expect(!TA::ActiveEditor(shell).dirty(), "that one write saved the buffer");

  Expect(TA::HandleTextInput(shell, "y"), "edit again");
  Expect(TA::BeginSaveTab(shell, tab), "a save of the new revision starts");
  TA::SettleFileWrites(shell);
  Expect(gate.writes.load() == 2, "a new revision is written again");
  Expect(ReadFile(file) == "xyone\n", "the file holds both edits, got: " + ReadFile(file));
}

void TestSavingADiffsSideDoesNotWaitForAnotherFilesWrite() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "repo";
  const std::filesystem::path big = root / "big.txt";
  const std::filesystem::path notes = root / "notes.txt";
  WriteFile(big, "big\n");
  WriteFile(notes, "base\n");
  InitializeGitRepo(root);
  CommitAll(root, "base", "base");
  WriteFile(notes, "changed\n");

  WorkspaceShell shell;
  Expect(TA::OpenProjectTab(shell, root, false, false), "the project opens");
  CountingHeldGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, big), "open the big file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  Expect(TA::BeginSaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "its write starts and is held");
  Expect(TA::OpenWorkingTreeComparison(shell, notes, "HEAD", "HEAD"), "the diff opens");
  Expect(TA::ActiveCompare(shell).right_editable, "the diff's working-tree side is editable");
  TA::ActiveCompare(shell).right_viewport.InsertText("mine ");

  constexpr auto kHeld = std::chrono::milliseconds(600);
  std::thread releaser([&gate, kHeld] {
    std::this_thread::sleep_for(kHeld);
    gate.release.set_value();
  });
  const auto started = std::chrono::steady_clock::now();
  const bool saved = TA::BeginSaveTab(shell, TA::ActiveTabIndex(shell));
  const auto waited = std::chrono::steady_clock::now() - started;
  releaser.join();
  Expect(saved, "the diff's side starts saving");
  Expect(waited < kHeld / 2, "saving the diff's side waits for no other file's write; it waited " +
                                 std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()) +
                                 " ms");
  TA::SettleFileWrites(shell);
  Expect(ReadFile(notes) == "mine changed\n", "the diff's side is on disk, got: " + ReadFile(notes));
  Expect(!TA::ActiveCompare(shell).right_viewport.dirty(), "and the diff's side is clean");
  Expect(ReadFile(big) == "xbig\n", "the big file's held write landed too, got: " + ReadFile(big));
}

void TestSavingAMergeResultDoesNotWaitForAnotherFilesWrite() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path big = root / "big.txt";
  const std::filesystem::path output = root / "merged.txt";
  const std::filesystem::path base = temp_dir.path() / "base.txt";
  const std::filesystem::path incoming = temp_dir.path() / "incoming.txt";
  WriteFile(big, "big\n");
  WriteFile(output, "<<<<<<< HEAD\nours\n=======\ntheirs\n>>>>>>> feature\n");
  WriteFile(base, "base\n");
  WriteFile(incoming, "theirs\n");

  WorkspaceShell shell;
  Expect(TA::OpenProjectTab(shell, root, false, false), "the project opens");
  CountingHeldGate gate;
  TA::SetProjectWriteGate(shell, gate);
  Expect(TA::OpenFileInNewTab(shell, big), "open the big file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  Expect(TA::BeginSaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "its write starts and is held");
  Expect(TA::OpenMergeEditor(shell, base, incoming, output, output), "the merge opens");
  TA::ActiveMerge(shell).result_viewport.InsertText("resolving ");
  const std::string resolved = TA::ActiveMerge(shell).result_viewport.SerializeDocumentText();

  constexpr auto kHeld = std::chrono::milliseconds(600);
  std::thread releaser([&gate, kHeld] {
    std::this_thread::sleep_for(kHeld);
    gate.release.set_value();
  });
  const auto started = std::chrono::steady_clock::now();
  const bool saved = TA::BeginSaveTab(shell, TA::ActiveTabIndex(shell));
  const auto waited = std::chrono::steady_clock::now() - started;
  releaser.join();
  Expect(saved, "the merge result starts saving");
  Expect(waited < kHeld / 2, "saving the merge result waits for no other file's write; it waited " +
                                 std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()) +
                                 " ms");
  TA::SettleFileWrites(shell);
  const auto& merge = TA::ActiveMerge(shell);
  Expect(ReadFile(output) == resolved, "the merge result is on disk, got: " + ReadFile(output));
  Expect(!merge.result_viewport.dirty(), "and the merge result is clean");
  Expect(merge.persisted_output_baseline == resolved, "its baseline is what was written");
  Expect(!merge.external_result_stale, "its own write is not an outside change");
}

void TestReloadingIdenticalContentKeepsTheEditHistory() {
  using microide::workspace::WorkspaceShell;
  using TA = WorkspaceShell::TestAccess;
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path file = root / "note.txt";
  WriteFile(file, "one\n");

  WorkspaceShell shell;
  TA::SetProjectRoot(shell, root);
  Expect(TA::OpenFileInNewTab(shell, file), "open the file");
  Expect(TA::HandleTextInput(shell, "x"), "edit it");
  Expect(TA::SaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "save the edit");
  Expect(TA::ExecuteAction(shell, WorkspaceShell::ActionId::Undo, {}), "undo it");
  Expect(TA::SaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "save the undo");
  Expect(ReadFile(file) == "one\n", "the file holds the undone text");

  TA::ReloadCleanEditorTabsForPath(shell, file);
  Expect(TA::ExecuteAction(shell, WorkspaceShell::ActionId::Redo, {}), "redo");
  Expect(TA::ActiveEditor(shell).lines().LineView(0) == "xone",
         "a reload of identical bytes must keep the redo history");

  Expect(TA::SaveTab(shell, TA::GroupActiveTabIndex(shell, 0)), "save the redo");
  WriteFile(file, "changed on disk\n");
  TA::ReloadCleanEditorTabsForPath(shell, file);
  Expect(TA::ActiveEditor(shell).lines().LineView(0) == "changed on disk",
         "a file that really changed is reloaded");
}

void TestFileWriteGateRefusesANameWithANul() {
  TemporaryDirectory temp;
  FileWriteGate& gate = LocalFileWriteGate();
  const std::filesystem::path cut = temp.path() / "echo";
  const std::filesystem::path named = temp.path() / std::string("echo\0tail", 9);
  const auto written = gate.WriteText(named, "x\n", project::WriteExpectation::Anything());
  Expect(!written.ok, "a write to a name with a NUL is refused");
  Expect(!std::filesystem::exists(cut), "and nothing is written under the name cut short at it");
  WriteFile(temp.path() / "a.txt", "a\n");
  const std::vector<FileWriteGate::TreeOp> rename = {FileWriteGate::TreeOp{
      .kind = FileWriteGate::TreeOp::Kind::Rename, .path = temp.path() / "a.txt", .new_path = named}};
  const auto renamed = gate.ApplyTreeOps(rename);
  Expect(!renamed.ok && renamed.error_message.find("NUL") != std::string::npos,
         "a rename to such a name is refused, saying why: " + renamed.error_message);
  Expect(std::filesystem::exists(temp.path() / "a.txt") && !std::filesystem::exists(cut),
         "and the file stays where it was");
}

}

void RegisterFileWriteGateTests(std::vector<TestCase>& tests) {
  AddTest(tests, "FileWriteGate/RefusesANameWithANul", TestFileWriteGateRefusesANameWithANul);
  AddTest(tests, "FileWriteGate/AReadThatRacedAWriterIsNotTheFile", TestAReadThatRacedAWriterIsNotTheFile);
  AddTest(tests, "FileWriteGate/SameTickRewriteIsStillADiskConflict",
          TestSameTickRewriteIsStillADiskConflict);
  AddTest(tests, "FileWriteGate/LocalGateWritesAndReportsTheSignature",
          TestLocalGateWritesAndReportsTheSignature);
  AddTest(tests, "FileWriteGate/LocalGateReportsFailureWithoutTouchingTheFile",
          TestLocalGateReportsFailureWithoutTouchingTheFile);
  AddTest(tests, "FileWriteGate/EditorSaveRecordsTheGatesSignature",
          TestEditorSaveRecordsTheGatesSignature);
  AddTest(tests, "FileWriteGate/ASaveWhereNoFileWasNeverReplacesOneThatAppeared",
          TestASaveWhereNoFileWasNeverReplacesOneThatAppeared);
  AddTest(tests, "FileWriteGate/IdenticalRewriteIsNotADiskConflict",
          TestIdenticalRewriteIsNotADiskConflict);
  AddTest(tests, "FileWriteGate/RealEditIsStillADiskConflict",
          TestRealEditIsStillADiskConflict);
  AddTest(tests, "FileWriteGate/SaveRecordsContentSoTheNextCheckIsClean",
          TestSaveRecordsContentSoTheNextCheckIsClean);
  AddTest(tests, "FileWriteGate/IdenticalRewriteIsNotAConflictForADirtyBuffer",
          TestIdenticalRewriteIsNotAConflictForADirtyBuffer);
  AddTest(tests, "FileWriteGate/ReloadingIdenticalContentKeepsTheEditHistory",
          TestReloadingIdenticalContentKeepsTheEditHistory);
  AddTest(tests, "FileWriteGate/AnEditorSaveGoesThroughTheProjectsGateEvenAfterAReload",
          TestAnEditorSaveGoesThroughTheProjectsGateEvenAfterAReload);
  AddTest(tests, "FileWriteGate/ThePersistenceQueryCountsAnEditorSaveUntilItsWriteLands",
          TestThePersistenceQueryCountsAnEditorSaveUntilItsWriteLands);
  AddTest(tests, "FileWriteGate/SavingAMergeResultDoesNotWaitForAnotherFilesWrite",
          TestSavingAMergeResultDoesNotWaitForAnotherFilesWrite);
  AddTest(tests, "FileWriteGate/SavingADiffsSideDoesNotWaitForAnotherFilesWrite",
          TestSavingADiffsSideDoesNotWaitForAnotherFilesWrite);
  AddTest(tests, "FileWriteGate/AskingToSaveARevisionAlreadyBeingWrittenWaitsForThatWrite",
          TestAskingToSaveARevisionAlreadyBeingWrittenWaitsForThatWrite);
  AddTest(tests, "FileWriteGate/ALateSaveLeavesAnUnseenChangeAlone", TestALateSaveLeavesAnUnseenChangeAlone);
  AddTest(tests, "FileWriteGate/KeepingMyEditsCoversOnlyTheChangeThatWasShown",
          TestKeepingMyEditsCoversOnlyTheChangeThatWasShown);
  AddTest(tests, "FileWriteGate/SeenContentIsWrittenOverAndUnseenIsNot", TestSeenContentIsWrittenOverAndUnseenIsNot);
  AddTest(tests, "FileWriteGate/GateSkipsTheSignatureStatByDefault",
          TestGateSkipsTheSignatureStatByDefault);
}

}
