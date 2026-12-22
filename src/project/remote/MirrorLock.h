#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

#include "util/PosixFd.h"

namespace microide::project::remote {

class MirrorLock {
 public:
  enum class Result : std::uint8_t { Held, HeldElsewhere, Failed };

  explicit MirrorLock(std::filesystem::path meta) : meta_(std::move(meta)) {}
  ~MirrorLock();
  MirrorLock(const MirrorLock&) = delete;
  MirrorLock& operator=(const MirrorLock&) = delete;

  [[nodiscard]] Result Take(std::string* error);
  [[nodiscard]] std::filesystem::path path() const { return meta_ / "lock"; }

 private:
  std::filesystem::path meta_;
  std::mutex mutex_;
  util::UniqueFd fd_;
  bool held_ = false;
};

}
