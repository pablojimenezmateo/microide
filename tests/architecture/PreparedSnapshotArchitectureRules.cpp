#include "architecture/WorkspaceViewModelArchitectureRules.h"

#include "TestSupport.h"
#include "architecture/ArchitectureFileScanner.h"
#include "architecture/ArchitectureRuleFixtures.h"
#include "architecture/SourcePattern.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {

namespace {

enum class TextHold { Owns, KeptAliveByOwner, ReadsGeometryOnly };

struct BetweenFrameRead {
  std::string_view path;
  TextHold hold;
  std::string_view owner;
};

constexpr std::array<BetweenFrameRead, 23> kBetweenFrameReads = {{
    {"caret_visible", TextHold::Owns, ""},
    {"context_menu_rect", TextHold::Owns, ""},
    {"debug_pane.edits", TextHold::Owns, ""},
    {"debug_pane.visible", TextHold::Owns, ""},
    {"debug_toolbar", TextHold::Owns, ""},
    {"focus_autosave_armed", TextHold::Owns, ""},
    {"git_panel", TextHold::KeptAliveByOwner, "presentation"},
    {"markdown_views", TextHold::Owns, ""},
    {"menu_popup_rect", TextHold::Owns, ""},
    {"menu_popups", TextHold::Owns, ""},
    {"menu_submenu_rect", TextHold::Owns, ""},
    {"notification_toasts", TextHold::ReadsGeometryOnly, ""},
    {"pointer_occluder", TextHold::Owns, ""},
    {"search_sidebar.empty", TextHold::Owns, ""},
    {"search_sidebar.visible", TextHold::Owns, ""},
    {"settings_card", TextHold::ReadsGeometryOnly, ""},
    {"shortcuts_tab", TextHold::ReadsGeometryOnly, ""},
    {"sidebar_dock", TextHold::Owns, ""},
    {"sidebar_list", TextHold::Owns, ""},
    {"syntax_catch_up_owed", TextHold::Owns, ""},
    {"tooltip_card", TextHold::Owns, ""},
    {"tree_sidebar", TextHold::Owns, ""},
    {"window_title", TextHold::Owns, ""},
}};

constexpr std::string_view kFrameMember = "frame_state_";
constexpr std::string_view kSnapshotHeader = "src/workspace/render/PreparedFrameState.h";

bool IsIdentifierChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

std::string IdentifierAt(std::string_view text, std::size_t at) {
  std::size_t end = at;
  while (end < text.size() && IsIdentifierChar(text[end])) {
    ++end;
  }
  return std::string(text.substr(at, end - at));
}

std::size_t SkipSpaces(std::string_view text, std::size_t at) {
  while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])) != 0) {
    ++at;
  }
  return at;
}

std::optional<std::size_t> PreviousCodeChar(std::string_view text, std::size_t at) {
  while (at > 0) {
    --at;
    if (std::isspace(static_cast<unsigned char>(text[at])) == 0) {
      return at;
    }
  }
  return std::nullopt;
}

std::string PathAfter(std::string_view text, std::size_t dot) {
  std::string path = IdentifierAt(text, dot + 1);
  const std::size_t after = dot + 1 + path.size();
  if (after < text.size() && text[after] == '.' && after + 1 < text.size() && IsIdentifierChar(text[after + 1])) {
    path += "." + IdentifierAt(text, after + 1);
  }
  return path;
}

std::optional<std::string> CalleeOfArgument(std::string_view text, std::size_t at) {
  std::size_t depth = 0;
  while (at > 0) {
    --at;
    if (text[at] == ')') {
      ++depth;
    } else if (text[at] == '(') {
      if (depth == 0) {
        std::size_t end = at;
        while (end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
          --end;
        }
        std::size_t begin = end;
        while (begin > 0 && IsIdentifierChar(text[begin - 1])) {
          --begin;
        }
        return begin == end ? std::nullopt : std::optional<std::string>(std::string(text.substr(begin, end - begin)));
      }
      --depth;
    } else if (text[at] == ';' || text[at] == '{' || text[at] == '}') {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> MatchingBrace(std::string_view text, const std::vector<bool>& mask, std::size_t open) {
  std::size_t depth = 0;
  for (std::size_t i = open; i < text.size(); ++i) {
    if (!mask[i]) {
      continue;
    }
    if (text[i] == '{') {
      ++depth;
    } else if (text[i] == '}' && --depth == 0) {
      return i;
    }
  }
  return std::nullopt;
}

struct SourceFile {
  std::filesystem::path path;
  std::string text;
  std::vector<bool> mask;
};

struct SnapshotRead {
  std::string path;
  std::filesystem::path file;
  std::size_t line = 0;
};

struct Member {
  std::string type;
  std::string name;
};

struct StructBody {
  std::filesystem::path file;
  std::size_t line = 0;
  std::vector<Member> members;
};

bool EndsInParameterList(const std::string& statement) {
  static const SourcePattern parameters(R"(\)\s*(const\s*)?(noexcept\s*)?(override\s*)?(final\s*)?$)");
  return Search(statement, parameters);
}

std::vector<Member> MembersOf(std::string_view body) {
  std::vector<Member> members;
  std::string statement;
  std::size_t depth = 0;
  bool function_body = false;
  for (const char c : body) {
    if (c == '{') {
      if (depth == 0) {
        function_body = EndsInParameterList(statement);
      }
      ++depth;
      continue;
    }
    if (c == '}') {
      if (depth > 0 && --depth == 0 && function_body) {
        statement.clear();
        function_body = false;
      }
      continue;
    }
    if (depth > 0) {
      continue;
    }
    if (c != ';') {
      statement.push_back(c);
      continue;
    }
    static const SourcePattern access(R"(^\s*(public|private|protected)\s*:)");
    std::string declaration = EraseMatches(statement, access);
    statement.clear();
    static const SourcePattern defaulted(R"(\)\s*(const\s*)?=\s*(default|delete|0)\s*$)");
    if (Search(declaration, defaulted)) {
      continue;
    }
    if (const std::size_t equals = declaration.find('='); equals != std::string::npos) {
      declaration.resize(equals);
    }
    static const SourcePattern skipped(R"(^\s*(struct|class|enum|union|using|static|friend|template|typedef)\b)");
    if (EndsInParameterList(declaration) || Search(declaration, skipped)) {
      continue;
    }
    static const SourcePattern member(R"(^\s*(.*\S)\s+(\w+)\s*(\[[^\]]*\])?\s*$)");
    SourceMatch match;
    if (MatchesWhole(declaration, match, member)) {
      members.push_back(Member{.type = match[1].str(), .name = match[2].str()});
    }
  }
  return members;
}

std::map<std::string, StructBody> StructsIn(const std::vector<SourceFile>& headers) {
  std::map<std::string, StructBody> structs;
  static const SourcePattern head(R"(\bstruct\s+(\w+)\s*(final\s*)?\{)");
  for (const SourceFile& header : headers) {
    for (SourceMatchIterator it(header.text.begin(), header.text.end(), head), none; it != none; ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      const std::size_t open = at + static_cast<std::size_t>(it->length()) - 1;
      if (!header.mask[at]) {
        continue;
      }
      const std::optional<std::size_t> close = MatchingBrace(header.text, header.mask, open);
      if (!close.has_value()) {
        continue;
      }
      structs.try_emplace((*it)[1].str(),
                          StructBody{.file = header.path,
                                     .line = LineNumberAt(header.text, at),
                                     .members = MembersOf(std::string_view(header.text).substr(
                                         open + 1, *close - open - 1))});
    }
  }
  return structs;
}

bool HoldsBorrowedText(std::string_view type) {
  static const SourcePattern borrowed(R"(\bstd::string_view\b|\bstd::span\s*<|\bchar\s*\*|\bwstring_view\b)");
  const std::string text(type);
  return Search(text, borrowed);
}

bool IsOwningHandle(std::string_view type) {
  const std::string_view trimmed = type.substr(type.find_first_not_of(" \t\n"));
  return trimmed.starts_with("std::shared_ptr<") || trimmed.starts_with("std::unique_ptr<");
}

void CollectBorrowedText(const std::map<std::string, StructBody>& structs, const std::string& type,
                         const std::string& chain, std::set<std::string>& visited, std::vector<std::string>& found) {
  if (IsOwningHandle(type)) {
    return;
  }
  if (HoldsBorrowedText(type)) {
    found.push_back(chain + " (" + type + ")");
    return;
  }
  static const SourcePattern identifier(R"([A-Za-z_]\w*)");
  for (SourceMatchIterator it(type.begin(), type.end(), identifier), none; it != none; ++it) {
    const std::string name = it->str();
    const auto body = structs.find(name);
    if (body == structs.end() || !visited.insert(name).second) {
      continue;
    }
    for (const Member& member : body->second.members) {
      CollectBorrowedText(structs, member.type, chain + "." + member.name, visited, found);
    }
  }
}

std::optional<Member> MemberNamed(const StructBody& body, std::string_view name) {
  const auto it = std::ranges::find_if(body.members, [name](const Member& member) { return member.name == name; });
  return it == body.members.end() ? std::nullopt : std::optional<Member>(*it);
}

std::optional<std::string> StructNameOf(const std::map<std::string, StructBody>& structs, const std::string& type) {
  static const SourcePattern identifier(R"([A-Za-z_]\w*)");
  for (SourceMatchIterator it(type.begin(), type.end(), identifier), none; it != none; ++it) {
    if (structs.contains(it->str())) {
      return it->str();
    }
  }
  return std::nullopt;
}

const BetweenFrameRead* ClassificationOf(std::string_view path) {
  for (const BetweenFrameRead& entry : kBetweenFrameReads) {
    if (path == entry.path ||
        (entry.path.find('.') == std::string_view::npos && path.starts_with(std::string(entry.path) + "."))) {
      return &entry;
    }
  }
  return nullptr;
}

struct CalleeDefinition {
  const SourceFile* file = nullptr;
  std::string parameter;
  std::size_t open = 0;
  std::size_t close = 0;
};

std::optional<CalleeDefinition> FindFrameCallee(const std::vector<SourceFile>& sources, const std::string& name) {
  const SourcePattern signature("\\b" + name + R"(\s*\(\s*const\s+PreparedFrameState\s*&\s*(\w+))");
  for (const SourceFile& source : sources) {
    for (SourceMatchIterator it(source.text.begin(), source.text.end(), signature), none; it != none; ++it) {
      const auto at = static_cast<std::size_t>(it->position());
      const std::size_t open = source.text.find_first_of("{;", at);
      if (!source.mask[at] || open == std::string::npos || source.text[open] != '{') {
        continue;
      }
      const std::optional<std::size_t> close = MatchingBrace(source.text, source.mask, open);
      if (close.has_value()) {
        return CalleeDefinition{.file = &source, .parameter = (*it)[1].str(), .open = open, .close = *close};
      }
    }
  }
  return std::nullopt;
}

void CollectCalleeReads(RuleResult& result, const CalleeDefinition& callee, const std::string& name,
                        const SnapshotRead& call, std::vector<SnapshotRead>& reads) {
  const std::string& text = callee.file->text;
  const std::string& parameter = callee.parameter;
  for (std::size_t at = text.find(parameter, callee.open); at != std::string::npos && at < callee.close;
       at = text.find(parameter, at + parameter.size())) {
    const std::size_t after = at + parameter.size();
    if (!callee.file->mask[at] || (at > 0 && IsIdentifierChar(text[at - 1])) ||
        (after < text.size() && IsIdentifierChar(text[after]))) {
      continue;
    }
    if (after < text.size() && text[after] == '.') {
      reads.push_back(SnapshotRead{.path = PathAfter(text, after), .file = call.file, .line = call.line});
      continue;
    }
    result.violations.push_back(Violation{
        .path = callee.file->path,
        .line = LineNumberAt(text, at),
        .message = name + " is handed the whole prepared frame between frames and passes it on whole; read "
                           "the snapshot fields it needs so each one is classified"});
  }
}

std::vector<SourceFile> LoadSources(const std::filesystem::path& root, std::span<const std::string_view> extensions) {
  std::vector<SourceFile> files;
  for (const std::filesystem::path& path : SourceFilesUnder(root, extensions)) {
    std::string text = ReadText(path);
    std::vector<bool> mask = BuildCodeMask(text);
    files.push_back(SourceFile{.path = path, .text = std::move(text), .mask = std::move(mask)});
  }
  return files;
}

bool IsFrameUnit(const std::filesystem::path& path) {
  const std::string generic = path.generic_string();
  return generic.find("/render/") != std::string::npos;
}

}

RuleResult CheckBetweenFrameReadsHoldNoBorrowedText(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "a prepared snapshot read between frames owns its text or names what keeps it alive";
  result.hard_fail = true;
  const std::filesystem::path workspace = repo_root / "src/workspace";
  const std::filesystem::path snapshot_header = repo_root / kSnapshotHeader;
  if (!RequireRuleTarget(result, snapshot_header) || !RequireRuleTarget(result, workspace)) {
    return result;
  }
  static constexpr std::array<std::string_view, 1> kHeaders = {".h"};
  const std::vector<SourceFile> sources = LoadSources(workspace, kDefaultSourceExtensions);
  const std::map<std::string, StructBody> structs = StructsIn(LoadSources(workspace, kHeaders));
  const auto frame = structs.find("PreparedFrameState");
  if (frame == structs.end()) {
    result.missing_targets.push_back(Violation{
        .path = snapshot_header, .line = 1, .message = "struct PreparedFrameState not found"});
    return result;
  }

  std::vector<SnapshotRead> reads;
  for (const SourceFile& source : sources) {
    if (IsFrameUnit(source.path)) {
      continue;
    }
    const std::string& text = source.text;
    for (const std::size_t at : FindCodeLiteralOccurrences(text, kFrameMember)) {
      const std::size_t after = at + kFrameMember.size();
      if ((at > 0 && IsIdentifierChar(text[at - 1])) || (after < text.size() && IsIdentifierChar(text[after]))) {
        continue;
      }
      const SnapshotRead here{.file = source.path, .line = LineNumberAt(text, at)};
      if (after < text.size() && text[after] == '.') {
        reads.push_back(SnapshotRead{.path = PathAfter(text, after), .file = here.file, .line = here.line});
        continue;
      }
      const std::size_t next = SkipSpaces(text, after);
      if (next < text.size() && (text[next] == '(' || text[next] == '{')) {
        continue;
      }
      const std::optional<std::size_t> previous = PreviousCodeChar(text, at);
      const bool argument = previous.has_value() && (text[*previous] == '(' || text[*previous] == ',') &&
                            next < text.size() && (text[next] == ',' || text[next] == ')');
      const std::optional<std::string> callee = argument ? CalleeOfArgument(text, at) : std::nullopt;
      const std::optional<CalleeDefinition> definition =
          callee.has_value() ? FindFrameCallee(sources, *callee) : std::nullopt;
      if (!definition.has_value()) {
        result.violations.push_back(Violation{
            .path = source.path,
            .line = here.line,
            .message = "the whole prepared frame is used between frames where its reads cannot be followed; "
                       "read the snapshot fields, or pass the frame to a function taking "
                       "const PreparedFrameState& whose reads this rule follows"});
        continue;
      }
      CollectCalleeReads(result, *definition, *callee, here, reads);
    }
  }

  std::set<std::string_view> used;
  for (const SnapshotRead& read : reads) {
    const BetweenFrameRead* entry = ClassificationOf(read.path);
    if (entry == nullptr) {
      result.violations.push_back(Violation{
          .path = read.file,
          .line = read.line,
          .message = "frame_state_." + read.path +
                     " is read between frames but not classified in kBetweenFrameReads: say whether it owns "
                     "its text, names the member that keeps its text alive, or is read for geometry only "
                     "(a borrowed view read after the next input event dangles)"});
      continue;
    }
    used.insert(entry->path);
  }

  for (const BetweenFrameRead& entry : kBetweenFrameReads) {
    if (!used.contains(entry.path)) {
      result.violations.push_back(Violation{
          .path = snapshot_header,
          .line = 1,
          .message = "kBetweenFrameReads classifies " + std::string(entry.path) +
                     ", which nothing reads between frames any more: drop the entry"});
      continue;
    }
    const std::string path(entry.path);
    const std::string field = path.substr(0, path.find('.'));
    const std::optional<Member> member = MemberNamed(frame->second, field);
    if (!member.has_value()) {
      result.violations.push_back(Violation{
          .path = snapshot_header,
          .line = frame->second.line,
          .message = "PreparedFrameState has no member " + field + " (kBetweenFrameReads is stale)"});
      continue;
    }
    std::optional<Member> target = member;
    if (path.find('.') != std::string::npos) {
      const std::optional<std::string> owner_type = StructNameOf(structs, member->type);
      target = owner_type.has_value() ? MemberNamed(structs.at(*owner_type), path.substr(field.size() + 1))
                                      : std::nullopt;
      if (!target.has_value()) {
        result.violations.push_back(Violation{
            .path = snapshot_header,
            .line = frame->second.line,
            .message = "the snapshot path " + path + " does not resolve (kBetweenFrameReads is stale)"});
        continue;
      }
    }
    if (entry.hold == TextHold::Owns) {
      std::set<std::string> visited;
      std::vector<std::string> borrowed;
      CollectBorrowedText(structs, target->type, path, visited, borrowed);
      for (const std::string& where : borrowed) {
        result.violations.push_back(Violation{
            .path = snapshot_header,
            .line = frame->second.line,
            .message = "frame_state_." + path + " is read between frames and must own its text, but " + where +
                       " borrows storage the snapshot does not own: copy it into the snapshot (a reused "
                       "buffer and offsets), or hold static text as util::StaticText"});
      }
    } else if (entry.hold == TextHold::KeptAliveByOwner) {
      const std::optional<std::string> type = StructNameOf(structs, target->type);
      const std::optional<Member> owner =
          type.has_value() ? MemberNamed(structs.at(*type), entry.owner) : std::nullopt;
      if (!owner.has_value() || !IsOwningHandle(owner->type)) {
        result.violations.push_back(Violation{
            .path = snapshot_header,
            .line = frame->second.line,
            .message = "frame_state_." + path + " borrows text kept alive by its member " +
                       std::string(entry.owner) + ", which is not an owning handle (std::shared_ptr) in it"});
      }
    }
  }
  return result;
}

void RunBetweenFrameReadRuleFixtures() {
  TemporaryDirectory dir;
  const std::filesystem::path& root = dir.path();
  Expect(!CheckBetweenFrameReadsHoldNoBorrowedText(root).missing_targets.empty(),
         "a tree without the prepared frame must report a missing target");

  std::string snapshot =
      "struct RowPaint {\n  SDL_FRect rect{};\n  std::size_t label_at = 0;\n};\n"
      "struct ListPaint {\n  std::array<RowPaint, static_cast<std::size_t>(Slot::Count)> rows{};\n  std::string text;\n"
      "  std::string_view Label(const RowPaint& row) const { return std::string_view(text); }\n};\n"
      "struct BorrowedRowPaint {\n  std::string_view label;\n};\n"
      "struct Presentation {\n  std::string label;\n};\n"
      "struct PanelPaint {\n  std::shared_ptr<const Presentation> presentation;\n"
      "  std::vector<BorrowedRowPaint> rows;\n};\n"
      "struct GridPaint {\n  bool visible = false;\n  std::vector<BorrowedRowPaint> rows;\n"
      "  std::optional<RowPaint> empty;\n  std::vector<RowPaint> edits;\n};\n"
      "struct PreparedFrameState {\n";
  for (const BetweenFrameRead& entry : kBetweenFrameReads) {
    const std::string path(entry.path);
    const std::string field = path.substr(0, path.find('.'));
    if (snapshot.find(" " + field + ";") != std::string::npos) {
      continue;
    }
    snapshot += entry.hold == TextHold::KeptAliveByOwner ? "  PanelPaint " + field + ";\n"
                : path.find('.') != std::string::npos   ? "  GridPaint " + field + ";\n"
                : entry.hold == TextHold::Owns          ? "  ListPaint " + field + ";\n"
                                                        : "  GridPaint " + field + ";\n";
  }
  snapshot += "};\n";
  WriteFile(root / kSnapshotHeader, snapshot);
  std::string reader = "void Reader() {\n";
  for (const BetweenFrameRead& entry : kBetweenFrameReads) {
    reader += "  Use(frame_state_." + std::string(entry.path) + ");\n";
  }
  reader += "}\n";
  const std::filesystem::path reader_file = root / "src/workspace/shell/Reader.cpp";
  WriteFile(reader_file, reader);
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.empty(),
         "classified reads of owning, kept-alive and geometry-only snapshots must pass");

  WriteFile(root / "src/workspace/render/ListPaint.cpp", "void Paint() { Use(frame_state_.unlisted); }\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.empty(),
         "a frame unit under render/ reads its snapshot inside the frame and is not a between-frame reader");

  WriteFile(reader_file, reader + "void Hover() { Use(frame_state_.unlisted); }\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.size() == 1,
         "an unclassified between-frame read must be flagged");

  WriteFile(reader_file, reader + "void Hover() { const auto& frame = frame_state_; }\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.size() == 1,
         "binding the whole frame between frames must be flagged: its reads cannot be followed");

  WriteFile(root / "src/workspace/render/Hit.cpp",
            "std::optional<int> HitList(const PreparedFrameState& frame, float x) {\n"
            "  return frame.unlisted.rows.size();\n}\n");
  WriteFile(reader_file, reader + "void Hover() { (void)HitList(frame_state_, 1.0f); }\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.size() == 1,
         "a field a whole-frame callee reads is a between-frame read and must be classified");
  WriteFile(root / "src/workspace/render/Hit.cpp",
            "std::optional<int> HitList(const PreparedFrameState& frame, float x) {\n"
            "  return Other(frame);\n}\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.size() == 1,
         "a whole-frame callee that passes the frame on whole must be flagged");
  std::filesystem::remove(root / "src/workspace/render/Hit.cpp");

  WriteFile(reader_file, reader);
  std::string borrowed = snapshot;
  borrowed.replace(borrowed.find("std::size_t label_at = 0;"), 25, "std::string_view label;");
  WriteFile(root / kSnapshotHeader, borrowed);
  Expect(!CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.empty(),
         "a row view in a snapshot classified as owning its text must be flagged, through vectors of rows");

  std::string ownerless = snapshot;
  ownerless.replace(ownerless.find("std::shared_ptr<const Presentation> presentation;"), 49,
                    "const Presentation* presentation;");
  WriteFile(root / kSnapshotHeader, ownerless);
  Expect(!CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.empty(),
         "a kept-alive snapshot whose owner is not an owning handle must be flagged");

  WriteFile(root / kSnapshotHeader, snapshot);
  std::string fewer = "void Reader() {\n";
  for (std::size_t i = 1; i < kBetweenFrameReads.size(); ++i) {
    fewer += "  Use(frame_state_." + std::string(kBetweenFrameReads[i].path) + ");\n";
  }
  WriteFile(reader_file, fewer + "}\n");
  Expect(CheckBetweenFrameReadsHoldNoBorrowedText(root).violations.size() == 1,
         "a classification nothing reads any more must be flagged: the list cannot go stale");
}

}
