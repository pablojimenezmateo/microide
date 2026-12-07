#pragma once

#include <chrono>
#include <cstdint>

#include "TestSupport.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests {

inline bool WaitForProjectReload(workspace::WorkspaceShell& shell, std::chrono::milliseconds timeout) {
  using Access = workspace::WorkspaceShell::TestAccess;
  const std::uint64_t applied_before = Access::LastAppliedProjectChangeGeneration(shell);
  return WaitUntil(
      [&shell, applied_before]() {
        (void)Access::ReloadProjectIfFilesChanged(shell, false);
        return Access::LastAppliedProjectChangeGeneration(shell) > applied_before;
      },
      timeout, std::chrono::milliseconds(10));
}

}
