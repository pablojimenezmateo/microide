#pragma once

#include <cstdint>

#include "project/ProjectBackgroundExecutor.h"
#include "util/HeapUsage.h"
#include "util/LargeBlockPool.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

inline std::uint64_t TabContentBytes(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
    return tab.editor_state->viewport.content_bytes();
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return tab.compare->right_viewport.content_bytes();
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return tab.merge->result_viewport.content_bytes();
  }
  return 0;
}

inline std::uint64_t OpenTabContentBytes(const ProjectWorkspaceState& state) {
  std::uint64_t bytes = 0;
  for (const EditorGroup& group : state.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      bytes += TabContentBytes(tab);
    }
  }
  return bytes;
}

inline void ReleaseHeapAfterClosedContent(util::FreedHeapTally& tally, project::ProjectBackgroundExecutor& executor,
                                          std::uint64_t closed_bytes) {
  if (tally.NoteFreed(closed_bytes)) {
    executor.Post([]() { (void)util::LargeBlockPool::Process().ReleaseKeptBlocks(); });
  }
}

}
