#include "platform/RuntimePaths.h"

#include "platform/AppDirectories.h"

#include <cstdlib>
#include <string>
#include <system_error>
#include <vector>

#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace microide::platform {

namespace {

std::filesystem::path BasePath() {
  std::error_code ec;
  const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) {
    return {};
  }
  return exe.parent_path().lexically_normal();
}

}

std::filesystem::path ResolveBundledAssetDirectoryForBasePath(
    const std::filesystem::path& base_path,
    const std::filesystem::path& explicit_asset_root) {
  const std::vector<std::filesystem::path> candidates = {
      explicit_asset_root,
      base_path / "assets",
      base_path / ".." / "assets",
      base_path / ".." / "share" / "microide" / "assets",
      base_path / ".." / "Resources" / "assets",
      base_path / ".." / ".." / "Resources" / "assets",
  };

  for (const auto& candidate : candidates) {
    std::error_code dir_ec;
    if (!candidate.empty() && std::filesystem::is_directory(candidate, dir_ec) && !dir_ec) {
      return candidate.lexically_normal();
    }
  }
  return {};
}

std::filesystem::path ResolveBundledAssetDirectory() {
  return ResolveBundledAssetDirectoryForBasePath(BasePath(),
                                                 EnvironmentPath("MICROIDE_ASSET_ROOT"));
}

std::filesystem::path ResolveBundledAssetPath(std::string_view relative_path) {
  const std::filesystem::path asset_root = ResolveBundledAssetDirectory();
  if (asset_root.empty()) {
    return {};
  }
  return (asset_root / std::string(relative_path)).lexically_normal();
}

std::string NormalizeArchitecture(std::string_view uname_m) {
  while (!uname_m.empty() && (uname_m.back() == '\n' || uname_m.back() == '\r' || uname_m.back() == ' ')) {
    uname_m.remove_suffix(1);
  }
  if (uname_m == "arm64") {
    return "aarch64";
  }
  if (uname_m == "amd64") {
    return "x86_64";
  }
  return std::string(uname_m);
}

std::string ThisMachineArchitecture() {
  struct utsname name{};
  if (::uname(&name) == 0) {
    return NormalizeArchitecture(name.machine);
  }
  return {};
}

ServerBinarySource LocateServerBinaries() {
  ServerBinarySource source{.named = std::nullopt, .base = BasePath()};
  if (std::filesystem::path named = EnvironmentPath("MICROIDE_SERVER_BINARY"); !named.empty()) {
    source.named = std::move(named);
  }
  return source;
}

std::filesystem::path ResolveBundledServerBinary(const ServerBinarySource& source, std::string_view arch) {
  std::error_code ec;
  if (source.named.has_value()) {
    return std::filesystem::is_regular_file(*source.named, ec) ? *source.named : std::filesystem::path();
  }
  return ResolveBundledServerBinaryForBasePath(source.base, arch);
}

std::filesystem::path ResolveBundledServerBinaryForBasePath(const std::filesystem::path& base,
                                                            std::string_view arch) {
  std::error_code ec;
  if (base.empty() || arch.empty()) {
    return {};
  }
  const std::string name = "microide-server-" + std::string(arch);
  for (const std::filesystem::path& packaged :
       {base.parent_path() / "lib" / "microide" / "server" / name, base / name}) {
    if (std::filesystem::is_regular_file(packaged, ec)) {
      return packaged;
    }
  }
  const std::filesystem::path beside = base / "microide-server";
  return arch == ThisMachineArchitecture() && std::filesystem::is_regular_file(beside, ec)
             ? beside
             : std::filesystem::path();
}

bool EnsureSecurePrivateDirectory(const std::filesystem::path& dir) {
  if (dir.empty()) {
    return false;
  }
  std::error_code ec;
  if (dir.has_parent_path()) {
    std::filesystem::create_directories(dir.parent_path(), ec);
  }

  struct stat st{};
  if (::lstat(dir.c_str(), &st) == 0) {
    if (S_ISLNK(st.st_mode)) {
      return false;
    }
    if (!S_ISDIR(st.st_mode)) {
      return false;
    }
    if (st.st_uid != ::geteuid()) {
      return false;
    }
    if ((st.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
      if (::chmod(dir.c_str(), S_IRWXU) != 0) {
        return false;
      }
    }
    return true;
  }

  if (::mkdir(dir.c_str(), S_IRWXU) != 0) {
    return false;
  }
  return ::chmod(dir.c_str(), S_IRWXU) == 0;
}

}
