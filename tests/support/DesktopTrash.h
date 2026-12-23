#pragma once

#include <filesystem>

#include "TestSupport.h"

namespace microide::tests {

struct DesktopTrash {
  TemporaryDirectory data;
  ScopedEnvVar data_home{"XDG_DATA_HOME", data.path().string()};
  std::filesystem::path files = data.path() / "Trash" / "files";
  std::filesystem::path info = data.path() / "Trash" / "info";
};

}
