#include "project/NotesLibrary.h"

#include "platform/AppDirectories.h"
#include "util/CrashPoint.h"
#include "util/DurableFile.h"
#include "util/PerformanceCounters.h"
#include "util/PosixFd.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <functional>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::project::notes {

namespace {

constexpr int kMaxAttachmentCandidates = 10000;
constexpr std::string_view kFallbackAttachmentName = "attachment";
constexpr std::array<std::string_view, 7> kImageExtensions = {".png", ".jpg", ".jpeg", ".gif",
                                                              ".webp", ".svg", ".bmp"};

bool IsControlByte(unsigned char c) { return c < 0x20 || c == 0x7f; }

bool IsAsciiPunctuation(char c) {
  return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

std::error_code ErrnoCode(int value) { return {value != 0 ? value : EIO, std::generic_category()}; }

bool Fail(std::error_code* error, std::error_code why) {
  if (error != nullptr) {
    *error = why;
  }
  return false;
}

std::string_view ExtensionOf(std::string_view name) {
  const std::size_t dot = name.rfind('.');
  return dot == std::string_view::npos || dot == 0 ? std::string_view{} : name.substr(dot);
}

std::string_view StemOf(std::string_view name) { return name.substr(0, name.size() - ExtensionOf(name).size()); }

std::string SanitizedAttachmentName(std::string_view original_name) {
  const std::size_t slash = original_name.rfind('/');
  if (slash != std::string_view::npos) {
    original_name.remove_prefix(slash + 1);
  }
  std::string name;
  name.reserve(original_name.size());
  for (const char c : original_name) {
    name.push_back(IsControlByte(static_cast<unsigned char>(c)) ? '-' : c);
  }
  if (name.empty() || name == "." || name == "..") {
    return std::string(kFallbackAttachmentName);
  }
  return name;
}

void AppendEscapedLinkText(std::string& out, std::string_view text) {
  for (const char c : text) {
    if (c == '\\' || c == '[' || c == ']') {
      out.push_back('\\');
    }
    out.push_back(c);
  }
}

bool DestinationNeedsAngleBrackets(std::string_view name) {
  return name.find_first_of(" \t()<>\\") != std::string_view::npos;
}

void AppendDestination(std::string& out, std::string_view name) {
  const bool angle = DestinationNeedsAngleBrackets(name);
  if (angle) {
    out.push_back('<');
  }
  out.append(kAttachmentsFolder);
  out.push_back('/');
  for (const char c : name) {
    if (c == '%') {
      out.append("%25");
      continue;
    }
    if (angle && (c == '<' || c == '>' || c == '\\')) {
      out.push_back('\\');
    }
    out.push_back(c);
  }
  if (angle) {
    out.push_back('>');
  }
}

int HexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::string PercentDecoded(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && HexValue(text[i + 1]) >= 0 && HexValue(text[i + 2]) >= 0) {
      out.push_back(static_cast<char>(HexValue(text[i + 1]) * 16 + HexValue(text[i + 2])));
      i += 2;
      continue;
    }
    out.push_back(text[i]);
  }
  return out;
}

std::size_t SkipDestinationLeadingSpace(std::string_view text, std::size_t at) {
  bool newline_seen = false;
  while (at < text.size()) {
    const char c = text[at];
    if (c == ' ' || c == '\t') {
      ++at;
    } else if (c == '\n' && !newline_seen) {
      newline_seen = true;
      ++at;
    } else {
      break;
    }
  }
  return at;
}

std::optional<std::string> ReadAngleDestination(std::string_view text, std::size_t at) {
  std::string raw;
  for (std::size_t i = at + 1; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\n' || c == '<') {
      return std::nullopt;
    }
    if (c == '>') {
      return raw;
    }
    if (c == '\\' && i + 1 < text.size() && IsAsciiPunctuation(text[i + 1])) {
      raw.push_back(text[++i]);
      continue;
    }
    raw.push_back(c);
  }
  return std::nullopt;
}

std::string ReadBareDestination(std::string_view text, std::size_t at) {
  std::string raw;
  int depth = 0;
  for (std::size_t i = at; i < text.size(); ++i) {
    const char c = text[i];
    if (c == ' ' || IsControlByte(static_cast<unsigned char>(c))) {
      break;
    }
    if (c == '\\' && i + 1 < text.size() && IsAsciiPunctuation(text[i + 1])) {
      raw.push_back(text[++i]);
      continue;
    }
    if (c == '(') {
      ++depth;
    } else if (c == ')') {
      if (depth == 0) {
        break;
      }
      --depth;
    }
    raw.push_back(c);
  }
  return raw;
}

std::optional<std::string> StoredNameOfDestination(std::string_view raw) {
  std::string decoded = PercentDecoded(raw);
  std::string_view rest = decoded;
  while (rest.starts_with("./")) {
    rest.remove_prefix(2);
  }
  if (!rest.starts_with(kAttachmentsFolder) || rest.size() <= kAttachmentsFolder.size() ||
      rest[kAttachmentsFolder.size()] != '/') {
    return std::nullopt;
  }
  rest.remove_prefix(kAttachmentsFolder.size() + 1);
  if (rest.empty() || rest == "." || rest == ".." || rest.find('/') != std::string_view::npos ||
      rest.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }
  return std::string(rest);
}

bool IsBackslashEscaped(std::string_view text, std::size_t at) {
  std::size_t backslashes = 0;
  while (backslashes < at && text[at - 1 - backslashes] == '\\') {
    ++backslashes;
  }
  return backslashes % 2 == 1;
}

void CollectDestinationAt(std::string_view text, std::size_t at, std::vector<std::string>& names) {
  at = SkipDestinationLeadingSpace(text, at);
  if (at >= text.size()) {
    return;
  }
  const std::optional<std::string> raw =
      text[at] == '<' ? ReadAngleDestination(text, at) : std::optional<std::string>(ReadBareDestination(text, at));
  if (!raw.has_value()) {
    return;
  }
  if (std::optional<std::string> name = StoredNameOfDestination(*raw)) {
    names.push_back(std::move(*name));
  }
}

struct ScopeView {
  ScopeKind kind = ScopeKind::General;
  std::string_view project_key;
};

std::string NormalRootText(const std::filesystem::path& root) {
  std::string text = root.lexically_normal().native();
  while (!text.empty() && text.back() == '/') {
    text.pop_back();
  }
  return text;
}

bool IsLexicallyNormalAbsolute(std::string_view path) {
  if (path.empty() || path.front() != '/') {
    return false;
  }
  return path.find("//") == std::string_view::npos && path.find("/./") == std::string_view::npos &&
         path.find("/../") == std::string_view::npos && !path.ends_with("/.") && !path.ends_with("/..");
}

std::optional<ScopeView> LocateScopeInNormalPath(std::string_view path, std::string_view normal_root) {
  if (!path.starts_with(normal_root) || path.size() <= normal_root.size() + 1 || path[normal_root.size()] != '/') {
    return std::nullopt;
  }
  std::string_view rest = path.substr(normal_root.size() + 1);
  const std::string_view folder = rest.substr(0, rest.find('/'));
  if (folder == kGeneralFolder) {
    return ScopeView{};
  }
  if (folder != kProjectsFolder || rest.size() <= folder.size() + 1) {
    return std::nullopt;
  }
  rest.remove_prefix(folder.size() + 1);
  const std::string_view key = rest.substr(0, rest.find('/'));
  if (key.empty()) {
    return std::nullopt;
  }
  return ScopeView{.kind = ScopeKind::Project, .project_key = key};
}

std::size_t ScopeFolderEnd(std::string_view path, std::string_view normal_root, const ScopeView& scope) {
  if (scope.kind == ScopeKind::Project) {
    return static_cast<std::size_t>(scope.project_key.data() - path.data()) + scope.project_key.size();
  }
  return normal_root.size() + 1 + kGeneralFolder.size();
}

bool IsNoteInNormalPath(std::string_view path, std::string_view normal_root) {
  const std::optional<ScopeView> scope = LocateScopeInNormalPath(path, normal_root);
  if (!scope.has_value()) {
    return false;
  }
  const std::string_view rest = path.substr(ScopeFolderEnd(path, normal_root, *scope));
  return rest.size() > 1 && rest.front() == '/' && IsNoteFileName(rest.substr(1));
}

std::optional<Scope> ToScope(std::optional<ScopeView> view) {
  if (!view.has_value()) {
    return std::nullopt;
  }
  return Scope{.kind = view->kind, .project_key = std::string(view->project_key)};
}

template <typename Use>
auto WithNormalAbsolutePath(std::string_view path, Use use) -> decltype(use(path)) {
  if (path.empty() || path.front() != '/') {
    return {};
  }
  if (IsLexicallyNormalAbsolute(path)) {
    return use(path);
  }
  const std::string normal = std::filesystem::path(path).lexically_normal().native();
  return use(std::string_view(normal));
}

std::optional<Scope> LocateScope(std::string_view path, std::string_view normal_root) {
  return WithNormalAbsolutePath(path, [normal_root](std::string_view normal) {
    return ToScope(LocateScopeInNormalPath(normal, normal_root));
  });
}

using StagingWriter = std::function<bool(const std::filesystem::path& staging, std::error_code* error)>;

std::optional<std::string> StoreStaged(const std::filesystem::path& attachments_folder, std::string_view desired_name,
                                       const StagingWriter& write_staging, std::error_code* error) {
  std::error_code why;
  std::filesystem::create_directories(attachments_folder, why);
  if (why) {
    Fail(error, why);
    return std::nullopt;
  }
  const std::string first = AttachmentCandidate(desired_name, 1);
  const std::filesystem::path staging = util::UniqueTemporaryPath(attachments_folder / first);
  const auto abandon = [&](std::error_code reason) {
    std::error_code ignored;
    std::filesystem::remove(staging, ignored);
    Fail(error, reason);
    return std::nullopt;
  };
  if (!write_staging(staging, &why)) {
    return abandon(why);
  }
  if (const int code = util::FaultPoint("notes.attachment-staged", staging.native()); code != 0) {
    return abandon(ErrnoCode(code));
  }
  for (int n = 1; n <= kMaxAttachmentCandidates; ++n) {
    std::string candidate = n == 1 ? first : AttachmentCandidate(desired_name, n);
    if (util::RenameNoReplace(staging, attachments_folder / candidate, &why)) {
      (void)util::FsyncDirectory(attachments_folder);
      return candidate;
    }
    if (why != std::errc::file_exists) {
      return abandon(why);
    }
  }
  return abandon(ErrnoCode(EEXIST));
}

bool CopyRegularFileDurably(const std::filesystem::path& source, const std::filesystem::path& staging,
                            std::error_code* error) {
  const util::UniqueFd in(::open(source.c_str(), O_RDONLY | O_CLOEXEC));
  if (!in.IsValid()) {
    return Fail(error, ErrnoCode(errno));
  }
  struct stat info {};
  if (::fstat(in.Get(), &info) != 0) {
    return Fail(error, ErrnoCode(errno));
  }
  if (!S_ISREG(info.st_mode)) {
    return Fail(error, ErrnoCode(S_ISDIR(info.st_mode) ? EISDIR : EINVAL));
  }
  util::UniqueFd out(::open(staging.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644));
  if (!out.IsValid()) {
    return Fail(error, ErrnoCode(errno));
  }
  if (!util::CopyDescriptorContents(in.Get(), out.Get(), error)) {
    return false;
  }
  if (::fsync(out.Get()) != 0 || ::close(out.Release()) != 0) {
    return Fail(error, ErrnoCode(errno));
  }
  return true;
}

}

const std::filesystem::path& NotesRoot() {
  struct RootMemo {
    bool resolved = false;
    std::string xdg_data_home;
    std::string home;
    std::filesystem::path root;
  };
  thread_local RootMemo memo;
  const char* xdg_data_home = std::getenv("XDG_DATA_HOME");
  const char* home = std::getenv("HOME");
  const std::string_view xdg_value = xdg_data_home != nullptr ? xdg_data_home : "";
  const std::string_view home_value = home != nullptr ? home : "";
  if (!memo.resolved || xdg_value != memo.xdg_data_home || home_value != memo.home) {
    memo.resolved = true;
    memo.xdg_data_home.assign(xdg_value);
    memo.home.assign(home_value);
    const std::filesystem::path data = platform::ResolveAppDirectory(platform::UserDirectoryKind::Data, "microide");
    memo.root = data.empty() ? std::filesystem::path{} : std::filesystem::path(NormalRootText(data / "notes"));
  }
  return memo.root;
}

std::filesystem::path ScopeFolder(const std::filesystem::path& notes_root, const Scope& scope) {
  if (notes_root.empty()) {
    return {};
  }
  if (scope.kind == ScopeKind::General) {
    return notes_root / kGeneralFolder;
  }
  if (scope.project_key.empty()) {
    return {};
  }
  return notes_root / kProjectsFolder / scope.project_key;
}

std::filesystem::path AttachmentsFolder(const std::filesystem::path& scope_folder) {
  return scope_folder / kAttachmentsFolder;
}

std::filesystem::path NotePath(const std::filesystem::path& scope_folder, std::string_view name) {
  std::string file_name(name);
  file_name.append(kNoteExtension);
  return scope_folder / file_name;
}

std::optional<Scope> ScopeOf(const std::filesystem::path& path, const std::filesystem::path& notes_root) {
  if (notes_root.empty()) {
    return std::nullopt;
  }
  return LocateScope(path.native(), NormalRootText(notes_root));
}

std::optional<Scope> ScopeOf(const std::filesystem::path& path) {
  const std::filesystem::path& root = NotesRoot();
  if (root.empty()) {
    return std::nullopt;
  }
  return LocateScope(path.native(), root.native());
}

bool IsInNotes(const std::filesystem::path& path) {
  const std::filesystem::path& root = NotesRoot();
  return !root.empty() && WithNormalAbsolutePath(path.native(), [&root](std::string_view normal) {
           return LocateScopeInNormalPath(normal, root.native()).has_value();
         });
}

bool IsNoteFileName(std::string_view file_name) {
  return file_name.size() > kNoteExtension.size() && !file_name.starts_with('.') &&
         file_name.find('/') == std::string_view::npos && file_name.ends_with(kNoteExtension);
}

bool IsNote(const std::filesystem::path& path, const std::filesystem::path& notes_root) {
  return !notes_root.empty() && WithNormalAbsolutePath(path.native(), [&notes_root](std::string_view normal) {
           return IsNoteInNormalPath(normal, notes_root.native());
         });
}

bool IsNote(const std::filesystem::path& path) { return IsNote(path, NotesRoot()); }

NameRefusal ValidateNoteName(std::string_view name, std::span<const NoteEntry> scope_listing) {
  if (name.empty()) {
    return NameRefusal::Empty;
  }
  if (name.front() == '.') {
    return NameRefusal::LeadingDot;
  }
  if (name.find('/') != std::string_view::npos) {
    return NameRefusal::Slash;
  }
  if (std::ranges::any_of(name, [](char c) { return IsControlByte(static_cast<unsigned char>(c)); })) {
    return NameRefusal::ControlCharacter;
  }
  if (std::ranges::any_of(scope_listing, [name](const NoteEntry& entry) { return entry.name == name; })) {
    return NameRefusal::Duplicate;
  }
  return NameRefusal::None;
}

std::vector<std::string> ListProjectKeys(const std::filesystem::path& projects_folder) {
  std::vector<std::string> keys;
  std::error_code why;
  std::filesystem::directory_iterator it(projects_folder, why);
  for (const std::filesystem::directory_iterator end; !why && it != end; it.increment(why)) {
    std::string name = it->path().filename().string();
    std::error_code type_error;
    if (!name.starts_with('.') && it->is_directory(type_error)) {
      keys.push_back(std::move(name));
    }
  }
  std::ranges::sort(keys);
  return keys;
}

std::string ProjectKeyName(std::string_view project_key) {
  const std::size_t dash = project_key.rfind('-');
  return std::string(dash == std::string_view::npos || dash == 0 ? project_key : project_key.substr(0, dash));
}

namespace {

constexpr std::string_view kEllipsis = "\xE2\x80\xA6";

bool IsUtf8Continuation(char byte) { return (static_cast<unsigned char>(byte) & 0xC0u) == 0x80u; }

std::string_view TrimSpaces(std::string_view line) {
  const std::size_t first = line.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  return line.substr(first, line.find_last_not_of(" \t\r") + 1 - first);
}

}

std::optional<std::string> FirstMatchingLine(std::string_view text, std::string_view query, std::size_t width) {
  if (query.empty()) {
    return std::nullopt;
  }
  const std::size_t at = util::FindCaseInsensitiveAscii(text, query);
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t line_start = text.rfind('\n', at) == std::string_view::npos ? 0 : text.rfind('\n', at) + 1;
  const std::size_t line_end = std::min(text.find('\n', at), text.size());
  const std::string_view whole = text.substr(line_start, line_end - line_start);
  const std::string_view line = TrimSpaces(whole);
  if (line.size() <= width) {
    return std::string(line);
  }
  const std::size_t line_offset = static_cast<std::size_t>(line.data() - text.data());
  const std::size_t match = at > line_offset ? at - line_offset : 0;
  const std::size_t room = width > query.size() ? width - query.size() : 0;
  std::size_t begin = match > room / 2 ? match - room / 2 : 0;
  std::size_t end = std::min(line.size(), begin + width);
  begin = end - begin < width && end == line.size() ? (line.size() > width ? line.size() - width : 0) : begin;
  while (begin > 0 && begin < line.size() && IsUtf8Continuation(line[begin])) {
    --begin;
  }
  while (end < line.size() && IsUtf8Continuation(line[end])) {
    --end;
  }
  std::string trimmed;
  if (begin > 0) {
    trimmed.append(kEllipsis);
  }
  trimmed.append(line.substr(begin, end - begin));
  if (end < line.size()) {
    trimmed.append(kEllipsis);
  }
  return trimmed;
}

std::vector<NoteEntry> ListScope(const std::filesystem::path& scope_folder, std::error_code* error) {
  util::AddPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  std::vector<NoteEntry> notes;
  std::error_code why;
  std::filesystem::directory_iterator it(scope_folder, why);
  if (why) {
    if (why != std::errc::no_such_file_or_directory) {
      Fail(error, why);
    }
    return notes;
  }
  for (const std::filesystem::directory_iterator end; it != end; it.increment(why)) {
    if (why) {
      Fail(error, why);
      break;
    }
    const std::filesystem::path& path = it->path();
    const std::string file_name = path.filename().string();
    if (!IsNoteFileName(file_name)) {
      continue;
    }
    std::error_code entry_error;
    if (!it->is_regular_file(entry_error)) {
      continue;
    }
    const std::filesystem::file_time_type modified = it->last_write_time(entry_error);
    if (entry_error) {
      continue;
    }
    notes.push_back(NoteEntry{.name = path.stem().string(), .modified = modified});
  }
  SortNewestFirst(notes);
  return notes;
}

void SortNewestFirst(std::vector<NoteEntry>& notes) {
  std::ranges::sort(notes, [](const NoteEntry& a, const NoteEntry& b) {
    return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
  });
}

std::vector<std::string> OrphanedAttachments(const std::filesystem::path& scope_folder,
                                             const std::filesystem::path& deleted_note,
                                             std::span<const OpenNoteText> open_notes) {
  const auto text_of = [&open_notes](const std::filesystem::path& note) -> std::optional<std::string> {
    const auto open = std::ranges::find_if(open_notes, [&note](const OpenNoteText& entry) {
      return entry.path.lexically_normal() == note;
    });
    return open != open_notes.end() ? std::optional<std::string>(open->text) : util::ReadTextFile(note);
  };
  const std::filesystem::path deleted = deleted_note.lexically_normal();
  const std::optional<std::string> deleted_text = text_of(deleted);
  if (!deleted_text.has_value()) {
    return {};
  }
  std::vector<std::string> candidates = CollectAttachmentLinks(*deleted_text);
  std::ranges::sort(candidates);
  candidates.erase(std::ranges::unique(candidates).begin(), candidates.end());
  if (candidates.empty()) {
    return candidates;
  }
  std::error_code listing_error;
  const std::vector<NoteEntry> others = ListScope(scope_folder, &listing_error);
  if (listing_error) {
    return {};
  }
  for (const NoteEntry& other : others) {
    const std::filesystem::path other_path = NotePath(scope_folder, other.name).lexically_normal();
    if (other_path == deleted) {
      continue;
    }
    const std::optional<std::string> text = text_of(other_path);
    if (!text.has_value()) {
      return {};
    }
    for (const std::string& linked : CollectAttachmentLinks(*text)) {
      std::erase(candidates, linked);
    }
    if (candidates.empty()) {
      return candidates;
    }
  }
  const std::filesystem::path attachments = AttachmentsFolder(scope_folder);
  std::erase_if(candidates, [&attachments](const std::string& name) {
    std::error_code error;
    return !std::filesystem::is_regular_file(std::filesystem::symlink_status(attachments / name, error));
  });
  return candidates;
}

std::string AttachmentCandidate(std::string_view original_name, int n) {
  std::string name = SanitizedAttachmentName(original_name);
  if (n <= 1) {
    return name;
  }
  const std::string_view extension = ExtensionOf(name);
  std::string candidate(StemOf(name));
  candidate.push_back('-');
  candidate.append(std::to_string(n));
  candidate.append(extension);
  return candidate;
}

std::string PastedImageName(const std::tm& local_time) {
  std::array<char, 64> buffer{};
  const int written = std::snprintf(buffer.data(), buffer.size(), "pasted-%04d%02d%02d-%02d%02d%02d.png",
                                    local_time.tm_year + 1900, local_time.tm_mon + 1, local_time.tm_mday,
                                    local_time.tm_hour, local_time.tm_min, local_time.tm_sec);
  return std::string(buffer.data(), written > 0 ? static_cast<std::size_t>(written) : 0);
}

bool IsImageAttachment(std::string_view stored_name) {
  const std::string_view extension = ExtensionOf(stored_name);
  return std::ranges::any_of(kImageExtensions, [extension](std::string_view image) {
    return extension.size() == image.size() &&
           std::ranges::equal(extension, image, [](char a, char b) {
             return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b;
           });
  });
}

std::string FormatAttachmentLink(std::string_view stored_name, AttachmentOrigin origin) {
  std::string link;
  link.reserve(stored_name.size() * 2 + kAttachmentsFolder.size() + 8);
  if (IsImageAttachment(stored_name)) {
    link.append("![");
    if (origin == AttachmentOrigin::Dropped) {
      AppendEscapedLinkText(link, StemOf(stored_name));
    }
  } else {
    link.push_back('[');
    AppendEscapedLinkText(link, stored_name);
  }
  link.append("](");
  AppendDestination(link, stored_name);
  link.push_back(')');
  return link;
}

std::vector<std::string> CollectAttachmentLinks(std::string_view note_text) {
  std::vector<std::string> names;
  for (std::size_t i = 1; i < note_text.size(); ++i) {
    if (note_text[i - 1] != ']' || IsBackslashEscaped(note_text, i - 1)) {
      continue;
    }
    if (note_text[i] == '(' || note_text[i] == ':') {
      CollectDestinationAt(note_text, i + 1, names);
    }
  }
  std::ranges::sort(names);
  const auto [first, last] = std::ranges::unique(names);
  names.erase(first, last);
  return names;
}

platform::TrashOperationResult TrashNote(const std::filesystem::path& note_path) {
  return platform::MovePathToTrash(note_path);
}

bool DiscardAttachment(const std::filesystem::path& stored) {
  std::error_code error;
  return std::filesystem::remove(stored, error);
}

bool CreateNoteExclusive(const std::filesystem::path& note_path, std::error_code* error) {
  std::error_code why;
  std::filesystem::create_directories(note_path.parent_path(), why);
  if (why) {
    return Fail(error, why);
  }
  util::UniqueFd fd(::open(note_path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644));
  if (!fd.IsValid()) {
    return Fail(error, ErrnoCode(errno));
  }
  if (::fsync(fd.Get()) != 0 || ::close(fd.Release()) != 0) {
    const std::error_code reason = ErrnoCode(errno);
    std::filesystem::remove(note_path, why);
    return Fail(error, reason);
  }
  (void)util::FsyncDirectory(note_path.parent_path());
  return true;
}

std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                           const std::filesystem::path& source, std::string_view desired_name,
                                           std::error_code* error) {
  return StoreStaged(
      attachments_folder, desired_name,
      [&source](const std::filesystem::path& staging, std::error_code* why) {
        return CopyRegularFileDurably(source, staging, why);
      },
      error);
}

std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                           std::span<const std::byte> bytes, std::string_view desired_name,
                                           std::error_code* error) {
  return StoreStaged(
      attachments_folder, desired_name,
      [bytes](const std::filesystem::path& staging, std::error_code* why) {
        return util::WriteFileBytesDurable(staging, bytes, why);
      },
      error);
}

}
