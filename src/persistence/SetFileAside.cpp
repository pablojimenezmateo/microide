#include "persistence/SetFileAside.h"

#include <chrono>
#include <ctime>
#include <string_view>

namespace microide::persistence {
namespace {

constexpr std::string_view kDamagedSuffix = ".damaged-";

}

std::string AsideStamp() {
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
  localtime_r(&now, &local);
  char stamp[32] = {};
  (void)std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
  return stamp;
}

std::optional<std::filesystem::path> SetDamagedFileAside(const std::filesystem::path& file, std::error_code* error) {
  const std::string base = file.string() + std::string(kDamagedSuffix) + AsideStamp();
  std::filesystem::path aside = base;
  for (int attempt = 2; std::filesystem::exists(std::filesystem::symlink_status(aside, *error)); ++attempt) {
    aside = base + "-" + std::to_string(attempt);
  }
  error->clear();
  std::filesystem::rename(file, aside, *error);
  if (*error) {
    return std::nullopt;
  }
  return aside;
}

bool DamagedCopyIsKept(const std::filesystem::path& file) {
  const std::string prefix = file.filename().string() + std::string(kDamagedSuffix);
  std::error_code error;
  for (std::filesystem::directory_iterator it(file.parent_path(), error), end; !error && it != end; it.increment(error)) {
    if (it->path().filename().string().starts_with(prefix)) {
      return true;
    }
  }
  return static_cast<bool>(error);
}

}
