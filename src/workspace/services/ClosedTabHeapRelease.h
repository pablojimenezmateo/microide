#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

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

inline void ReleaseClosedContent(util::FreedHeapTally& tally, project::ProjectBackgroundExecutor& executor,
                                 std::vector<TabEntry> closed) {
  std::uint64_t bytes = 0;
  std::erase_if(closed, [&bytes](const TabEntry& tab) {
    const std::uint64_t tab_bytes = TabContentBytes(tab);
    bytes += tab_bytes;
    return tab_bytes < util::FreedHeapTally::kReleaseAfterBytes;
  });
  if (!tally.NoteFreed(bytes)) {
    return;
  }
  executor.Post([content = std::make_shared<std::vector<TabEntry>>(std::move(closed))]() mutable {
    content.reset();
    (void)util::LargeBlockPool::Process().ReleaseKeptBlocks();
  });
}

inline void ReleaseClosedContent(util::FreedHeapTally& tally, project::ProjectBackgroundExecutor& executor,
                                 TabEntry& closed) {
  std::vector<TabEntry> tabs;
  tabs.push_back(std::move(closed));
  closed = TabEntry{};
  ReleaseClosedContent(tally, executor, std::move(tabs));
}

inline std::vector<TabEntry> TakeOpenTabs(ProjectWorkspaceState& state) {
  std::vector<TabEntry> tabs;
  for (EditorGroup& group : state.editor_groups) {
    std::move(group.open_tabs.begin(), group.open_tabs.end(), std::back_inserter(tabs));
    group.open_tabs.clear();
  }
  return tabs;
}

}
