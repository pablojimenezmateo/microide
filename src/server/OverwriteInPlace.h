#pragma once

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <string_view>
#include <system_error>

#include "util/PosixFd.h"

namespace microide::server {

namespace overwrite_detail {

inline int WriteWhole(int fd, std::string_view bytes) {
  std::size_t written = 0;
  while (written < bytes.size()) {
    const ssize_t count = ::pwrite(fd, bytes.data() + written, bytes.size() - written, static_cast<off_t>(written));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return count < 0 ? errno : EIO;
    }
    written += static_cast<std::size_t>(count);
  }
  return ::ftruncate(fd, static_cast<off_t>(bytes.size())) == 0 ? 0 : errno;
}

inline int ReserveRoom(int fd, std::size_t size) {
  if (size == 0) {
    return 0;
  }
  const int failure = ::posix_fallocate(fd, 0, static_cast<off_t>(size));
  return failure == EINVAL || failure == EOPNOTSUPP || failure == ENODEV || failure == ESPIPE ? 0 : failure;
}

}

[[nodiscard]] inline std::error_code OverwriteInPlace(const std::filesystem::path& path, std::string_view bytes,
                                                      std::string_view original) {
  const util::UniqueFd out(::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666));
  if (!out.IsValid()) {
    return {errno, std::generic_category()};
  }
  int failure = overwrite_detail::ReserveRoom(out.Get(), bytes.size());
  if (failure == 0) {
    failure = overwrite_detail::WriteWhole(out.Get(), bytes);
  }
  if (failure != 0) {
    (void)overwrite_detail::WriteWhole(out.Get(), original);
  }
  return {failure, std::generic_category()};
}

}
