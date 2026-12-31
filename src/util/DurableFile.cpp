#include "util/DurableFile.h"

#include "util/CrashPoint.h"
#include "util/StringUtil.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <string>
#include <system_error>

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::util {
namespace {

constexpr mode_t kNewFileMode = 0644;
constexpr mode_t kPrivateUntilItsPermissionsAreApplied = 0600;

int OpenForBinaryWrite(const std::filesystem::path& path, mode_t mode) {
  return ::open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, mode);
}

std::error_code LastError() { return std::error_code(errno != 0 ? errno : EIO, std::generic_category()); }

bool WriteAll(int fd, std::span<const std::byte> bytes) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const std::size_t remaining = bytes.size() - offset;
    const std::size_t chunk = std::min<std::size_t>(remaining, static_cast<std::size_t>(1u << 20));
    const ssize_t wrote = ::write(fd, bytes.data() + static_cast<std::ptrdiff_t>(offset), chunk);
    if (wrote < 0 && errno == EINTR) {
      continue;
    }
    if (wrote <= 0) {
      if (wrote == 0) {
        errno = EIO;
      }
      return false;
    }
    offset += static_cast<std::size_t>(wrote);
  }
  return true;
}

bool FsyncFile(int fd) {
  return fsync(fd) == 0;
}

bool CloseFile(int fd) {
  return close(fd) == 0;
}

}

bool WriteFileBytesDurable(const std::filesystem::path& path, std::span<const std::byte> bytes,
                           std::error_code* error, const FilePermissions& permissions) {
  const std::span<const std::byte> parts[] = {bytes};
  return WriteFilePartsDurable(path, parts, error, permissions);
}

bool WriteFilePartsDurable(const std::filesystem::path& path, std::span<const std::span<const std::byte>> parts,
                           std::error_code* error, const FilePermissions& permissions) {
  const auto fail = [error] {
    if (error != nullptr) {
      *error = LastError();
    }
    return false;
  };
  const int fd = OpenForBinaryWrite(path, permissions.valid ? kPrivateUntilItsPermissionsAreApplied : kNewFileMode);
  if (fd < 0) {
    return fail();
  }
  const auto injected = [](const char* site, const std::filesystem::path& file) {
    const int code = FaultPoint(site, file.native());
    if (code != 0) {
      errno = code;
    }
    return code != 0;
  };
  const auto write_parts = [&] {
    const bool written = std::all_of(parts.begin(), parts.end(),
                                     [fd](std::span<const std::byte> part) { return WriteAll(fd, part); });
    if (written) {
      (void)ApplyFilePermissions(fd, permissions);
    }
    return written;
  };
  if (injected("durable.writing", path) || !write_parts() ||
      injected("durable.fsyncing", path) || !FsyncFile(fd)) {
    const std::error_code why = LastError();
    (void)CloseFile(fd);
    if (error != nullptr) {
      *error = why;
    }
    return false;
  }
  if (!CloseFile(fd)) {
    return fail();
  }
  CrashPoint("durable.written", path.native());
  return true;
}

namespace {

ssize_t CopyRangeInKernel(int from_fd, int to_fd) {
#if defined(__ANDROID__) && __ANDROID_API__ < 34
  (void)from_fd;
  (void)to_fd;
  errno = ENOSYS;
  return -1;
#else
  return ::copy_file_range(from_fd, nullptr, to_fd, nullptr, 1u << 30, 0);
#endif
}

}

bool CopyDescriptorContents(int from_fd, int to_fd, std::error_code* error) {
  const auto fail = [error] {
    if (error != nullptr) {
      *error = LastError();
    }
    return false;
  };
  for (;;) {
    const ssize_t count = CopyRangeInKernel(from_fd, to_fd);
    if (count == 0) {
      return true;
    }
    if (count > 0) {
      continue;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EXDEV || errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP) {
      break;
    }
    return fail();
  }
  std::array<std::byte, 64 * 1024> buffer;
  for (;;) {
    const ssize_t count = ::read(from_fd, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      return fail();
    }
    if (count == 0) {
      return true;
    }
    if (!WriteAll(to_fd, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(count)))) {
      return fail();
    }
  }
}

namespace {

bool FailWith(std::error_code* error, int code) {
  if (error != nullptr) {
    *error = std::error_code(code != 0 ? code : EIO, std::generic_category());
  }
  return false;
}

}

UniqueFd OpenRegularFileForReading(const std::filesystem::path& file, std::error_code* error) {
  UniqueFd in(::open(file.c_str(), O_RDONLY | O_CLOEXEC));
  struct stat info {};
  if (!in.IsValid() || ::fstat(in.Get(), &info) != 0) {
    FailWith(error, errno);
    return UniqueFd();
  }
  if (!S_ISREG(info.st_mode)) {
    FailWith(error, S_ISDIR(info.st_mode) ? EISDIR : EINVAL);
    return UniqueFd();
  }
  return in;
}

bool CopyOpenFileDurably(int from_fd, const std::filesystem::path& staging, std::error_code* error) {
  UniqueFd out(::open(staging.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, kNewFileMode));
  if (!out.IsValid()) {
    return FailWith(error, errno);
  }
  if (!CopyDescriptorContents(from_fd, out.Get(), error)) {
    return false;
  }
  if (::fsync(out.Get()) != 0 || ::close(out.Release()) != 0) {
    return FailWith(error, errno);
  }
  return true;
}

bool CopyRegularFileDurably(const std::filesystem::path& source, const std::filesystem::path& staging,
                            std::error_code* error) {
  const UniqueFd in = OpenRegularFileForReading(source, error);
  return in.IsValid() && CopyOpenFileDurably(in.Get(), staging, error);
}

bool LinkOrCopyDurably(const std::filesystem::path& source, const std::filesystem::path& second_name,
                       std::error_code* error) {
  if (const int code = FaultPoint("durable.linking", second_name.native()); code != 0) {
    return FailWith(error, code);
  }
  if (::link(source.c_str(), second_name.c_str()) != 0 && !CopyRegularFileDurably(source, second_name, error)) {
    return false;
  }
  CrashPoint("durable.linked", second_name.native());
  return true;
}

bool RenameReplacing(const std::filesystem::path& from, const std::filesystem::path& to,
                     std::error_code* error_out) {
  std::error_code error;
  CrashPoint("durable.renaming-source", from.native());
  if (const int code = FaultPoint("durable.renaming", to.native()); code != 0) {
    if (error_out != nullptr) {
      *error_out = std::error_code(code, std::generic_category());
    }
    return false;
  }
  std::filesystem::rename(from, to, error);
  if (error && error_out != nullptr) {
    *error_out = error;
  }
  if (!error) {
    CrashPoint("durable.renamed", to.native());
  }
  return !error;
}

int RenameEntryNoReplace(int from_dir, const char* from, int to_dir, const char* to) {
  int refused = FaultPoint("durable.renaming-exclusively", to);
#if defined(RENAME_NOREPLACE)
  if (refused == 0) {
    if (::renameat2(from_dir, from, to_dir, to, RENAME_NOREPLACE) == 0) {
      return 0;
    }
    refused = errno;
  }
#else
  refused = refused != 0 ? refused : ENOSYS;
#endif
  if (refused != EINVAL && refused != ENOSYS) {
    errno = refused;
    return -1;
  }
  if (::linkat(from_dir, from, to_dir, to, 0) == 0) {
    ::unlinkat(from_dir, from, 0);
    return 0;
  }
  if (errno != EPERM && errno != EOPNOTSUPP && errno != ENOSYS) {
    return -1;
  }
  struct stat there {};
  if (::fstatat(to_dir, to, &there, AT_SYMLINK_NOFOLLOW) == 0) {
    errno = EEXIST;
    return -1;
  }
  return errno == ENOENT ? ::renameat(from_dir, from, to_dir, to) : -1;
}

bool RenameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to,
                     std::error_code* error_out) {
  const auto fail = [error_out](int code) {
    if (error_out != nullptr) {
      *error_out = std::error_code(code, std::generic_category());
    }
    return false;
  };
  CrashPoint("durable.renaming-source", from.native());
  if (const int code = FaultPoint("durable.renaming", to.native()); code != 0) {
    return fail(code);
  }
  if (RenameEntryNoReplace(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str()) != 0) {
    return fail(errno);
  }
  CrashPoint("durable.renamed", to.native());
  return true;
}

bool FsyncDirectory(const std::filesystem::path& directory) {
  const int fd = ::open(directory.empty() ? "." : directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  const bool synced = ::fsync(fd) == 0;
  (void)CloseFile(fd);
  CrashPoint("durable.directory-synced", directory.native());
  return synced;
}

std::filesystem::path UniqueTemporaryPath(const std::filesystem::path& path) {
  static std::atomic<std::uint64_t> counter{0};
  const std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
  const long long pid = static_cast<long long>(::getpid());
  const std::string ending =
      std::string(kTemporaryStagingMarker) + std::to_string(pid) + '.' + std::to_string(seq);
  return path.parent_path() / FileNameWithin("." + path.filename().string(), ending, NAME_MAX);
}

bool TemporaryStagingIsAbandoned(std::string_view filename) {
  if (!IsTemporaryStagingFilename(filename)) {
    return false;
  }
  const std::size_t marker = filename.rfind(kTemporaryStagingMarker);
  std::string_view rest = filename.substr(marker + kTemporaryStagingMarker.size());
  const std::size_t dot = rest.find('.');
  if (dot == std::string_view::npos || dot == 0 || dot > 18) {
    return false;
  }
  long long pid = 0;
  for (const char c : rest.substr(0, dot)) {
    if (c < '0' || c > '9') {
      return false;
    }
    pid = pid * 10 + (c - '0');
  }
  if (pid <= 0 || pid > std::numeric_limits<pid_t>::max()) {
    return true;
  }
  return static_cast<pid_t>(pid) != ::getpid() && ::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH;
}

bool SweepAbandonedTemporaryStaging(std::string_view absolute_path, std::chrono::seconds min_age) {
  const std::size_t slash = absolute_path.rfind('/');
  const std::string_view name = slash == std::string_view::npos ? absolute_path : absolute_path.substr(slash + 1);
  if (name.empty() || name.front() != '.' || !TemporaryStagingIsAbandoned(name)) {
    return false;
  }
  const std::string path(absolute_path);
  struct stat info {};
  if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
    return false;
  }
  const auto modified = std::chrono::system_clock::time_point(std::chrono::seconds(info.st_mtim.tv_sec));
  if (std::chrono::system_clock::now() - modified < min_age) {
    return false;
  }
  return ::unlink(path.c_str()) == 0;
}

bool IsTemporaryStagingFilename(std::string_view filename) {
  return filename.starts_with('.') &&
         filename.find(kTemporaryStagingMarker) != std::string_view::npos;
}

FilePermissions CaptureFilePermissions(const std::filesystem::path& path) {
  struct stat status{};
  if (::stat(path.c_str(), &status) != 0) {
    return FilePermissions{};
  }
  return PermissionsOf(status);
}

FilePermissions PermissionsOf(const struct stat& status) {
  return FilePermissions{
      .valid = true,
      .mode = static_cast<std::uint32_t>(status.st_mode & 07777),
      .uid = static_cast<std::uint32_t>(status.st_uid),
      .gid = static_cast<std::uint32_t>(status.st_gid),
  };
}

bool ApplyFilePermissions(int fd, const FilePermissions& permissions) {
  if (!permissions.valid) {
    return true;
  }
  constexpr uid_t kSameOwner = static_cast<uid_t>(-1);
  constexpr gid_t kSameGroup = static_cast<gid_t>(-1);
  const bool group_kept = ::fchown(fd, kSameOwner, static_cast<gid_t>(permissions.gid)) == 0;
  const bool owner_kept = ::fchown(fd, static_cast<uid_t>(permissions.uid), kSameGroup) == 0;
  mode_t mode = static_cast<mode_t>(permissions.mode);
  if (!group_kept) {
    const mode_t what_everyone_may = (mode & S_IRWXO) << 3;
    mode &= ~static_cast<mode_t>(S_IRWXG) | what_everyone_may;
  }
  if (!group_kept || !owner_kept) {
    mode &= ~static_cast<mode_t>(S_ISUID | S_ISGID);
  }
  return ::fchmod(fd, mode) == 0;
}

}
