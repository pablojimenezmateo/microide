#include "project/NoteHistory.h"

#include <algorithm>
#include <ctime>
#include <ranges>
#include <system_error>

#include "platform/FsOps.h"
#include "project/NotesLibrary.h"
#include "project/remote/RemoteManifest.h"
#include "util/DurableFile.h"
#include "util/Parse.h"
#include "util/TextFileIO.h"

namespace microide::project::notes {
namespace {

constexpr std::string_view kVersionExtension = ".md";

std::optional<std::int64_t> ReplacedAt(const std::filesystem::path& file) {
  if (file.extension() != kVersionExtension) {
    return std::nullopt;
  }
  const std::optional<std::int64_t> ns = util::ParseInt64(file.stem().string());
  return ns.has_value() && *ns > 0 ? ns : std::nullopt;
}

std::int64_t Nanoseconds(std::chrono::system_clock::time_point at) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}

std::int64_t NewestVersion(const std::filesystem::path& folder) {
  std::int64_t newest = 0;
  std::error_code error;
  for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
    newest = std::max(newest, ReplacedAt(it->path()).value_or(0));
  }
  return newest;
}

std::filesystem::path VersionFile(const std::filesystem::path& folder, std::int64_t replaced_ns) {
  return folder / (std::to_string(replaced_ns) + std::string(kVersionExtension));
}

bool MoveVersion(const std::filesystem::path& version, const std::filesystem::path& folder) {
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  std::optional<std::int64_t> ns = ReplacedAt(version);
  if (error || !ns.has_value()) {
    return false;
  }
  while (!platform::MovePathNoOverwrite(version, VersionFile(folder, *ns))) {
    if (!std::filesystem::exists(VersionFile(folder, *ns), error)) {
      return false;
    }
    ++*ns;
  }
  return true;
}

bool MergeHistory(const std::filesystem::path& source, const std::filesystem::path& target) {
  std::vector<std::filesystem::path> versions;
  std::vector<std::filesystem::path> folders{source};
  std::error_code error;
  for (std::filesystem::recursive_directory_iterator it(source, error), end; !error && it != end; it.increment(error)) {
    std::error_code kind;
    (it->is_directory(kind) ? folders : versions).push_back(it->path());
  }
  for (const std::filesystem::path& version : versions) {
    (void)MoveVersion(version, target / version.parent_path().lexically_relative(source));
  }
  for (const std::filesystem::path& folder : folders | std::views::reverse) {
    std::error_code still_holds_versions;
    std::filesystem::remove(folder, still_holds_versions);
  }
  return !std::filesystem::exists(source, error) && !error;
}

}

std::filesystem::path HistoryRoot(const std::filesystem::path& notes_root) {
  return notes_root / std::string(kSyncFolderName) / "history";
}

namespace {

std::optional<std::filesystem::path> NewVersionFile(const std::filesystem::path& notes_root, std::string_view relative,
                                                    std::chrono::system_clock::time_point replaced) {
  if (!remote::IsSafeRelativePath(relative)) {
    return std::nullopt;
  }
  const std::filesystem::path folder = HistoryRoot(notes_root) / std::filesystem::path(std::string(relative));
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    return std::nullopt;
  }
  return VersionFile(folder, std::max(Nanoseconds(replaced), NewestVersion(folder) + 1));
}

}

bool KeepVersion(const std::filesystem::path& notes_root, std::string_view relative, std::string_view text,
                 std::chrono::system_clock::time_point replaced) {
  const std::optional<std::filesystem::path> version = NewVersionFile(notes_root, relative, replaced);
  return version.has_value() && util::WriteTextFileAtomically(*version, text);
}

KeptVersion KeepVersionOfFile(const std::filesystem::path& notes_root, std::string_view relative,
                              const std::filesystem::path& file, std::chrono::system_clock::time_point replaced) {
  const util::UniqueFd note = util::OpenRegularFileForReading(file);
  if (!note.IsValid()) {
    return KeptVersion::NoteUnreadable;
  }
  const std::optional<std::filesystem::path> version = NewVersionFile(notes_root, relative, replaced);
  if (!version.has_value()) {
    return KeptVersion::HistoryUnwritable;
  }
  const std::filesystem::path staging = util::UniqueTemporaryPath(*version);
  if (util::CopyOpenFileDurably(note.Get(), staging) && util::RenameNoReplace(staging, *version)) {
    return KeptVersion::Kept;
  }
  std::error_code ignored;
  std::filesystem::remove(staging, ignored);
  return KeptVersion::HistoryUnwritable;
}

bool KeepVersionBeforeSave(const std::filesystem::path& notes_root, std::string_view relative, std::string_view saving,
                           std::chrono::system_clock::time_point now, std::chrono::minutes interval) {
  if (!remote::IsSafeRelativePath(relative)) {
    return false;
  }
  const std::filesystem::path name{std::string(relative)};
  const std::int64_t newest = NewestVersion(HistoryRoot(notes_root) / name);
  if (newest > Nanoseconds(now - interval) && newest <= Nanoseconds(now)) {
    return false;
  }
  const std::optional<std::string> current = util::ReadTextFile(notes_root / name);
  return current.has_value() && !current->empty() && *current != saving &&
         KeepVersion(notes_root, relative, *current, now);
}

std::size_t DropVersionsOlderThan(const std::filesystem::path& notes_root,
                                  std::chrono::system_clock::time_point oldest) {
  std::vector<std::filesystem::path> old;
  std::error_code error;
  for (std::filesystem::recursive_directory_iterator it(HistoryRoot(notes_root), error), end; !error && it != end;
       it.increment(error)) {
    const std::optional<std::int64_t> replaced = ReplacedAt(it->path());
    if (replaced.has_value() && *replaced < Nanoseconds(oldest) && it->is_regular_file(error)) {
      old.push_back(it->path());
    }
  }
  return static_cast<std::size_t>(std::ranges::count_if(old, [](const std::filesystem::path& version) {
    std::error_code gone;
    return std::filesystem::remove(version, gone);
  }));
}

bool MoveHistory(const std::filesystem::path& notes_root, std::string_view from, std::string_view to) {
  if (!remote::IsSafeRelativePath(from) || !remote::IsSafeRelativePath(to)) {
    return false;
  }
  const std::filesystem::path source = HistoryRoot(notes_root) / std::filesystem::path(std::string(from));
  const std::filesystem::path target = HistoryRoot(notes_root) / std::filesystem::path(std::string(to));
  std::error_code error;
  if (!std::filesystem::is_directory(source, error)) {
    return true;
  }
  std::filesystem::create_directories(target.parent_path(), error);
  if (error) {
    return false;
  }
  std::filesystem::rename(source, target, error);
  if (!error) {
    return true;
  }
  return MergeHistory(source, target);
}

std::vector<NoteVersion> ListVersions(const std::filesystem::path& notes_root, std::string_view relative) {
  std::vector<NoteVersion> versions;
  if (!remote::IsSafeRelativePath(relative)) {
    return versions;
  }
  std::error_code error;
  std::filesystem::directory_iterator it(HistoryRoot(notes_root) / std::filesystem::path(std::string(relative)), error);
  for (; !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
    if (!it->is_regular_file(error)) {
      continue;
    }
    if (const std::optional<std::int64_t> ns = ReplacedAt(it->path())) {
      versions.push_back(NoteVersion{.file = it->path(), .replaced_ns = *ns});
    }
  }
  std::ranges::sort(versions, [](const NoteVersion& a, const NoteVersion& b) { return a.replaced_ns > b.replaced_ns; });
  return versions;
}

std::optional<std::string> VersionOwner(const std::filesystem::path& notes_root, const std::filesystem::path& version) {
  if (!ReplacedAt(version).has_value()) {
    return std::nullopt;
  }
  const std::filesystem::path owner =
      version.lexically_normal().parent_path().lexically_relative(HistoryRoot(notes_root).lexically_normal());
  const std::string relative = owner.generic_string();
  if (relative.empty() || !remote::IsSafeRelativePath(relative) || !IsNoteFileName(owner.filename().string())) {
    return std::nullopt;
  }
  return relative;
}

std::string RestoredCopyName(std::string_view note_name, int attempt) {
  std::string name(note_name);
  name += " (restored";
  if (attempt > 1) {
    name += " " + std::to_string(attempt);
  }
  name += ")";
  return name;
}

std::string VersionLabel(std::int64_t replaced_ns) {
  const std::time_t seconds = static_cast<std::time_t>(replaced_ns / 1'000'000'000);
  std::tm local{};
  localtime_r(&seconds, &local);
  char text[32];
  const std::size_t length = std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
  return std::string(text, length);
}

}
