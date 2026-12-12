#include "TestSupport.h"

#include "workspace/WorkspaceFileDrop.h"

#include <sys/types.h>
#include <sys/stat.h>

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::ApplyFileDrop;
using microide::workspace::FileDropAction;
using microide::workspace::FileDropOperations;
using microide::workspace::FileDropRequest;
using microide::workspace::ResolveFileDrop;
using microide::workspace::TerminalDropText;

void TestDroppedDirectoryOpensAsProject() {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "some-repo";
  std::filesystem::create_directories(dir);

  const FileDropRequest request = ResolveFileDrop(dir, false);
  Expect(request.action == FileDropAction::OpenProject,
         "dropping a directory should open it as the project");
  Expect(request.project_root == dir.lexically_normal(),
         "the dropped directory should become the project root");

  const FileDropRequest with_project = ResolveFileDrop(dir, true);
  Expect(with_project.action == FileDropAction::OpenProject,
         "dropping a directory should open it as the project even when one is open");
}

void TestDroppedFileWithProjectOpenOpensATab() {
  TemporaryDirectory temp;
  const std::filesystem::path file = temp.path() / "project" / "main.cpp";
  WriteFile(file, "int main() {}\n");

  const FileDropRequest request = ResolveFileDrop(file, true);
  Expect(request.action == FileDropAction::OpenFile,
         "dropping a file with a project open should open an editor tab");
  Expect(request.file_path == file.lexically_normal(), "the dropped file should be the tab path");
  Expect(request.project_root.empty(),
         "opening a tab should not re-point the project root");
}

void TestDroppedFileOutsideTheProjectStillOpensATab() {
  TemporaryDirectory temp;
  const std::filesystem::path outside = temp.path() / "elsewhere" / "notes.txt";
  WriteFile(outside, "notes\n");

  const FileDropRequest request = ResolveFileDrop(outside, true);
  Expect(request.action == FileDropAction::OpenFile,
         "a file outside the project root should still open as a tab");
}

void TestDroppedFileWithNoProjectOpensItsParentFirst() {
  TemporaryDirectory temp;
  const std::filesystem::path dir = temp.path() / "loose";
  const std::filesystem::path file = dir / "script.py";
  WriteFile(file, "print('hi')\n");

  const FileDropRequest request = ResolveFileDrop(file, false);
  Expect(request.action == FileDropAction::OpenProjectThenFile,
         "dropping a file with no project open should open its parent as the project");
  Expect(request.project_root == dir.lexically_normal(),
         "the file's parent directory should become the project root");
  Expect(request.file_path == file.lexically_normal(),
         "the dropped file should still be opened as a tab");
}

void TestDroppedPathThatDoesNotExistIsIgnored() {
  TemporaryDirectory temp;
  const FileDropRequest missing = ResolveFileDrop(temp.path() / "nope.txt", true);
  Expect(missing.action == FileDropAction::None, "a nonexistent path should be ignored");

  const FileDropRequest empty = ResolveFileDrop(std::filesystem::path{}, true);
  Expect(empty.action == FileDropAction::None, "an empty path should be ignored");
}

void TestAFileDroppedOnANoteResolvesToAnAttachment() {
  TemporaryDirectory temp;
  const std::filesystem::path note = temp.path() / "notes" / "general" / "plan.md";
  const std::filesystem::path image = temp.path() / "elsewhere" / "diagram.png";
  const std::filesystem::path pdf = temp.path() / "elsewhere" / "spec.pdf";
  WriteFile(image, "png");
  WriteFile(pdf, "pdf");
  for (const std::filesystem::path& dropped : {image, pdf}) {
    const FileDropRequest request = ResolveFileDrop(dropped, true, note);
    Expect(request.action == FileDropAction::AttachToNote, "a file dropped on a note attaches: " + dropped.string());
    Expect(request.file_path == dropped.lexically_normal() && request.note_path == note,
           "naming the dropped file and the note");
    Expect(request.project_root.empty(), "and opening no project");
  }
  const FileDropRequest no_project = ResolveFileDrop(image, false, note);
  Expect(no_project.action == FileDropAction::AttachToNote, "a note open with no project still attaches");

  const FileDropRequest on_source = ResolveFileDrop(image, true);
  Expect(on_source.action == FileDropAction::OpenFile && on_source.note_path.empty(),
         "the same file dropped on a source file's pane opens as before");
}

void TestAFolderDroppedOnANoteDoesNothing() {
  TemporaryDirectory temp;
  const std::filesystem::path folder = temp.path() / "repo";
  std::filesystem::create_directories(folder);
  const FileDropRequest request = ResolveFileDrop(folder, true, temp.path() / "notes" / "general" / "plan.md");
  Expect(request.action == FileDropAction::None && request.project_root.empty(),
         "a folder dropped on a note opens no project and attaches nothing");
  const FileDropRequest missing = ResolveFileDrop(temp.path() / "nope.png", true, temp.path() / "plan.md");
  Expect(missing.action == FileDropAction::None, "a missing file dropped on a note does nothing");
}

void TestApplyingAnAttachmentDropCallsOnlyTheAttach() {
  std::filesystem::path attached_source;
  std::filesystem::path attached_note;
  bool opened = false;
  const FileDropOperations operations{
      .open_project = [&](const std::filesystem::path&) { return opened = true; },
      .open_file = [&](const std::filesystem::path&) { opened = true; },
      .attach_to_note =
          [&](const std::filesystem::path& source, const std::filesystem::path& note) {
            attached_source = source;
            attached_note = note;
            return true;
          },
  };
  const FileDropRequest request{.action = FileDropAction::AttachToNote, .file_path = "/x/a.png", .note_path = "/n/plan.md"};
  Expect(ApplyFileDrop(request, operations), "the attachment drop is applied");
  Expect(attached_source == "/x/a.png" && attached_note == "/n/plan.md" && !opened,
         "through the attach operation alone");
  Expect(!ApplyFileDrop(request, FileDropOperations{}), "with no attach operation the drop is refused");
}

void TestDroppedDanglingSymlinkIsIgnored() {
  TemporaryDirectory temp;
  const std::filesystem::path link = temp.path() / "dangling";
  std::error_code ec;
  std::filesystem::create_symlink(temp.path() / "does-not-exist", link, ec);
  if (ec) {
    return;
  }

  const FileDropRequest request = ResolveFileDrop(link, true);
  Expect(request.action == FileDropAction::None, "a dangling symlink should be ignored");
}

void TestDroppedNonRegularFileIsIgnored() {
  TemporaryDirectory temp;
  const std::filesystem::path fifo = temp.path() / "pipe";
  if (mkfifo(fifo.c_str(), 0600) != 0) {
    return;
  }
  Expect(std::filesystem::exists(fifo), "the fifo fixture should exist, or this asserts nothing");

  const FileDropRequest request = ResolveFileDrop(fifo, true);
  Expect(request.action == FileDropAction::None, "a fifo should not be opened as a file");
}

void TestApplyFileDropDispatchesInOrder() {
  std::vector<std::string> calls;
  const FileDropOperations operations{
      .open_project =
          [&calls](const std::filesystem::path& root) {
            calls.push_back("project:" + root.filename().string());
            return true;
          },
      .open_file =
          [&calls](const std::filesystem::path& path) {
            calls.push_back("file:" + path.filename().string());
          },
  };

  Expect(ApplyFileDrop(FileDropRequest{.action = FileDropAction::OpenProjectThenFile,
                                       .project_root = "/tmp/root",
                                       .file_path = "/tmp/root/a.txt"},
                       operations),
         "a project-then-file drop should report handled");
  Expect(calls.size() == 2 && calls[0] == "project:root" && calls[1] == "file:a.txt",
         "the project must be opened before the file, or the tab lands in the old project");
}

void TestApplyFileDropStopsWhenTheProjectFailsToOpen() {
  bool opened_file = false;
  const FileDropOperations operations{
      .open_project = [](const std::filesystem::path&) { return false; },
      .open_file = [&opened_file](const std::filesystem::path&) { opened_file = true; },
  };

  Expect(!ApplyFileDrop(FileDropRequest{.action = FileDropAction::OpenProjectThenFile,
                                        .project_root = "/tmp/root",
                                        .file_path = "/tmp/root/a.txt"},
                        operations),
         "a failed project open should report unhandled");
  Expect(!opened_file, "no file should be opened after the project open failed");
}

void TestApplyFileDropIgnoresAnEmptyRequest() {
  bool touched = false;
  const FileDropOperations operations{
      .open_project = [&touched](const std::filesystem::path&) { touched = true; return true; },
      .open_file = [&touched](const std::filesystem::path&) { touched = true; },
  };
  Expect(!ApplyFileDrop(FileDropRequest{}, operations), "a None request should report unhandled");
  Expect(!touched, "a None request should call nothing");
}

void TestTerminalDropTextQuotesOnlyWhatAShellWouldSplit() {
  Expect(TerminalDropText("/home/me/shot-1.png") == "/home/me/shot-1.png ", "a plain path is typed as is");
  Expect(TerminalDropText("/home/me/Screenshot 2026.png") == "'/home/me/Screenshot 2026.png' ",
         "a space is quoted");
  Expect(TerminalDropText("/tmp/it's $HOME") == "'/tmp/it'\\''s $HOME' ",
         "a quote closes, escapes and reopens; $ stays literal: " + TerminalDropText("/tmp/it's $HOME"));
  Expect(TerminalDropText("/tmp/caf\xc3\xa9.txt") == "/tmp/caf\xc3\xa9.txt ", "UTF-8 needs no quoting");
}

}

void RegisterWorkspaceFileDropTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceFileDrop/TerminalDropTextQuotesOnlyWhatAShellWouldSplit",
          TestTerminalDropTextQuotesOnlyWhatAShellWouldSplit);
  AddTest(tests, "WorkspaceFileDrop/DirectoryOpensAsProject", TestDroppedDirectoryOpensAsProject);
  AddTest(tests, "WorkspaceFileDrop/AFileDroppedOnANoteResolvesToAnAttachment",
          TestAFileDroppedOnANoteResolvesToAnAttachment);
  AddTest(tests, "WorkspaceFileDrop/AFolderDroppedOnANoteDoesNothing", TestAFolderDroppedOnANoteDoesNothing);
  AddTest(tests, "WorkspaceFileDrop/ApplyingAnAttachmentDropCallsOnlyTheAttach",
          TestApplyingAnAttachmentDropCallsOnlyTheAttach);
  AddTest(tests, "WorkspaceFileDrop/FileWithProjectOpensATab",
          TestDroppedFileWithProjectOpenOpensATab);
  AddTest(tests, "WorkspaceFileDrop/FileOutsideProjectStillOpensATab",
          TestDroppedFileOutsideTheProjectStillOpensATab);
  AddTest(tests, "WorkspaceFileDrop/FileWithNoProjectOpensItsParentFirst",
          TestDroppedFileWithNoProjectOpensItsParentFirst);
  AddTest(tests, "WorkspaceFileDrop/NonexistentPathIsIgnored",
          TestDroppedPathThatDoesNotExistIsIgnored);
  AddTest(tests, "WorkspaceFileDrop/DanglingSymlinkIsIgnored", TestDroppedDanglingSymlinkIsIgnored);
  AddTest(tests, "WorkspaceFileDrop/NonRegularFileIsIgnored", TestDroppedNonRegularFileIsIgnored);
  AddTest(tests, "WorkspaceFileDrop/ApplyDispatchesInOrder", TestApplyFileDropDispatchesInOrder);
  AddTest(tests, "WorkspaceFileDrop/ApplyStopsWhenProjectFails",
          TestApplyFileDropStopsWhenTheProjectFailsToOpen);
  AddTest(tests, "WorkspaceFileDrop/ApplyIgnoresEmptyRequest", TestApplyFileDropIgnoresAnEmptyRequest);
}

}
