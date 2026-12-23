#include "project/remote/RecentlyDeleted.h"

#include <iterator>
#include <system_error>
#include <utility>

#include "platform/Trash.h"

namespace microide::project::remote {

void RecentlyDeleted::Item::Erase() const {
  if (!trashed) {
    std::error_code ignored;
    std::filesystem::remove_all(aside, ignored);
  }
}

void RecentlyDeleted::EraseLeftovers() const {
  std::error_code ignored;
  std::filesystem::remove_all(directory_, ignored);
}

void RecentlyDeleted::TrashLeftovers(const std::filesystem::path& trash) const {
  std::error_code ignored;
  for (const auto& left : std::filesystem::directory_iterator(directory_, ignored)) {
    (void)platform::MovePathToTrashFolder(trash, left.path(), left.path());
  }
  EraseLeftovers();
}

std::filesystem::path RecentlyDeleted::NextPlace() {
  std::error_code ignored;
  std::filesystem::create_directories(directory_, ignored);
  return directory_ / std::to_string(++serial_);
}

void RecentlyDeleted::ExpireBefore(TimePoint cutoff) {
  while (!items_.empty() && items_.front().at < cutoff) {
    items_.front().Erase();
    items_.pop_front();
  }
}

std::vector<RecentlyDeleted::Item> RecentlyDeleted::TakeAll() {
  std::vector<Item> taken(std::make_move_iterator(items_.begin()), std::make_move_iterator(items_.end()));
  items_.clear();
  return taken;
}

}
