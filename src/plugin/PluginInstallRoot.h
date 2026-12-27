#pragma once

#include <filesystem>
#include <string>

namespace microide::plugin {

std::filesystem::path ResolveUserPluginInstallRoot();

struct PluginUserEnvironment {
  std::filesystem::path data_root;
  std::filesystem::path home;
  std::filesystem::path config_root;
  std::string tool_path;
};
[[nodiscard]] PluginUserEnvironment ReadPluginUserEnvironment();

}
