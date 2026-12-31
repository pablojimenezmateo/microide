#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "compare/BranchReviewStateTypes.h"
#include "terminal/TerminalLinks.h"
#include "terminal/TerminalRowSpace.h"
#include "util/Fnv1a.h"
#include "platform/ProcessLauncher.h"
#include "project/GitCompareService.h"
#include "project/NotesLibrary.h"
#include "compare/CompareModel.h"
#include "compare/ComparePresentationModel.h"
#include "compare/CompareReviewTypes.h"
#include "compare/CompareSemanticMetadata.h"
#include "compare/MergeConflictKind.h"
#include "compare/MergeModel.h"
#include "editor/AsyncBufferWork.h"
#include "editor/FoldingModel.h"
#include "editor/RuntimeSyntaxRegistry.h"
#include "editor/SnippetEngine.h"
#include "editor/TextLayout.h"
#include "editor/BracketScanner.h"
#include "editor/TextViewport.h"
#include "terminal/TerminalSession.h"
#include "util/PathMatch.h"
#include "workspace/state/ReviewFileList.h"
#include "workspace/lsp/LspPositionEncoding.h"
#include "workspace/DiffWrapLayout.h"
#include "workspace/render/OverviewRuler.h"
#include "workspace/state/SurfaceTokenWindow.h"
#include "workspace/TerminalPaneLayout.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/WorkspaceTerminalSelection.h"
#include "terminal/TerminalSelection.h"

namespace microide::workspace {

enum class CompareHoverKind {
  CollapsedContextPreviousAction,
  CollapsedContextAllAction,
  CollapsedContextNextAction,
  HunkToggleReviewed,
  HunkComment,
  NoteEdit,
  NoteDelete,
};

struct CompareHoverState {
  CompareHoverKind kind = CompareHoverKind::CollapsedContextAllAction;
  std::size_t presentation_row = 0;
  std::size_t collapsed_run_start_model_row = 0;
  std::size_t collapsed_run_length = 0;
  int hunk = -1;
  bool operator==(const CompareHoverState&) const = default;
};

struct CompareReviewHeaderState {
  std::string kind_line;
  std::string summary_line;
};

struct CompareVisibleLayoutCacheKey {
  std::size_t model_row = 0;
  std::size_t horizontal_scroll = 0;
  std::size_t visible_columns = 0;
  std::size_t tab_size = 0;
  bool right_side = false;

  bool operator==(const CompareVisibleLayoutCacheKey&) const = default;
};

struct CompareVisibleLayoutCacheKeyHash {
  std::size_t operator()(const CompareVisibleLayoutCacheKey& key) const noexcept {
    std::size_t h = key.model_row;
    h ^= key.horizontal_scroll * 2654435761ULL + 0x9e3779b9ULL + (h << 6) + (h >> 2);
    h ^= key.visible_columns * 2654435761ULL + 0x9e3779b9ULL + (h << 6) + (h >> 2);
    h ^= key.tab_size * 2654435761ULL + 0x9e3779b9ULL + (h << 6) + (h >> 2);
    h ^= static_cast<std::size_t>(key.right_side) + 0x9e3779b9ULL + (h << 6) + (h >> 2);
    return h;
  }
};

struct CompareVisibleLayoutCache {
  static constexpr std::size_t kLimit = 512;
  static constexpr std::size_t kTableSize = 1024;

  std::uint64_t model_revision = 0;
  std::size_t live_count = 0;
  std::vector<editor::LayoutLine> layouts;
  std::vector<CompareVisibleLayoutCacheKey> keys;
  std::vector<std::uint32_t> table;
};

struct CompareTabLoadResult;

struct StartedSave {
  std::uint64_t content_revision = 0;
  editor::TextViewport::SaveTransforms transforms = editor::TextViewport::SaveTransforms::Apply;
  std::filesystem::path path;
  bool operator==(const StartedSave&) const = default;
};

enum class CompareEntryChange { First, Last };

struct CompareTabState {
  editor::AsyncBufferWork pending_format_save;
  std::optional<StartedSave> save_writing;
  std::filesystem::path path;
  std::filesystem::path left_path;
  std::filesystem::path right_path;
  std::string title;
  std::string commit_hash;
  std::string right_ref;
  std::string left_label;
  std::string right_label;
  compare::CompareTextBuffer left_content = compare::EmptyCompareText();
  compare::CompareReviewMode review_mode = compare::CompareReviewMode::WorkingTree;
  compare::ReviewKind review_kind = compare::ReviewKind::None;
  compare::WorkingTreeStagingView staging_view = compare::WorkingTreeStagingView::Combined;
  compare::BranchReviewTargetIdentity branch_target;
  compare::CompareSemanticFileMetadata semantic_file;
  compare::ComparePresentationModel presentation;
  CompareReviewHeaderState review_header;
  std::vector<compare::BranchReviewHunkMarker> review_hunk_markers;
  std::string review_file_note;
  bool review_file_note_sent = false;
  std::vector<compare::BranchReviewNote> review_detached_notes;
  std::vector<compare::BranchReviewLineNotePlacement> review_line_notes;
  std::size_t review_reviewed_hunk_count = 0;
  bool review_file_reviewed = false;
  std::size_t review_reviewed_file_count = 0;
  ReviewFileList review_markers_built_files;
  std::uint64_t review_notes_fingerprint = 0;
  compare::BranchReviewTargetIdentity review_markers_built_target;
  std::uint64_t review_markers_built_presentation_revision = 0;
  std::uint64_t review_markers_built_review_revision = 0;
  bool review_markers_valid = false;
  int review_hover_visible_row = -1;
  std::uint64_t presentation_revision = 0;
  compare::CompareBuildOptions build_options;
  bool show_whitespace = false;
  bool opened_from_commit_picker = false;
  ReviewFileList review_files;
  std::size_t review_file_index = 0;
  compare::CompareModel model;
  editor::TextViewport right_viewport;
  DiffWrapLayout wrap_layout;
  SurfaceTokenWindow left_token_window;
  SurfaceTokenWindow right_token_window;
  util::LargeVector<std::uint32_t> left_line_rows;
  util::LargeVector<std::uint32_t> right_line_rows;
  bool token_windows_stale = true;
  std::optional<editor::BracketMatchMemo> bracket_match;

  CompareVisibleLayoutCache visible_layouts;
  bool syntax_highlighting_enabled = true;
  std::uint64_t model_revision = 0;
  std::uint64_t token_windows_model_revision = 0;
  std::uint64_t derived_right_content_revision = 0;
  util::LineEnding derived_right_line_ending = util::LineEnding::LF;
  compare::CompareTextBuffer derived_left_content;
  std::size_t derived_left_line_count = 0;
  bool derived_ignore_whitespace = false;
  std::shared_ptr<const compare::DiffSyntax> derived_syntax;
  bool derived_fingerprint_valid = false;
  bool semantic_inputs_valid = false;
  std::size_t semantic_git_entry_signature = 0;
  compare::CompareByteCensus census;
  bool presentation_valid = false;
  std::uint64_t presentation_built_model_revision = 0;
  bool presentation_built_show_whitespace = false;
  bool load_pending = false;
  bool keep_view_on_load = false;
  CompareEntryChange entry_change = CompareEntryChange::First;
  editor::AsyncBufferWork pending_load;
  bool refresh_owed = false;
  editor::AsyncBufferWork pending_refresh;
  editor::AsyncBufferWork pending_build;
  std::optional<CompareHoverState> hover_state;
  std::size_t selected_row = 0;
  int scroll_row = 0;
  std::size_t horizontal_scroll = 0;
  std::size_t max_visual_columns = 0;
  bool scrollbar_marker_cache_valid = false;
  std::uint64_t scrollbar_marker_cache_revision = 0;
  std::size_t scrollbar_marker_cache_rows = 0;
  std::pair<std::size_t, std::size_t> scrollbar_marker_cache_columns{};
  std::uint64_t scrollbar_marker_cache_theme_token = 0;
  SDL_FRect scrollbar_marker_cache_track{};
  std::vector<overview::Marker> scrollbar_marker_cache;
  std::vector<CompareScrollbarRun> scrollbar_run_scratch;
  std::vector<overview::MarkerInput> scrollbar_marker_input_scratch;
  float divider_fraction = kWorkspaceDefaultCompareDividerFraction;
  bool right_editable = false;
  bool right_view_active = false;
  bool persistable = true;
  bool plain_compare = false;
  bool note_version = false;
};

inline bool CompareRowRightTokensAliasLeft(const CompareTabState& tab, std::size_t row) {
  if (row >= tab.model.rows.size()) {
    return false;
  }
  const compare::CompareRow& compare_row = tab.model.rows[row];
  if (compare_row.kind != compare::CompareRowKind::Unchanged || compare_row.left_line <= 0 ||
      compare_row.right_line <= 0 || compare_row.left_text != compare_row.right_text) {
    return false;
  }
  const auto left = static_cast<std::size_t>(compare_row.left_line - 1);
  const auto right = static_cast<std::size_t>(compare_row.right_line - 1);
  if (left >= tab.left_token_window.frontier()) {
    return false;
  }
  return right >= tab.right_token_window.frontier() ||
         tab.left_token_window.StateBefore(left) == tab.right_token_window.StateBefore(right);
}

inline const std::vector<editor::SyntaxTokenKind>& CompareRowLeftTokens(const CompareTabState& tab,
                                                                        const compare::CompareRow& row) {
  static const std::vector<editor::SyntaxTokenKind> kNone;
  return row.left_line > 0 ? tab.left_token_window.Tokens(static_cast<std::size_t>(row.left_line - 1)) : kNone;
}
inline const std::vector<editor::SyntaxTokenKind>& CompareRowRightOwnTokens(const CompareTabState& tab,
                                                                            const compare::CompareRow& row) {
  static const std::vector<editor::SyntaxTokenKind> kNone;
  return row.right_line > 0 ? tab.right_token_window.Tokens(static_cast<std::size_t>(row.right_line - 1)) : kNone;
}

struct MergeIndexConflict {
  bool conflicted = false;
  project::GitConflictKind kind = project::GitConflictKind::None;
  std::string merge_head;

  bool operator==(const MergeIndexConflict&) const = default;
};

inline bool IsTheSameConflictWithItsMergeHead(const MergeIndexConflict& expected, const MergeIndexConflict& current) {
  return expected.conflicted && current.conflicted && expected.kind == current.kind && expected.merge_head.empty();
}

struct MergeUnresolvedPrompt {
  std::uint64_t result_revision = 0;
  std::size_t unresolved = 0;

  bool operator==(const MergeUnresolvedPrompt&) const = default;
};

struct MergeTabState {
  editor::AsyncBufferWork pending_format_save;
  std::optional<StartedSave> save_writing;
  std::filesystem::path base_path;
  std::filesystem::path incoming_path;
  std::filesystem::path current_path;
  std::filesystem::path output_path;
  std::string title;
  std::string incoming_label;
  std::string result_label;
  std::string current_label;
  std::string base_label;
  compare::MergeFileConflictMetadata file_conflict;
  compare::MergeSidesPresent sides_present;
  std::size_t remaining_conflicted_files = 0;
  bool follows_index = false;
  std::filesystem::path index_path;
  std::optional<MergeIndexConflict> expected_index;
  std::optional<std::uint64_t> disk_result_tick;
  bool base_pane_visible = false;
  bool marked_resolved = false;
  bool index_stale = false;
  bool external_result_stale = false;
  std::optional<std::uint64_t> markers_asked_about_at_revision;
  std::optional<MergeUnresolvedPrompt> unresolved_override_prompt;
  std::string status_message;
  editor::TextViewport::LineEnding result_line_ending = editor::TextViewport::LineEnding::LF;
  compare::MergeModel model;
  SurfaceTokenWindow incoming_token_window;
  SurfaceTokenWindow current_token_window;
  editor::TextViewport result_viewport;
  DiffWrapLayout wrap_layout;
  std::optional<std::string> persisted_output_baseline;
  std::vector<MergeTrackedConflict> conflicts;
  mutable std::vector<MergeTrackedConflict> visual_conflicts;
  mutable const void* marker_scan_document = nullptr;
  mutable std::uint64_t marker_scan_revision = 0;
  mutable bool marker_scan_valid = false;
  mutable bool marker_scan_found_marker = false;
  std::optional<MergeHoverState> hover_state;
  std::size_t selected_hunk = 0;
  int scroll_row = 0;
  std::size_t horizontal_scroll = 0;
  std::size_t max_visual_columns = 0;
  std::uint64_t model_revision = 0;
  bool scrollbar_marker_cache_valid = false;
  std::uint64_t scrollbar_marker_cache_revision = 0;
  std::size_t scrollbar_marker_cache_rows = 0;
  std::uint64_t scrollbar_marker_cache_theme_token = 0;
  SDL_FRect scrollbar_marker_cache_track{};
  std::vector<overview::Marker> scrollbar_marker_cache;
  std::vector<overview::MarkerInput> scrollbar_marker_input_scratch;
  std::vector<std::string> preview_lines_cache;
  bool preview_lines_cache_valid = false;
  std::size_t preview_lines_cache_conflict = 0;
  compare::MergeChoice preview_lines_cache_choice = compare::MergeChoice::Base;
  std::uint64_t preview_lines_cache_revision = 0;
  std::string resolver_progress_buffer;
  float left_divider_fraction = kWorkspaceDefaultMergeLeftDividerFraction;
  float right_divider_fraction = kWorkspaceDefaultMergeRightDividerFraction;
  bool persistable = true;
};

inline void NoteMergeMarkedResolved(MergeTabState& merge_tab) {
  merge_tab.marked_resolved = true;
  if (merge_tab.follows_index) {
    merge_tab.expected_index = MergeIndexConflict{};
  }
}

struct DeferredTabHandle {
  std::filesystem::path path;
  std::size_t cursor_line = 0;
  std::size_t cursor_column = 0;
  std::size_t scroll_line = 0;
  std::size_t horizontal_scroll = 0;
  std::optional<editor::SelectionRange> selection;
  std::vector<std::size_t> collapsed_fold_openers;
  bool scroll_counts_folds = true;

  void ApplyViewStateTo(editor::TextViewport& view) const {
    view.ApplyRestoredViewState(cursor_line, cursor_column, scroll_line, horizontal_scroll,
                                selection);
  }
};

struct CaretReveal {
  std::size_t line = 0;
  std::size_t column = 0;
  lsp_encoding::PositionEncoding counts = lsp_encoding::PositionEncoding::Utf8;

  void ApplyTo(editor::TextViewport& view) const;
};

struct EditorTabState {
  editor::TextViewport viewport;
  enum class Content : std::uint8_t {
    Ready,
    Deferred,
    Loading,
    Failed,
  };
  Content content = Content::Ready;
  [[nodiscard]] bool content_pending() const { return content != Content::Ready; }

  DeferredTabHandle restore;
  std::optional<CaretReveal> reveal_on_load;
  void ShowLoadedContent();
  void RememberViewState();
  void GoToAwaitedPlace();

  editor::AsyncBufferWork pending_format_save;
  [[nodiscard]] bool save_pending() const { return pending_format_save.armed() || viewport.save_in_flight(); }
  std::optional<StartedSave> save_writing;
  editor::AsyncBufferWork pending_load;
  std::unique_ptr<editor::FoldingModel> folding_model =
      std::make_unique<editor::FoldingModel>();
  std::optional<editor::TextPosition> fold_reveal_last_caret;
  std::size_t fold_reveal_last_secondary_count = 0;
  editor::SnippetSessionState snippet_session;
};

enum class EditorReloadEchoGuard { Check, AlreadyResolved };

struct TabEntry {
  enum class Kind {
    Editor,
    Compare,
    Merge,
    Settings,
    Shortcuts,
    MarkdownView,
  };

  using EditorTabState = workspace::EditorTabState;
  using DeferredTabHandle = workspace::DeferredTabHandle;

  Kind kind = Kind::Editor;
  std::filesystem::path path;
  std::string title;
  std::uint32_t untitled_number = 0;
  std::uint64_t stable_id = 0;
  std::optional<EditorTabState> editor_state;
  std::optional<DeferredTabHandle> deferred_handle;
  std::optional<CompareTabState> compare;
  std::optional<MergeTabState> merge;
};

inline const char* TabKindName(TabEntry::Kind kind) {
  switch (kind) {
    case TabEntry::Kind::Editor:
      return "editor";
    case TabEntry::Kind::Compare:
      return "compare";
    case TabEntry::Kind::Merge:
      return "merge";
    case TabEntry::Kind::Settings:
      return "settings";
    case TabEntry::Kind::Shortcuts:
      return "shortcuts";
    case TabEntry::Kind::MarkdownView:
      return "markdown-view";
  }
  return "editor";
}

inline std::optional<DeferredTabHandle> EditorTabViewState(const TabEntry& tab) {
  if (tab.kind != TabEntry::Kind::Editor) {
    return std::nullopt;
  }
  if (!tab.editor_state.has_value()) {
    return tab.deferred_handle;
  }
  const EditorTabState& editor = *tab.editor_state;
  if (editor.content_pending()) {
    return editor.restore;
  }
  const editor::TextViewport& view = editor.viewport;
  DeferredTabHandle handle{
      .path = view.path(),
      .cursor_line = view.cursor_line(),
      .cursor_column = view.cursor_column(),
      .scroll_line = view.scroll_line(),
      .horizontal_scroll = view.horizontal_scroll(),
      .selection = view.selection_range(),
  };
  if (!editor.restore.collapsed_fold_openers.empty()) {
    handle.collapsed_fold_openers = editor.restore.collapsed_fold_openers;
    handle.scroll_counts_folds = editor.restore.scroll_counts_folds;
  } else if (editor.folding_model != nullptr) {
    for (const editor::FoldRange& range : editor.folding_model->collapsed_ranges()) {
      handle.collapsed_fold_openers.push_back(range.opener_line);
    }
  }
  return handle;
}

inline std::string UntitledTitle(std::uint32_t untitled_number) {
  return untitled_number == 0 ? std::string("Untitled")
                              : "Untitled-" + std::to_string(untitled_number);
}

inline std::string TabTitleForPath(const std::filesystem::path& path, std::uint32_t untitled_number) {
  return path.empty() ? UntitledTitle(untitled_number) : path.filename().string();
}

inline std::uint64_t EnsureTabStableId(TabEntry& tab) {
  static std::uint64_t next_stable_id = 1;
  if (tab.stable_id == 0) {
    tab.stable_id = next_stable_id++;
  }
  return tab.stable_id;
}

[[nodiscard]] inline bool CompareLeftSideIsHeld(const CompareTabState& compare_tab) {
  return project::IsFullGitObjectId(compare_tab.commit_hash) && compare_tab.left_content &&
         compare_tab.build_options.left_exists.has_value();
}

[[nodiscard]] inline bool CompareRightSideIsALiveBuffer(const CompareTabState& compare_tab) {
  return compare_tab.right_editable && (!compare_tab.load_pending || compare_tab.right_viewport.dirty());
}

static_assert(std::is_default_constructible_v<TabEntry::EditorTabState>);

inline bool TabEntryIsDirty(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return tab.compare->right_editable && tab.compare->right_viewport.dirty();
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return tab.merge->result_viewport.dirty();
  }
  if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value()) {
    return false;
  }
  return tab.editor_state->viewport.dirty();
}

[[nodiscard]] inline bool TabIsNote(const TabEntry& tab) {
  return tab.kind == TabEntry::Kind::Editor && project::notes::IsNote(tab.path);
}

[[nodiscard]] inline bool TabShowsANote(const TabEntry& tab) {
  return (tab.kind == TabEntry::Kind::Editor || tab.kind == TabEntry::Kind::MarkdownView) &&
         project::notes::IsNote(tab.path);
}

[[nodiscard]] inline bool WrapIsTheTabsOwn(const editor::TextViewport& viewport) {
  return project::notes::IsNote(viewport.path());
}

[[nodiscard]] inline bool ResolvedSoftWrap(const editor::TextViewport& viewport, bool preference) {
  return viewport.own_soft_wrap().value_or(WrapIsTheTabsOwn(viewport) || preference);
}

[[nodiscard]] inline bool TabAutosavesRegardlessOfSetting(const TabEntry& tab) {
  return TabIsNote(tab);
}

[[nodiscard]] inline bool TabCountsAsUnsaved(const TabEntry& tab) {
  if (!TabEntryIsDirty(tab)) {
    return false;
  }
  return !TabIsNote(tab) || tab.editor_state->viewport.last_write_failed();
}

[[nodiscard]] inline const editor::TextViewport* UnsavedCompareSide(const TabEntry& tab) {
  return tab.kind == TabEntry::Kind::Compare && TabEntryIsDirty(tab) ? &tab.compare->right_viewport : nullptr;
}
static_assert(std::is_default_constructible_v<TabEntry::DeferredTabHandle>);

[[nodiscard]] inline const editor::TextViewport* LoadedBufferViewOf(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value() &&
      !tab.editor_state->content_pending()) {
    return &tab.editor_state->viewport;
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
      CompareRightSideIsALiveBuffer(*tab.compare)) {
    return &tab.compare->right_viewport;
  }
  return nullptr;
}

[[nodiscard]] inline editor::TextViewport* LoadedBufferViewOf(TabEntry& tab) {
  return const_cast<editor::TextViewport*>(LoadedBufferViewOf(std::as_const(tab)));
}

[[nodiscard]] inline std::optional<StartedSave>* SaveWritingOf(TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
    return &tab.editor_state->save_writing;
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return &tab.compare->save_writing;
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return &tab.merge->save_writing;
  }
  return nullptr;
}

[[nodiscard]] inline const editor::TextViewport* SavedViewOf(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return &tab.merge->result_viewport;
  }
  return LoadedBufferViewOf(tab);
}

[[nodiscard]] inline editor::TextViewport* SavedViewOf(TabEntry& tab) {
  return const_cast<editor::TextViewport*>(SavedViewOf(std::as_const(tab)));
}

class DocumentsSeen {
 public:
  [[nodiscard]] bool Add(const TabEntry& tab) {
    const editor::TextViewport* view = LoadedBufferViewOf(tab);
    return view == nullptr || seen_.insert(view->document_identity()).second;
  }

 private:
  std::set<const void*> seen_;
};

[[nodiscard]] inline bool TabSavePending(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
    return tab.editor_state->save_pending();
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return tab.compare->pending_format_save.armed() || tab.compare->right_viewport.save_in_flight();
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return tab.merge->pending_format_save.armed() || tab.merge->result_viewport.save_in_flight();
  }
  return false;
}

[[nodiscard]] inline bool TabSaveHoldsItsText(const TabEntry& tab) {
  const auto holds = [](const editor::AsyncBufferWork& formatting, const std::optional<StartedSave>& writing,
                        const editor::TextViewport& view) {
    return formatting.ArmedAt(view.content_revision()) ||
           (view.save_in_flight() && writing.has_value() && writing->content_revision == view.content_revision());
  };
  if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
    return holds(tab.editor_state->pending_format_save, tab.editor_state->save_writing, tab.editor_state->viewport);
  }
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return holds(tab.compare->pending_format_save, tab.compare->save_writing, tab.compare->right_viewport);
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return holds(tab.merge->pending_format_save, tab.merge->save_writing, tab.merge->result_viewport);
  }
  return false;
}

struct TerminalLinkHit {
  std::string target;
  terminal::TerminalLinkSpan span;
  std::size_t pane = 0;
};

std::uint64_t NextTerminalPaneSerial();

struct TerminalPaneState {
  terminal::TerminalSession session;
  std::optional<terminal::TerminalLinkSpan> hovered_link;
  terminal::TerminalLineRangeSnapshot visible_lines_snapshot;
  std::vector<std::uint64_t> visible_row_keys;
  terminal::TerminalCursorSnapshot frame_cursor{};
  std::size_t frame_line_count = 0;
  bool frame_reverse_video = false;
  std::optional<terminal::TerminalSelectionBounds> frame_selection;
  bool frame_selection_live = false;
  std::size_t visible_lines_first_row = 0;
  std::size_t visible_lines_max_rows = 0;
  int scroll_row = 0;
  bool follow_tail = true;
  bool focus_events_active = false;
  bool mouse_selecting = false;
  std::optional<terminal::TerminalSelectionPoint> selection_anchor;
  std::optional<terminal::TerminalSelectionPoint> selection_head;
  terminal::TerminalSelectionUnit selection_unit = terminal::TerminalSelectionUnit::Cell;
  terminal::TerminalSelectionBounds selection_origin{};
  static constexpr std::size_t kMaxPendingInputBytes = 1u * 1024 * 1024;
  std::string pending_input;
  bool pending_input_truncated = false;
  std::string last_command_invocation;
  std::string last_command_prompt_prefix;
  std::size_t last_command_start_row = 0;
  bool has_last_command = false;
  terminal::TerminalRowSpace row_space;
  std::filesystem::path launch_working_directory;
  std::string launch_command;
  std::shared_ptr<const platform::ProcessLauncher> launcher;
  std::string label_prefix;
  std::uint64_t seen_host_handle = 0;
  std::uint64_t banner_scan_mark = 0;
  std::uint64_t seen_host_screen = 0;
  std::uint64_t serial = NextTerminalPaneSerial();
  std::vector<terminal::ProgramStatusRecord> program_status;
  std::uint64_t program_status_generation = 0;
  std::uint64_t program_status_seen_serial = 0;
};

struct TerminalTabState {
  std::vector<std::unique_ptr<TerminalPaneState>> panes;
  TerminalPaneWeights weights;
  std::size_t active_pane = 0;
  bool has_unseen_output = false;
  bool has_unseen_bell = false;
  std::uint64_t layout_revision = 0;
  std::string name;

  TerminalPaneState* active() {
    return active_pane < panes.size() ? panes[active_pane].get() : nullptr;
  }
  const TerminalPaneState* active() const {
    return active_pane < panes.size() ? panes[active_pane].get() : nullptr;
  }
  std::size_t pane_count() const { return panes.size(); }
  bool full() const { return panes.size() >= kMaxTerminalPanes; }
  template <typename Visit>
  decltype(auto) VisitTitle(Visit&& visit) const {
    if (!name.empty()) {
      return std::forward<Visit>(visit)(std::string_view(name));
    }
    const TerminalPaneState* pane = active();
    return pane != nullptr ? pane->session.VisitTitle(std::forward<Visit>(visit))
                           : std::forward<Visit>(visit)(std::string_view());
  }
  std::string Title() const {
    return VisitTitle([](std::string_view title) { return std::string(title); });
  }
  std::uint64_t FoldTitle(std::uint64_t hash) const {
    return VisitTitle([hash](std::string_view title) { return util::Fnv1aBytes(hash, title); });
  }

  bool InsertPane(std::size_t index, std::unique_ptr<TerminalPaneState> pane) {
    if (full() || pane == nullptr) {
      return false;
    }
    index = std::min(index, panes.size());
    InsertTerminalPaneWeight(weights, index);
    panes.insert(panes.begin() + static_cast<std::ptrdiff_t>(index), std::move(pane));
    active_pane = index;
    ++layout_revision;
    return true;
  }

  std::unique_ptr<TerminalPaneState> RemovePane(std::size_t index) {
    if (index >= panes.size()) {
      return nullptr;
    }
    std::unique_ptr<TerminalPaneState> removed = std::move(panes[index]);
    panes.erase(panes.begin() + static_cast<std::ptrdiff_t>(index));
    RemoveTerminalPaneWeight(weights, index);
    if (panes.empty()) {
      active_pane = 0;
    } else if (active_pane > index || active_pane >= panes.size()) {
      active_pane = std::min(active_pane == 0 ? 0 : active_pane - 1, panes.size() - 1);
    }
    ++layout_revision;
    return removed;
  }

  bool ResizeDivider(std::size_t boundary, float first_share) {
    if (!ResizeTerminalPaneDivider(weights, boundary, first_share)) {
      return false;
    }
    ++layout_revision;
    return true;
  }
  bool ResetDivider(std::size_t boundary) { return ResizeDivider(boundary, 0.5f); }

  TerminalPaneRectsLayout PaneRects(const SDL_FRect& body) const {
    return ComputeTerminalPaneRects(body, std::span<const float>(weights.data(), weights.size()));
  }
  SDL_FRect ActivePaneRect(const SDL_FRect& body) const {
    if (panes.size() < 2) {
      return body;
    }
    const TerminalPaneRectsLayout rects = PaneRects(body);
    return active_pane < rects.panes.size() ? rects.panes[active_pane] : body;
  }
};

inline std::unique_ptr<TerminalTabState> MakeTerminalTab(std::unique_ptr<TerminalPaneState> pane) {
  auto tab = std::make_unique<TerminalTabState>();
  tab->InsertPane(0, std::move(pane));
  return tab;
}

struct EditorPreferences {
  std::size_t tab_size = 4;
  std::size_t indent_width = 4;
  bool soft_tabs = true;
  bool soft_wrap = false;
  int font_size = 13;
};

[[nodiscard]] inline const std::filesystem::path& EditorViewPathRef(
    const TabEntry::EditorTabState& editor_state) {
  return editor_state.content_pending() ? editor_state.restore.path
                                        : editor_state.viewport.path();
}

[[nodiscard]] inline bool EditorViewPathIs(const TabEntry::EditorTabState& editor_state,
                                           const std::filesystem::path& normalized_path) {
  return util::SameAsNormalizedPath(EditorViewPathRef(editor_state), normalized_path);
}

}
