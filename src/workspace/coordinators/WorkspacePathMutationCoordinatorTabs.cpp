#include "workspace/MergeWrapRows.h"
#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

#include "editor/SyntaxHighlighter.h"
#include "util/PathMatch.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/state/EditorGroupTabs.h"
#include "workspace/state/ToolTab.h"

namespace microide::workspace {

namespace {

std::filesystem::path EditorTabPath(const TabEntry& tab) {
  return tab.kind == TabEntry::Kind::Editor ? util::NormalizedPath(tab.path) : std::filesystem::path{};
}

}

PathMutationCoordinator::TabRetargetOutcome
PathMutationCoordinator::RetargetSpecialTabForRename(TabEntry& tab,
                                                     const std::filesystem::path& old_path,
                                                     const std::filesystem::path& new_path,
                                                     bool preserve_unsaved_state) {
  auto& state = CurrentProjectState();

  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
      util::PathEqualsOrWithinNormalized(tab.compare->path, old_path)) {
    CompareTabState& compare = *tab.compare;
    const auto retarget_in_place = [&] {
      compare.path = util::NormalizedPath(util::ReplacePathPrefix(compare.path, old_path, new_path));
      if (compare.right_ref == "WORKTREE" && util::PathEqualsOrWithinNormalized(compare.right_path, old_path)) {
        compare.right_path = util::ReplacePathPrefix(compare.right_path, old_path, new_path).lexically_normal();
        compare.right_viewport.SetPath(compare.right_path);
      }
      compare.title = "compare: " + compare.path.filename().string();
      tab.path = compare.path;
      tab.title = compare.title;
    };
    if (compare.load_pending) {
      retarget_in_place();
      return TabRetargetOutcome::Retargeted;
    }
    const bool keep_unsaved = preserve_unsaved_state && compare.right_editable && compare.right_viewport.dirty();
    if (!keep_unsaved && CompareRefreshReadsGit(compare)) {
      retarget_in_place();
      compare.refresh_owed = true;
      return TabRetargetOutcome::Retargeted;
    }
    retarget_in_place();
    auto rebuilt = operations_.build_compare_tab_entry(compare.path, compare);
    if (!rebuilt.has_value() || !rebuilt->compare.has_value()) {
      return keep_unsaved ? TabRetargetOutcome::Retargeted : TabRetargetOutcome::MustClose;
    }
    if (keep_unsaved) {
      rebuilt->compare->right_editable = compare.right_editable;
      rebuilt->compare->right_view_active = compare.right_view_active;
      rebuilt->compare->persistable = compare.persistable;
    }
    ReplaceRebuiltTab(tab, std::move(*rebuilt));
    return TabRetargetOutcome::Retargeted;
  }

  if (tab.kind == TabEntry::Kind::MarkdownView && util::PathEqualsOrWithinNormalized(tab.path, old_path)) {
    RetargetMarkdownViewTab(tab, util::ReplacePathPrefix(tab.path, old_path, new_path).lexically_normal());
    return TabRetargetOutcome::Retargeted;
  }
  if (tab.kind != TabEntry::Kind::Merge || !tab.merge.has_value()) {
    return TabRetargetOutcome::Unaffected;
  }

  auto update_merge_path = [&](const std::filesystem::path& path) {
    return util::PathEqualsOrWithinNormalized(path, old_path)
               ? util::ReplacePathPrefix(path, old_path, new_path).lexically_normal()
               : util::NormalizedPath(path);
  };
  if (!util::PathEqualsOrWithinNormalized(tab.merge->base_path, old_path) &&
      !util::PathEqualsOrWithinNormalized(tab.merge->incoming_path, old_path) &&
      !util::PathEqualsOrWithinNormalized(tab.merge->current_path, old_path) &&
      !util::PathEqualsOrWithinNormalized(tab.merge->output_path, old_path)) {
    return TabRetargetOutcome::Unaffected;
  }

  const std::filesystem::path updated_base = update_merge_path(tab.merge->base_path);
  const std::filesystem::path updated_incoming = update_merge_path(tab.merge->incoming_path);
  const std::filesystem::path updated_current = update_merge_path(tab.merge->current_path);
  const std::filesystem::path updated_output = update_merge_path(tab.merge->output_path);

  if (!preserve_unsaved_state) {
    auto rebuilt =
        operations_.build_merge_tab_entry(updated_base, updated_incoming, updated_current, updated_output);
    if (!rebuilt.has_value() || !rebuilt->merge.has_value()) {
      return TabRetargetOutcome::MustClose;
    }
    RestoreMergeViewState(*rebuilt->merge, *tab.merge);
    ReplaceRebuiltTab(tab, std::move(*rebuilt));
    return TabRetargetOutcome::Retargeted;
  }

  tab.merge->base_path = updated_base;
  tab.merge->incoming_path = updated_incoming;
  tab.merge->current_path = updated_current;
  tab.merge->output_path = updated_output;
  tab.merge->title = "merge: " + updated_output.filename().string();
  tab.merge->incoming_label = RelativePathLabel(state.root, updated_incoming);
  tab.merge->result_label = RelativePathLabel(state.root, updated_output);
  tab.merge->current_label = RelativePathLabel(state.root, updated_current);
  tab.merge->result_viewport.SetPath(updated_output);
  tab.merge->incoming_token_window.Reset(
      tab.merge->model.incoming_lines.size(),
      editor::SyntaxHighlighter::InitialState(updated_output, tab.merge->model.incoming_lines));
  tab.merge->current_token_window.Reset(
      tab.merge->model.current_lines.size(),
      editor::SyntaxHighlighter::InitialState(updated_output, tab.merge->model.current_lines));
  ScrollMergePanesTogether(*tab.merge);
  tab.path = updated_output;
  tab.title = tab.merge->title;
  return TabRetargetOutcome::Retargeted;
}

const editor::TextViewport* PathMutationCoordinator::ReopenedView(ReopenedViews& views,
                                                                  const std::filesystem::path& path) const {
  auto it = views.find(path.generic_string());
  if (it == views.end()) {
    editor::TextViewport view;
    if (!view.OpenFile(path)) {
      return nullptr;
    }
    operations_.apply_editor_preferences(view);
    operations_.apply_detected_indent_on_open(view);
    it = views.emplace(path.generic_string(), std::move(view)).first;
  }
  return &it->second;
}

PathMutationCoordinator::TabRetargetOutcome PathMutationCoordinator::RetargetEditorTabForRename(
    TabEntry& tab,
    const std::filesystem::path& old_path,
    const std::filesystem::path& new_path,
    bool preserve_unsaved_state,
    ReopenedViews& reopened) const {
  const std::filesystem::path current_path = EditorTabPath(tab);
  if (current_path.empty() || !PathEqualsOrWithin(current_path, old_path)) {
    return TabRetargetOutcome::Unaffected;
  }
  const std::filesystem::path updated_path =
      util::ReplacePathPrefix(current_path, old_path, new_path).lexically_normal();
  if (!tab.editor_state.has_value()) {
    tab.deferred_handle->path = updated_path;
  } else if (tab.editor_state->content_pending()) {
    tab.editor_state->restore.path = updated_path;
  } else {
    editor::TextViewport& view = tab.editor_state->viewport;
    if (preserve_unsaved_state || !view.dirty()) {
      view.SetPath(updated_path);
    } else {
      const editor::TextViewport* reopened_view = ReopenedView(reopened, updated_path);
      if (reopened_view == nullptr) {
        return TabRetargetOutcome::MustClose;
      }
      const std::size_t cursor_line = view.cursor_line();
      const std::size_t cursor_column = view.cursor_column();
      const std::size_t scroll_line = view.scroll_line();
      const std::size_t horizontal_scroll = view.horizontal_scroll();
      view = *reopened_view;
      view.MoveCursorTo(cursor_line, cursor_column);
      view.SetScrollLine(scroll_line);
      view.SetHorizontalScroll(horizontal_scroll);
    }
    tab.editor_state->RememberViewState();
  }
  tab.path = updated_path;
  tab.title = TabTitleForPath(tab.path, tab.untitled_number);
  return TabRetargetOutcome::Retargeted;
}

void PathMutationCoordinator::RetargetOpenTabsForRename(
    const std::filesystem::path& old_path,
    const std::filesystem::path& new_path,
    bool preserve_unsaved_state) {
  auto& state = CurrentProjectState();
  if (editor_tabs_.ActiveTabIsEditor()) {
    editor_tabs_.SyncActiveEditorTab();
  }

  ReopenedViews reopened;
  std::vector<std::uint64_t> tabs_to_close;
  for (EditorGroup& group : state.editor_groups) {
    for (TabEntry& tab : group.open_tabs) {
      const TabRetargetOutcome outcome =
          tab.kind == TabEntry::Kind::Editor
              ? RetargetEditorTabForRename(tab, old_path, new_path, preserve_unsaved_state, reopened)
              : RetargetSpecialTabForRename(tab, old_path, new_path, preserve_unsaved_state);
      if (outcome == TabRetargetOutcome::MustClose) {
        tabs_to_close.push_back(EnsureTabStableId(tab));
      }
    }
  }
  editor_tabs_.CloseTabsById(tabs_to_close);
  if (editor_tabs_.ActiveTabIsEditor()) {
    operations_.sync_active_editor_tab_metadata();
  }

  if (!state.overlay.workflow.compare_picker.path.empty() &&
      PathEqualsOrWithin(state.overlay.workflow.compare_picker.path, old_path)) {
    state.overlay.workflow.compare_picker.path =
        util::ReplacePathPrefix(state.overlay.workflow.compare_picker.path, old_path, new_path);
    if (state.overlay.visible && state.overlay.mode == OverlayMode::CommitPicker) {
      HideOverlay(state);
    }
  }
}

void PathMutationCoordinator::CloseOpenTabsForPath(const std::filesystem::path& path) {
  auto& state = CurrentProjectState();
  if (editor_tabs_.ActiveTabIsEditor()) {
    editor_tabs_.SyncActiveEditorTab();
  }

  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  std::vector<std::uint64_t> affected;
  for (EditorGroup& group : state.editor_groups) {
    for (TabEntry& tab : std::views::reverse(group.open_tabs)) {
      const std::filesystem::path editor_path = EditorTabPath(tab);
      if ((!editor_path.empty() && PathEqualsOrWithin(editor_path, normalized_path)) ||
          CompareTabAffectedByPath(tab, normalized_path) || MergeTabAffectedByPath(tab, normalized_path)) {
        affected.push_back(EnsureTabStableId(tab));
      }
    }
  }
  editor_tabs_.CloseTabsById(affected);

  if (!state.overlay.workflow.compare_picker.path.empty() &&
      PathEqualsOrWithin(state.overlay.workflow.compare_picker.path, path)) {
    state.overlay.workflow.compare_picker.path.clear();
    state.overlay.workflow.compare_picker.query.SetText("");
    state.overlay.workflow.compare_picker.items.clear();
    state.overlay.workflow.compare_picker.matches.clear();
    if (state.overlay.visible && state.overlay.mode == OverlayMode::CommitPicker) {
      HideOverlay(state);
    }
  }
}

}
