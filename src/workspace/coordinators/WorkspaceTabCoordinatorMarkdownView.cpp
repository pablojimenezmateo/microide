#include "workspace/coordinators/WorkspaceTabCoordinator.h"

#include <cstddef>
#include <filesystem>
#include <utility>
#include <vector>

#include "workspace/state/ToolTab.h"

namespace microide::workspace {

namespace {

constexpr std::string_view kMarkdownLanguage = "markdown";

std::optional<TabLocation> FindOrphanedMarkdownView(const ProjectWorkspaceState& state) {
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const EditorGroup& group = state.editor_groups[g];
    for (std::size_t t = 0; t < group.open_tabs.size(); ++t) {
      const TabEntry& tab = group.open_tabs[t];
      if (tab.kind == TabEntry::Kind::MarkdownView && !HasMarkdownSourceTab(state.editor_groups, tab.path)) {
        return TabLocation{.group = g, .tab = t};
      }
    }
  }
  return std::nullopt;
}

}

TabCoordinator::MarkdownViewToggle TabCoordinator::ToggleMarkdownView() {
  const TabEntry::EditorTabState* editor_tab = ActiveEditorTab();
  if (editor_tab == nullptr || state_.surface.focus != FocusTarget::Editor ||
      editor_tab->viewport.language_id() != kMarkdownLanguage) {
    return MarkdownViewToggle::NotMarkdown;
  }
  if (editor_tab->viewport.path().empty()) {
    return MarkdownViewToggle::Unsaved;
  }
  const std::filesystem::path document = editor_tab->viewport.path().lexically_normal();
  if (const std::optional<TabLocation> open = FindMarkdownView(state_, document); open.has_value()) {
    CloseGroupTab(open->group, open->tab);
    operations_.request_frame();
    return MarkdownViewToggle::Closed;
  }
  const std::size_t source = state_.clamped_focused_group_index();
  if (state_.editor_groups.size() == 1) {
    if (!SplitWouldFit([&](EditorSplitTree& tree) { return tree.InsertLeaf(source, EditorSplitOrientation::Vertical, false); })) {
      return MarkdownViewToggle::NoRoom;
    }
    SyncActiveEditorTabMetadata();
    const std::size_t carved = state_.editor_split.InsertLeaf(source, EditorSplitOrientation::Vertical, false);
    if (carved == EditorSplitTree::kNoLeaf) {
      return MarkdownViewToggle::NoRoom;
    }
    EditorGroup group;
    group.open_tabs.push_back(MakeMarkdownViewTab(document));
    group.active_tab_index = 0;
    state_.editor_groups.insert(state_.editor_groups.begin() + static_cast<std::ptrdiff_t>(carved), std::move(group));
    if (carved <= source) {
      state_.focused_group_index = source + 1;
    }
  } else {
    const std::size_t target = source + 1 < state_.editor_groups.size() ? source + 1 : source - 1;
    EditorGroup& group = state_.editor_groups[target];
    if (group.open_tabs.size() >= kMaxOpenTabsPerGroup) {
      return MarkdownViewToggle::NoRoom;
    }
    group.open_tabs.push_back(MakeMarkdownViewTab(document));
    group.active_tab_index = group.open_tabs.size() - 1;
  }
  operations_.invalidate_tab_strip_geometry();
  EnsureEveryGroupActiveTabVisible();
  operations_.request_frame();
  return MarkdownViewToggle::Opened;
}

void TabCoordinator::LoadMarkdownViewSource(const std::filesystem::path& document) {
  TabEntry* unloaded = nullptr;
  for (EditorGroup& group : state_.editor_groups) {
    for (TabEntry& tab : group.open_tabs) {
      if (tab.kind != TabEntry::Kind::Editor || !SameDocument(tab.path, document)) {
        continue;
      }
      if (tab.editor_state.has_value() && tab.editor_state->content != EditorTabState::Content::Deferred) {
        return;
      }
      unloaded = unloaded != nullptr ? unloaded : &tab;
    }
  }
  if (unloaded != nullptr) {
    (void)LoadEditorTabForActivation(*unloaded);
  }
}

void TabCoordinator::ReadingViewFollowsItsSourceTo(const std::filesystem::path& previous,
                                                   const editor::TextViewport& saved) {
  if (const std::optional<TabLocation> view = FindMarkdownView(state_, previous.lexically_normal());
      view.has_value() && saved.language_id() == kMarkdownLanguage) {
    RetargetMarkdownViewTab(state_.editor_groups[view->group].open_tabs[view->tab], saved.path().lexically_normal());
  }
  CloseOrphanedMarkdownViews();
}

void TabCoordinator::CloseOrphanedMarkdownViews() {
  while (const std::optional<TabLocation> orphan = FindOrphanedMarkdownView(state_)) {
    CloseGroupTab(orphan->group, orphan->tab);
  }
}

}
