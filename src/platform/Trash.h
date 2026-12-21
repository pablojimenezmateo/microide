#pragma once

#include <filesystem>
#include <string>

namespace microide::platform {

struct TrashOperationResult {
  bool ok = false;
  std::filesystem::path resulting_path;
  std::string error_message;
};

TrashOperationResult MovePathToTrash(const std::filesystem::path& path);
TrashOperationResult MovePathToTrashAs(const std::filesystem::path& path, const std::filesystem::path& deleted_from);
void ForgetTrashInfo(const std::filesystem::path& trashed_path);

}
