#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <vector>

#include "project/remote/MirrorLock.h"
#include "project/remote/RemoteProject.h"

namespace microide::project::remote {

class RemoteProjectCloser {
 public:
  [[nodiscard]] std::function<void()> Close(std::unique_ptr<RemoteProject> project,
                                            std::function<void()> await_writers);
  [[nodiscard]] MirrorHandover HandoverOf(const std::filesystem::path& tree) const;
  void Reopened(const std::filesystem::path& tree) { closing_.erase(tree); }
  void AwaitReleases(std::chrono::steady_clock::time_point deadline) const;
  void Join() { closers_.clear(); }

 private:
  std::map<std::filesystem::path, MirrorHandover> closing_;
  std::vector<std::future<void>> closers_;
};

}
