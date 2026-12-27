#include "platform/FsOps.h"

#include <system_error>

#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>

#include "util/CrashPoint.h"
#include "util/DurableFile.h"
#include "util/PosixFd.h"

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif

namespace microide::platform {

std::filesystem::path NormalizeAbsolutePath(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::path absolute = std::filesystem::absolute(path, error);
  return (error ? path : absolute).lexically_normal();
}

bool CopyPath(const std::filesystem::path& source, const std::filesystem::path& destination) {
  std::error_code error;

  const std::filesystem::file_status source_link_status =
      std::filesystem::symlink_status(source, error);
  if (error) {
    return false;
  }
  if (std::filesystem::is_symlink(source_link_status)) {
    const std::filesystem::path link_parent = destination.parent_path();
    if (!link_parent.empty()) {
      std::filesystem::create_directories(link_parent, error);
      if (error) {
        return false;
      }
    }
    std::filesystem::copy_symlink(source, destination, error);
    return !error;
  }

  if (std::filesystem::is_directory(source, error)) {
    if (error) {
      return false;
    }
    std::filesystem::copy(
        source, destination,
        std::filesystem::copy_options::recursive | std::filesystem::copy_options::copy_symlinks,
        error);
    return !error;
  }

  const std::filesystem::path parent = destination.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, error);
    if (error) {
      return false;
    }
  }
  std::filesystem::copy_file(source, destination, std::filesystem::copy_options::none, error);
  return !error;
}

bool RemovePath(const std::filesystem::path& path) {
  std::error_code error;
  if (std::filesystem::is_directory(path, error)) {
    if (error) {
      return false;
    }
    std::filesystem::remove_all(path, error);
    return !error;
  }

  std::filesystem::remove(path, error);
  return !error;
}

namespace {

bool ReleaseCopiedOriginal(const std::filesystem::path& original, const std::filesystem::path& copy) {
  const std::filesystem::path released = util::UniqueTemporaryPath(original);
  if (::rename(original.c_str(), released.c_str()) != 0) {
    RemovePath(copy);
    return false;
  }
  if (!RemovePath(released)) {
    (void)::rename(released.c_str(), original.c_str());
  }
  return true;
}

}

namespace {

enum class Renamed : std::uint8_t { Yes, Refused, AnotherFilesystem };

Renamed RenameNoOverwrite(const std::filesystem::path& source, const std::filesystem::path& destination) {
  if (::syscall(SYS_renameat2, AT_FDCWD, source.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) == 0) {
    return Renamed::Yes;
  }
  const int err = errno;
  if (err != EXDEV && err != EINVAL && err != ENOSYS) {
    return Renamed::Refused;
  }
  std::error_code error;
  if (std::filesystem::symlink_status(destination, error).type() != std::filesystem::file_type::not_found) {
    return Renamed::Refused;
  }
  if (err == EXDEV) {
    return Renamed::AnotherFilesystem;
  }
  if (::rename(source.c_str(), destination.c_str()) == 0) {
    return Renamed::Yes;
  }
  return errno == EXDEV ? Renamed::AnotherFilesystem : Renamed::Refused;
}

bool CopyIsOnDisk(const std::filesystem::path& copy) {
  if (util::FaultPoint("fs.copy-syncing", copy.native()) != 0) {
    return false;
  }
  std::error_code error;
  const bool one_file = std::filesystem::is_regular_file(std::filesystem::symlink_status(copy, error));
  const util::UniqueFd opened(one_file ? ::open(copy.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
                                       : ::open(copy.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  return opened.IsValid() && (one_file ? ::fsync(opened.Get()) : ::syncfs(opened.Get())) == 0;
}

void SyncFolder(const std::filesystem::path& folder) {
  const util::UniqueFd opened(::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (opened.IsValid()) {
    (void)::fsync(opened.Get());
  }
}

}

bool MovePathNoOverwrite(const std::filesystem::path& source,
                         const std::filesystem::path& destination) {
  const Renamed renamed = RenameNoOverwrite(source, destination);
  if (renamed != Renamed::AnotherFilesystem) {
    return renamed == Renamed::Yes;
  }
  const std::filesystem::path staged = util::UniqueTemporaryPath(destination);
  if (!CopyPath(source, staged) || !CopyIsOnDisk(staged) || RenameNoOverwrite(staged, destination) != Renamed::Yes) {
    RemovePath(staged);
    return false;
  }
  SyncFolder(destination.parent_path());
  return ReleaseCopiedOriginal(source, destination);
}

bool ExchangePaths(const std::filesystem::path& a, const std::filesystem::path& b) {
  return ::syscall(SYS_renameat2, AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), RENAME_EXCHANGE) == 0;
}

}
