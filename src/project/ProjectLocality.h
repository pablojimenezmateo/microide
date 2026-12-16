#pragma once

#include <memory>

#include "platform/ProcessLauncher.h"
#include "project/FileWriteGate.h"

namespace microide::project {

inline std::shared_ptr<const platform::ProcessLauncher> BorrowLauncher(const platform::ProcessLauncher& launcher) {
  return {std::shared_ptr<const platform::ProcessLauncher>{}, &launcher};
}

struct ProjectLocality {
  std::shared_ptr<const platform::ProcessLauncher> launcher = BorrowLauncher(platform::LocalProcessLauncher());
  FileWriteGate* write_gate = &LocalFileWriteGate();
};

}
