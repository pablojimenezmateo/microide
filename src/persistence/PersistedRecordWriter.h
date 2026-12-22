#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <system_error>

namespace microide::persistence {

enum class PersistedRecordWriterError {
  None = 0,
  InvalidPath,
  TooLarge,
  CreateDirectoryFailed,
  EncodeFailed,
  OpenFailed,
  WriteFailed,
  FlushFailed,
  BackupFailed,
  RenameFailed,
};

const char* PersistedRecordWriterErrorName(PersistedRecordWriterError error);

class PersistedRecordWriter {
 public:
  static bool WriteFile(const std::filesystem::path& path,
                        std::span<const std::byte> body,
                        std::uint32_t capability_flags,
                        PersistedRecordWriterError* error = nullptr,
                        std::error_code* cause = nullptr);
  static std::filesystem::path BackupPathFor(const std::filesystem::path& path);
  static std::uint64_t WritesOnThisThread();
};

}
