#include "persistence/PersistedRecordLog.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <limits>

#include "persistence/PersistedRecord.h"
#include "util/CrashPoint.h"
#include "util/DurableFile.h"
#include "util/PosixFd.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::persistence {
namespace {

constexpr std::array<char, 4> kLogMagic = {'M', 'I', 'D', 'L'};
constexpr std::uint32_t kLogFormatVersion = 1;
constexpr std::size_t kHeaderBytes = kLogMagic.size() + sizeof(std::uint32_t);
constexpr std::size_t kFrameBytes = 2 * sizeof(std::uint32_t);

void PutU32(std::vector<std::byte>& out, std::uint32_t value) {
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    out.push_back(std::byte(static_cast<unsigned char>((value >> (i * 8)) & 0xFFu)));
  }
}

std::uint32_t GetU32(std::span<const std::byte> bytes) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < sizeof(value); ++i) {
    value |= static_cast<std::uint32_t>(std::to_integer<unsigned char>(bytes[i])) << (i * 8);
  }
  return value;
}

bool WriteAll(int fd, std::span<const std::byte> bytes) {
  for (std::size_t off = 0; off < bytes.size();) {
    const ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  return true;
}

bool ReadAll(int fd, std::vector<std::byte>& out) {
  std::array<std::byte, 64 * 1024> chunk{};
  while (true) {
    const ssize_t n = ::read(fd, chunk.data(), chunk.size());
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n < 0) {
      return false;
    }
    if (n == 0) {
      return true;
    }
    out.insert(out.end(), chunk.begin(), chunk.begin() + n);
  }
}

}

std::size_t PersistedRecordLog::FramedBytes(std::size_t record_bytes) {
  return kFrameBytes + record_bytes;
}

bool PersistedRecordLog::Append(const std::filesystem::path& path, std::span<const std::byte> record) {
  if (record.size() > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  const util::UniqueFd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600));
  if (fd.Get() < 0) {
    return false;
  }
  struct stat info {};
  if (::fstat(fd.Get(), &info) != 0) {
    return false;
  }
  const bool created = info.st_size == 0;
  std::vector<std::byte> bytes;
  bytes.reserve(kHeaderBytes + FramedBytes(record.size()));
  if (created) {
    for (const char c : kLogMagic) {
      bytes.push_back(std::byte(static_cast<unsigned char>(c)));
    }
    PutU32(bytes, kLogFormatVersion);
  }
  PutU32(bytes, static_cast<std::uint32_t>(record.size()));
  PutU32(bytes, ComputeCrc32c(record));
  bytes.insert(bytes.end(), record.begin(), record.end());
  if (!WriteAll(fd.Get(), bytes)) {
    (void)!::ftruncate(fd.Get(), info.st_size);
    return false;
  }
  util::CrashPoint("persisted-log.appended", path.native());
  if (::fdatasync(fd.Get()) != 0) {
    return false;
  }
  util::CrashPoint("persisted-log.synced", path.native());
  return !created || util::FsyncDirectory(path.parent_path());
}

PersistedLogRead PersistedRecordLog::Read(const std::filesystem::path& path) {
  PersistedLogRead read;
  const util::UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
  if (fd.Get() < 0) {
    read.torn = errno != ENOENT;
    return read;
  }
  std::vector<std::byte> bytes;
  if (!ReadAll(fd.Get(), bytes)) {
    read.found = true;
    read.torn = true;
    return read;
  }
  return Parse(bytes);
}

PersistedLogRead PersistedRecordLog::Parse(std::span<const std::byte> all) {
  PersistedLogRead read;
  read.found = true;
  if (all.size() < kHeaderBytes || std::memcmp(all.data(), kLogMagic.data(), kLogMagic.size()) != 0 ||
      GetU32(all.subspan(kLogMagic.size())) != kLogFormatVersion) {
    read.torn = !all.empty();
    return read;
  }
  std::size_t offset = kHeaderBytes;
  while (all.size() - offset >= kFrameBytes) {
    const std::uint32_t length = GetU32(all.subspan(offset));
    const std::uint32_t crc = GetU32(all.subspan(offset + sizeof(std::uint32_t)));
    if (all.size() - offset - kFrameBytes < length) {
      break;
    }
    const std::span<const std::byte> record = all.subspan(offset + kFrameBytes, length);
    if (ComputeCrc32c(record) != crc) {
      break;
    }
    read.records.emplace_back(record.begin(), record.end());
    offset += kFrameBytes + length;
  }
  read.intact_bytes = offset;
  read.torn = offset != all.size();
  return read;
}

}
