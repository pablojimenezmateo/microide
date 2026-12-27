#include "workspace/persistence/EarlierCopyEdits.h"

#include <algorithm>

#include "util/TextFileIO.h"
#include "workspace/persistence/SessionPaths.h"

namespace microide::workspace {

namespace {

bool FileIsNewerThanSeen(const PersistedEditorTabState::DiskBaseline& seen, const util::FileSignature& now) {
  return now.exists && !now.error && (!seen.exists || now.mtime_ticks > seen.mtime_ticks);
}

bool HoldsEditsOlderThanItsFile(const PersistedEditorTabState& tab, const std::filesystem::path& project_root) {
  return tab.dirty_snapshot && tab.disk_baseline.has_value() && !tab.path.empty() &&
         (tab.kind == "editor" || tab.kind == "compare") &&
         FileIsNewerThanSeen(*tab.disk_baseline, util::StatFileSignature(ResolveSessionPath(project_root, tab.path)));
}

void LeaveOutOlderEdits(std::vector<PersistedEditorTabState>& tabs, const std::filesystem::path& project_root,
                        std::vector<std::string>& left_out) {
  for (PersistedEditorTabState& tab : tabs) {
    if (!HoldsEditsOlderThanItsFile(tab, project_root)) {
      continue;
    }
    tab.dirty_snapshot = false;
    tab.buffer = {};
    tab.disk_baseline.reset();
    std::string name = tab.path.filename().string();
    if (std::find(left_out.begin(), left_out.end(), name) == left_out.end()) {
      left_out.push_back(std::move(name));
    }
  }
}

}

std::vector<std::string> LeaveOutEditsOlderThanTheirFiles(PersistedProjectSessionState& session,
                                                          const std::filesystem::path& project_root) {
  std::vector<std::string> left_out;
  for (PersistedEditorGroupState& group : session.groups) {
    LeaveOutOlderEdits(group.tabs, project_root, left_out);
  }
  LeaveOutOlderEdits(session.closed_editors, project_root, left_out);
  return left_out;
}

}
