#include "plugin/PluginInstallRoot.h"

#include <cstdlib>

#include "platform/AppDirectories.h"

namespace microide::plugin {

std::filesystem::path ResolveUserPluginInstallRoot() {
  const std::filesystem::path config_root =
      platform::ResolveAppDirectory(platform::UserDirectoryKind::Config, "microide");
  return config_root.empty() ? std::filesystem::path{} : config_root / "plugins";
}

PluginUserEnvironment ReadPluginUserEnvironment() {
  const std::filesystem::path data_root = platform::ResolveAppDirectory(platform::UserDirectoryKind::Data, "microide");
  const char* home = std::getenv("HOME");
  const char* tool_path = std::getenv("PATH");
  return {.data_root = data_root.empty() ? std::filesystem::path{} : data_root / "plugins",
          .home = home != nullptr ? home : "",
          .config_root = platform::ResolveUserDirectory(platform::UserDirectoryKind::Config),
          .tool_path = tool_path != nullptr ? tool_path : ""};
}

}
