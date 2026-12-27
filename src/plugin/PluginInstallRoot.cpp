#include "plugin/PluginInstallRoot.h"

#include "platform/AppDirectories.h"

namespace microide::plugin {

std::filesystem::path ResolveUserPluginInstallRoot() {
  const std::filesystem::path config_root =
      platform::ResolveAppDirectory(platform::UserDirectoryKind::Config, "microide");
  return config_root.empty() ? std::filesystem::path{} : config_root / "plugins";
}

std::filesystem::path ResolveUserPluginDataRoot() {
  const std::filesystem::path data_root = platform::ResolveAppDirectory(platform::UserDirectoryKind::Data, "microide");
  return data_root.empty() ? std::filesystem::path{} : data_root / "plugins";
}

}
