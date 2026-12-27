#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::project::notes {

struct NoteVersion {
  std::filesystem::path file;
  std::int64_t replaced_ns = 0;
};

std::filesystem::path HistoryRoot(const std::filesystem::path& notes_root);
[[nodiscard]] bool KeepVersion(const std::filesystem::path& notes_root, std::string_view relative, std::string_view text,
                               std::chrono::system_clock::time_point replaced);
enum class KeptVersion { Kept, NoteUnreadable, HistoryUnwritable };
[[nodiscard]] KeptVersion KeepVersionOfFile(const std::filesystem::path& notes_root, std::string_view relative,
                                            const std::filesystem::path& file,
                                            std::chrono::system_clock::time_point replaced);
bool KeepVersionBeforeSave(const std::filesystem::path& notes_root, std::string_view relative, std::string_view saving,
                           std::chrono::system_clock::time_point now, std::chrono::minutes interval);
std::size_t DropVersionsOlderThan(const std::filesystem::path& notes_root, std::chrono::system_clock::time_point oldest);
[[nodiscard]] bool MoveHistory(const std::filesystem::path& notes_root, std::string_view from, std::string_view to);
std::vector<NoteVersion> ListVersions(const std::filesystem::path& notes_root, std::string_view relative);
std::optional<std::string> VersionOwner(const std::filesystem::path& notes_root, const std::filesystem::path& version);
std::string VersionLabel(std::int64_t replaced_ns);
std::string RestoredCopyName(std::string_view note_name, int attempt);

}
