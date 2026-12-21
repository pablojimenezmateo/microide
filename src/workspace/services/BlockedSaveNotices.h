#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/MirrorSyncEngine.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

class BlockedSaveNotices {
 public:
  struct Place {
    std::filesystem::path root;
    std::string host;
    std::string where;
  };
  struct Operations {
    std::function<void(NotificationService::Request)> notify;
    std::function<void(std::string_view key)> dismiss;
  };

  void Publish(const Place& place, const std::vector<project::remote::MirrorSyncEngine::Blocked>& blocked,
               const Operations& operations);

 private:
  std::vector<std::string> shown_;
};

[[nodiscard]] std::string UnreadableOnHostSentence(std::size_t count, std::string_view host,
                                                   std::string_view first, std::string_view missing_from);

}
