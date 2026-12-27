#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "platform/ProcessLauncher.h"
#include "project/FileWriteGate.h"

namespace microide::project {

inline std::shared_ptr<const platform::ProcessLauncher> BorrowLauncher(const platform::ProcessLauncher& launcher) {
  return {std::shared_ptr<const platform::ProcessLauncher>{}, &launcher};
}

inline std::shared_ptr<const platform::ProcessLauncher> SharedLauncherOrLocal(
    const std::function<std::shared_ptr<const platform::ProcessLauncher>()>& source) {
  std::shared_ptr<const platform::ProcessLauncher> launcher = source ? source() : nullptr;
  return launcher != nullptr ? std::move(launcher) : BorrowLauncher(platform::LocalProcessLauncher());
}

struct ProjectLocality {
  std::shared_ptr<const platform::ProcessLauncher> launcher = BorrowLauncher(platform::LocalProcessLauncher());
  FileWriteGate* write_gate = &LocalFileWriteGate();
};

}
