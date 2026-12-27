#pragma once

#include <filesystem>

namespace microide::plugin {

std::filesystem::path ResolveUserPluginInstallRoot();
std::filesystem::path ResolveUserPluginDataRoot();

}
