#include "TestRunner.h"
#include "TestSupport.h"

#include "project/NotesLibrary.h"
#include "support/ScopedFileSizeLimit.h"
#include "util/CrashPoint.h"
#include "util/DurableFile.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using notes::AttachmentOrigin;
using notes::NameRefusal;
using notes::NoteEntry;

const std::filesystem::path kRoot = "/home/u/.local/share/microide/notes";

std::vector<std::string> FilesIn(const std::filesystem::path& folder) {
  std::vector<std::string> names;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
    names.push_back(entry.path().filename().string());
  }
  std::ranges::sort(names);
  return names;
}

void SetModified(const std::filesystem::path& path, std::filesystem::file_time_type base,
                 std::chrono::seconds offset) {
  std::filesystem::last_write_time(path, base + offset);
}

std::span<const std::byte> BytesOf(std::string_view text) {
  return std::as_bytes(std::span<const char>(text.data(), text.size()));
}

std::vector<std::string> FolderNames(const notes::FolderListing& listing) {
  std::vector<std::string> names;
  for (const notes::FolderEntry& entry : listing.folders) {
    names.push_back(entry.name);
  }
  return names;
}

std::vector<std::string> NoteNames(const notes::FolderListing& listing) {
  std::vector<std::string> names;
  for (const NoteEntry& entry : listing.notes) {
    names.push_back(entry.name);
  }
  return names;
}

notes::FolderListing ListingOf(std::vector<std::string> folders, std::vector<std::string> note_names) {
  notes::FolderListing listing;
  for (std::string& name : folders) {
    listing.folders.push_back(notes::FolderEntry{.name = std::move(name)});
  }
  for (std::string& name : note_names) {
    listing.notes.push_back(NoteEntry{.name = std::move(name), .modified = {}});
  }
  return listing;
}

void TestFolderPathsAndNotePaths() {
  Expect(notes::FolderPath(kRoot, "") == kRoot, "the root folder is the notes root");
  Expect(notes::FolderPath(kRoot, "Work/Clients") == kRoot / "Work" / "Clients", "a folder path is under the root");
  Expect(notes::FolderPath({}, "Work").empty(), "no notes root means no folder");
  Expect(notes::NotePath(kRoot / "Work", "plan") == kRoot / "Work" / "plan.md", "a note is <name>.md");
  Expect(notes::NotePath(kRoot, "notes") == kRoot / "notes.md", "a root note sits in the root");
  Expect(notes::AttachmentsFolder(kRoot / "Work") == kRoot / "Work" / "attachments",
         "attachments sit in the note's folder");
}

void TestANoteIsAMarkdownFileInAVisibleFolderAtAnyDepth() {
  Expect(notes::IsNoteFileName("plan.md") && !notes::IsNoteFileName("notes.md.txt") &&
             !notes::IsNoteFileName(".hidden.md") && !notes::IsNoteFileName(".md") && !notes::IsNoteFileName("old/x.md"),
         "a note's file name is a visible <name>.md");
  Expect(notes::IsNote(kRoot / "notes.md", kRoot), "a note may sit at the root");
  Expect(notes::IsNote(kRoot / "Work" / "Clients" / "acme.md", kRoot), "a note in a nested folder is a note");
  Expect(notes::IsNote(kRoot / "Work" / "old" / ".." / "plan.md", kRoot), "a path is normalised first");
  Expect(notes::IsNote(kRoot / "x.md" / "y.md", kRoot), "a folder whose name ends in .md is still a folder");
  Expect(!notes::IsNote(kRoot / "attachments" / "readme.md", kRoot), "a file among the root's attachments is not");
  Expect(!notes::IsNote(kRoot / "Work" / "attachments" / "readme.md", kRoot), "nor among a folder's attachments");
  Expect(!notes::IsNote(kRoot / ".reminders" / "Work" / "plan.md", kRoot), "a hidden folder holds no notes");
  Expect(!notes::IsNote(kRoot / ".sync" / "x.md", kRoot), "the sync folder holds no notes");
  Expect(!notes::IsNote(kRoot / "Work" / ".old" / "x.md", kRoot), "a hidden folder at any depth holds no notes");
  Expect(!notes::IsNote(kRoot / "Work" / ".hidden.md", kRoot), "a hidden file is not a note");
  Expect(!notes::IsNote(kRoot / "Work" / "notes.md.txt", kRoot), "a file named past .md is not a note");
  Expect(!notes::IsNote(kRoot / "Work", kRoot), "a folder is not a note");
  Expect(!notes::IsNote(kRoot, kRoot), "the root is not a note");
  Expect(!notes::IsNote("/home/u/src/app/README.md", kRoot), "a project file is not a note");
  Expect(!notes::IsNote("/home/u/.local/share/microide/notes-old/plan.md", kRoot),
         "a folder that only shares a prefix with the root is not notes");
  Expect(!notes::IsNote(kRoot / "Work" / ".." / ".." / "x.md", kRoot), "a path that climbs out is not a note");
  Expect(!notes::IsNote("Work/plan.md", kRoot), "a relative path is never a note");
  Expect(notes::IsNote(kRoot / "plan.md", "/home/u/.local/share/microide/notes/"),
         "a trailing separator on the root changes nothing");
  Expect(!notes::IsNote(kRoot / "plan.md", {}), "no root recognises nothing");
}

void TestTheFolderOfANoteAndOfAFolder() {
  Expect(notes::NoteFolderOf(kRoot / "notes.md", kRoot) == std::optional<std::string>(""),
         "a root note's folder is the root");
  Expect(notes::NoteFolderOf(kRoot / "Work" / "Clients" / "acme.md", kRoot) == std::optional<std::string>("Work/Clients"),
         "a nested note's folder is its path from the root");
  Expect(!notes::NoteFolderOf(kRoot / "Work" / "attachments" / "a.md", kRoot).has_value(), "an attachment has none");
  Expect(notes::NotesFolderOf(kRoot, kRoot) == std::optional<std::string>(""), "the root is the empty folder");
  Expect(notes::NotesFolderOf(kRoot / "Work" / "Clients", kRoot) == std::optional<std::string>("Work/Clients"),
         "a folder's path from the root");
  Expect(!notes::NotesFolderOf(kRoot / "Work" / "attachments", kRoot).has_value(), "attachments is no notes folder");
  Expect(!notes::NotesFolderOf(kRoot / ".reminders", kRoot).has_value(), "a hidden folder is no notes folder");
  Expect(!notes::NotesFolderOf("/home/u/src", kRoot).has_value(), "a folder outside is no notes folder");
  Expect(notes::ParentFolder("Work/Clients") == "Work" && notes::ParentFolder("Work").empty() &&
             notes::ParentFolder("").empty(),
         "a folder's parent");
  Expect(notes::FolderName("Work/Clients") == "Clients" && notes::FolderName("Work") == "Work",
         "a folder's own name");
  Expect(notes::ChildFolder("", "Work") == "Work" && notes::ChildFolder("Work", "Clients") == "Work/Clients",
         "a child folder's path");
  Expect(notes::IsSameOrInsideFolder("Work", "Work") && notes::IsSameOrInsideFolder("Work", "Work/Clients") &&
             !notes::IsSameOrInsideFolder("Work", "Workshop") && !notes::IsSameOrInsideFolder("Work/Clients", "Work") &&
             notes::IsSameOrInsideFolder("", "Work"),
         "inside a folder means the folder or below it, by whole names");
}

void TestNotesRootFollowsTheDataHome() {
  TemporaryDirectory temp;
  const std::filesystem::path first = temp.path() / "first";
  const std::filesystem::path second = temp.path() / "second";
  const std::filesystem::path note = first / "microide" / "notes" / "General" / "plan.md";
  {
    ScopedEnvVar data_home("XDG_DATA_HOME", first.string());
    Expect(notes::NotesRoot() == first / "microide" / "notes", "the notes root is under the data home");
    Expect(notes::IsNote(note), "a note under the data home is recognised");
    Expect(notes::IsInNotes(note) && notes::IsInNotes(first / "microide" / "notes" / "attachments" / "a.png"),
           "anything under the root is in notes");
    Expect(!notes::IsInNotes(first / "project" / "README.md"), "a project file is not in notes");
  }
  {
    ScopedEnvVar data_home("XDG_DATA_HOME", second.string());
    Expect(notes::NotesRoot() == second / "microide" / "notes", "a changed data home moves the notes root");
    Expect(!notes::IsNote(note), "a note of the old root is no longer recognised");
    Expect(!notes::IsInNotes(note), "IsInNotes follows the new root");
  }
  {
    ScopedEnvVar data_home("XDG_DATA_HOME", "");
    ScopedEnvVar home("HOME", (temp.path() / "home").string());
    Expect(notes::NotesRoot() == temp.path() / "home" / ".local" / "share" / "microide" / "notes",
           "without a data home the root follows HOME");
  }
}

void TestValidateNoteNameRefusals() {
  const notes::FolderListing listing = ListingOf({"Clients"}, {"plan", "Review"});
  Expect(notes::ValidateNoteName("ideas", listing) == NameRefusal::None, "a fresh name is accepted");
  Expect(notes::ValidateNoteName("", listing) == NameRefusal::Empty, "an empty name is refused");
  Expect(notes::ValidateNoteName(".hidden", listing) == NameRefusal::LeadingDot, "a leading dot is refused");
  Expect(notes::ValidateNoteName("a/b", listing) == NameRefusal::Slash, "a slash is refused");
  Expect(notes::ValidateNoteName("a\\b", listing) == NameRefusal::None, "a backslash is an ordinary character of a name");
  Expect(notes::ValidateNoteName("../outside", listing) != NameRefusal::None, "a path that climbs is refused");
  Expect(notes::ValidateNoteName("tab\there", listing) == NameRefusal::ControlCharacter,
         "a control character is refused");
  Expect(notes::ValidateNoteName(std::string_view("nul\0x", 5), listing) == NameRefusal::ControlCharacter,
         "a NUL byte is refused");
  Expect(notes::ValidateNoteName("del\x7f", listing) == NameRefusal::ControlCharacter, "DEL is refused");
  Expect(notes::ValidateNoteName("plan", listing) == NameRefusal::DuplicateNote, "an existing note's name is refused");
  Expect(notes::ValidateNoteName("Clients", listing) == NameRefusal::DuplicateFolder,
         "a folder's name in the same folder is refused");
  Expect(notes::ValidateNoteName("review", listing) == NameRefusal::None, "the duplicate check is exact-case");
  Expect(notes::ValidateNoteName("attachments", listing) == NameRefusal::None,
         "a note may be named attachments: its file is attachments.md");
  Expect(notes::ValidateNoteName("plan v2 (draft)", listing) == NameRefusal::None,
         "spaces and parentheses are fine in a name");
}

void TestValidateFolderNameRefusals() {
  const notes::FolderListing listing = ListingOf({"Clients"}, {"plan"});
  Expect(notes::ValidateFolderName("Archive", listing) == NameRefusal::None, "a fresh folder name is accepted");
  Expect(notes::ValidateFolderName("attachments", listing) == NameRefusal::Reserved, "attachments is reserved");
  Expect(notes::ValidateFolderName(".hidden", listing) == NameRefusal::LeadingDot, "a hidden folder is refused");
  Expect(notes::ValidateFolderName("", listing) == NameRefusal::Empty, "an empty name is refused");
  Expect(notes::ValidateFolderName("a/b", listing) == NameRefusal::Slash, "a slash is refused");
  Expect(notes::ValidateFolderName("a\\b", listing) == NameRefusal::None, "a backslash is an ordinary character of a name");
  Expect(notes::ValidateFolderName("a\nb", listing) == NameRefusal::ControlCharacter,
         "a control character is refused");
  Expect(notes::ValidateFolderName("Clients", listing) == NameRefusal::DuplicateFolder,
         "an existing folder's name is refused");
  Expect(notes::ValidateFolderName("plan", listing) == NameRefusal::DuplicateNote,
         "a note's name in the same folder is refused");
}

void TestListFolderListsFoldersThenNotesNewestFirst() {
  TemporaryDirectory temp;
  const std::filesystem::path folder = temp.path() / "Work";
  WriteFile(folder / "old.md", "a");
  WriteFile(folder / "new.md", "b");
  WriteFile(folder / "b-tie.md", "c");
  WriteFile(folder / "a-tie.md", "d");
  WriteFile(folder / "readme.txt", "not a note");
  WriteFile(folder / ".hidden.md", "hidden");
  WriteFile(folder / "attachments" / "inner.md", "attachment");
  WriteFile(folder / ".hidden" / "x.md", "hidden folder");
  WriteFile(folder / "old" / "x.md", "nested");
  WriteFile(folder / "zeta" / "y.md", "nested");
  std::filesystem::create_directories(folder / "Alpha");
  std::filesystem::create_directories(folder / "folder.md");
  std::filesystem::create_directory_symlink(folder / "zeta", folder / "linked");
  const auto base = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  SetModified(folder / "old.md", base, std::chrono::seconds(0));
  SetModified(folder / "a-tie.md", base, std::chrono::seconds(10));
  SetModified(folder / "b-tie.md", base, std::chrono::seconds(10));
  SetModified(folder / "new.md", base, std::chrono::seconds(20));

  std::error_code error;
  const notes::FolderListing listing = notes::ListFolder(folder, &error);
  Expect(!error, "listing a readable folder reports no error");
  Expect(FolderNames(listing) == std::vector<std::string>{"Alpha", "folder.md", "old", "zeta"},
         [&] { return "folders by name ignoring case, without attachments, hidden or linked folders; got " +
                      std::to_string(listing.folders.size()); });
  Expect(NoteNames(listing) == std::vector<std::string>{"new", "a-tie", "b-tie", "old"},
         [&] { return "notes newest first then by name, without other files; got " +
                      std::to_string(listing.notes.size()); });
}

void TestListFolderOfAMissingFolderIsEmpty() {
  TemporaryDirectory temp;
  std::error_code error;
  const notes::FolderListing listing = notes::ListFolder(temp.path() / "never", &error);
  Expect(listing.folders.empty() && listing.notes.empty(), "a missing folder lists nothing");
  Expect(!error, "a missing folder is not an error");
  Expect(!std::filesystem::exists(temp.path() / "never"), "listing creates no folder");
}

void TestListNoteTreeWalksEveryVisibleFolder() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  WriteFile(root / "notes.md", "q");
  WriteFile(root / "General" / "ideas.md", "i");
  WriteFile(root / "Work" / "Clients" / "acme.md", "a");
  WriteFile(root / "Work" / "attachments" / "x.md", "attachment");
  WriteFile(root / ".reminders" / "Work" / "plan.md", "reminder");
  WriteFile(root / ".sync" / "state.md", "state");
  WriteFile(root / "Work" / "readme.txt", "not a note");
  std::vector<std::string> found;
  for (const notes::TreeNote& note : notes::ListNoteTree(root)) {
    found.push_back(note.folder + "|" + note.name);
  }
  std::ranges::sort(found);
  Expect(found == std::vector<std::string>{"General|ideas", "Work/Clients|acme", "|notes"},
         [&] { return "every note at any depth and nothing else; got " + std::to_string(found.size()); });
  std::vector<std::string> folders = notes::ListFolderTree(root);
  std::ranges::sort(folders);
  Expect(folders == std::vector<std::string>{"General", "Work", "Work/Clients"},
         [&] { return "every visible folder; got " + std::to_string(folders.size()); });
  Expect(notes::CountNotesUnder(root / "Work") == 1 && notes::CountNotesUnder(root) == 3,
         "the notes a folder holds at any depth are counted");
  bool stopped = false;
  Expect(notes::ListNoteTree(root, [&stopped] { return stopped = true; }).empty(), "a stopped walk returns nothing");
}

void TestCreateFolderExclusiveAndRenameEntryExclusive() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "notes";
  std::error_code error;
  Expect(notes::CreateFolderExclusive(root / "Work" / "Clients", &error), "a nested folder is created with its parents");
  Expect(std::filesystem::is_directory(root / "Work" / "Clients"), "the folder exists");
  Expect(!notes::CreateFolderExclusive(root / "Work" / "Clients", &error) && error == std::errc::file_exists,
         "an existing folder is refused");
  WriteFile(root / "Work" / "Clients" / "acme.md", "keep");
  Expect(notes::RenameEntryExclusive(root / "Work", root / "Job", &error), "a folder is renamed with its notes");
  Expect(ReadFile(root / "Job" / "Clients" / "acme.md") == "keep", "the notes come along unchanged");
  std::filesystem::create_directories(root / "Taken");
  Expect(!notes::RenameEntryExclusive(root / "Job", root / "Taken", &error) && error == std::errc::file_exists,
         "renaming onto an existing folder is refused");
  Expect(std::filesystem::is_directory(root / "Job") && std::filesystem::is_empty(root / "Taken"),
         "and changes nothing");
}

void TestRewriteAttachmentLinksRewritesOnlyTheRenamedDestinations() {
  const std::string text =
      "![diagram](attachments/diagram.png) [spec.pdf](attachments/spec.pdf)\n"
      "[log](<attachments/error log (1).txt>) ![](attachments/diagram.png \"title\")\n"
      "[ref]: attachments/diagram.png\n"
      "[web](https://example.com/attachments/diagram.png)\n";
  const std::array<std::pair<std::string, std::string>, 2> renamed = {
      std::pair<std::string, std::string>{"diagram.png", "diagram-2.png"},
      std::pair<std::string, std::string>{"error log (1).txt", "error log (1)-2.txt"}};
  const std::string rewritten = notes::RewriteAttachmentLinks(text, renamed);
  Expect(rewritten ==
             "![diagram](attachments/diagram-2.png) [spec.pdf](attachments/spec.pdf)\n"
             "[log](<attachments/error log (1)-2.txt>) ![](attachments/diagram-2.png \"title\")\n"
             "[ref]: attachments/diagram-2.png\n"
             "[web](https://example.com/attachments/diagram.png)\n",
         "every link to a renamed attachment is rewritten and nothing else: " + rewritten);
  Expect(notes::RewriteAttachmentLinks(text, {}) == text, "no rename changes nothing");
  const std::vector<notes::AttachmentLink> links = notes::FindAttachmentLinks("x [a](attachments/a.png)");
  Expect(links.size() == 1 && links.front().name == "a.png" && links.front().offset == 6 &&
             links.front().length == std::string_view("attachments/a.png").size(),
         "a link's destination span is reported");
}

struct MoveFixture {
  TemporaryDirectory temp;
  std::filesystem::path general = temp.path() / "General";
  std::filesystem::path work = temp.path() / "Work";
  std::filesystem::path acme = general / "acme.md";

  notes::NoteMoveResult Move(std::span<const notes::OpenNoteText> open = {}) const {
    return notes::MoveNote(acme, work, open);
  }
};

void TestMovingANoteTakesTheAttachmentOnlyItUses() {
  MoveFixture fixture;
  WriteFile(fixture.acme, "![diagram](attachments/diagram.png)\n");
  WriteFile(fixture.general / "attachments" / "diagram.png", "png");
  std::filesystem::create_directories(fixture.work);
  const notes::NoteMoveResult result = fixture.Move();
  Expect(result.moved.has_value() && !result.error, "the move succeeds: " + result.error.message());
  Expect(ReadFile(fixture.work / "acme.md") == "![diagram](attachments/diagram.png)\n" &&
             !std::filesystem::exists(fixture.acme),
         "the note moved with its text unchanged");
  Expect(ReadFile(fixture.work / "attachments" / "diagram.png") == "png", "its attachment moved with it");
  Expect(!std::filesystem::exists(fixture.general / "attachments" / "diagram.png"),
         "and is gone from the folder it left");
  Expect(result.moved->renamed_attachments.empty(), "no link needed a rewrite");
  Expect(result.moved->copied_attachments == std::vector<std::string>{"diagram.png"} &&
             result.moved->removed_from_source == std::vector<std::string>{"diagram.png"},
         "the move reports the copy it made and the source it removed, for sync to replay");
}

void TestMovingANoteCopiesASharedAttachment() {
  MoveFixture fixture;
  WriteFile(fixture.acme, "![diagram](attachments/diagram.png)\n");
  WriteFile(fixture.general / "review.md", "![](attachments/diagram.png)\n");
  WriteFile(fixture.general / "attachments" / "diagram.png", "png");
  const notes::NoteMoveResult result = fixture.Move();
  Expect(result.moved.has_value(), "the move succeeds: " + result.error.message());
  Expect(ReadFile(fixture.work / "attachments" / "diagram.png") == "png" &&
             ReadFile(fixture.general / "attachments" / "diagram.png") == "png",
         "both folders hold the attachment");
  Expect(result.moved->copied_attachments == std::vector<std::string>{"diagram.png"} &&
             result.moved->removed_from_source.empty(),
         "a shared attachment is reported copied and not removed");
}

void TestMovingANoteRenamesAnAttachmentWhoseNameIsTaken() {
  MoveFixture fixture;
  WriteFile(fixture.acme, "![diagram](attachments/diagram.png) and [spec](attachments/spec.pdf)\n");
  WriteFile(fixture.general / "attachments" / "diagram.png", "mine");
  WriteFile(fixture.general / "attachments" / "spec.pdf", "same");
  WriteFile(fixture.work / "attachments" / "diagram.png", "theirs");
  WriteFile(fixture.work / "attachments" / "spec.pdf", "same");
  Expect(::chmod(fixture.acme.c_str(), 0640) == 0, "only its group may read the note");
  const notes::NoteMoveResult result = fixture.Move();
  Expect(result.moved.has_value(), "the move succeeds: " + result.error.message());
  Expect(ReadFile(fixture.work / "attachments" / "diagram-2.png") == "mine" &&
             ReadFile(fixture.work / "attachments" / "diagram.png") == "theirs",
         "the moved file takes the next free name and the other is unchanged");
  Expect(!std::filesystem::exists(fixture.work / "attachments" / "spec-2.pdf"),
         "an identical file already there is used as it is");
  Expect(result.moved->copied_attachments == std::vector<std::string>{"diagram-2.png"},
         "only the file written under its new name is reported copied");
  Expect(ReadFile(fixture.work / "acme.md") ==
             "![diagram](attachments/diagram-2.png) and [spec](attachments/spec.pdf)\n",
         "the note links to the renamed file");
  Expect(result.moved->rewrote_note && result.moved->renamed_attachments.size() == 1, "the rewrite is reported");
  Expect(util::CaptureFilePermissions(fixture.work / "acme.md").mode == 0640, "the rewritten note is still for its group alone");
  Expect(!std::filesystem::exists(fixture.general / "attachments" / "diagram.png") &&
             !std::filesystem::exists(fixture.general / "attachments" / "spec.pdf"),
         "the source folder keeps neither");
}

void TestMovingAnOpenNoteLeavesTheLinkRewriteToItsTab() {
  MoveFixture fixture;
  WriteFile(fixture.acme, "old text on disk\n");
  WriteFile(fixture.general / "attachments" / "diagram.png", "mine");
  WriteFile(fixture.work / "attachments" / "diagram.png", "theirs");
  const std::array<notes::OpenNoteText, 1> open{
      notes::OpenNoteText{.path = fixture.acme, .text = "![d](attachments/diagram.png) typed\n"}};
  const notes::NoteMoveResult result = fixture.Move(open);
  Expect(result.moved.has_value(), "the move succeeds: " + result.error.message());
  Expect(ReadFile(fixture.work / "acme.md") == "old text on disk\n", "the file on disk is not rewritten");
  Expect(!result.moved->rewrote_note && result.moved->renamed_attachments.size() == 1 &&
             result.moved->renamed_attachments.front().second == "diagram-2.png",
         "the tab is told which link to rewrite");
  Expect(ReadFile(fixture.work / "attachments" / "diagram-2.png") == "mine", "the unwritten link's file moved");
}

void TestAMoveOntoATakenNameChangesNothing() {
  MoveFixture fixture;
  WriteFile(fixture.acme, "![diagram](attachments/diagram.png)\n");
  WriteFile(fixture.general / "attachments" / "diagram.png", "png");
  WriteFile(fixture.work / "acme.md", "the other acme\n");
  const notes::NoteMoveResult result = fixture.Move();
  Expect(!result.moved.has_value() && result.error == std::errc::file_exists, "the move is refused");
  Expect(ReadFile(fixture.acme) == "![diagram](attachments/diagram.png)\n" &&
             ReadFile(fixture.work / "acme.md") == "the other acme\n",
         "both notes are unchanged");
  Expect(!std::filesystem::exists(fixture.work / "attachments") &&
             ReadFile(fixture.general / "attachments" / "diagram.png") == "png",
         "no attachment moved");
  std::filesystem::remove(fixture.work / "acme.md");
  std::filesystem::create_directories(fixture.work / "acme");
  Expect(fixture.Move().error == std::errc::file_exists, "a folder of the note's name in the destination refuses it");
  Expect(notes::MoveNote(fixture.acme, fixture.general, {}).error == std::errc::file_exists,
         "a move into its own folder is refused");
}

void TestAttachmentCandidates() {
  Expect(notes::AttachmentCandidate("diagram.png", 1) == "diagram.png", "the first candidate is the original name");
  Expect(notes::AttachmentCandidate("diagram.png", 2) == "diagram-2.png", "a clash adds -n before the extension");
  Expect(notes::AttachmentCandidate("a.tar.gz", 3) == "a.tar-3.gz", "only the last extension is kept apart");
  Expect(notes::AttachmentCandidate("Makefile", 2) == "Makefile-2", "a name without extension gets -n at the end");
  Expect(notes::AttachmentCandidate(".bashrc", 2) == ".bashrc-2", "a dot file's dot is not an extension");
  Expect(notes::AttachmentCandidate("error log (1).txt", 2) == "error log (1)-2.txt",
         "spaces and parentheses are kept");
  Expect(notes::AttachmentCandidate("/tmp/x/shot.png", 1) == "shot.png", "a path keeps only its file name");
  Expect(notes::AttachmentCandidate("a\nb.png", 1) == "a-b.png", "control characters become dashes");
  Expect(notes::AttachmentCandidate("..", 1) == "attachment", "a dot-dot name falls back");
  Expect(notes::AttachmentCandidate("", 2) == "attachment-2", "an empty name falls back");
}

void TestPastedImageName() {
  std::tm moment{};
  moment.tm_year = 2026 - 1900;
  moment.tm_mon = 11;
  moment.tm_mday = 12;
  moment.tm_hour = 14;
  moment.tm_min = 3;
  moment.tm_sec = 27;
  Expect(notes::PastedImageName(moment) == "pasted-20261212-140327.png", "a pasted image is named by its moment");
}

void TestFormatAttachmentLink() {
  Expect(notes::FormatAttachmentLink("diagram.png", AttachmentOrigin::Dropped) == "![diagram](attachments/diagram.png)",
         "a dropped image links with its stem as text");
  Expect(notes::FormatAttachmentLink("pasted-20261212-140327.png", AttachmentOrigin::Pasted) ==
             "![](attachments/pasted-20261212-140327.png)",
         "a pasted image links with empty text");
  Expect(notes::FormatAttachmentLink("SHOT.JPEG", AttachmentOrigin::Dropped) == "![SHOT](attachments/SHOT.JPEG)",
         "image extensions are case-insensitive");
  Expect(notes::FormatAttachmentLink("spec.pdf", AttachmentOrigin::Dropped) == "[spec.pdf](attachments/spec.pdf)",
         "any other file links with its name as text");
  Expect(notes::FormatAttachmentLink("spec.pdf", AttachmentOrigin::Pasted) == "[spec.pdf](attachments/spec.pdf)",
         "a non-image link does not depend on its origin");
  Expect(notes::FormatAttachmentLink("error log (1).txt", AttachmentOrigin::Dropped) ==
             "[error log (1).txt](<attachments/error log (1).txt>)",
         "a name with spaces and parentheses gets an angle destination");
  Expect(notes::FormatAttachmentLink("a[1].png", AttachmentOrigin::Dropped) == "![a\\[1\\]](attachments/a[1].png)",
         "brackets in the link text are escaped");
  Expect(notes::FormatAttachmentLink("a<b>.txt", AttachmentOrigin::Dropped) == "[a<b>.txt](<attachments/a\\<b\\>.txt>)",
         "angle brackets in an angle destination are escaped");
  Expect(notes::FormatAttachmentLink("100%.txt", AttachmentOrigin::Dropped) == "[100%.txt](attachments/100%25.txt)",
         "a percent sign is percent-encoded in the destination");
}

void TestCollectAttachmentLinksBothForms() {
  const std::string text =
      "# Plan\n"
      "![diagram](attachments/diagram.png) and [spec.pdf](attachments/spec.pdf \"title\")\n"
      "[log](<attachments/error log (1).txt>)\n"
      "![](attachments/diagram.png)\n"
      "[ref]: attachments/ref.png\n"
      "[ref2]:  <attachments/ref two.png>\n"
      "[x](./attachments/dot.png) [y](attachments/a%20b.png) [z](attachments/bal(1).png)\n"
      "[w](attachments/esc\\(.png) [a](<attachments/a\\>b.png>)\n";
  const std::vector<std::string> names = notes::CollectAttachmentLinks(text);
  const std::vector<std::string> expected = {"a b.png",      "a>b.png",          "bal(1).png", "diagram.png",
                                             "dot.png",      "error log (1).txt", "esc(.png",   "ref two.png",
                                             "ref.png",      "spec.pdf"};
  Expect(names == expected, [&] {
    std::string got;
    for (const std::string& name : names) {
      got += "[" + name + "]";
    }
    return "both destination forms collected, sorted and unique; got " + got;
  });
}

void TestCollectAttachmentLinksIgnoresOtherLinksAndTraversal() {
  const std::string text =
      "[web](https://example.com/attachments/x.png) [rel](docs/attachments/y.png)\n"
      "[up](attachments/../plan.md) [sub](attachments/sub/z.png) [bare](attachments/)\n"
      "plain attachments/mentioned.png text [open](<attachments/unterminated.png\n"
      "[dot](attachments/.) [enc](attachments/%2e%2e) [slash](attachments/a%2fb.png)\n";
  const std::vector<std::string> names = notes::CollectAttachmentLinks(text);
  Expect(names.empty(), [&] { return "only flat attachments/ destinations count; got " + std::to_string(names.size()); });
}

void TestAnEscapedBracketClosesNoLink() {
  const std::vector<std::string> escaped = notes::CollectAttachmentLinks("\\[t\\](attachments/x.png) \\]: attachments/y.png");
  Expect(escaped.empty(), [&] {
    return "a backslash-escaped ] is a literal bracket, not the end of link text; got " + std::to_string(escaped.size());
  });
  const std::vector<std::string> closed = notes::CollectAttachmentLinks("[a\\\\](attachments/x.png)");
  Expect(closed.size() == 1 && closed.front() == "x.png", "an escaped backslash before ] leaves the ] closing the link");
}

void TestFormattedLinksRoundTripThroughTheScanner() {
  const std::array<std::string_view, 9> stored = {
      "diagram.png", "error log (1).txt", "a[1].png", "a<b>.txt", "100%.txt", "back\\slash.txt", "x).md",
      "[e](attachments%2fb)", "[up]\xd5" "atta [eta [e](attachment.](attachment.md)---- [e](attachments%2fb)-"};
  for (const std::string_view name : stored) {
    for (const AttachmentOrigin origin : {AttachmentOrigin::Dropped, AttachmentOrigin::Pasted}) {
      const std::vector<std::string> names =
          notes::CollectAttachmentLinks("before " + notes::FormatAttachmentLink(name, origin) + " after");
      Expect(names.size() == 1 && names.front() == name,
             [&] { return "the scanner reads back the stored name of " + std::string(name); });
    }
  }
}

void TestCreateNoteExclusiveMakesTheFolderAndRefusesAnExistingNote() {
  TemporaryDirectory temp;
  const std::filesystem::path note = temp.path() / "Work" / "Clients" / "notes.md";
  std::error_code error;
  Expect(notes::CreateNoteExclusive(note, &error), "the first create succeeds and makes the folder");
  Expect(std::filesystem::is_regular_file(note) && std::filesystem::file_size(note) == 0, "a new note is empty");
  WriteFile(note, "keep me");
  Expect(!notes::CreateNoteExclusive(note, &error), "creating an existing note fails");
  Expect(error == std::errc::file_exists, "the failure says the note exists");
  Expect(ReadFile(note) == "keep me", "an existing note is never replaced");
}

void TestStoreAttachmentCopiesUnderItsNameAndAvoidsClashes() {
  TemporaryDirectory temp;
  const std::filesystem::path source = temp.path() / "in" / "diagram.png";
  WriteFile(source, "first");
  const std::filesystem::path attachments = temp.path() / "general" / "attachments";
  std::error_code error;
  const std::optional<std::string> first = notes::StoreAttachment(attachments, source, "diagram.png", &error);
  Expect(first == "diagram.png", "the first attachment keeps its name");
  WriteFile(source, "second");
  const std::optional<std::string> second = notes::StoreAttachment(attachments, source, "diagram.png", &error);
  Expect(second == "diagram-2.png", "a clash takes the smallest free -n");
  Expect(ReadFile(attachments / "diagram.png") == "first", "the existing attachment is unchanged");
  Expect(ReadFile(attachments / "diagram-2.png") == "second", "the new attachment holds the new bytes");
  Expect(ReadFile(source) == "second", "the original file is untouched");
  Expect(FilesIn(attachments) == std::vector<std::string>{"diagram-2.png", "diagram.png"},
         "no staging file remains");
}

void TestStoreAttachmentFromBytes() {
  TemporaryDirectory temp;
  const std::filesystem::path attachments = temp.path() / "general" / "attachments";
  WriteFile(attachments / "pasted-20261212-140327.png", "taken");
  const std::optional<std::string> stored =
      notes::StoreAttachment(attachments, BytesOf("png bytes"), "pasted-20261212-140327.png");
  Expect(stored == "pasted-20261212-140327-2.png", "pasted bytes avoid a clash too");
  Expect(ReadFile(attachments / *stored) == "png bytes", "the bytes are stored");
}

void TestStoreAttachmentRefusesAFolderAndLeavesNothing() {
  TemporaryDirectory temp;
  std::filesystem::create_directories(temp.path() / "folder");
  const std::filesystem::path attachments = temp.path() / "general" / "attachments";
  std::error_code error;
  Expect(!notes::StoreAttachment(attachments, temp.path() / "folder", "folder", &error).has_value(),
         "a folder is not attached");
  Expect(error == std::errc::is_a_directory, "the reason says it is a folder");
  Expect(FilesIn(attachments).empty(), "nothing is left behind");
  Expect(!notes::StoreAttachment(attachments, temp.path() / "missing.png", "missing.png", &error).has_value(),
         "a missing source is not attached");
  Expect(FilesIn(attachments).empty(), "nothing is left behind after a missing source");
}

int FailStagedAttachment(const char* site, std::string_view) {
  return std::string_view(site) == "notes.attachment-staged" ? ENOSPC : 0;
}

void TestStoreAttachmentFailureLeavesNoPartialFile() {
  TemporaryDirectory temp;
  const std::filesystem::path source = temp.path() / "big.bin";
  WriteFile(source, std::string(256 * 1024, 'x'));
  const std::filesystem::path attachments = temp.path() / "general" / "attachments";
  std::error_code error;
  util::SetCrashPointHook(&FailStagedAttachment);
  const std::optional<std::string> stored = notes::StoreAttachment(attachments, source, "big.bin", &error);
  util::SetCrashPointHook(nullptr);
  Expect(!stored.has_value(), "a failed store returns no name");
  Expect(error == std::errc::no_space_on_device, "the reason is reported");
  Expect(FilesIn(attachments).empty(), "no partial or staging file remains");
}

struct OrphanFixture {
  TemporaryDirectory temp;
  std::filesystem::path scope = temp.path() / "General";
  std::filesystem::path plan = scope / "plan.md";
  std::filesystem::path review = scope / "review.md";

  OrphanFixture() {
    WriteFile(scope / "attachments" / "diagram.png", "png");
    WriteFile(scope / "attachments" / "spec.pdf", "pdf");
  }
  std::vector<std::string> Orphans(std::span<const notes::OpenNoteText> open = {}) const {
    std::vector<std::string> found = notes::OrphanedAttachments(scope, plan, open);
    std::ranges::sort(found);
    return found;
  }
};

void TestOrphanedAttachmentsAreThoseNoOtherNoteLinks() {
  OrphanFixture fixture;
  WriteFile(fixture.plan, "![diagram](attachments/diagram.png)\n[spec.pdf](attachments/spec.pdf)\n");
  WriteFile(fixture.review, "see [the spec](<attachments/spec.pdf>)\n");
  Expect(fixture.Orphans() == std::vector<std::string>{"diagram.png"},
         "only the attachment no other note links is an orphan");
  std::filesystem::remove(fixture.review);
  Expect(fixture.Orphans() == std::vector<std::string>{"diagram.png", "spec.pdf"},
         "with the other note gone both are");
}

void TestOrphanedAttachmentsReadUnwrittenText() {
  OrphanFixture fixture;
  WriteFile(fixture.plan, "![diagram](attachments/diagram.png)\n");
  WriteFile(fixture.review, "nothing yet\n");
  const std::array<notes::OpenNoteText, 1> review_open{
      notes::OpenNoteText{.path = fixture.review, .text = "![](attachments/diagram.png)"}};
  Expect(fixture.Orphans(review_open).empty(), "a link only in another note's unwritten text keeps the attachment");
  const std::array<notes::OpenNoteText, 1> plan_open{
      notes::OpenNoteText{.path = fixture.plan, .text = "[spec.pdf](attachments/spec.pdf)"}};
  Expect(fixture.Orphans(plan_open) == std::vector<std::string>{"spec.pdf"},
         "the deleted note's own unwritten text decides what it links");
}

void TestOrphanedAttachmentsNeverNameAFileThatIsNotThere() {
  OrphanFixture fixture;
  WriteFile(fixture.plan, "![](attachments/gone.png) ![](attachments/diagram.png) ![](diagram.png)\n");
  Expect(fixture.Orphans() == std::vector<std::string>{"diagram.png"},
         "a link to a missing file or outside attachments/ names nothing");
}

void TestOrphanedAttachmentsKeepEverythingWhenANoteCannotBeRead() {
  if (::geteuid() == 0) {
    return;
  }
  OrphanFixture fixture;
  WriteFile(fixture.plan, "![](attachments/diagram.png)\n");
  WriteFile(fixture.review, "![](attachments/diagram.png)\n");
  std::filesystem::permissions(fixture.review, std::filesystem::perms::none);
  const std::vector<std::string> orphans = fixture.Orphans();
  std::filesystem::permissions(fixture.review, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
  Expect(orphans.empty(), "an unreadable note might link it, so nothing is an orphan");
}

void TestFirstMatchingLineIsTheTrimmedLineOfTheFirstMatch() {
  const std::string text = "# Todo\n\n  pay the Invoice for May  \r\ncall the invoice desk\n";
  Expect(notes::FirstMatchingLine(text, "invoice") == std::optional<std::string>("pay the Invoice for May"),
         "the first match's line, ignoring case and trimmed of spaces and the carriage return");
  Expect(!notes::FirstMatchingLine(text, "receipt").has_value(), "no line without a match");
  Expect(!notes::FirstMatchingLine(text, "").has_value(), "an empty query matches nothing");
  Expect(notes::FirstMatchingLine("invoice", "invoice") == std::optional<std::string>("invoice"),
         "a match on a text without a newline");
}

void TestALongLineIsCutAroundTheMatch() {
  const std::string head(200, 'a');
  const std::string tail(200, 'b');
  const std::optional<std::string> line = notes::FirstMatchingLine(head + "needle" + tail, "needle", 20);
  Expect(line.has_value() && line->find("needle") != std::string::npos, "the cut keeps the match");
  Expect(line->starts_with("\xE2\x80\xA6") && line->ends_with("\xE2\x80\xA6"),
         "and marks what it left out on both sides: " + *line);
  Expect(line->size() == 20 + 2 * 3, "the window is the width asked for");
  const std::optional<std::string> at_end = notes::FirstMatchingLine(head + "needle", "needle", 20);
  Expect(at_end.has_value() && at_end->ends_with("needle") && at_end->starts_with("\xE2\x80\xA6"),
         "a match at the end keeps the end: " + at_end.value_or(""));
  const std::string accents = std::string(60, 'a') + "\xC3\xA9\xC3\xA9needle\xC3\xA9\xC3\xA9" + std::string(60, 'b');
  const std::optional<std::string> utf8 = notes::FirstMatchingLine(accents, "needle", 9);
  Expect(utf8.has_value() && util::IsValidUtf8(*utf8), "a cut never splits a character");
}

void TestFolderPathsAreJudgedSegmentBySegment() {
  Expect(notes::IsNotesFolderPath("Work") && notes::IsNotesFolderPath("Work/2026 plans"),
         "every segment a folder name makes a folder path");
  Expect(!notes::IsNotesFolderPath("") && !notes::IsNotesFolderPath("Work/") && !notes::IsNotesFolderPath("/Work") &&
             !notes::IsNotesFolderPath("Work//2026") && !notes::IsNotesFolderPath("Work/.sync") &&
             !notes::IsNotesFolderPath("Work/" + std::string(notes::kAttachmentsFolder)),
         "an empty, dot or attachments segment anywhere is no folder path");
  Expect(notes::IsInDotFolder(".sync/base") && notes::IsInDotFolder("Work/.reminders/plan.md") &&
             notes::IsInDotFolder("a/b/.c/d"),
         "a file under a dot folder at any depth is in a dot folder");
  Expect(!notes::IsInDotFolder(".hidden.md") && !notes::IsInDotFolder("Work/.hidden.md") &&
             !notes::IsInDotFolder("Work/plan.md") && !notes::IsInDotFolder("") && !notes::IsInDotFolder("//x"),
         "a dot file name alone does not put a file in a dot folder");
}

void TestANoteWhoseLinksCannotBeRewrittenStaysWhereItWas() {
  MoveFixture fixture;
  const std::string text = "![d](attachments/diagram.png)\n" + std::string(4096, 'x') + "\n";
  WriteFile(fixture.acme, text);
  WriteFile(fixture.general / "attachments" / "diagram.png", "mine");
  WriteFile(fixture.work / "attachments" / "diagram.png", "theirs");
  const notes::NoteMoveResult result = [&] {
    const ScopedFileSizeLimit no_room_for_the_note(1024);
    return fixture.Move();
  }();
  Expect(!result.moved.has_value() && result.error, "the move is refused with the reason");
  Expect(ReadFile(fixture.acme) == text && !std::filesystem::exists(fixture.work / "acme.md"),
         "the note is in its old folder");
  Expect(ReadFile(fixture.general / "attachments" / "diagram.png") == "mine",
         "with the attachment its link names");
  Expect(!std::filesystem::exists(fixture.work / "attachments" / "diagram-2.png"), "and no copy is left behind");
}

}

void RegisterNotesLibraryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesLibrary/FolderPathsAreJudgedSegmentBySegment", TestFolderPathsAreJudgedSegmentBySegment);
  AddTest(tests, "NotesLibrary/FirstMatchingLineIsTheTrimmedLineOfTheFirstMatch",
          TestFirstMatchingLineIsTheTrimmedLineOfTheFirstMatch);
  AddTest(tests, "NotesLibrary/ALongLineIsCutAroundTheMatch", TestALongLineIsCutAroundTheMatch);
  AddTest(tests, "NotesLibrary/NotesRootFollowsTheDataHome", TestNotesRootFollowsTheDataHome);
  AddTest(tests, "NotesLibrary/FolderPathsAndNotePaths", TestFolderPathsAndNotePaths);
  AddTest(tests, "NotesLibrary/ANoteIsAMarkdownFileInAVisibleFolderAtAnyDepth",
          TestANoteIsAMarkdownFileInAVisibleFolderAtAnyDepth);
  AddTest(tests, "NotesLibrary/TheFolderOfANoteAndOfAFolder", TestTheFolderOfANoteAndOfAFolder);
  AddTest(tests, "NotesLibrary/ValidateNoteNameRefusals", TestValidateNoteNameRefusals);
  AddTest(tests, "NotesLibrary/ValidateFolderNameRefusals", TestValidateFolderNameRefusals);
  AddTest(tests, "NotesLibrary/ListFolderListsFoldersThenNotesNewestFirst",
          TestListFolderListsFoldersThenNotesNewestFirst);
  AddTest(tests, "NotesLibrary/ListFolderOfAMissingFolderIsEmpty", TestListFolderOfAMissingFolderIsEmpty);
  AddTest(tests, "NotesLibrary/ListNoteTreeWalksEveryVisibleFolder", TestListNoteTreeWalksEveryVisibleFolder);
  AddTest(tests, "NotesLibrary/CreateFolderExclusiveAndRenameEntryExclusive",
          TestCreateFolderExclusiveAndRenameEntryExclusive);
  AddTest(tests, "NotesLibrary/RewriteAttachmentLinksRewritesOnlyTheRenamedDestinations",
          TestRewriteAttachmentLinksRewritesOnlyTheRenamedDestinations);
  AddTest(tests, "NotesLibrary/MovingANoteTakesTheAttachmentOnlyItUses", TestMovingANoteTakesTheAttachmentOnlyItUses);
  AddTest(tests, "NotesLibrary/MovingANoteCopiesASharedAttachment", TestMovingANoteCopiesASharedAttachment);
  AddTest(tests, "NotesLibrary/MovingANoteRenamesAnAttachmentWhoseNameIsTaken",
          TestMovingANoteRenamesAnAttachmentWhoseNameIsTaken);
  AddTest(tests, "NotesLibrary/MovingAnOpenNoteLeavesTheLinkRewriteToItsTab",
          TestMovingAnOpenNoteLeavesTheLinkRewriteToItsTab);
  AddTest(tests, "NotesLibrary/AMoveOntoATakenNameChangesNothing", TestAMoveOntoATakenNameChangesNothing);
  AddTest(tests, "NotesLibrary/AttachmentCandidates", TestAttachmentCandidates);
  AddTest(tests, "NotesLibrary/PastedImageName", TestPastedImageName);
  AddTest(tests, "NotesLibrary/FormatAttachmentLink", TestFormatAttachmentLink);
  AddTest(tests, "NotesLibrary/CollectAttachmentLinksBothForms", TestCollectAttachmentLinksBothForms);
  AddTest(tests, "NotesLibrary/CollectAttachmentLinksIgnoresOtherLinksAndTraversal",
          TestCollectAttachmentLinksIgnoresOtherLinksAndTraversal);
  AddTest(tests, "NotesLibrary/FormattedLinksRoundTripThroughTheScanner",
          TestFormattedLinksRoundTripThroughTheScanner);
  AddTest(tests, "NotesLibrary/AnEscapedBracketClosesNoLink", TestAnEscapedBracketClosesNoLink);
  AddTest(tests, "NotesLibrary/CreateNoteExclusiveMakesTheFolderAndRefusesAnExistingNote",
          TestCreateNoteExclusiveMakesTheFolderAndRefusesAnExistingNote);
  AddTest(tests, "NotesLibrary/StoreAttachmentCopiesUnderItsNameAndAvoidsClashes",
          TestStoreAttachmentCopiesUnderItsNameAndAvoidsClashes);
  AddTest(tests, "NotesLibrary/StoreAttachmentFromBytes", TestStoreAttachmentFromBytes);
  AddTest(tests, "NotesLibrary/StoreAttachmentRefusesAFolderAndLeavesNothing",
          TestStoreAttachmentRefusesAFolderAndLeavesNothing);
  AddTest(tests, "NotesLibrary/StoreAttachmentFailureLeavesNoPartialFile",
          TestStoreAttachmentFailureLeavesNoPartialFile);
  AddTest(tests, "NotesLibrary/OrphanedAttachmentsAreThoseNoOtherNoteLinks",
          TestOrphanedAttachmentsAreThoseNoOtherNoteLinks);
  AddTest(tests, "NotesLibrary/OrphanedAttachmentsReadUnwrittenText", TestOrphanedAttachmentsReadUnwrittenText);
  AddTest(tests, "NotesLibrary/OrphanedAttachmentsNeverNameAFileThatIsNotThere",
          TestOrphanedAttachmentsNeverNameAFileThatIsNotThere);
  AddTest(tests, "NotesLibrary/OrphanedAttachmentsKeepEverythingWhenANoteCannotBeRead",
          TestOrphanedAttachmentsKeepEverythingWhenANoteCannotBeRead);
  AddTest(tests, "NotesLibrary/ANoteWhoseLinksCannotBeRewrittenStaysWhereItWas",
          TestANoteWhoseLinksCannotBeRewrittenStaysWhereItWas);
}

}
