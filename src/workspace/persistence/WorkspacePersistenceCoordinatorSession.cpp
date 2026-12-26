#include "compare/CompareReviewTypes.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/git/CompareTabReview.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

#include "util/PathMatch.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/git/MergeResultValidation.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/state/ToolTab.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

namespace {

std::size_t& MaxDirtySnapshotBytesStorage() {
  static std::size_t bytes = 64u * 1024 * 1024;
  return bytes;
}

std::size_t MaxDirtySnapshotBytes() { return MaxDirtySnapshotBytesStorage(); }

bool FitsDirtySnapshotBudget(const editor::TextViewport& view) {
  constexpr std::size_t kMaxPersistedBufferLines = 4'000'000;
  const std::size_t max_buffer_bytes = MaxDirtySnapshotBytes();
  const editor::LineSpan span = view.lines();
  if (span.size() > kMaxPersistedBufferLines) {
    return false;
  }
  std::size_t total_bytes = 0;
  for (std::size_t i = 0; i < span.size(); ++i) {
    total_bytes += span[i].size() + 1;
    if (total_bytes > max_buffer_bytes) {
      return false;
    }
  }
  return true;
}

void StageDirtyBuffer(const editor::TextViewport& view, const std::filesystem::path& normalized_path,
                      PersistedEditorTabState& out) {
  out.dirty_snapshot = true;
  out.line_ending = view.line_ending();
  out.utf8_bom = view.has_utf8_bom();
  out.buffer = view.lines().SnapshotDocument();
  view.TraceBufferIo("session-stage");
  if (!normalized_path.empty()) {
    const util::FileSignature& seen = view.disk_signature();
    out.disk_baseline = PersistedEditorTabState::DiskBaseline{
        .exists = seen.exists, .mtime_ticks = seen.mtime_ticks, .size = static_cast<std::uint64_t>(seen.size)};
    if (seen.exists && seen.has_content_hash) {
      out.disk_baseline->content_hash = static_cast<std::uint64_t>(seen.content_hash);
      out.disk_baseline->hash_probe = util::QuickContentHashProbe();
    }
  }
}

std::optional<PersistedEditorTabState::DiskBaseline> MergeResultDiskBaseline(const MergeTabState& merge) {
  const util::FileSignature& seen = merge.result_viewport.disk_signature();
  if (!seen.exists && MergeResultChangedOnDisk(merge)) {
    return PersistedEditorTabState::DiskBaseline{
        .exists = true, .mtime_ticks = 0, .size = static_cast<std::uint64_t>(-1)};
  }
  const util::FileSignature signature = seen.exists ? seen : util::StatFileSignature(merge.output_path);
  PersistedEditorTabState::DiskBaseline baseline{.exists = signature.exists,
                                                 .mtime_ticks = signature.mtime_ticks,
                                                 .size = static_cast<std::uint64_t>(signature.size)};
  if (signature.exists && signature.has_content_hash) {
    baseline.content_hash = static_cast<std::uint64_t>(signature.content_hash);
    baseline.hash_probe = util::QuickContentHashProbe();
  }
  return baseline;
}

void StageTypedMergeResult(const MergeTabState& merge, PersistedEditorTabState& out) {
  const editor::TextViewport& result = merge.result_viewport;
  if (!result.dirty() || merge.output_path.empty()) {
    return;
  }
  if (!FitsDirtySnapshotBudget(result)) {
    result.TraceBufferIo("session-stage-skipped-over-budget");
    return;
  }
  out.path = merge.output_path.lexically_normal();
  StageDirtyBuffer(result, out.path, out);
  out.disk_baseline = MergeResultDiskBaseline(merge);
  out.merge_conflict_spans.reserve(merge.conflicts.size());
  for (const MergeTrackedConflict& conflict : merge.conflicts) {
    out.merge_conflict_spans.push_back(PersistedMergeConflictSpan{
        .hunk_index = conflict.hunk_index,
        .start_line = conflict.start_line,
        .end_line = conflict.end_line,
        .last_choice = compare::MergeChoiceLabel(conflict.last_choice),
        .valid = conflict.valid,
        .resolved = conflict.resolved,
    });
  }
}

void WriteViewState(const DeferredTabHandle& view, PersistedEditorTabState& out) {
  out.cursor_line = view.cursor_line;
  out.cursor_column = view.cursor_column;
  out.scroll_line = view.scroll_line;
  out.horizontal_scroll = view.horizontal_scroll;
  out.collapsed_fold_openers = view.collapsed_fold_openers;
}

}

void PersistenceCoordinator::SetMaxDirtySnapshotBytesForTesting(std::size_t bytes) {
  MaxDirtySnapshotBytesStorage() = bytes == 0 ? 64u * 1024 * 1024 : bytes;
}

namespace {

PersistedProjectSessionState SessionLayoutOf(const ProjectWorkspaceState& state) {
  PersistedProjectSessionState persisted_session;
  persisted_session.sidebar_visible = state.sidebar.visible;
  persisted_session.sidebar_width = state.sidebar.width;
  persisted_session.bottom_panel_height = state.panel.height;
  persisted_session.outgoing_base_choice = state.sidebar.git.outgoing_base_choice;
  persisted_session.focused_group_index = state.focused_group_index;
  persisted_session.split_tree = state.editor_split.Flatten();
  persisted_session.right_pane_visible = state.debug_pane.visible;
  persisted_session.right_pane_width = state.debug_pane.width;
  persisted_session.right_pane_mode = static_cast<std::uint8_t>(state.debug_pane.mode);
  persisted_session.right_pane_collapsed_sections = DebugPaneCollapsedSectionBits(state.debug_pane);
  persisted_session.notes_expanded_folders.assign(state.sidebar.notes.expanded.begin(), state.sidebar.notes.expanded.end());

  persisted_session.expanded_tree_paths = state.directory_tree.ExpandedRelativePaths();
  persisted_session.collapsed_tree_paths = state.directory_tree.ManuallyCollapsedRelativePaths();
  if (const auto selected = state.directory_tree.SelectedPath();
      selected.has_value() && !state.root.empty()) {
    const auto relative = selected->lexically_relative(state.root);
    if (!relative.empty() && relative != std::filesystem::path(".") &&
        !(relative.begin() != relative.end() &&
          *relative.begin() == std::filesystem::path(".."))) {
      persisted_session.selected_tree_path = relative.generic_string();
    }
  }
  persisted_session.sidebar_scroll_row = state.sidebar.scroll_row;
  persisted_session.sidebar_view_id = state.sidebar.view_id;
  persisted_session.dock_expanded = state.sidebar.dock_expanded;
  persisted_session.dock_share = state.sidebar.dock_share;
  persisted_session.panel_maximized = state.panel.maximized;
  return persisted_session;
}

}

namespace {

bool RestoresThroughTheSharedDirtyView(const PersistedEditorTabState& tab) {
  return tab.dirty_snapshot && (tab.kind == "editor" || tab.kind == "compare") &&
         (!tab.path.empty() || tab.untitled_number != 0);
}

void StoreEachUnsavedBufferOnce(PersistedProjectSessionState& session) {
  std::vector<const PersistedEditorTabState*> holders;
  for (PersistedEditorGroupState& group : session.groups) {
    for (PersistedEditorTabState& tab : group.tabs) {
      if (!RestoresThroughTheSharedDirtyView(tab)) {
        continue;
      }
      const bool held = std::ranges::any_of(holders, [&tab](const PersistedEditorTabState* holder) {
        return holder->path == tab.path && holder->untitled_number == tab.untitled_number;
      });
      if (held) {
        tab.buffer = {};
      } else {
        holders.push_back(&tab);
      }
    }
  }
}

struct UnkeptText {
  const editor::TextViewport* view = nullptr;
  const MergeTabState* merge = nullptr;
};

std::vector<UnkeptText> UnsavedDiffSidesOf(const ProjectWorkspaceState& state) {
  std::vector<UnkeptText> sides;
  for (const EditorGroup& group : state.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      const bool unkept_merge = tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() && !tab.merge->persistable &&
                                !tab.merge->output_path.empty();
      if (tab.kind != TabEntry::Kind::Compare && !unkept_merge) {
        continue;
      }
      const editor::TextViewport* side = unkept_merge ? &tab.merge->result_viewport : UnsavedCompareSide(tab);
      if (side != nullptr && side->dirty() && !side->path().empty() && FitsDirtySnapshotBudget(*side)) {
        sides.push_back(UnkeptText{.view = side, .merge = unkept_merge ? &*tab.merge : nullptr});
      }
    }
  }
  return sides;
}

}

void PersistenceCoordinator::SaveSessionState() {
  operations_.sync_active_editor_tab();

  auto& state = CurrentProjectState();
  const std::filesystem::path session_path = SessionStatePath();
  if (session_path.empty() || state.stored_records_unread) {
    return;
  }
  if (operations_.persistence_service->KeepsUnreadRecord(session_path)) {
    SaveDebugState();
    return;
  }

  PersistedProjectSessionState persisted_session = SessionLayoutOf(state);
  if (operations_.capture_terminal_layout) {
    persisted_session.terminal_layout = operations_.capture_terminal_layout();
  }

  const std::vector<UnkeptText> unsaved_diff_sides = UnsavedDiffSidesOf(state);
  const auto stage_unkept = [](const UnkeptText& text, const std::filesystem::path& path,
                               PersistedEditorTabState& record) {
    StageDirtyBuffer(*text.view, path, record);
    if (text.merge != nullptr) {
      record.disk_baseline = MergeResultDiskBaseline(*text.merge);
    }
  };
  const auto editor_tab_is_on = [&state](const std::filesystem::path& path) {
    for (const EditorGroup& group : state.editor_groups) {
      for (const TabEntry& tab : group.open_tabs) {
        if (tab.kind == TabEntry::Kind::Editor && util::SameAsNormalizedPath(tab.path, path)) {
          return true;
        }
      }
    }
    return false;
  };
  const auto file_buffer_is_unsaved = [&state](const std::filesystem::path& path) {
    for (const EditorGroup& group : state.editor_groups) {
      for (const TabEntry& tab : group.open_tabs) {
        const editor::TextViewport* buffer = tab.kind == TabEntry::Kind::Merge ? nullptr : LoadedBufferViewOf(tab);
        if (buffer != nullptr && buffer->dirty() && util::SameAsNormalizedPath(buffer->path(), path)) {
          return true;
        }
      }
    }
    return false;
  };
  const auto result_takes_the_files_path = [&unsaved_diff_sides, &file_buffer_is_unsaved](
                                               const UnkeptText& result, const std::filesystem::path& path) {
    if (file_buffer_is_unsaved(path)) {
      return false;
    }
    const auto first = std::ranges::find_if(unsaved_diff_sides, [&path](const UnkeptText& text) {
      return text.merge != nullptr && util::SameAsNormalizedPath(text.view->path(), path);
    });
    return first != unsaved_diff_sides.end() && first->view->SharesDocumentWith(*result.view);
  };
  std::vector<const editor::TextViewport*> stood_in;

  for (auto& group : state.editor_groups) {
    PersistedEditorGroupState persisted_group;
    for (std::size_t tab_index = 0; tab_index < group.open_tabs.size(); ++tab_index) {
      auto& tab = group.open_tabs[tab_index];
      std::optional<PersistedEditorTabState> persisted_tab;
      if (tab.kind == TabEntry::Kind::Compare || tab.kind == TabEntry::Kind::Merge) {
        persisted_tab =
            tab.kind == TabEntry::Kind::Compare ? BuildPersistedCompareTabState(tab) : BuildPersistedMergeTabState(tab);
        const editor::TextViewport* side =
            persisted_tab.has_value()                ? nullptr
            : tab.kind == TabEntry::Kind::Compare    ? UnsavedCompareSide(tab)
            : tab.merge.has_value()                  ? &tab.merge->result_viewport
                                                     : nullptr;
        const auto unkept = std::find_if(unsaved_diff_sides.begin(), unsaved_diff_sides.end(),
                                         [side](const UnkeptText& text) { return text.view == side; });
        if (side != nullptr && unkept != unsaved_diff_sides.end() &&
            std::none_of(stood_in.begin(), stood_in.end(),
                         [side](const editor::TextViewport* other) { return other->SharesDocumentWith(*side); })) {
          const std::filesystem::path path = side->path().lexically_normal();
          if (unkept->merge != nullptr && !result_takes_the_files_path(*unkept, path)) {
            persisted_tab.emplace();
            persisted_tab->kind = "editor";
            StageDirtyBuffer(*side, {}, *persisted_tab);
            stood_in.push_back(side);
          } else if (!editor_tab_is_on(path)) {
            persisted_tab.emplace();
            persisted_tab->kind = "editor";
            persisted_tab->path = path;
            stage_unkept(*unkept, path, *persisted_tab);
            stood_in.push_back(side);
          }
        }
      } else if (tab.kind == TabEntry::Kind::MarkdownView) {
        persisted_tab.emplace();
        persisted_tab->kind = kPersistedReadingViewKind;
        persisted_tab->path = tab.path.lexically_normal();
      } else if (IsToolTab(tab.kind)) {
        persisted_tab.emplace();
        persisted_tab->kind = TabKindName(tab.kind);
      } else {
        persisted_tab = BuildPersistedEditorTabState(tab_index, tab);
        if (persisted_tab.has_value() && !persisted_tab->dirty_snapshot && !persisted_tab->path.empty()) {
          const UnkeptText* staged = nullptr;
          for (const UnkeptText& text : unsaved_diff_sides) {
            if (util::SameAsNormalizedPath(text.view->path(), persisted_tab->path) &&
                (staged == nullptr || (staged->merge != nullptr && text.merge == nullptr))) {
              staged = &text;
            }
          }
          if (staged != nullptr &&
              (staged->merge == nullptr || result_takes_the_files_path(*staged, persisted_tab->path))) {
            stage_unkept(*staged, persisted_tab->path, *persisted_tab);
          }
        }
      }
      if (!persisted_tab.has_value()) {
        continue;
      }
      if (tab_index == group.active_tab_index) {
        persisted_group.active_tab_index = persisted_group.tabs.size();
      }
      persisted_group.tabs.push_back(std::move(*persisted_tab));
    }
    persisted_session.groups.push_back(std::move(persisted_group));
  }
  if (persisted_session.focused_group_index >= persisted_session.groups.size()) {
    persisted_session.focused_group_index =
        persisted_session.groups.empty() ? 0 : persisted_session.groups.size() - 1;
  }
  for (const DeferredTabHandle& closed : state.recently_closed_editors) {
    PersistedEditorTabState persisted_closed;
    persisted_closed.path = closed.path;
    WriteViewState(closed, persisted_closed);
    persisted_session.closed_editors.push_back(std::move(persisted_closed));
  }

  StoreEachUnsavedBufferOnce(persisted_session);
  util::InvokeIfSet(operations_.session_saved, persisted_session);
  operations_.persistence_service->SaveProjectSession(session_path, std::move(persisted_session));
  state.host_terminals_unrecorded = false;
  SaveDebugState();
}

bool PersistenceCoordinator::SessionKeepsUnsavedText(const ProjectWorkspaceState& state) const {
  const std::filesystem::path session_path =
      state.root.empty() ? SessionOfNoProjectPath() : ProjectStateDirectory(state.root) / "session";
  if (session_path.empty() || state.stored_records_unread ||
      operations_.persistence_service->KeepsUnreadRecord(session_path) ||
      operations_.persistence_service->WriteFailing(session_path)) {
    return false;
  }
  return std::ranges::all_of(state.editor_groups, [](const EditorGroup& group) {
    return std::ranges::all_of(group.open_tabs, [](const TabEntry& tab) {
      const editor::TextViewport* view = TabCountsAsUnsaved(tab) ? SavedViewOf(tab) : nullptr;
      return view == nullptr || FitsDirtySnapshotBudget(*view);
    });
  });
}

bool PersistenceCoordinator::SaveUnsavedTextNow() {
  SaveSessionState();
  operations_.persistence_service->FlushPendingWrites();
  return SessionKeepsUnsavedText(CurrentProjectState());
}

bool PersistenceCoordinator::SaveTerminalLayout(const std::filesystem::path& root,
                                                TerminalLayoutRecord layout) {
  if (operations_.persistence_service == nullptr || root.empty()) {
    return false;
  }
  const std::filesystem::path session_path = ProjectStateDirectory(root) / "session";
  PersistedProjectSessionState persisted_session;
  if (operations_.persistence_service->KeepsUnreadRecord(session_path) ||
      !operations_.persistence_service->LoadProjectSession(session_path, &persisted_session)) {
    return false;
  }
  persisted_session.terminal_layout = std::move(layout);
  return operations_.persistence_service->SaveProjectSession(session_path, std::move(persisted_session));
}

std::optional<PersistedEditorTabState>
PersistenceCoordinator::BuildPersistedCompareTabState(
    const TabEntry& tab) const {
  if (tab.kind != TabEntry::Kind::Compare || !tab.compare.has_value() ||
      !tab.compare->persistable) {
    return std::nullopt;
  }

  PersistedEditorTabState persisted_tab;
  persisted_tab.kind = "compare";
  persisted_tab.compare_path = tab.compare->path.lexically_normal();
  persisted_tab.compare_left_path = tab.compare->left_path.lexically_normal();
  persisted_tab.compare_right_path = tab.compare->right_path.lexically_normal();
  persisted_tab.compare_commit_hash = tab.compare->commit_hash;
  persisted_tab.compare_commit_short_hash = tab.compare->left_label;
  persisted_tab.compare_right_ref = tab.compare->right_ref;
  persisted_tab.compare_right_label = tab.compare->right_label;
  persisted_tab.compare_selected_row = tab.compare->selected_row;
  persisted_tab.compare_scroll_row = static_cast<std::size_t>(std::max(0, tab.compare->scroll_row));
  persisted_tab.compare_horizontal_scroll = tab.compare->horizontal_scroll;
  persisted_tab.compare_divider_fraction = tab.compare->divider_fraction;
  persisted_tab.compare_review_mode = compare::CompareReviewModeLabel(tab.compare->review_mode);
  persisted_tab.compare_staging_view =
      compare::WorkingTreeStagingViewLabel(tab.compare->staging_view);
  persisted_tab.compare_review_kind = std::string(compare::ReviewKindLabel(tab.compare->review_kind));
  if (const editor::TextViewport* right = UnsavedCompareSide(tab); right != nullptr && !right->path().empty()) {
    if (FitsDirtySnapshotBudget(*right)) {
      persisted_tab.path = right->path().lexically_normal();
      StageDirtyBuffer(*right, persisted_tab.path, persisted_tab);
    } else {
      right->TraceBufferIo("session-stage-skipped-over-budget");
    }
  }
  return persisted_tab;
}

std::optional<PersistedEditorTabState>
PersistenceCoordinator::BuildPersistedMergeTabState(
    const TabEntry& tab) const {
  if (tab.kind != TabEntry::Kind::Merge || !tab.merge.has_value() ||
      !tab.merge->persistable) {
    return std::nullopt;
  }

  PersistedEditorTabState persisted_tab;
  persisted_tab.kind = "merge";
  persisted_tab.merge_base_path = tab.merge->base_path.lexically_normal();
  persisted_tab.merge_incoming_path = tab.merge->incoming_path.lexically_normal();
  persisted_tab.merge_current_path = tab.merge->current_path.lexically_normal();
  persisted_tab.merge_output_path = tab.merge->output_path.lexically_normal();
  persisted_tab.merge_selected_hunk = tab.merge->selected_hunk;
  persisted_tab.merge_scroll_row = static_cast<std::size_t>(std::max(0, tab.merge->scroll_row));
  persisted_tab.merge_horizontal_scroll = tab.merge->horizontal_scroll;
  persisted_tab.merge_left_divider_fraction = tab.merge->left_divider_fraction;
  persisted_tab.merge_right_divider_fraction = tab.merge->right_divider_fraction;
  constexpr std::size_t kMaxPersistedMergeHunkChoices = 200'000;
  const std::vector<compare::MergeHunk>& hunks = tab.merge->model.hunks;
  const std::size_t bounded =
      std::min<std::size_t>(hunks.size(), kMaxPersistedMergeHunkChoices);
  persisted_tab.merge_hunk_choices.reserve(bounded);
  for (std::size_t i = 0; i < bounded; ++i) {
    persisted_tab.merge_hunk_choices.emplace_back(compare::MergeChoiceLabel(hunks[i].choice));
  }
  StageTypedMergeResult(*tab.merge, persisted_tab);
  return persisted_tab;
}

std::optional<PersistedEditorTabState>
PersistenceCoordinator::BuildPersistedEditorTabState(std::size_t ,
                                                     TabEntry& tab) {
  if (tab.kind != TabEntry::Kind::Editor) {
    return std::nullopt;
  }

  if (!tab.editor_state.has_value()) {
    if (!tab.deferred_handle.has_value() || tab.deferred_handle->path.empty()) {
      return std::nullopt;
    }
    PersistedEditorTabState persisted_tab;
    persisted_tab.kind = "editor";
    persisted_tab.path = tab.deferred_handle->path.lexically_normal();
    WriteViewState(*tab.deferred_handle, persisted_tab);
    persisted_tab.dirty_snapshot = false;
    persisted_tab.line_ending = editor::TextViewport::LineEnding::LF;
    return persisted_tab;
  }

  auto& editor_state = tab.editor_state.value();
  const editor::TextViewport* persisted_viewport = &editor_state.viewport;
  const std::filesystem::path& source_path =
      editor_state.content_pending() ? editor_state.restore.path : persisted_viewport->path();
  const std::filesystem::path normalized_path =
      util::PathTextNeedsNormalizing(source_path.native()) ? source_path.lexically_normal()
                                                           : source_path;
  const bool dirty_snapshot = !editor_state.content_pending() && persisted_viewport->dirty();
  const bool persist_dirty = dirty_snapshot && FitsDirtySnapshotBudget(*persisted_viewport);
  if (normalized_path.empty() && !persist_dirty) {
    return std::nullopt;
  }
  PersistedEditorTabState persisted_tab;
  persisted_tab.kind = "editor";
  persisted_tab.path = normalized_path;
  if (const std::optional<DeferredTabHandle> view = EditorTabViewState(tab); view.has_value()) {
    WriteViewState(*view, persisted_tab);
  }
  persisted_tab.untitled_number = normalized_path.empty() ? tab.untitled_number : 0;
  persisted_tab.line_ending = persisted_viewport->line_ending();
  if (persist_dirty) {
    StageDirtyBuffer(*persisted_viewport, normalized_path, persisted_tab);
  } else if (dirty_snapshot) {
    persisted_viewport->TraceBufferIo("session-stage-skipped-over-budget");
  }
  return persisted_tab;
}

}
