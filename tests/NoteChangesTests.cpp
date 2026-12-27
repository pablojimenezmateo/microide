#include "TestSupport.h"
#include "support/DesktopTrash.h"

#include "platform/Trash.h"
#include "project/NoteChanges.h"
#include "project/NotesLibrary.h"

#include <functional>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

namespace notes = project::notes;

bool IsEmptyOrMissing(const std::filesystem::path& folder) {
  std::error_code error;
  return !std::filesystem::exists(folder, error) || std::filesystem::is_empty(folder, error);
}

struct TrashedPlan {
  DesktopTrash trash;
  TemporaryDirectory root;
  std::filesystem::path plan = root.path() / "Work" / "plan.md";
  std::filesystem::path picture = notes::AttachmentsFolder(root.path() / "Work") / "sketch.png";
  notes::TrashedNote trashed;

  TrashedPlan() {
    WriteFile(plan, "the plan\n");
    WriteFile(picture, "png bytes");
    trashed = notes::TrashNoteWithAttachments(plan, std::vector<std::string>{"sketch.png"}, std::bind_front(notes::TrashNote, platform::SystemTrashFolder()));
    Expect(trashed.result.ok && trashed.moved.size() == 2 && !std::filesystem::exists(plan) &&
               !std::filesystem::exists(picture),
           "the note and its attachment are in the trash, and what the trash returned for each is remembered");
  }
};

void TestATrashedNoteComesBackWithItsAttachments() {
  TrashedPlan deleted;
  const notes::RestoredFromTrash restored = notes::RestoreTrashed(deleted.trashed.moved);
  Expect(restored.ok() && ReadFile(deleted.plan) == "the plan\n" && ReadFile(deleted.picture) == "png bytes",
         "the note and its attachment are back where they were: " + restored.refusal);
  Expect(restored.changes.ops.empty() &&
             restored.changes.written == std::vector<std::filesystem::path>{deleted.plan, deleted.picture},
         "and each is an ordinary write for sync");
  Expect(IsEmptyOrMissing(deleted.trash.files) && IsEmptyOrMissing(deleted.trash.info),
         "nothing of them stays in the trash");
  Expect(notes::RestoreTrashed(deleted.trashed.moved).refusal == "it is no longer in the trash",
         "what was put back cannot be put back again");
}

void TestATrashedNoteIsNotPutBackOverANewOne() {
  TrashedPlan deleted;
  WriteFile(deleted.plan, "written since\n");
  const notes::RestoredFromTrash restored = notes::RestoreTrashed(deleted.trashed.moved);
  Expect(restored.refusal == "that name is taken again" && ReadFile(deleted.plan) == "written since\n" &&
             restored.changes.written.empty() && !std::filesystem::exists(deleted.picture),
         "a note written under the name since is left alone, and nothing is restored: " + restored.refusal);
  Expect(std::filesystem::exists(deleted.trashed.moved.front().trashed), "the deleted note stays in the trash");
}

void TestATrashedNoteEmptiedFromTheTrashIsRefused() {
  TrashedPlan deleted;
  std::filesystem::remove(deleted.trashed.moved.front().trashed);
  const notes::RestoredFromTrash restored = notes::RestoreTrashed(deleted.trashed.moved);
  Expect(restored.refusal == "it is no longer in the trash" && !std::filesystem::exists(deleted.plan) &&
             !std::filesystem::exists(deleted.picture),
         "a note no longer in the trash is refused, and its attachment is not put back alone");
  Expect(notes::RestoreTrashed({}).refusal == "it is no longer in the trash", "as is nothing at all");
}

void TestARestoreTheTrashCannotMakeIsRefusedWithItsReason() {
  TrashedPlan deleted;
  const std::filesystem::path work = deleted.plan.parent_path();
  std::filesystem::remove_all(work);
  WriteFile(work, "a file where the folder was");
  const notes::RestoredFromTrash restored = notes::RestoreTrashed(deleted.trashed.moved);
  Expect(!restored.ok() && restored.refusal != "that name is taken again" &&
             restored.refusal != "it is no longer in the trash" && restored.changes.written.empty() &&
             restored.changes.ops.empty(),
         "a restore the trash cannot make is refused with the trash's reason, and sync is told of nothing: " +
             restored.refusal);
  Expect(std::filesystem::exists(deleted.trashed.moved.front().trashed) &&
             std::filesystem::exists(deleted.trashed.moved.back().trashed) && ReadFile(work) == "a file where the folder was",
         "the note and its attachment stay in the trash");
}

void TestATrashedFolderComesBackWithEverythingInIt() {
  DesktopTrash trash;
  TemporaryDirectory root;
  const std::filesystem::path work = root.path() / "Work";
  WriteFile(work / "plan.md", "the plan\n");
  WriteFile(work / "Old" / "ideas.md", "ideas\n");
  WriteFile(notes::AttachmentsFolder(work) / "sketch.png", "png bytes");
  const platform::TrashOperationResult result = platform::MovePathToTrashFolder(platform::SystemTrashFolder(), work, work);
  Expect(result.ok && !std::filesystem::exists(work), "the folder is in the trash");
  const std::vector<platform::TrashedPath> moved = {notes::MovedToTrash(work, result)};
  const notes::RestoredFromTrash restored = notes::RestoreTrashed(moved);
  Expect(restored.ok() && ReadFile(work / "plan.md") == "the plan\n" && ReadFile(work / "Old" / "ideas.md") == "ideas\n" &&
             ReadFile(notes::AttachmentsFolder(work) / "sketch.png") == "png bytes",
         "the folder is back with its notes, folders and attachments: " + restored.refusal);
  std::vector<std::filesystem::path> written = restored.changes.written;
  std::ranges::sort(written);
  std::vector<std::filesystem::path> files = {work / "plan.md", work / "Old" / "ideas.md",
                                              notes::AttachmentsFolder(work) / "sketch.png"};
  std::ranges::sort(files);
  using TreeOp = project::FileWriteGate::TreeOp;
  Expect(written == files && !restored.changes.ops.empty() &&
             std::ranges::all_of(restored.changes.ops,
                                 [](const TreeOp& op) { return op.kind == TreeOp::Kind::CreateDirectory; }) &&
             restored.changes.ops.front().path == work,
         "sync is told of the folder, each folder in it and every file");
}

}

void RegisterNoteChangesTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NoteChanges/ATrashedNoteComesBackWithItsAttachments", TestATrashedNoteComesBackWithItsAttachments);
  AddTest(tests, "NoteChanges/ATrashedNoteIsNotPutBackOverANewOne", TestATrashedNoteIsNotPutBackOverANewOne);
  AddTest(tests, "NoteChanges/ATrashedNoteEmptiedFromTheTrashIsRefused", TestATrashedNoteEmptiedFromTheTrashIsRefused);
  AddTest(tests, "NoteChanges/ARestoreTheTrashCannotMakeIsRefusedWithItsReason",
          TestARestoreTheTrashCannotMakeIsRefusedWithItsReason);
  AddTest(tests, "NoteChanges/ATrashedFolderComesBackWithEverythingInIt", TestATrashedFolderComesBackWithEverythingInIt);
}

}
