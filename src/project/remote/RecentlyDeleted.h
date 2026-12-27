#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "project/remote/MirrorStore.h"
#include "project/remote/TreeFiles.h"

namespace microide::project::remote {

class RecentlyDeleted {
 public:
  using TimePoint = std::chrono::steady_clock::time_point;

  struct Item {
    std::string path;
    std::filesystem::path aside;
    MirrorStore::Entry entry;
    TimePoint at;
    bool trashed = false;

    void Erase() const;
  };

  explicit RecentlyDeleted(std::filesystem::path directory) : directory_(std::move(directory)) {}

  void EraseLeftovers() const;
  void TrashLeftovers(const std::filesystem::path& trash, const std::filesystem::path& tree,
                      std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) const;
  std::filesystem::path NextPlace();

  struct Trashed {
    FileOpResult result;
    bool moved = false;
    std::filesystem::path place;
    std::string failure;
  };
  Trashed SetAsideInTrash(const std::filesystem::path& tree, std::string_view path, const Precondition& expect,
                          const std::filesystem::path& trash);
  void Keep(Item item) { items_.push_back(std::move(item)); }
  std::size_t size() const { return items_.size(); }
  void ExpireBefore(TimePoint cutoff);
  void ExpireAll() { ExpireBefore(TimePoint::max()); }
  std::vector<Item> TakeAll();

 private:
  std::filesystem::path directory_;
  std::deque<Item> items_;
  std::uint64_t serial_ = 0;
};

}
