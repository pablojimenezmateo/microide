#pragma once

#include "platform/ProcessLauncher.h"
#include "project/GitCompareService.h"

#include <filesystem>
#include <string>

namespace microide::tests {

inline std::string CurrentGitBranch(const std::filesystem::path& root) {
  for (const auto& branch : project::CollectGitBranches(root, platform::LocalProcessLauncher())) {
    if (branch.is_head) {
      return branch.label;
    }
  }
  return {};
}

}
