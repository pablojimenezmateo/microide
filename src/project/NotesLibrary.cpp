#include "project/NotesLibrary.h"

#include "platform/AppDirectories.h"
#include "platform/Filesystem.h"
#include "util/ContentHash.h"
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

std::optional<std::string> ReadAngleDestination(std::string_view text, std::size_t at, std::size_t* end) {
  std::string raw;
  for (std::size_t i = at + 1; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\n' || c == '<') {
      return std::nullopt;
    }
    if (c == '>') {
      *end = i + 1;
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

std::string ReadBareDestination(std::string_view text, std::size_t at, std::size_t* end) {
  std::string raw;
  int depth = 0;
  std::size_t i = at;
  for (; i < text.size(); ++i) {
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
  *end = i;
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

void CollectDestinationAt(std::string_view text, std::size_t at, std::vector<AttachmentLink>& links) {
  at = SkipDestinationLeadingSpace(text, at);
  if (at >= text.size()) {
    return;
  }
  std::size_t end = at;
  const std::optional<std::string> raw = text[at] == '<'
                                             ? ReadAngleDestination(text, at, &end)
                                             : std::optional<std::string>(ReadBareDestination(text, at, &end));
  if (!raw.has_value()) {
    return;
  }
  if (std::optional<std::string> name = StoredNameOfDestination(*raw)) {
    links.push_back(AttachmentLink{.offset = at, .length = end - at, .name = std::move(*name)});
  }
}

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

template <typename Use>
auto WithNormalRoot(const std::filesystem::path& root, Use use) -> decltype(use(std::string_view{})) {
  const std::string_view text = root.native();
  if (IsLexicallyNormalAbsolute(text) && !text.ends_with('/')) {
    return use(text);
  }
  const std::string normal = NormalRootText(root);
  return use(std::string_view(normal));
}

std::optional<std::string_view> RelativeInRoot(std::string_view normal, std::string_view normal_root) {
  if (normal_root.empty()) {
    return std::nullopt;
  }
  if (normal == normal_root) {
    return std::string_view{};
  }
  if (normal.size() <= normal_root.size() + 1 || !normal.starts_with(normal_root) || normal[normal_root.size()] != '/') {
    return std::nullopt;
  }
  return normal.substr(normal_root.size() + 1);
}

std::optional<std::string_view> NoteFolderInRoot(std::string_view normal, std::string_view normal_root) {
  const std::optional<std::string_view> relative = RelativeInRoot(normal, normal_root);
  if (!relative.has_value() || relative->empty()) {
    return std::nullopt;
  }
  const std::size_t slash = relative->rfind('/');
  const std::string_view file = slash == std::string_view::npos ? *relative : relative->substr(slash + 1);
  const std::string_view folder = slash == std::string_view::npos ? std::string_view{} : relative->substr(0, slash);
  if (!IsNoteFileName(file) || (!folder.empty() && !IsNotesFolderPath(folder))) {
    return std::nullopt;
  }
  return folder;
}

bool HasControlByte(std::string_view name) {
  return std::ranges::any_of(name, [](char c) { return IsControlByte(static_cast<unsigned char>(c)); });
}

NameRefusal ValidateNameShape(std::string_view name) {
  if (name.empty()) {
    return NameRefusal::Empty;
  }
  if (name.front() == '.') {
    return NameRefusal::LeadingDot;
  }
  if (name.find('/') != std::string_view::npos) {
    return NameRefusal::Slash;
  }
  if (HasControlByte(name)) {
    return NameRefusal::ControlCharacter;
  }
  return NameRefusal::None;
}

NameRefusal ClashIn(std::string_view name, const FolderListing& listing) {
  if (std::ranges::any_of(listing.folders, [name](const FolderEntry& entry) { return entry.name == name; })) {
    return NameRefusal::DuplicateFolder;
  }
  if (std::ranges::any_of(listing.notes, [name](const NoteEntry& entry) { return entry.name == name; })) {
    return NameRefusal::DuplicateNote;
  }
  return NameRefusal::None;
}

char LowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool FolderNameLess(const FolderEntry& a, const FolderEntry& b) {
  const auto lowered_less = std::ranges::lexicographical_compare(
      a.name, b.name, [](char x, char y) { return LowerAscii(x) < LowerAscii(y); });
  const auto lowered_greater = std::ranges::lexicographical_compare(
      b.name, a.name, [](char x, char y) { return LowerAscii(x) < LowerAscii(y); });
  return lowered_less || (!lowered_greater && a.name < b.name);
}

bool IsRealDirectory(const std::filesystem::directory_entry& entry) {
  std::error_code error;
  return entry.symlink_status(error).type() == std::filesystem::file_type::directory;
}

void WalkNoteTree(const std::filesystem::path& folder_path, const std::string& folder, int depth,
                  const std::function<bool()>& stop, std::vector<TreeNote>* notes, std::vector<std::string>* folders,
                  bool* stopped) {
  if (*stopped || depth > platform::kMaxTreeWalkDepth) {
    return;
  }
  if (stop && stop()) {
    *stopped = true;
    return;
  }
  FolderListing listing = ListFolder(folder_path);
  if (notes != nullptr) {
    for (NoteEntry& note : listing.notes) {
      notes->push_back(TreeNote{.folder = folder, .name = std::move(note.name), .modified = note.modified});
    }
  }
  for (const FolderEntry& child : listing.folders) {
    std::string child_folder = ChildFolder(folder, child.name);
    if (folders != nullptr) {
      folders->push_back(child_folder);
    }
    WalkNoteTree(folder_path / child.name, child_folder, depth + 1, stop, notes, folders, stopped);
  }
}

bool SameBytes(const std::filesystem::path& a, const std::filesystem::path& b) {
  const std::optional<util::ContentHash> first = util::HashFileContent(a);
  return first.has_value() && first == util::HashFileContent(b);
}

bool WriteNoteTextReplacing(const std::filesystem::path& note, std::string_view text) {
  const std::filesystem::path staging = util::UniqueTemporaryPath(note);
  if (!util::WriteFileBytesDurable(staging, std::as_bytes(std::span<const char>(text.data(), text.size()))) ||
      !util::RenameReplacing(staging, note)) {
    std::error_code ignored;
    std::filesystem::remove(staging, ignored);
    return false;
  }
  (void)util::FsyncDirectory(note.parent_path());
  return true;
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

namespace {

void AppendWithSeparator(std::string& text, std::string_view part) {
  text.append(part);
  if (!part.ends_with('/')) {
    text.push_back('/');
  }
}

}

std::filesystem::path FolderPath(const std::filesystem::path& notes_root, std::string_view folder) {
  if (notes_root.empty()) {
    return {};
  }
  if (folder.empty()) {
    return notes_root;
  }
  std::string text;
  text.reserve(notes_root.native().size() + 1 + folder.size());
  AppendWithSeparator(text, notes_root.native());
  text.append(folder);
  return std::filesystem::path(std::move(text));
}

std::filesystem::path NotePath(const std::filesystem::path& notes_root, std::string_view folder,
                               std::string_view name) {
  if (notes_root.empty()) {
    return {};
  }
  std::string text;
  text.reserve(notes_root.native().size() + folder.size() + name.size() + kNoteExtension.size() + 2);
  AppendWithSeparator(text, notes_root.native());
  if (!folder.empty()) {
    AppendWithSeparator(text, folder);
  }
  text.append(name).append(kNoteExtension);
  return std::filesystem::path(std::move(text));
}

std::filesystem::path AttachmentsFolder(const std::filesystem::path& folder_path) {
  return folder_path / kAttachmentsFolder;
}

std::filesystem::path NotePath(const std::filesystem::path& folder_path, std::string_view name) {
  std::string file_name(name);
  file_name.append(kNoteExtension);
  return folder_path / file_name;
}

bool IsInNotes(const std::filesystem::path& path) {
  const std::filesystem::path& root = NotesRoot();
  return !root.empty() && WithNormalAbsolutePath(path.native(), [&root](std::string_view normal) {
           return RelativeInRoot(normal, root.native()).has_value();
         });
}

bool IsNoteFileName(std::string_view file_name) {
  return file_name.size() > kNoteExtension.size() && !file_name.starts_with('.') &&
         file_name.find('/') == std::string_view::npos && file_name.ends_with(kNoteExtension);
}

bool IsNote(const std::filesystem::path& path, const std::filesystem::path& notes_root) {
  if (notes_root.empty()) {
    return false;
  }
  return WithNormalRoot(notes_root, [&path](std::string_view root) {
    return WithNormalAbsolutePath(path.native(), [root](std::string_view normal) {
      return NoteFolderInRoot(normal, root).has_value();
    });
  });
}

bool IsNote(const std::filesystem::path& path) { return IsNote(path, NotesRoot()); }

std::optional<std::string> NoteFolderOf(const std::filesystem::path& note, const std::filesystem::path& notes_root) {
  if (notes_root.empty()) {
    return std::nullopt;
  }
  return WithNormalRoot(notes_root, [&note](std::string_view root) {
    return WithNormalAbsolutePath(note.native(), [root](std::string_view normal) -> std::optional<std::string> {
      const std::optional<std::string_view> folder = NoteFolderInRoot(normal, root);
      return folder.has_value() ? std::optional<std::string>(std::string(*folder)) : std::nullopt;
    });
  });
}

std::optional<std::string> NoteFolderOf(const std::filesystem::path& note) { return NoteFolderOf(note, NotesRoot()); }

std::optional<std::string> NotesFolderOf(const std::filesystem::path& folder, const std::filesystem::path& notes_root) {
  if (notes_root.empty()) {
    return std::nullopt;
  }
  return WithNormalRoot(notes_root, [&folder](std::string_view root) {
    return WithNormalAbsolutePath(folder.native(), [root](std::string_view normal) -> std::optional<std::string> {
      const std::optional<std::string_view> relative = RelativeInRoot(normal, root);
      if (!relative.has_value() || (!relative->empty() && !IsNotesFolderPath(*relative))) {
        return std::nullopt;
      }
      return std::string(*relative);
    });
  });
}

std::optional<std::string> NotesFolderOf(const std::filesystem::path& folder) {
  return NotesFolderOf(folder, NotesRoot());
}

std::string ParentFolder(std::string_view folder) {
  const std::size_t slash = folder.rfind('/');
  return slash == std::string_view::npos ? std::string() : std::string(folder.substr(0, slash));
}

std::string_view FolderName(std::string_view folder) {
  const std::size_t slash = folder.rfind('/');
  return slash == std::string_view::npos ? folder : folder.substr(slash + 1);
}

std::string ChildFolder(std::string_view parent, std::string_view name) {
  if (parent.empty()) {
    return std::string(name);
  }
  std::string child(parent);
  child.push_back('/');
  child.append(name);
  return child;
}

bool IsSameOrInsideFolder(std::string_view folder, std::string_view candidate) {
  return folder.empty() || candidate == folder ||
         (candidate.size() > folder.size() && candidate.starts_with(folder) && candidate[folder.size()] == '/');
}

std::string MovedFolder(std::string_view folder, std::string_view from, std::string_view to) {
  std::string moved(to);
  moved.append(folder.substr(from.size()));
  return moved;
}

NameRefusal ValidateNoteName(std::string_view name, const FolderListing& folder_listing) {
  const NameRefusal shape = ValidateNameShape(name);
  return shape != NameRefusal::None ? shape : ClashIn(name, folder_listing);
}

NameRefusal ValidateFolderName(std::string_view name, const FolderListing& folder_listing) {
  const NameRefusal shape = ValidateNameShape(name);
  if (shape != NameRefusal::None) {
    return shape;
  }
  if (name == kAttachmentsFolder) {
    return NameRefusal::Reserved;
  }
  return ClashIn(name, folder_listing);
}

void SortFoldersByName(std::vector<FolderEntry>& folders) { std::ranges::sort(folders, FolderNameLess); }

FolderListing ListFolder(const std::filesystem::path& folder_path, std::error_code* error) {
  util::AddPerformanceCounter(util::PerfCounterId::NotesFolderListings);
  FolderListing listing;
  std::error_code why;
  std::filesystem::directory_iterator it(folder_path, why);
  if (why) {
    if (why != std::errc::no_such_file_or_directory) {
      Fail(error, why);
    }
    return listing;
  }
  for (const std::filesystem::directory_iterator end; it != end; it.increment(why)) {
    if (why) {
      Fail(error, why);
      break;
    }
    const std::filesystem::path& path = it->path();
    std::string file_name = path.filename().string();
    if (IsRealDirectory(*it)) {
      if (IsNotesFolderName(file_name)) {
        listing.folders.push_back(FolderEntry{.name = std::move(file_name)});
      }
      continue;
    }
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
    listing.notes.push_back(NoteEntry{.name = path.stem().string(), .modified = modified});
  }
  SortFoldersByName(listing.folders);
  SortNewestFirst(listing.notes);
  return listing;
}

std::vector<TreeNote> ListNoteTree(const std::filesystem::path& notes_root, const std::function<bool()>& stop) {
  std::vector<TreeNote> notes;
  bool stopped = false;
  WalkNoteTree(notes_root, {}, 0, stop, &notes, nullptr, &stopped);
  return stopped ? std::vector<TreeNote>{} : notes;
}

std::vector<std::string> ListFolderTree(const std::filesystem::path& notes_root) {
  std::vector<std::string> folders;
  bool stopped = false;
  WalkNoteTree(notes_root, {}, 0, {}, nullptr, &folders, &stopped);
  return folders;
}

std::size_t CountNotesUnder(const std::filesystem::path& folder_path) { return ListNoteTree(folder_path).size(); }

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
  const std::vector<NoteEntry> others = ListFolder(scope_folder, &listing_error).notes;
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

std::vector<AttachmentLink> FindAttachmentLinks(std::string_view note_text) {
  std::vector<AttachmentLink> links;
  for (std::size_t i = 1; i < note_text.size(); ++i) {
    if (note_text[i - 1] != ']' || IsBackslashEscaped(note_text, i - 1)) {
      continue;
    }
    if (note_text[i] == '(' || note_text[i] == ':') {
      CollectDestinationAt(note_text, i + 1, links);
    }
  }
  return links;
}

std::string RewriteAttachmentLinks(std::string_view note_text,
                                   std::span<const std::pair<std::string, std::string>> renamed) {
  if (renamed.empty()) {
    return std::string(note_text);
  }
  std::string out;
  out.reserve(note_text.size());
  std::size_t copied = 0;
  for (const AttachmentLink& link : FindAttachmentLinks(note_text)) {
    const auto rename = std::ranges::find_if(
        renamed, [&link](const std::pair<std::string, std::string>& entry) { return entry.first == link.name; });
    if (rename == renamed.end()) {
      continue;
    }
    out.append(note_text.substr(copied, link.offset - copied));
    AppendDestination(out, rename->second);
    copied = link.offset + link.length;
  }
  out.append(note_text.substr(copied));
  return out;
}

std::vector<std::string> CollectAttachmentLinks(std::string_view note_text) {
  std::vector<std::string> names;
  for (AttachmentLink& link : FindAttachmentLinks(note_text)) {
    names.push_back(std::move(link.name));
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

bool CreateFolderExclusive(const std::filesystem::path& folder_path, std::error_code* error) {
  std::error_code why;
  std::filesystem::create_directories(folder_path.parent_path(), why);
  if (why) {
    return Fail(error, why);
  }
  if (::mkdir(folder_path.c_str(), 0755) != 0) {
    return Fail(error, ErrnoCode(errno));
  }
  (void)util::FsyncDirectory(folder_path.parent_path());
  return true;
}

bool RenameEntryExclusive(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code* error) {
  if (!util::RenameNoReplace(from, to, error)) {
    return false;
  }
  (void)util::FsyncDirectory(to.parent_path());
  if (from.parent_path() != to.parent_path()) {
    (void)util::FsyncDirectory(from.parent_path());
  }
  return true;
}

namespace {

struct CarriedAttachment {
  std::string name;
  std::string stored;
  bool copied = false;
  bool remove_source = false;
};

std::optional<std::string> TextOf(const std::filesystem::path& note, std::span<const OpenNoteText> open_notes) {
  const auto open = std::ranges::find_if(
      open_notes, [&note](const OpenNoteText& entry) { return entry.path.lexically_normal() == note; });
  return open != open_notes.end() ? std::optional<std::string>(open->text) : util::ReadTextFile(note);
}

bool IsOpen(const std::filesystem::path& note, std::span<const OpenNoteText> open_notes) {
  return std::ranges::any_of(open_notes,
                             [&note](const OpenNoteText& entry) { return entry.path.lexically_normal() == note; });
}

std::optional<std::vector<std::string>> LinkedByOtherNotes(const std::filesystem::path& folder,
                                                           const std::filesystem::path& note,
                                                           std::span<const OpenNoteText> open_notes) {
  std::error_code listing_error;
  const FolderListing listing = ListFolder(folder, &listing_error);
  if (listing_error) {
    return std::nullopt;
  }
  std::vector<std::string> linked;
  for (const NoteEntry& other : listing.notes) {
    const std::filesystem::path other_path = NotePath(folder, other.name).lexically_normal();
    if (other_path == note) {
      continue;
    }
    const std::optional<std::string> text = TextOf(other_path, open_notes);
    if (!text.has_value()) {
      return std::nullopt;
    }
    for (std::string& name : CollectAttachmentLinks(*text)) {
      linked.push_back(std::move(name));
    }
  }
  return linked;
}

bool IsRegularFile(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_regular_file(std::filesystem::symlink_status(path, error));
}

bool EntryExists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::symlink_status(path, error).type() != std::filesystem::file_type::not_found && !error;
}

void DiscardCopies(const std::filesystem::path& attachments, const std::vector<CarriedAttachment>& carried) {
  for (const CarriedAttachment& attachment : carried) {
    if (attachment.copied) {
      std::error_code ignored;
      std::filesystem::remove(attachments / attachment.stored, ignored);
    }
  }
}

}

NoteMoveResult MoveNote(const std::filesystem::path& note, const std::filesystem::path& destination_folder,
                        std::span<const OpenNoteText> open_notes) {
  const std::filesystem::path from = note.lexically_normal();
  const std::filesystem::path source_folder = from.parent_path();
  const std::filesystem::path target_folder = destination_folder.lexically_normal();
  const std::string name = from.stem().string();
  const std::filesystem::path to = NotePath(target_folder, name);
  if (source_folder == target_folder || EntryExists(to) || EntryExists(target_folder / name)) {
    return NoteMoveResult{.moved = std::nullopt, .error = ErrnoCode(EEXIST)};
  }
  std::error_code why;
  std::filesystem::create_directories(target_folder, why);
  if (why) {
    return NoteMoveResult{.moved = std::nullopt, .error = why};
  }
  const std::optional<std::string> text = TextOf(from, open_notes);
  const std::filesystem::path source_attachments = AttachmentsFolder(source_folder);
  const std::filesystem::path target_attachments = AttachmentsFolder(target_folder);
  std::vector<std::string> linked = text.has_value() ? CollectAttachmentLinks(*text) : std::vector<std::string>{};
  std::erase_if(linked, [&](const std::string& attachment) { return !IsRegularFile(source_attachments / attachment); });
  const std::optional<std::vector<std::string>> shared =
      linked.empty() ? std::optional<std::vector<std::string>>(std::vector<std::string>{})
                     : LinkedByOtherNotes(source_folder, from, open_notes);
  std::vector<CarriedAttachment> carried;
  for (const std::string& attachment : linked) {
    CarriedAttachment entry{.name = attachment, .stored = attachment};
    entry.remove_source = shared.has_value() && std::ranges::find(*shared, attachment) == shared->end();
    const std::filesystem::path existing = target_attachments / attachment;
    if (!(IsRegularFile(existing) && SameBytes(existing, source_attachments / attachment))) {
      std::optional<std::string> stored = StoreAttachment(target_attachments, source_attachments / attachment,
                                                          attachment, &why);
      if (!stored.has_value()) {
        DiscardCopies(target_attachments, carried);
        return NoteMoveResult{.moved = std::nullopt, .error = why};
      }
      entry.stored = std::move(*stored);
      entry.copied = true;
    }
    carried.push_back(std::move(entry));
  }
  if (!RenameEntryExclusive(from, to, &why)) {
    DiscardCopies(target_attachments, carried);
    return NoteMoveResult{.moved = std::nullopt, .error = why};
  }
  NoteMove moved{.from = from, .to = to};
  for (const CarriedAttachment& entry : carried) {
    if (entry.stored != entry.name) {
      moved.renamed_attachments.emplace_back(entry.name, entry.stored);
    }
    if (entry.copied) {
      moved.copied_attachments.push_back(entry.stored);
    }
  }
  if (!moved.renamed_attachments.empty() && text.has_value() && !IsOpen(from, open_notes)) {
    moved.rewrote_note = WriteNoteTextReplacing(to, RewriteAttachmentLinks(*text, moved.renamed_attachments));
  }
  for (const CarriedAttachment& entry : carried) {
    std::error_code removal;
    if (!entry.remove_source) {
      continue;
    }
    if (std::filesystem::remove(source_attachments / entry.name, removal)) {
      moved.removed_from_source.push_back(entry.name);
    } else {
      moved.left_in_source.push_back(entry.name);
    }
  }
  (void)util::FsyncDirectory(source_attachments);
  return NoteMoveResult{.moved = std::move(moved), .error = {}};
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
