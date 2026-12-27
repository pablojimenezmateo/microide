#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorPush.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::project::remote {

class MirrorPusher {
 public:
  struct Engine {
    std::function<void(std::string_view, MirrorStore::Entry)> put_entry;
    std::function<void(std::string)> set_error;
    std::function<void()> save_now;
    std::function<void()> save;
    std::function<void()> list_pending;
    std::function<void()> changed;
    std::function<void(std::string)> push_later;
    std::function<bool(const std::string& path, std::uint64_t bytes)> push_waits;
  };

  MirrorPusher(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects, PushLimits limits,
               Engine engine);

  void PushAll(std::vector<std::string> paths);
  void PushBatch(const std::vector<std::string>& paths);

 private:
  [[nodiscard]] std::optional<MirrorPush> ReadPush(const std::string& path);
  void RecordUnanswered(const std::vector<MirrorPush>& batch);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorObjects& objects_;
  PushLimits limits_;
  Engine engine_;
};

}
