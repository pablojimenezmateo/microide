#include "workspace/MergeWrapRows.h"
#include "workspace/state/EditorGroupTabs.h"

#include <algorithm>


namespace microide::workspace {

void CaretReveal::ApplyTo(editor::TextViewport& view) const {
  const std::size_t line_count = view.lines().LineCount();
  const std::size_t shown = std::min(line, line_count == 0 ? 0 : line_count - 1);
  const std::size_t byte_column =
      shown < line_count ? lsp_encoding::LspCharacterToByteColumn(view.lines().LineView(shown), column, counts) : 0;
  const std::size_t first_visible = view.scroll_line();
  const bool in_view = shown >= first_visible && shown - first_visible < view.visible_lines();
  view.JumpCursorTo(shown, byte_column);
  if (!in_view) {
    view.CenterLine(shown);
  }
}

void TabEntry::EditorTabState::ShowLoadedContent() {
  restore.ApplyViewStateTo(viewport);
  GoToAwaitedPlace();
  content = Content::Ready;
  folding_model->Clear();
}

void TabEntry::EditorTabState::GoToAwaitedPlace() {
  if (reveal_on_load.has_value()) {
    reveal_on_load->ApplyTo(viewport);
    reveal_on_load.reset();
  }
}

void TabEntry::EditorTabState::RememberViewState() {
  restore.path = viewport.path().lexically_normal();
  restore.cursor_line = viewport.cursor_line();
  restore.cursor_column = viewport.cursor_column();
  restore.scroll_line = viewport.scroll_line();
  restore.horizontal_scroll = viewport.horizontal_scroll();
  content = Content::Ready;
}

TabEntry::EditorTabState* GroupActiveEditorTab(EditorGroup& group) {
  if (group.active_tab_index >= group.open_tabs.size()) {
    return nullptr;
  }
  TabEntry& tab = group.active_tab();
  if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value()) {
    return nullptr;
  }
  return &tab.editor_state.value();
}

const TabEntry::EditorTabState* GroupActiveEditorTab(const EditorGroup& group) {
  if (group.active_tab_index >= group.open_tabs.size()) {
    return nullptr;
  }
  const TabEntry& tab = group.active_tab();
  if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value()) {
    return nullptr;
  }
  return &tab.editor_state.value();
}

bool GroupShowsText(const EditorGroup& group) {
  return !group.has_active_tab() || group.active_tab().kind == TabEntry::Kind::Editor;
}

editor::TextViewport* GroupActiveViewport(EditorGroup& group) {
  TabEntry::EditorTabState* editor_tab = GroupActiveEditorTab(group);
  if (editor_tab == nullptr) {
    return &group.welcome_surface.viewport;
  }
  return &editor_tab->viewport;
}

const editor::TextViewport* GroupActiveViewport(const EditorGroup& group) {
  const TabEntry::EditorTabState* editor_tab = GroupActiveEditorTab(group);
  if (editor_tab == nullptr) {
    return &group.welcome_surface.viewport;
  }
  return &editor_tab->viewport;
}

editor::FoldingModel* GroupFoldingModelPtr(EditorGroup& group) {
  TabEntry::EditorTabState* editor_tab = GroupActiveEditorTab(group);
  return editor_tab == nullptr ? nullptr : editor_tab->folding_model.get();
}

TabEntry::EditorTabState MakeEditorTabState(const editor::TextViewport& view) {
  TabEntry::EditorTabState state;
  state.viewport = view;
  state.RememberViewState();
  return state;
}

void ReplaceRebuiltTab(TabEntry& shown, TabEntry rebuilt) {
  rebuilt.stable_id = shown.stable_id;
  if (shown.compare.has_value() && rebuilt.compare.has_value()) {
    rebuilt.compare->pending_format_save = shown.compare->pending_format_save;
    rebuilt.compare->save_writing = std::move(shown.compare->save_writing);
  }
  shown = std::move(rebuilt);
}

void RestoreMergeViewState(MergeTabState& rebuilt_merge, const MergeTabState& previous_merge) {
  rebuilt_merge.selected_hunk =
      rebuilt_merge.conflicts.empty()
          ? 0
          : std::min(previous_merge.selected_hunk, rebuilt_merge.conflicts.size() - 1);
  rebuilt_merge.scroll_row = previous_merge.scroll_row;
  rebuilt_merge.horizontal_scroll = previous_merge.horizontal_scroll;
  rebuilt_merge.left_divider_fraction = previous_merge.left_divider_fraction;
  rebuilt_merge.right_divider_fraction = previous_merge.right_divider_fraction;
  rebuilt_merge.persistable = previous_merge.persistable;
  rebuilt_merge.result_viewport.SetViewportSize(previous_merge.result_viewport.visible_lines(),
                                                previous_merge.result_viewport.visible_columns());
  ScrollMergePanesTogether(rebuilt_merge);
}

std::filesystem::path EditorViewPath(const TabEntry::EditorTabState& editor_state) {
  return editor_state.content_pending() ? editor_state.restore.path.lexically_normal()
                                        : editor_state.viewport.path().lexically_normal();
}

}
