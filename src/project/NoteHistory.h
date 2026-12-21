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

inline constexpr std::size_t kKeptVersions = 16;

struct NoteVersion {
  std::filesystem::path file;
  std::int64_t replaced_ns = 0;
};

std::filesystem::path HistoryRoot(const std::filesystem::path& notes_root);
[[nodiscard]] bool KeepVersion(const std::filesystem::path& notes_root, std::string_view relative, std::string_view text,
                               std::chrono::system_clock::time_point replaced);
[[nodiscard]] bool MoveHistory(const std::filesystem::path& notes_root, std::string_view from, std::string_view to);
std::vector<NoteVersion> ListVersions(const std::filesystem::path& notes_root, std::string_view relative);
std::optional<std::string> VersionOwner(const std::filesystem::path& notes_root, const std::filesystem::path& version);
std::string VersionLabel(std::int64_t replaced_ns);
std::string RestoredCopyName(std::string_view note_name, int attempt);

}
