#include "project/remote/MirrorLock.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/file.h>

#include "platform/RuntimePaths.h"

namespace microide::project::remote {

MirrorLock::~MirrorLock() {
  if (owners_ > 0) {
    ::flock(fd_.Get(), LOCK_UN);
  }
}

void MirrorLock::Release() {
  std::lock_guard lock(mutex_);
  if (owners_ > 0 && --owners_ == 0) {
    ::flock(fd_.Get(), LOCK_UN);
    fd_.Reset();
  }
}

MirrorLock::Result MirrorLock::Take(std::string* error) {
  std::lock_guard lock(mutex_);
  if (owners_ > 0) {
    ++owners_;
    return Result::Held;
  }
  if (!fd_.IsValid()) {
    if (!platform::EnsureSecurePrivateDirectory(meta_)) {
      *error = "cannot create the mirror directory " + meta_.string();
      return Result::Failed;
    }
    fd_.Reset(::open(path().c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
    if (!fd_.IsValid()) {
      *error = "cannot open " + path().string() + ": " + std::strerror(errno);
      return Result::Failed;
    }
  }
  if (::flock(fd_.Get(), LOCK_EX | LOCK_NB) == 0) {
    owners_ = 1;
    return Result::Held;
  }
  if (errno == EWOULDBLOCK) {
    return Result::HeldElsewhere;
  }
  *error = "cannot lock " + path().string() + ": " + std::strerror(errno);
  return Result::Failed;
}

}
