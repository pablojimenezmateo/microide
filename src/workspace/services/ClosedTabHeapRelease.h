#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "project/ProjectBackgroundExecutor.h"
#include "util/HeapUsage.h"
#include "util/LargeBlockPool.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {

inline std::uint64_t TextBytes(const compare::CompareTextBuffer& text) { return text != nullptr ? text->size() : 0; }

inline std::uint64_t TabContentBytes(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
    return tab.editor_state->viewport.content_bytes();
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return tab.compare->right_viewport.content_bytes() + TextBytes(tab.compare->left_content);
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    const compare::MergeModel& model = tab.merge->model;
    return tab.merge->result_viewport.content_bytes() + TextBytes(model.base_source) +
           TextBytes(model.incoming_source) + TextBytes(model.current_source);
  }
  return 0;
}

struct ClosedContent {
  std::vector<editor::TextViewport> viewports;
  std::vector<std::unique_ptr<editor::FoldingModel>> folding_models;
  std::vector<compare::CompareModel> compare_models;
  std::vector<compare::ComparePresentationModel> presentations;
  std::vector<compare::MergeModel> merge_models;
  std::vector<DiffWrapLayout> wrap_layouts;
  std::vector<SurfaceTokenWindow> token_windows;
  std::vector<util::LargeVector<std::uint32_t>> line_rows;
  std::vector<compare::CompareTextBuffer> texts;
};

inline void TakeClosedContent(TabEntry& tab, ClosedContent& content) {
  if (tab.editor_state.has_value()) {
    content.viewports.push_back(std::move(tab.editor_state->viewport));
    content.folding_models.push_back(std::move(tab.editor_state->folding_model));
    tab.editor_state.reset();
  }
  if (tab.compare.has_value()) {
    CompareTabState& compare = *tab.compare;
    content.viewports.push_back(std::move(compare.right_viewport));
    content.compare_models.push_back(std::move(compare.model));
    content.presentations.push_back(std::move(compare.presentation));
    content.wrap_layouts.push_back(std::move(compare.wrap_layout));
    content.token_windows.push_back(std::move(compare.left_token_window));
    content.token_windows.push_back(std::move(compare.right_token_window));
    content.line_rows.push_back(std::move(compare.left_line_rows));
    content.line_rows.push_back(std::move(compare.right_line_rows));
    content.texts.push_back(std::move(compare.left_content));
    content.texts.push_back(std::move(compare.derived_left_content));
    content.texts.push_back(std::move(compare.census.left_source));
    content.texts.push_back(std::move(compare.census.right_source));
    tab.compare.reset();
  }
  if (tab.merge.has_value()) {
    MergeTabState& merge = *tab.merge;
    content.viewports.push_back(std::move(merge.result_viewport));
    content.merge_models.push_back(std::move(merge.model));
    content.wrap_layouts.push_back(std::move(merge.wrap_layout));
    content.token_windows.push_back(std::move(merge.incoming_token_window));
    content.token_windows.push_back(std::move(merge.current_token_window));
    tab.merge.reset();
  }
}

class ClosedContentRelease {
 public:
  explicit ClosedContentRelease(ClosedContent content) : content_(std::move(content)) {}
  ClosedContentRelease(const ClosedContentRelease&) = delete;
  ClosedContentRelease& operator=(const ClosedContentRelease&) = delete;
  ~ClosedContentRelease() {
    content_ = ClosedContent{};
    (void)util::LargeBlockPool::Process().ReleaseKeptBlocks();
  }

 private:
  ClosedContent content_;
};

inline void ReleaseClosedContent(util::FreedHeapTally& tally, project::ProjectBackgroundExecutor& executor,
                                 std::span<TabEntry> closed) {
  std::uint64_t bytes = 0;
  for (const TabEntry& tab : closed) {
    bytes += TabContentBytes(tab);
  }
  if (!tally.NoteFreed(bytes)) {
    return;
  }
  ClosedContent content;
  for (TabEntry& tab : closed) {
    if (TabContentBytes(tab) >= util::FreedHeapTally::kReleaseAfterBytes) {
      TakeClosedContent(tab, content);
    }
  }
  executor.Post([release = std::make_shared<ClosedContentRelease>(std::move(content))]() mutable { release.reset(); });
}

inline void ReleaseClosedContent(util::FreedHeapTally& tally, project::ProjectBackgroundExecutor& executor,
                                 TabEntry& closed) {
  ReleaseClosedContent(tally, executor, std::span<TabEntry>(&closed, 1));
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
