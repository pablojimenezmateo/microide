#include "compare/CompareReviewTypes.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/git/CompareTabLoad.h"
#include "workspace/git/CompareTabReview.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include "util/PathMatch.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "util/StartupTrace.h"
#include "util/TextFileIO.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/state/ToolTab.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

util::FileSignature RestoredDiskBaseline(const PersistedEditorTabState::DiskBaseline& baseline,
                                         const std::filesystem::path& path) {
  util::FileSignature signature;
  if (baseline.exists) {
    signature.exists = true;
    signature.mtime_ticks = baseline.mtime_ticks;
    signature.size = static_cast<std::uintmax_t>(baseline.size);
    if (baseline.content_hash.has_value() && baseline.hash_probe == util::QuickContentHashProbe()) {
      signature.has_content_hash = true;
      signature.content_hash = static_cast<std::size_t>(*baseline.content_hash);
    }
    return signature;
  }
  std::error_code error;
  if (std::filesystem::exists(path, error) || error) {
    signature.exists = true;
    signature.size = static_cast<std::uintmax_t>(-1);
  }
  return signature;
}

DeferredTabHandle ReadViewState(const PersistedEditorTabState& tab, std::filesystem::path path) {
  return DeferredTabHandle{
      .path = std::move(path),
      .cursor_line = tab.cursor_line,
      .cursor_column = tab.cursor_column,
      .scroll_line = tab.scroll_line,
      .horizontal_scroll = tab.horizontal_scroll,
      .selection = std::nullopt,
      .collapsed_fold_openers = tab.collapsed_fold_openers,
  };
}

std::filesystem::path ResolveSessionPath(const std::filesystem::path& root,
                                         std::filesystem::path path) {
  if (path.empty()) {
    return path;
  }
  if (path.is_relative()) {
    path = root / path;
  }
  return path.lexically_normal();
}

int ScrollRowFromSession(std::size_t row) {
  return static_cast<int>(
      std::min<std::size_t>(row, static_cast<std::size_t>(std::numeric_limits<int>::max())));
}

}

std::optional<TabEntry> PersistenceCoordinator::RestoreCompareTab(
    const PersistedEditorTabState& persisted_tab, const std::filesystem::path& root,
    const editor::TextViewport* unsaved_right) {
  const std::filesystem::path compare_path = ResolveSessionPath(root, persisted_tab.compare_path);
  if (compare_path.empty() || persisted_tab.compare_commit_hash.empty() ||
      persisted_tab.compare_commit_short_hash.empty()) {
    return std::nullopt;
  }

  const auto side_path = [&](const std::filesystem::path& path) {
    return path.empty() ? compare_path : ResolveSessionPath(root, path);
  };
  const std::string right_ref =
      persisted_tab.compare_right_ref.empty() ? std::string("WORKTREE") : persisted_tab.compare_right_ref;
  CompareTabState compare_state;
  compare_state.path = compare_path;
  compare_state.left_path = side_path(persisted_tab.compare_left_path);
  compare_state.right_path = side_path(persisted_tab.compare_right_path);
  compare_state.commit_hash = persisted_tab.compare_commit_hash;
  compare_state.right_ref = right_ref;
  compare_state.left_label = persisted_tab.compare_commit_short_hash;
  compare_state.right_label = !persisted_tab.compare_right_label.empty() ? persisted_tab.compare_right_label
                              : right_ref == "WORKTREE"                  ? std::string("Working tree")
                                                                          : right_ref;
  compare_state.selected_row = persisted_tab.compare_selected_row;
  compare_state.scroll_row = ScrollRowFromSession(persisted_tab.compare_scroll_row);
  compare_state.horizontal_scroll = persisted_tab.compare_horizontal_scroll;
  if (!persisted_tab.compare_review_mode.empty()) {
    compare_state.review_mode = compare::ParseCompareReviewMode(persisted_tab.compare_review_mode);
  }
  if (!persisted_tab.compare_staging_view.empty()) {
    compare_state.staging_view = compare::ParseWorkingTreeStagingView(persisted_tab.compare_staging_view);
  }
  compare_state.review_kind = compare::ParseReviewKind(persisted_tab.compare_review_kind);
  compare_state.divider_fraction = persisted_tab.compare_divider_fraction;
  compare_state.persistable = true;
  std::optional<TabEntry> compare_tab = MakeCompareStandIn(std::move(compare_state));
  if (!compare_tab.has_value() || !compare_tab->compare.has_value()) {
    return std::nullopt;
  }
  CompareTabState& compare = *compare_tab->compare;
  compare.scroll_row = ScrollRowFromSession(persisted_tab.compare_scroll_row);
  compare.horizontal_scroll = persisted_tab.compare_horizontal_scroll;
  compare.divider_fraction = persisted_tab.compare_divider_fraction;
  if (unsaved_right != nullptr) {
    if (!compare.right_editable ||
        !util::SameAsNormalizedPath(compare.right_viewport.path(), unsaved_right->path())) {
      return std::nullopt;
    }
    RepointCompareRightSideToReloadedBuffer(compare, *unsaved_right);
  }
  ShowStoredReviewMark(compare, root, CurrentProjectState().branch_review);
  return compare_tab;
}

void PersistenceCoordinator::RestoreTypedMergeResult(const PersistedEditorTabState& persisted_tab,
                                                     const std::filesystem::path& output_path,
                                                     MergeTabState& merge) {
  editor::TextViewport result;
  result.LoadLines(persisted_tab.buffer.ToLines(), output_path, persisted_tab.line_ending);
  result.SetUtf8Bom(persisted_tab.utf8_bom);
  if (persisted_tab.disk_baseline.has_value()) {
    result.RebindToPath(output_path, RestoredDiskBaseline(*persisted_tab.disk_baseline, output_path));
  }
  operations_.apply_editor_preferences(result);
  merge.result_line_ending = persisted_tab.line_ending;
  merge.result_viewport = std::move(result);
  const std::vector<PersistedMergeConflictSpan>& spans = persisted_tab.merge_conflict_spans;
  const std::size_t line_count = merge.result_viewport.line_count();
  const bool spans_fit =
      spans.size() == merge.conflicts.size() &&
      std::equal(spans.begin(), spans.end(), merge.conflicts.begin(),
                 [line_count](const PersistedMergeConflictSpan& span, const MergeTrackedConflict& rebuilt) {
                   return span.hunk_index == rebuilt.hunk_index && span.start_line <= span.end_line &&
                          span.end_line <= line_count;
                 });
  if (spans_fit) {
    for (std::size_t i = 0; i < spans.size(); ++i) {
      MergeTrackedConflict& conflict = merge.conflicts[i];
      conflict.start_line = spans[i].start_line;
      conflict.end_line = spans[i].end_line;
      conflict.last_choice = compare::ParseMergeChoice(spans[i].last_choice);
      conflict.valid = spans[i].valid;
      conflict.resolved = spans[i].resolved;
    }
  } else if (operations_.merge_conflicts_for_result) {
    merge.conflicts = operations_.merge_conflicts_for_result(merge.model, merge.result_viewport.lines().Snapshot());
  }
  merge.visual_conflicts_valid = false;
  ++merge.model_revision;
  merge.max_visual_columns = std::max(merge.max_visual_columns, merge.result_viewport.max_visual_columns());
}

std::optional<TabEntry> PersistenceCoordinator::RestoreMergeTab(
    const PersistedEditorTabState& persisted_tab, const std::filesystem::path& root) {
  const std::filesystem::path merge_base = ResolveSessionPath(root, persisted_tab.merge_base_path);
  const std::filesystem::path merge_incoming =
      ResolveSessionPath(root, persisted_tab.merge_incoming_path);
  const std::filesystem::path merge_current =
      ResolveSessionPath(root, persisted_tab.merge_current_path);
  const std::filesystem::path merge_output =
      ResolveSessionPath(root, persisted_tab.merge_output_path);
  if (merge_base.empty() || merge_incoming.empty() || merge_current.empty() ||
      merge_output.empty()) {
    return std::nullopt;
  }

  auto merge_tab =
      operations_.build_merge_tab_entry(merge_base, merge_incoming, merge_current, merge_output);
  if (!merge_tab.has_value() || !merge_tab->merge.has_value()) {
    return std::nullopt;
  }

  auto& merge_state = merge_tab->merge.value();
  for (std::size_t i = 0;
       i < merge_state.model.hunks.size() && i < persisted_tab.merge_hunk_choices.size(); ++i) {
    if (!persisted_tab.merge_hunk_choices[i].empty()) {
      merge_state.model.hunks[i].choice = compare::ParseMergeChoice(persisted_tab.merge_hunk_choices[i]);
    }
  }
  merge_state.left_divider_fraction = persisted_tab.merge_left_divider_fraction;
  merge_state.right_divider_fraction = persisted_tab.merge_right_divider_fraction;
  operations_.refresh_merge_tab_derived_state(merge_state);
  if (persisted_tab.dirty_snapshot) {
    RestoreTypedMergeResult(persisted_tab, merge_output, merge_state);
  }
  merge_state.selected_hunk =
      merge_state.conflicts.empty()
          ? 0
          : std::min(persisted_tab.merge_selected_hunk, merge_state.conflicts.size() - 1);
  merge_state.scroll_row = ScrollRowFromSession(persisted_tab.merge_scroll_row);
  merge_state.horizontal_scroll = persisted_tab.merge_horizontal_scroll;
  merge_state.result_viewport.SetScrollLine(
      static_cast<std::size_t>(std::max(0, merge_state.scroll_row)));
  merge_state.result_viewport.SetHorizontalScroll(merge_state.horizontal_scroll);
  merge_state.scroll_row = static_cast<int>(merge_state.result_viewport.scroll_line());
  return merge_tab;
}

bool PersistenceCoordinator::RestoreSessionOfNoProject(StoredSession restore) {
  if (!CurrentProjectState().root.empty() || !RestoreSessionState(restore)) {
    return false;
  }
  operations_.apply_editor_preferences_to_all_tabs();
  operations_.activate_current_tab_after_state_load();
  return true;
}

bool PersistenceCoordinator::RestoreSessionState(StoredSession restore) {
  util::StartupTrace::Scope trace_scope("WorkspaceShell::RestoreSessionState");
  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::RestoreSessionState");
  const std::filesystem::path session_path = SessionStatePath();
  if (session_path.empty() || operations_.persistence_service == nullptr) {
    return false;
  }

  PersistedProjectSessionState persisted_session;
  persisted_session.sidebar_visible = CurrentProjectState().sidebar.visible;
  persisted_session.sidebar_width = CurrentProjectState().sidebar.width;
  persisted_session.bottom_panel_height = CurrentProjectState().panel.height;
  persisted_session.outgoing_base_choice = CurrentProjectState().sidebar.git.outgoing_base_choice;
  persisted_session.focused_group_index = CurrentProjectState().focused_group_index;
  persisted_session.right_pane_visible = CurrentProjectState().debug_pane.visible;
  persisted_session.right_pane_width = CurrentProjectState().debug_pane.width;
  persisted_session.right_pane_mode =
      static_cast<std::uint8_t>(CurrentProjectState().debug_pane.mode);
  persisted_session.right_pane_collapsed_sections =
      DebugPaneCollapsedSectionBits(CurrentProjectState().debug_pane);
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::RestoreSessionState::ParseSessionFile");
    if (!operations_.persistence_service->LoadProjectSession(session_path, &persisted_session)) {
      RestoreDebugState();
      return false;
    }
  }
  if (restore == StoredSession::WhenItHoldsUnsavedWork && !HoldsUnsavedWork(persisted_session)) {
    return false;
  }

  auto& state = CurrentProjectState();
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::RestoreSessionState::ResetState");
    state.editor_groups.clear();
    state.editor_groups.emplace_back();
    state.focused_group_index = 0;
    state.editor_split.Reset();
    state.overlay.visible = false;
    state.overlay.workflow.compare_picker.matches.clear();
    state.overlay.workflow.compare_picker.items.clear();
    state.overlay.workflow.compare_picker.selected_index = 0;
  }

  RestoreDebugState();

  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::RestoreSessionState::RebuildTabs");
    RestoreEditorGroups(persisted_session);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::RestoreSessionState::RestoreLayoutState");
    RestoreSessionLayout(persisted_session);
  }
  {
    util::PerformanceTrace::Scope scope("WorkspaceShell::RestoreSessionState::FinalizeState");
    for (EditorGroup& group : state.editor_groups) {
      if (group.open_tabs.empty()) {
        group.welcome_surface.viewport.SetPlaceholderText(
            "microide\n\n"
            "Project loaded.\n"
            "Use the sidebar to open files.\n");
      }
    }
    state.surface.focus = FocusTarget::Editor;
  }
  return true;
}

editor::TextViewport PersistenceCoordinator::RestoreDirtyView(
    const PersistedEditorTabState& persisted_tab, const std::filesystem::path& view_path,
    RestoredDirtyViews& dirty_views) {
  const std::string view_key =
      !view_path.empty()                    ? view_path.generic_string()
      : persisted_tab.untitled_number != 0 ? "untitled:" + std::to_string(persisted_tab.untitled_number)
                                           : std::string{};
  if (const auto shared = dirty_views.find(view_key);
      !view_key.empty() && shared != dirty_views.end()) {
    return shared->second;
  }
  editor::TextViewport restored_view;
  restored_view.LoadLines(persisted_tab.buffer.ToLines(), view_path, persisted_tab.line_ending);
  restored_view.SetUtf8Bom(persisted_tab.utf8_bom);
  if (persisted_tab.disk_baseline.has_value() && !view_path.empty()) {
    restored_view.RebindToPath(view_path, RestoredDiskBaseline(*persisted_tab.disk_baseline, view_path));
  }
  operations_.apply_editor_preferences(restored_view);
  operations_.apply_detected_indent_on_open(restored_view);
  if (!view_key.empty()) {
    dirty_views.emplace(view_key, restored_view);
  }
  return restored_view;
}

namespace {

void DropUnrestorableReadingViews(std::vector<EditorGroup>& groups) {
  std::set<std::filesystem::path> kept;
  for (EditorGroup& group : groups) {
    for (std::size_t t = group.open_tabs.size(); t-- > 0;) {
      const TabEntry& tab = group.open_tabs[t];
      if (tab.kind != TabEntry::Kind::MarkdownView) {
        continue;
      }
      if (HasMarkdownSourceTab(groups, tab.path) && kept.insert(tab.path).second) {
        continue;
      }
      group.open_tabs.erase(group.open_tabs.begin() + static_cast<std::ptrdiff_t>(t));
      if (group.active_tab_index > t) {
        --group.active_tab_index;
      }
    }
    group.active_tab_index = group.open_tabs.empty() ? 0 : std::min(group.active_tab_index, group.open_tabs.size() - 1);
  }
}

void CloseGroupsRestoredEmpty(ProjectWorkspaceState& state) {
  for (std::size_t g = state.editor_groups.size(); g-- > 0 && state.editor_groups.size() > 1;) {
    if (!state.editor_groups[g].open_tabs.empty()) {
      continue;
    }
    state.editor_groups.erase(state.editor_groups.begin() + static_cast<std::ptrdiff_t>(g));
    state.editor_split.RemoveLeaf(g);
    if (state.focused_group_index > g) {
      --state.focused_group_index;
    }
  }
  state.focused_group_index = std::min(state.focused_group_index, state.editor_groups.size() - 1);
}

}

namespace {

bool HoldsOtherUnsavedText(const PersistedProjectSessionState& session, const PersistedEditorTabState& tab) {
  return tab.dirty_snapshot && !tab.path.empty() &&
         std::ranges::any_of(session.groups, [&tab](const PersistedEditorGroupState& group) {
           return std::ranges::any_of(group.tabs, [&tab](const PersistedEditorTabState& other) {
             return &other != &tab && other.dirty_snapshot && other.path == tab.path;
           });
         });
}

}

std::optional<TabEntry> PersistenceCoordinator::RebuildTab(
    const PersistedEditorTabState& persisted_tab, bool should_eager_hydrate, bool file_has_other_unsaved_text,
    RestoredDirtyViews& dirty_views) {
  ProjectWorkspaceState& state = CurrentProjectState();
  const std::filesystem::path view_path = ResolveSessionPath(state.root, persisted_tab.path);
  if (persisted_tab.kind == "compare") {
    if (!persisted_tab.dirty_snapshot || view_path.empty()) {
      return RestoreCompareTab(persisted_tab, state.root, nullptr);
    }
    const editor::TextViewport unsaved = RestoreDirtyView(persisted_tab, view_path, dirty_views);
    if (std::optional<TabEntry> compare_tab = RestoreCompareTab(persisted_tab, state.root, &unsaved);
        compare_tab.has_value()) {
      return compare_tab;
    }
  } else if (persisted_tab.kind == "merge") {
    if (std::optional<TabEntry> merge_tab = RestoreMergeTab(persisted_tab, state.root);
        merge_tab.has_value() || !persisted_tab.dirty_snapshot) {
      return merge_tab;
    }
    if (file_has_other_unsaved_text) {
      PersistedEditorTabState unnamed = persisted_tab;
      unnamed.kind = "editor";
      unnamed.path.clear();
      return RebuildTab(unnamed, should_eager_hydrate, false, dirty_views);
    }
  } else if (persisted_tab.kind == TabKindName(TabEntry::Kind::Settings)) {
    return MakeToolTab(TabEntry::Kind::Settings);
  } else if (persisted_tab.kind == TabKindName(TabEntry::Kind::Shortcuts)) {
    return MakeToolTab(TabEntry::Kind::Shortcuts);
  } else if (persisted_tab.kind == kPersistedReadingViewKind) {
    if (view_path.empty()) {
      return std::nullopt;
    }
    return MakeMarkdownViewTab(view_path.lexically_normal());
  }

  TabEntry::EditorTabState editor_state;
  editor_state.restore = ReadViewState(persisted_tab, view_path);

  if (persisted_tab.dirty_snapshot) {
    editor::TextViewport restored_view = RestoreDirtyView(persisted_tab, view_path, dirty_views);
    editor_state.restore.ApplyViewStateTo(restored_view);
    editor_state.viewport = std::move(restored_view);
    editor_state.content = EditorTabState::Content::Ready;
  } else if (std::error_code exists_ec;
             !view_path.empty() && std::filesystem::exists(view_path, exists_ec) &&
             !exists_ec) {
    editor_state.content = EditorTabState::Content::Deferred;
  } else {
    return std::nullopt;
  }

  const std::filesystem::path tab_path = operations_.editor_view_path(editor_state);

  const std::uint32_t untitled_number = tab_path.empty() ? persisted_tab.untitled_number : 0;
  TabEntry restored_tab{
      .kind = TabEntry::Kind::Editor,
      .path = tab_path,
      .title = TabTitleForPath(tab_path, untitled_number),
      .editor_state = std::nullopt,
      .deferred_handle = std::nullopt,
      .compare = std::nullopt,
      .merge = std::nullopt,
  };
  restored_tab.untitled_number = untitled_number;
  if (should_eager_hydrate) {
    restored_tab.editor_state = std::move(editor_state);
  } else {
    restored_tab.deferred_handle = std::move(editor_state.restore);
    restored_tab.deferred_handle->path = tab_path;
    if (!editor_state.content_pending()) {
      restored_tab.deferred_handle->selection = editor_state.viewport.selection_range();
    }
  }
  return restored_tab;
}

void PersistenceCoordinator::RestoreEditorGroups(
    const PersistedProjectSessionState& persisted_session) {
  ProjectWorkspaceState& state = CurrentProjectState();
  RestoredDirtyViews dirty_views;
  state.editor_groups.clear();
  bool settings_restored = false;
  bool shortcuts_restored = false;
  for (const PersistedEditorGroupState& persisted_group : persisted_session.groups) {
    if (state.editor_groups.size() >= kMaxEditorGroups) {
      break;
    }
    EditorGroup group;
    std::size_t restored_active = 0;
    for (std::size_t i = 0; i < persisted_group.tabs.size(); ++i) {
      const PersistedEditorTabState& persisted_tab = persisted_group.tabs[i];
      const bool is_active = i == persisted_group.active_tab_index;
      if (group.open_tabs.size() >= kMaxOpenTabsPerGroup && !is_active && !persisted_tab.dirty_snapshot) {
        continue;
      }
      const bool should_eager_hydrate = is_active || persisted_tab.dirty_snapshot;
      std::optional<TabEntry> tab = RebuildTab(
          persisted_tab, should_eager_hydrate, HoldsOtherUnsavedText(persisted_session, persisted_tab), dirty_views);
      if (!tab.has_value() || (tab->kind == TabEntry::Kind::Settings && std::exchange(settings_restored, true)) ||
          (tab->kind == TabEntry::Kind::Shortcuts && std::exchange(shortcuts_restored, true))) {
        continue;
      }
      if (is_active) {
        restored_active = group.open_tabs.size();
      }
      group.open_tabs.push_back(std::move(*tab));
    }
    if (!group.open_tabs.empty()) {
      group.active_tab_index = std::min(restored_active, group.open_tabs.size() - 1);
    }
    state.editor_groups.push_back(std::move(group));
  }
  if (state.editor_groups.empty()) {
    state.editor_groups.emplace_back();
  }
  DropUnrestorableReadingViews(state.editor_groups);
  NumberUntitledTabs(state.editor_groups);
  RejoinRestoredCompareSides(state.editor_groups);
  if (!state.editor_split.Load(persisted_session.split_tree) ||
      state.editor_split.leaf_count() != state.editor_groups.size()) {
    state.editor_split.ResetToEvenSplit(state.editor_groups.size(),
                                        EditorSplitOrientation::Vertical);
  }
  state.focused_group_index =
      std::min(persisted_session.focused_group_index, state.editor_groups.size() - 1);
  CloseGroupsRestoredEmpty(state);
}

void PersistenceCoordinator::RestoreSessionLayout(
    PersistedProjectSessionState& persisted_session) {
  ProjectWorkspaceState& state = CurrentProjectState();
  const auto sanitize_pixels = [](float value, float fallback) {
    if (!std::isfinite(value) || value < 0.0f) {
      return fallback;
    }
    return std::min(value, 100000.0f);
  };
  state.sidebar.visible = persisted_session.sidebar_visible;
  state.sidebar.width = sanitize_pixels(persisted_session.sidebar_width, kWorkspaceDefaultSidebarWidth);
  state.panel.height = sanitize_pixels(persisted_session.bottom_panel_height, kWorkspaceDefaultBottomPanelHeight);
  state.sidebar.git.outgoing_base_choice = persisted_session.outgoing_base_choice;
  state.debug_pane.width = sanitize_pixels(persisted_session.right_pane_width, 0.0f);
  state.debug_pane.mode = persisted_session.right_pane_mode <=
                                  static_cast<std::uint8_t>(DebugPaneMode::Breakpoints)
                              ? static_cast<DebugPaneMode>(persisted_session.right_pane_mode)
                              : DebugPaneMode::CallStack;
  if (persisted_session.right_pane_collapsed_sections.has_value()) {
    SetDebugPaneCollapsedSectionBits(state.debug_pane, *persisted_session.right_pane_collapsed_sections);
  }
  state.sidebar.notes.expanded = std::set<std::string, std::less<>>(persisted_session.notes_expanded_folders.begin(),
                                                                   persisted_session.notes_expanded_folders.end());
  state.debug_pane.mode = DebugPaneFocusableSection(state.debug_pane, state.debug_pane.mode);
  const bool debugger_enabled =
      operations_.debugger_enabled && operations_.debugger_enabled();
  state.debug_pane.visible = persisted_session.right_pane_visible && debugger_enabled;

  state.directory_tree.RestoreExpansionState(persisted_session.expanded_tree_paths,
                                             persisted_session.collapsed_tree_paths);
  if (!persisted_session.selected_tree_path.empty() && !state.root.empty()) {
    state.directory_tree.SelectPath(
        state.root / std::filesystem::path(persisted_session.selected_tree_path));
  }
  state.sidebar.scroll_row = std::max(0, persisted_session.sidebar_scroll_row);
  state.sidebar.dock_expanded = persisted_session.dock_expanded;
  state.sidebar.dock_share = std::isfinite(persisted_session.dock_share)
                                 ? std::clamp(persisted_session.dock_share, 0.0f, 1.0f)
                                 : kSidebarDockDefaultShare;
  if (!persisted_session.sidebar_view_id.empty()) {
    state.sidebar.view_id = IsRetiredSidebarViewId(persisted_session.sidebar_view_id)
                                ? std::string(kDefaultSidebarViewId)
                                : persisted_session.sidebar_view_id;
  }
  state.panel.maximized = persisted_session.panel_maximized;
  state.terminal_layout_to_revive = std::move(persisted_session.terminal_layout);
  state.recently_closed_editors.clear();
  for (const PersistedEditorTabState& closed : persisted_session.closed_editors) {
    if (!closed.path.is_absolute() ||
        state.recently_closed_editors.size() >= ProjectWorkspaceState::kMaxRecentlyClosedEditors) {
      continue;
    }
    state.recently_closed_editors.push_back(ReadViewState(closed, closed.path.lexically_normal()));
  }
}

}
