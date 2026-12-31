#pragma once

#include <cstddef>
#include <cstdint>
#include <chrono>
#include <filesystem>
#include <system_error>
#include <optional>
#include <span>

#include <sys/stat.h>

#include "util/PosixFd.h"

namespace microide::util {

struct FilePermissions {
  bool valid = false;
  std::uint32_t mode = 0;
  std::uint32_t uid = 0;
  std::uint32_t gid = 0;
};

FilePermissions CaptureFilePermissions(const std::filesystem::path& path);
FilePermissions PermissionsOf(const struct stat& status);

[[nodiscard]] bool ApplyFilePermissions(int fd, const FilePermissions& permissions);

bool WriteFilePartsDurable(const std::filesystem::path& path, std::span<const std::span<const std::byte>> parts,
                           std::error_code* error = nullptr, const FilePermissions& permissions = {});
bool WriteFileBytesDurable(const std::filesystem::path& path, std::span<const std::byte> bytes,
                           std::error_code* error = nullptr, const FilePermissions& permissions = {});

[[nodiscard]] bool CopyDescriptorContents(int from_fd, int to_fd, std::error_code* error = nullptr);
[[nodiscard]] UniqueFd OpenRegularFileForReading(const std::filesystem::path& file, std::error_code* error = nullptr);
[[nodiscard]] bool CopyOpenFileDurably(int from_fd, const std::filesystem::path& staging,
                                       std::error_code* error = nullptr);
[[nodiscard]] bool CopyRegularFileDurably(const std::filesystem::path& source, const std::filesystem::path& staging,
                                          std::error_code* error = nullptr);

[[nodiscard]] bool LinkOrCopyDurably(const std::filesystem::path& source, const std::filesystem::path& second_name,
                                     std::error_code* error = nullptr);

bool RenameReplacing(const std::filesystem::path& from, const std::filesystem::path& to,
                     std::error_code* error = nullptr);

[[nodiscard]] int RenameEntryNoReplace(int from_dir, const char* from, int to_dir, const char* to);
bool RenameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to,
                     std::error_code* error = nullptr);

bool FsyncDirectory(const std::filesystem::path& directory);

inline constexpr std::string_view kTemporaryStagingMarker = ".microide-staging.";

std::filesystem::path UniqueTemporaryPath(const std::filesystem::path& path);

bool IsTemporaryStagingFilename(std::string_view filename);

bool TemporaryStagingIsAbandoned(std::string_view filename);

inline constexpr std::chrono::minutes kAbandonedStagingMinAge{10};
bool SweepAbandonedTemporaryStaging(std::string_view absolute_path,
                                    std::chrono::seconds min_age = kAbandonedStagingMinAge);

}
