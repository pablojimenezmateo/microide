#include "TestRunner.h"
#include "TestSupport.h"

#include "project/NotesLibrary.h"
#include "util/CrashPoint.h"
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

#include <unistd.h>

namespace microide::tests {
namespace {

namespace notes = microide::project::notes;
using notes::AttachmentOrigin;
using notes::NameRefusal;
using notes::NoteEntry;
using notes::Scope;
using notes::ScopeKind;

const std::filesystem::path kRoot = "/home/u/.local/share/microide/notes";

Scope ProjectScope(std::string key) { return Scope{.kind = ScopeKind::Project, .project_key = std::move(key)}; }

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

void TestScopeFoldersAndNotePaths() {
  Expect(notes::ScopeFolder(kRoot, Scope{}) == kRoot / "general", "General lives in general/");
  Expect(notes::ScopeFolder(kRoot, ProjectScope("app-0123")) == kRoot / "projects" / "app-0123",
         "a project's notes live in projects/<key>/");
  Expect(notes::ScopeFolder(kRoot, ProjectScope("")).empty(), "a project scope without a key has no folder");
  Expect(notes::ScopeFolder({}, Scope{}).empty(), "no notes root means no scope folder");
  Expect(notes::NotePath(kRoot / "general", "plan") == kRoot / "general" / "plan.md", "a note is <name>.md");
  Expect(notes::AttachmentsFolder(kRoot / "general") == kRoot / "general" / "attachments",
         "attachments sit in the scope folder");
}

void TestScopeOfRecognisesNotesAndAttachmentsOnly() {
  Expect(notes::ScopeOf(kRoot / "general" / "plan.md", kRoot) == Scope{}, "a General note is in General");
  Expect(notes::ScopeOf(kRoot / "projects" / "app-1" / "plan.md", kRoot) == ProjectScope("app-1"),
         "a project note is in its project's scope");
  Expect(notes::ScopeOf(kRoot / "projects" / "app-1" / "attachments" / "a.png", kRoot) == ProjectScope("app-1"),
         "an attachment is in its note's scope");
  Expect(!notes::ScopeOf("/home/u/src/app/README.md", kRoot).has_value(), "a project file is not a note");
  Expect(!notes::ScopeOf("/home/u/.local/share/microide/notes-old/general/plan.md", kRoot).has_value(),
         "a folder that only shares a prefix with the notes root is not notes");
  Expect(!notes::ScopeOf(kRoot / "projects", kRoot).has_value(), "projects/ without a key is no scope");
  Expect(!notes::ScopeOf(kRoot / "other" / "x.md", kRoot).has_value(), "an unknown folder is no scope");
  Expect(!notes::ScopeOf(kRoot, kRoot).has_value(), "the notes root itself is no scope");
  Expect(!notes::ScopeOf(kRoot / "general" / ".." / ".." / "x.md", kRoot).has_value(),
         "a path that climbs out of the root is not notes");
  Expect(!notes::ScopeOf("general/plan.md", kRoot).has_value(), "a relative path is never a note");
  Expect(notes::ScopeOf(kRoot / "general" / "plan.md", "/home/u/.local/share/microide/notes/") == Scope{},
         "a trailing separator on the root changes nothing");
  Expect(!notes::ScopeOf(kRoot / "general" / "plan.md", {}).has_value(), "no root recognises nothing");
}

void TestANoteIsAMarkdownFileDirectlyInItsScopesFolder() {
  const std::filesystem::path project = kRoot / "projects" / "app-1";
  Expect(notes::IsNoteFileName("plan.md") && !notes::IsNoteFileName("notes.md.txt") &&
             !notes::IsNoteFileName(".hidden.md") && !notes::IsNoteFileName(".md") && !notes::IsNoteFileName("old/x.md"),
         "a note's file name is a visible <name>.md");
  ScopedEnvVar data_home("XDG_DATA_HOME", kRoot.parent_path().parent_path().string());
  Expect(notes::NotesRoot() == kRoot, "the notes root is the test's");
  Expect(notes::IsNote(kRoot / "general" / "plan.md") && notes::IsNote(project / "plan.md"),
         "a note directly in General's or a project's folder is a note");
  Expect(notes::IsNote(kRoot / "general" / "old" / ".." / "plan.md"), "a path is normalised first");
  Expect(!notes::IsNote(project / "attachments" / "empty.txt"), "an attachment is not a note");
  Expect(!notes::IsNote(kRoot / "general" / "notes.md.txt"), "a file named past .md is not a note");
  Expect(!notes::IsNote(kRoot / "general" / "old" / "x.md"), "a .md in a scope's subfolder is not a note");
  Expect(!notes::IsNote(project / "attachments" / "readme.md"), "nor is one among the attachments");
  Expect(!notes::IsNote(kRoot / "general" / ".hidden.md"), "a hidden file is not a note");
  Expect(!notes::IsNote(kRoot / "general"), "a scope's folder is not a note");
  Expect(!notes::IsNote(kRoot / "projects" / "app-1.md"), "projects/ holds folders, not notes");
  Expect(!notes::IsNote("/home/u/src/app/README.md"), "a project file is not a note");
}

void TestScopeOfNormalisesNonNormalPaths() {
  Expect(notes::ScopeOf(kRoot / "general" / "." / "plan.md", kRoot) == Scope{}, "a dot component is normalised");
  Expect(notes::ScopeOf("/home/u/.local/share/microide//notes/general/plan.md", kRoot) == Scope{},
         "a doubled separator is normalised");
  Expect(notes::ScopeOf(kRoot / "general" / ".." / "projects" / "app-1" / "plan.md", kRoot) == ProjectScope("app-1"),
         "a dot-dot that stays inside the root is resolved");
  Expect(!notes::ScopeOf(kRoot / "projects" / "app-1" / ".." / ".." / ".." / "notes-old" / "general" / "x.md", kRoot)
              .has_value(),
         "a dot-dot that leaves the root is not notes");
  Expect(notes::ScopeOf(kRoot / "general" / "..", kRoot) == std::nullopt, "a trailing dot-dot lands on the root");
}

void TestNotesRootFollowsTheDataHome() {
  TemporaryDirectory temp;
  const std::filesystem::path first = temp.path() / "first";
  const std::filesystem::path second = temp.path() / "second";
  const std::filesystem::path note = first / "microide" / "notes" / "general" / "plan.md";
  {
    ScopedEnvVar data_home("XDG_DATA_HOME", first.string());
    Expect(notes::NotesRoot() == first / "microide" / "notes", "the notes root is under the data home");
    Expect(notes::ScopeOf(note) == Scope{}, "a note under the data home is recognised");
    Expect(notes::IsInNotes(note), "IsInNotes agrees with ScopeOf");
    Expect(!notes::IsInNotes(first / "project" / "README.md"), "a project file is not in notes");
  }
  {
    ScopedEnvVar data_home("XDG_DATA_HOME", second.string());
    Expect(notes::NotesRoot() == second / "microide" / "notes", "a changed data home moves the notes root");
    Expect(!notes::ScopeOf(note).has_value(), "a note of the old root is no longer recognised");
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
  const std::array<NoteEntry, 2> listing = {NoteEntry{.name = "plan", .modified = {}},
                                            NoteEntry{.name = "Review", .modified = {}}};
  Expect(notes::ValidateNoteName("ideas", listing) == NameRefusal::None, "a fresh name is accepted");
  Expect(notes::ValidateNoteName("", listing) == NameRefusal::Empty, "an empty name is refused");
  Expect(notes::ValidateNoteName(".hidden", listing) == NameRefusal::LeadingDot, "a leading dot is refused");
  Expect(notes::ValidateNoteName("a/b", listing) == NameRefusal::Slash, "a slash is refused");
  Expect(notes::ValidateNoteName("../outside", listing) != NameRefusal::None, "a path that climbs is refused");
  Expect(notes::ValidateNoteName("tab\there", listing) == NameRefusal::ControlCharacter,
         "a control character is refused");
  Expect(notes::ValidateNoteName(std::string_view("nul\0x", 5), listing) == NameRefusal::ControlCharacter,
         "a NUL byte is refused");
  Expect(notes::ValidateNoteName("del\x7f", listing) == NameRefusal::ControlCharacter, "DEL is refused");
  Expect(notes::ValidateNoteName("plan", listing) == NameRefusal::Duplicate, "an existing name is refused");
  Expect(notes::ValidateNoteName("review", listing) == NameRefusal::None, "the duplicate check is exact-case");
  Expect(notes::ValidateNoteName("plan v2 (draft)", listing) == NameRefusal::None,
         "spaces and parentheses are fine in a name");
}

void TestListScopeListsMarkdownNotesNewestFirst() {
  TemporaryDirectory temp;
  const std::filesystem::path scope = temp.path() / "general";
  WriteFile(scope / "old.md", "a");
  WriteFile(scope / "new.md", "b");
  WriteFile(scope / "b-tie.md", "c");
  WriteFile(scope / "a-tie.md", "d");
  WriteFile(scope / "readme.txt", "not a note");
  WriteFile(scope / ".hidden.md", "hidden");
  WriteFile(scope / "attachments" / "inner.md", "attachment");
  WriteFile(scope / "nested" / "deep.md", "nested");
  std::filesystem::create_directories(scope / "folder.md");
  const auto base = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
  SetModified(scope / "old.md", base, std::chrono::seconds(0));
  SetModified(scope / "a-tie.md", base, std::chrono::seconds(10));
  SetModified(scope / "b-tie.md", base, std::chrono::seconds(10));
  SetModified(scope / "new.md", base, std::chrono::seconds(20));

  std::error_code error;
  const std::vector<NoteEntry> listing = notes::ListScope(scope, &error);
  std::vector<std::string> names;
  for (const NoteEntry& entry : listing) {
    names.push_back(entry.name);
  }
  Expect(!error, "listing a readable scope reports no error");
  Expect(names == std::vector<std::string>{"new", "a-tie", "b-tie", "old"},
         [&] { return "notes listed newest first then by name, without other files; got " +
                      std::to_string(names.size()) + " entries"; });
}

void TestListScopeOfAMissingFolderIsEmpty() {
  TemporaryDirectory temp;
  std::error_code error;
  Expect(notes::ListScope(temp.path() / "projects" / "never", &error).empty(), "a missing scope lists nothing");
  Expect(!error, "a missing scope is not an error");
  Expect(!std::filesystem::exists(temp.path() / "projects"), "listing creates no folder");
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
  const std::filesystem::path note = temp.path() / "projects" / "app-1" / "notes.md";
  std::error_code error;
  Expect(notes::CreateNoteExclusive(note, &error), "the first create succeeds and makes the scope folder");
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
  std::filesystem::path scope = temp.path() / "general";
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

void TestProjectKeysAndTheirNames() {
  TemporaryDirectory temp;
  std::filesystem::create_directories(temp.path() / "server-1a2b");
  std::filesystem::create_directories(temp.path() / "app-9f9f");
  std::filesystem::create_directories(temp.path() / ".hidden");
  WriteFile(temp.path() / "stray.md", "x");
  Expect(notes::ListProjectKeys(temp.path()) == std::vector<std::string>{"app-9f9f", "server-1a2b"},
         "the project folders, sorted, without files or hidden folders");
  Expect(notes::ListProjectKeys(temp.path() / "missing").empty(), "no projects folder lists nothing");
  Expect(notes::ProjectKeyName("server-1a2b") == "server", "the name part drops the hash");
  Expect(notes::ProjectKeyName("my-app-1a2b") == "my-app", "only the last dash starts the hash");
  Expect(notes::ProjectKeyName("plain") == "plain", "a key without a dash is its own name");
}

}

void RegisterNotesLibraryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesLibrary/FirstMatchingLineIsTheTrimmedLineOfTheFirstMatch",
          TestFirstMatchingLineIsTheTrimmedLineOfTheFirstMatch);
  AddTest(tests, "NotesLibrary/ALongLineIsCutAroundTheMatch", TestALongLineIsCutAroundTheMatch);
  AddTest(tests, "NotesLibrary/ProjectKeysAndTheirNames", TestProjectKeysAndTheirNames);
  AddTest(tests, "NotesLibrary/ScopeFoldersAndNotePaths", TestScopeFoldersAndNotePaths);
  AddTest(tests, "NotesLibrary/ScopeOfRecognisesNotesAndAttachmentsOnly", TestScopeOfRecognisesNotesAndAttachmentsOnly);
  AddTest(tests, "NotesLibrary/ScopeOfNormalisesNonNormalPaths", TestScopeOfNormalisesNonNormalPaths);
  AddTest(tests, "NotesLibrary/ANoteIsAMarkdownFileDirectlyInItsScopesFolder",
          TestANoteIsAMarkdownFileDirectlyInItsScopesFolder);
  AddTest(tests, "NotesLibrary/NotesRootFollowsTheDataHome", TestNotesRootFollowsTheDataHome);
  AddTest(tests, "NotesLibrary/ValidateNoteNameRefusals", TestValidateNoteNameRefusals);
  AddTest(tests, "NotesLibrary/ListScopeListsMarkdownNotesNewestFirst", TestListScopeListsMarkdownNotesNewestFirst);
  AddTest(tests, "NotesLibrary/ListScopeOfAMissingFolderIsEmpty", TestListScopeOfAMissingFolderIsEmpty);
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
}

}
