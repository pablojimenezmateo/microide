#include "TestSupport.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "util/TextFileIO.h"
#include "workspace/markdown/MarkdownBlocks.h"
#include "workspace/markdown/MarkdownLinks.h"
#include "workspace/state/ToolTab.h"

namespace microide::tests {
namespace {

using namespace std::string_literals;

using microide::workspace::ClassifyMarkdownLink;
using microide::workspace::MarkdownFileLinkKind;
using microide::workspace::MarkdownLinkKind;
using microide::workspace::MarkdownScope;
using microide::workspace::MarkdownTreeKind;
using microide::workspace::ResolveMarkdownFileLink;

void TestDestinationsAreClassified() {
  struct Case {
    std::string destination;
    MarkdownLinkKind kind;
    std::string text;
    int line = 0;
    int column = 0;
  };
  const std::vector<Case> cases = {
      {"https://example.com/a?b#c", MarkdownLinkKind::Web, "https://example.com/a?b#c"},
      {"HTTP://example.com", MarkdownLinkKind::Web, "HTTP://example.com"},
      {"mailto:someone@example.com", MarkdownLinkKind::Web, "mailto:someone@example.com"},
      {"#Tables", MarkdownLinkKind::Heading, "tables"},
      {"#hello%2Dworld", MarkdownLinkKind::Heading, "hello-world"},
      {"docs/guide.md", MarkdownLinkKind::File, "docs/guide.md"},
      {"src/Parse.cpp:42", MarkdownLinkKind::File, "src/Parse.cpp", 42},
      {"Parse.cpp:42:7", MarkdownLinkKind::File, "Parse.cpp", 42, 7},
      {"src/Parse.cpp#L12", MarkdownLinkKind::File, "src/Parse.cpp", 12},
      {"guide.md#install", MarkdownLinkKind::File, "guide.md"},
      {"docs/My%20Guide.md?raw=1", MarkdownLinkKind::File, "docs/My Guide.md"},
      {"notes:draft.md", MarkdownLinkKind::Unsupported, ""},
      {"javascript:alert(1)", MarkdownLinkKind::Unsupported, ""},
      {"ftp://example.com/file", MarkdownLinkKind::Unsupported, ""},
      {"", MarkdownLinkKind::Unsupported, ""},
  };
  for (const Case& c : cases) {
    const auto target = ClassifyMarkdownLink(c.destination);
    Expect(target.kind == c.kind && target.text == c.text && target.line == c.line && target.column == c.column,
           "'" + c.destination + "' classifies as expected: '" + target.text + "' " + std::to_string(target.line) +
               ":" + std::to_string(target.column));
  }
}

void TestHeadingSlugsFollowGitHub() {
  microide::workspace::MarkdownDocument doc;
  microide::workspace::MarkdownBlockParser().Parse(
      "# Tables\n\ntext\n\n## Tables\n\n## Hello, World!\n\n### Ünïcode stays\n", doc);
  std::vector<std::uint32_t> headings;
  for (std::uint32_t b = 0; b < doc.blocks.size(); ++b) {
    if (doc.blocks[b].kind == microide::workspace::MarkdownBlockKind::Heading) {
      headings.push_back(b);
    }
  }
  Expect(headings.size() == 4, "the document has four headings");
  Expect(microide::workspace::FindMarkdownHeading(doc, "tables") == headings[0], "the first Tables is #tables");
  Expect(microide::workspace::FindMarkdownHeading(doc, "tables-1") == headings[1], "the second is #tables-1");
  Expect(microide::workspace::FindMarkdownHeading(doc, "hello-world") == headings[2], "punctuation is dropped");
  Expect(microide::workspace::FindMarkdownHeading(doc, "ünïcode-stays") == headings[3], "non-ASCII letters stay");
  Expect(!microide::workspace::FindMarkdownHeading(doc, "missing").has_value(), "an unknown slug finds nothing");
}

struct NotesFixture {
  TemporaryDirectory temp;
  std::filesystem::path project = temp.path() / "project";
  std::filesystem::path scope = temp.path() / "notes" / "projects" / "project-key";
  std::filesystem::path note = scope / "plan.md";

  NotesFixture() {
    WriteFile(project / "src" / "Parse.cpp", "int Parse();\n");
    WriteFile(project / "README.md", "# Project\n");
    WriteFile(note, "# Plan\n");
    WriteFile(scope / "other.md", "# Other\n");
    WriteFile(scope / "attachments" / "spec.pdf", "%PDF-1.7\n\0\x01" "binary"s);
    WriteFile(temp.path() / "secret.txt", "secret\n");
  }

  MarkdownScope ProjectNote() const {
    return MarkdownScope{.local = true, .kind = MarkdownTreeKind::Notes, .tree = scope, .project_root = project};
  }
  MarkdownScope GeneralNote() const {
    return MarkdownScope{.local = true, .kind = MarkdownTreeKind::Notes, .tree = scope};
  }
};

void TestFileLinksResolveInsideTheirTree() {
  NotesFixture f;
  const auto sibling = ResolveMarkdownFileLink("other.md", f.note, f.ProjectNote());
  Expect(sibling.kind == MarkdownFileLinkKind::Text && sibling.path == (f.scope / "other.md").lexically_normal(),
         "a note's sibling resolves against the note's folder");
  const auto code = ResolveMarkdownFileLink("src/Parse.cpp", f.note, f.ProjectNote());
  Expect(code.kind == MarkdownFileLinkKind::Text && code.path == (f.project / "src/Parse.cpp").lexically_normal(),
         "a project note's code link falls back to the project root");
  const auto general = ResolveMarkdownFileLink("src/Parse.cpp", f.note, f.GeneralNote());
  Expect(general.kind == MarkdownFileLinkKind::NotFound, "a General note has no project to fall back to");
  Expect(microide::workspace::MarkdownLinkRefusal(general.kind, MarkdownTreeKind::Notes, "src/Parse.cpp:42")
                 .find("not found") != std::string::npos,
         "and says the file was not found");
  const auto climbing = ResolveMarkdownFileLink("../../../../.ssh/id_ed25519", f.note, f.ProjectNote());
  Expect(climbing.kind == MarkdownFileLinkKind::Outside, "a link that climbs out is refused before any stat");
  Expect(microide::workspace::MarkdownLinkRefusal(climbing.kind, MarkdownTreeKind::Notes, "../x")
                 .find("outside the notes") != std::string::npos,
         "and says it points outside the notes");
  const auto rooted = ResolveMarkdownFileLink("/attachments/spec.pdf", f.note, f.ProjectNote());
  Expect(rooted.kind == MarkdownFileLinkKind::Other && rooted.path == (f.scope / "attachments/spec.pdf"),
         "a leading slash is the tree's root, and a binary file goes to the desktop");
  std::error_code error;
  std::filesystem::create_symlink(f.temp.path() / "secret.txt", f.scope / "leak.md", error);
  Expect(!error, "the symlink is created");
  Expect(ResolveMarkdownFileLink("leak.md", f.note, f.ProjectNote()).kind == MarkdownFileLinkKind::Outside,
         "a symlink that leaves the tree is refused after it is resolved");
  std::filesystem::create_directory_symlink(f.temp.path(), f.project / "up", error);
  Expect(ResolveMarkdownFileLink("up/secret.txt", f.note, f.ProjectNote()).kind == MarkdownFileLinkKind::Outside,
         "so is one reached through the project fallback");
  const MarkdownScope remote{.local = false, .kind = MarkdownTreeKind::Project, .tree = f.project};
  const auto on_host = ResolveMarkdownFileLink("src/Missing.cpp", f.project / "README.md", remote);
  Expect(on_host.kind == MarkdownFileLinkKind::Text && on_host.path == f.project / "src/Missing.cpp",
         "a remote project's link is resolved by name and opened in the editor, which reads it from the host");
  Expect(ResolveMarkdownFileLink("../secret.txt", f.project / "README.md", remote).kind ==
             MarkdownFileLinkKind::Outside,
         "and still may not climb out");
}

void TestALinkNeverStartsAProgram() {
  NotesFixture f;
  const std::string binary("\x7f" "ELF\0\x02\x01"s);
  WriteFile(f.scope / "attachments" / "setup.desktop", "[Desktop Entry]\0Exec=x"s);
  WriteFile(f.scope / "attachments" / "INSTALL.EXE", "MZ" + binary);
  WriteFile(f.scope / "attachments" / "tool", binary);
  std::filesystem::permissions(f.scope / "attachments" / "tool", std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  WriteFile(f.scope / "attachments" / "run.sh", "#!/bin/sh\necho hi\n");
  std::filesystem::permissions(f.scope / "attachments" / "run.sh", std::filesystem::perms::owner_exec,
                               std::filesystem::perm_options::add);
  for (const char* program : {"attachments/setup.desktop", "attachments/INSTALL.EXE", "attachments/tool"}) {
    const auto link = ResolveMarkdownFileLink(program, f.note, f.ProjectNote());
    Expect(link.kind == MarkdownFileLinkKind::Program, std::string("not handed to the desktop: ") + program);
  }
  Expect(microide::workspace::MarkdownLinkRefusal(MarkdownFileLinkKind::Program, MarkdownTreeKind::Notes, "tool")
                 .find("does not start programs") != std::string::npos,
         "and the refusal says why");
  Expect(ResolveMarkdownFileLink("attachments/run.sh", f.note, f.ProjectNote()).kind == MarkdownFileLinkKind::Text,
         "an executable script is text: it opens in the editor, where nothing runs it");
  Expect(ResolveMarkdownFileLink("attachments/spec.pdf", f.note, f.ProjectNote()).kind == MarkdownFileLinkKind::Other,
         "a document still opens in its program");
  Expect(ResolveMarkdownFileLink("attachments", f.note, f.ProjectNote()).kind == MarkdownFileLinkKind::Other,
         "a folder is no program: the desktop shows it");
}

void TestAnUnresolvableSymlinkCountsAsOutside() {
  NotesFixture f;
  std::error_code error;
  std::filesystem::create_symlink(f.scope / "b", f.scope / "a", error);
  std::filesystem::create_symlink(f.scope / "a", f.scope / "b", error);
  Expect(!error, "the symlink loop is created");
  Expect(!microide::workspace::StaysInTreeOnDisk(f.scope / "a", f.scope),
         "a path whose symlinks cannot be resolved is not known to stay in the tree");
  Expect(microide::workspace::StaysInTreeOnDisk(f.scope / "other.md", f.scope), "a plain file in the tree does");
}

void TestSniffReadsOnlyTheHead() {
  TemporaryDirectory temp;
  std::string late_nul(200 * 1024, 'a');
  late_nul[150 * 1024] = '\0';
  WriteFile(temp.path() / "late.txt", late_nul);
  WriteFile(temp.path() / "early.bin", "ab\0cd"s);
  Expect(util::SniffTextFile(temp.path() / "late.txt", 64 * 1024) == util::TextFileReadStatus::Ok,
         "a NUL past the head is not seen");
  Expect(util::SniffTextFile(temp.path() / "early.bin", 64 * 1024) == util::TextFileReadStatus::Binary,
         "a NUL in the head is");
  Expect(util::SniffTextFile(temp.path() / "missing", 64) == util::TextFileReadStatus::Missing, "a missing file");
  Expect(util::SniffTextFile(temp.path(), 64) == util::TextFileReadStatus::Unreadable, "a folder");
}

void TestATabPathMatchesItsDocumentHoweverSpelled() {
  using microide::workspace::SameDocument;
  const std::filesystem::path document = "/p/docs/plan.md";
  Expect(SameDocument("/p/docs/plan.md", document), "the same path");
  Expect(SameDocument("/p/docs/./plan.md", document) && SameDocument("/p/src/../docs/plan.md", document),
         "a path with . or .. components");
  Expect(!SameDocument("/p/docs/other.md", document) && !SameDocument("/p/docs/../plan.md", document),
         "not another file");
}

void TestMarkdownLinkAtFindsTheLinkUnderTheColumn() {
  using microide::workspace::MarkdownLinkAt;
  const auto at = [](std::string_view line, std::size_t column) {
    return MarkdownLinkAt(line, column).value_or(microide::workspace::MarkdownSourceLink{}).destination;
  };
  const std::string_view inline_links = "see [the plan](docs/plan.md \"Plan\") and ![logo](<img/a b.png>) end";
  Expect(at(inline_links, 4) == "docs/plan.md" && at(inline_links, 10) == "docs/plan.md" &&
             at(inline_links, 20) == "docs/plan.md" && at(inline_links, 34) == "docs/plan.md",
         "anywhere on an inline link, its title left out: " + at(inline_links, 10));
  Expect(at(inline_links, 2).empty() && at(inline_links, 36).empty(), "not beside it");
  Expect(at(inline_links, 42) == "img/a b.png", "an image with an angle-bracket destination");
  Expect(at("[a [nested] b](x.md)", 1) == "x.md", "nested brackets in the text");
  Expect(at("[w](https://en.wikipedia.org/wiki/A_(b))", 2) == "https://en.wikipedia.org/wiki/A_(b)",
         "balanced parentheses in the destination");
  const std::string_view bare = "go to https://example.com/a(b). or mailto:me@example.com, now";
  Expect(at(bare, 8) == "https://example.com/a(b)", "a bare web URL without its trailing period: " + at(bare, 8));
  Expect(at(bare, 40) == "mailto:me@example.com", "a mail URL without its comma");
  Expect(at("<https://example.com/x> <me@example.com>", 3) == "https://example.com/x", "an autolink");
  Expect(at("<https://example.com/x> <me@example.com>", 30) == "mailto:me@example.com", "an email autolink");
  Expect(at("   [ref]: ../notes.md \"title\"", 12) == "../notes.md", "a reference definition");
  Expect(at("`[x](y.md)` and `https://example.com`", 3).empty() && at("`[x](y.md)` and `https://example.com`", 20).empty(),
         "nothing inside a code span");
  Expect(at("\\[x](y.md)", 2).empty(), "an escaped bracket is no link");
  Expect(at("https://example.com", 19).empty() && at("", 0).empty(), "past the end is nothing");
}

}

void RegisterMarkdownLinkTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MarkdownLink/DestinationsAreClassified", TestDestinationsAreClassified);
  AddTest(tests, "MarkdownLink/HeadingSlugsFollowGitHub", TestHeadingSlugsFollowGitHub);
  AddTest(tests, "MarkdownLink/FileLinksResolveInsideTheirTree", TestFileLinksResolveInsideTheirTree);
  AddTest(tests, "MarkdownLink/SniffReadsOnlyTheHead", TestSniffReadsOnlyTheHead);
  AddTest(tests, "MarkdownLink/ALinkNeverStartsAProgram", TestALinkNeverStartsAProgram);
  AddTest(tests, "MarkdownLink/AnUnresolvableSymlinkCountsAsOutside", TestAnUnresolvableSymlinkCountsAsOutside);
  AddTest(tests, "MarkdownLink/ATabPathMatchesItsDocumentHoweverSpelled", TestATabPathMatchesItsDocumentHoweverSpelled);
  AddTest(tests, "MarkdownLink/LinkAtFindsTheLinkUnderTheColumn", TestMarkdownLinkAtFindsTheLinkUnderTheColumn);
}

}
