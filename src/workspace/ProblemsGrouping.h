#pragma once

#include <filesystem>
#include <vector>

#include "editor/DiagnosticsStore.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

std::vector<ProblemsSidebarEntry> GroupProblemsByFile(std::vector<editor::PublishedDiagnostic> diagnostics,
                                                      const std::filesystem::path& project_root);

}
