#include "project/NoteHistory.h"

#include <algorithm>
#include <ctime>
#include <system_error>

#include "project/NotesLibrary.h"
#include "project/remote/RemoteManifest.h"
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

}

std::filesystem::path HistoryRoot(const std::filesystem::path& notes_root) {
  return notes_root / std::string(kSyncFolderName) / "history";
}

bool KeepVersion(const std::filesystem::path& notes_root, std::string_view relative, std::string_view text,
                 std::chrono::system_clock::time_point replaced) {
  if (!remote::IsSafeRelativePath(relative)) {
    return false;
  }
  const std::filesystem::path folder = HistoryRoot(notes_root) / std::filesystem::path(std::string(relative));
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    return false;
  }
  std::int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(replaced.time_since_epoch()).count();
  const std::vector<NoteVersion> kept = ListVersions(notes_root, relative);
  if (!kept.empty()) {
    ns = std::max(ns, kept.front().replaced_ns + 1);
  }
  if (!util::WriteTextFileAtomically(folder / (std::to_string(ns) + std::string(kVersionExtension)), text)) {
    return false;
  }
  for (std::size_t index = kKeptVersions - 1; index < kept.size(); ++index) {
    std::filesystem::remove(kept[index].file, error);
  }
  return true;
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
  error.clear();
  std::vector<std::filesystem::path> versions;
  for (std::filesystem::recursive_directory_iterator it(source, error), end; !error && it != end; it.increment(error)) {
    if (it->is_regular_file(error)) {
      versions.push_back(it->path());
    }
  }
  bool all = !error;
  for (const std::filesystem::path& version : versions) {
    const std::filesystem::path moved = target / version.lexically_relative(source);
    std::error_code step;
    std::filesystem::create_directories(moved.parent_path(), step);
    if (!step && !std::filesystem::exists(moved, step)) {
      std::filesystem::rename(version, moved, step);
    }
    all = all && !step;
  }
  std::filesystem::remove_all(source, error);
  return all && !error;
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
