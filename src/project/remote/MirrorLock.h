#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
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
  void Release();
  [[nodiscard]] std::filesystem::path path() const { return meta_ / "lock"; }

 private:
  std::filesystem::path meta_;
  std::mutex mutex_;
  util::UniqueFd fd_;
  std::size_t owners_ = 0;
};

struct MirrorHandover {
  std::shared_ptr<MirrorLock> lock;
  std::shared_future<void> released;

  void AwaitRelease() const {
    if (released.valid()) {
      released.wait();
    }
  }
};

}
