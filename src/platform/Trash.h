#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace microide::platform {

struct TrashOperationResult {
  bool ok = false;
  std::filesystem::path resulting_path;
  std::string error_message;
};

std::filesystem::path SystemTrashFolder();
TrashOperationResult MovePathToTrash(const std::filesystem::path& path);
TrashOperationResult MovePathToTrashFolder(const std::filesystem::path& trash, const std::filesystem::path& path,
                                           const std::filesystem::path& deleted_from);
[[nodiscard]] TrashOperationResult ReserveTrashPlace(const std::filesystem::path& trash,
                                                     const std::filesystem::path& deleted_from);
bool TrashPlaceIsReserved(const std::filesystem::path& place);
struct TrashedPath {
  std::filesystem::path trashed;
  std::filesystem::path deleted_from;
  std::chrono::system_clock::time_point deleted_at;
};
std::vector<TrashedPath> ListTrashFolder(const std::filesystem::path& trash);
std::vector<TrashedPath> ListTrashRecordsWithoutAFile(const std::filesystem::path& trash);
std::optional<TrashedPath> TrashRecordOf(const std::filesystem::path& place);
void RemoveAbandonedTrashStaging(const std::filesystem::path& trash);
[[nodiscard]] TrashOperationResult RestoreFromTrash(const TrashedPath& item, const std::filesystem::path& destination);
void RemoveTrashedBefore(const std::filesystem::path& trash, std::chrono::system_clock::time_point cutoff);
void ForgetTrashInfo(const std::filesystem::path& trashed_path);

}
