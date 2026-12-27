#include "project/remote/RecentlyDeleted.h"

#include <chrono>
#include <iterator>
#include <string_view>
#include <system_error>
#include <utility>

#include "platform/FsOps.h"
#include "platform/Trash.h"
#include "util/PathMatch.h"

namespace microide::project::remote {

namespace {

constexpr std::chrono::minutes kAMoveIsOver{1};
constexpr std::string_view kToTrash = "to-trash";

void FinishTrashing(const std::filesystem::path& waiting, const std::filesystem::path& trash) {
  const std::filesystem::path place = trash / "files" / waiting.filename();
  if (platform::TrashPlaceIsReserved(place)) {
    (void)platform::MovePathNoOverwrite(waiting, place);
  } else if (platform::TrashRecordOf(place).has_value()) {
    platform::RemovePath(waiting);
  } else {
    (void)platform::MovePathToTrashFolder(trash, waiting, waiting);
  }
}

}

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

void RecentlyDeleted::TrashLeftovers(const std::filesystem::path& trash, const std::filesystem::path& tree,
                                     std::chrono::system_clock::time_point now) const {
  if (trash.empty()) {
    return;
  }
  const std::filesystem::path to_trash = directory_ / kToTrash;
  std::error_code ignored;
  for (const auto& left : std::filesystem::directory_iterator(to_trash, ignored)) {
    FinishTrashing(left.path(), trash);
  }
  for (const auto& left : std::filesystem::directory_iterator(directory_, ignored)) {
    if (left.path() != to_trash) {
      (void)platform::MovePathToTrashFolder(trash, left.path(), left.path());
    }
  }
  std::filesystem::remove(to_trash, ignored);
  std::filesystem::remove(directory_, ignored);
  platform::RemoveAbandonedTrashStaging(trash);
  for (const platform::TrashedPath& record : platform::ListTrashRecordsWithoutAFile(trash)) {
    const bool waits = std::filesystem::symlink_status(to_trash / record.trashed.filename(), ignored).type() !=
                       std::filesystem::file_type::not_found;
    if (!waits && record.deleted_at + kAMoveIsOver < now && record.deleted_from != tree &&
        util::PathEqualsOrWithin(record.deleted_from, tree)) {
      platform::ForgetTrashInfo(record.trashed);
    }
  }
}

std::filesystem::path RecentlyDeleted::NextPlace() {
  std::error_code ignored;
  std::filesystem::create_directories(directory_, ignored);
  return directory_ / std::to_string(++serial_);
}

RecentlyDeleted::Trashed RecentlyDeleted::SetAsideInTrash(const std::filesystem::path& tree, std::string_view path,
                                                          const Precondition& expect,
                                                          const std::filesystem::path& trash) {
  Trashed out;
  const platform::TrashOperationResult reserved = platform::ReserveTrashPlace(trash, tree / path);
  if (!reserved.ok) {
    out.failure = reserved.error_message;
    return out;
  }
  out.place = reserved.resulting_path;
  out.result = SetAsideTreeEntry(tree, path, expect, out.place, &out.moved);
  bool waits = false;
  if (out.result.status == FileOpResult::Status::Error) {
    std::error_code ignored;
    std::filesystem::create_directories(directory_ / kToTrash, ignored);
    const std::filesystem::path waiting = directory_ / kToTrash / out.place.filename();
    out.result = SetAsideTreeEntry(tree, path, expect, waiting, &out.moved);
    if (out.moved && !platform::MovePathNoOverwrite(waiting, out.place)) {
      out.moved = false;
      waits = !RestoreTreeEntry(tree, path, waiting).ok();
      out.failure = "it could not be moved to the trash" + (waits ? "; it is kept at " + waiting.string() : std::string());
    }
  }
  if (!out.moved && !waits) {
    platform::ForgetTrashInfo(out.place);
  }
  if (out.failure.empty() && out.result.status == FileOpResult::Status::Error) {
    out.failure = out.result.error;
  }
  return out;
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
