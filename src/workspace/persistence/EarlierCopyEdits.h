#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "workspace/persistence/WorkspacePersistenceFormat.h"

namespace microide::workspace {

std::vector<std::string> LeaveOutEditsOlderThanTheirFiles(PersistedProjectSessionState& session,
                                                          const std::filesystem::path& project_root);

}
