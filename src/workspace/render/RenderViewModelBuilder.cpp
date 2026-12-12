#include "workspace/render/RenderViewModelBuilder.h"

#include "workspace/PickerLayout.h"
#include "workspace/PickerMatchSpans.h"
#include "workspace/state/QuickOpenMode.h"
#include "workspace/state/ToolTab.h"
#include "workspace/services/ShortcutsViewService.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/debug/DebugPaneRegistry.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/WorkspaceGitSidebarPresentation.h"

#include "editor/EditorInsetLayout.h"
#include "editor/TextLayout.h"
#include "editor/FoldingModel.h"
#include "editor/PluginSurfaceStore.h"
#include "editor/RowDecorationBuilder.h"
#include "render/TextRenderer.h"
#include "util/Parse.h"
#include "util/PathMatch.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"

#include "workspace/persistence/RecentsService.h"
#include "workspace/render/SingleLineViewMetrics.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/WorkspaceUiText.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace microide::workspace {

namespace {

thread_local struct OccurrenceSeedDetectCache {
  std::uintptr_t viewport = 0;
  const void* document = nullptr;
  std::uint64_t content_revision = 0;
  std::size_t caret_line = 0;
  std::size_t caret_column = 0;
  bool case_sensitive = false;
  bool has_seed = false;
  std::size_t seed_line = 0;
  std::size_t seed_start = 0;
  std::size_t seed_end = 0;
  std::string needle;
  std::string lowered_needle;
} g_occurrence_seed_cache;

thread_local struct OccurrenceViewportScanCache {
  std::uintptr_t viewport = 0;
  const void* document = nullptr;
  std::uint64_t content_revision = 0;
  std::size_t scroll_line = 0;
  std::size_t visible_rows = 0;
  std::size_t horizontal_scroll = 0;
  std::size_t visible_columns = 0;
  bool case_sensitive = false;
  std::string needle_key;
  std::vector<editor::OccurrenceRange> ranges;
} g_occurrence_scan_cache;

thread_local std::uint64_t g_occurrence_seed_hits = 0;
thread_local std::uint64_t g_occurrence_seed_misses = 0;
thread_local std::uint64_t g_occurrence_scan_hits = 0;
thread_local std::uint64_t g_occurrence_scan_misses = 0;

thread_local struct StickyScrollViewportCache {
  std::uintptr_t viewport = 0;
  std::size_t scroll_line = 0;
  std::size_t pane_rows = 0;
  std::size_t visual_lines = 0;
  std::uint64_t fold_revision = 0;
  bool enabled = false;
  int max_depth = 0;
  std::vector<std::size_t> lines;
} g_sticky_scroll_cache;

thread_local struct WelcomeViewCache {
  bool valid = false;
  std::uint64_t recents_instance = 0;
  std::uint64_t recents_revision = 0;
  std::uint64_t remote_revision = 0;
  std::filesystem::path root;
  editor::WelcomeViewModel model;
} g_welcome_view_cache;

thread_local std::uint64_t g_welcome_view_hits = 0;
thread_local std::uint64_t g_welcome_view_misses = 0;

thread_local std::uint64_t g_sticky_scroll_hits = 0;
thread_local std::uint64_t g_sticky_scroll_misses = 0;

struct ProjectSearchStatusKey {
  bool editing = false;
  ProjectSearchEditField edit_field = ProjectSearchEditField::Query;
  bool error_empty = true;
  bool running = false;
  bool query_empty = true;
  bool truncated = false;
  std::size_t results_size = 0;
  std::size_t searched_files = 0;
  std::size_t total_files = 0;
  std::size_t total_matches = 0;
  bool searched_local_copy = false;
  bool operator==(const ProjectSearchStatusKey&) const = default;
};

thread_local struct ProjectSearchStatusCache {
  bool valid = false;
  ProjectSearchStatusKey key;
  std::string text;
} g_project_search_status_cache;

std::string ComposeProjectSearchStatusCore(const ProjectSearchState& ps);

std::string ComposeProjectSearchStatus(const ProjectSearchState& ps) {
  std::string status = ComposeProjectSearchStatusCore(ps);
  if (ps.searched_local_copy && !ps.editing && !ps.running) {
    return JoinHintSegments({status, "host offline: searched the local copy"});
  }
  return status;
}

std::string ComposeProjectSearchStatusCore(const ProjectSearchState& ps) {
  if (ps.editing) {
    return JoinHintSegments({"Enter apply", "Esc cancel"});
  }
  if (ps.running) {
    return BuildCountStatus("Searching ", ps.results.size(), " matches") +
           BuildSearchProgressSuffix(ps.searched_files, ps.total_files);
  }
  if (ps.results.empty() || !ps.error.empty()) {
    return {};
  }
  if (ps.truncated) {
    return ps.total_matches > ps.results.size()
               ? BuildShownOfTotalStatus(ps.results.size(), ps.total_matches, "")
               : BuildCountStatus("Showing first ", ps.results.size(), " matches");
  }
  return BuildCountStatus("", ps.results.size(), " matches");
}

std::string_view CachedProjectSearchStatus(const ProjectSearchState& ps) {
  const ProjectSearchStatusKey key{
      .editing = ps.editing,
      .edit_field = ps.edit_field,
      .error_empty = ps.error.empty(),
      .running = ps.running,
      .query_empty = ps.query.text().empty(),
      .truncated = ps.truncated,
      .results_size = ps.results.size(),
      .searched_files = ps.searched_files,
      .total_files = ps.total_files,
      .total_matches = ps.total_matches,
      .searched_local_copy = ps.searched_local_copy,
  };
  auto& cache = g_project_search_status_cache;
  if (!cache.valid || !(cache.key == key)) {
    cache.text = ComposeProjectSearchStatus(ps);
    cache.key = key;
    cache.valid = true;
  }
  return cache.text;
}

struct ProjectSearchEmptyKey {
  bool running = false;
  std::string error;
  std::string query;
};

thread_local struct ProjectSearchEmptyCache {
  bool valid = false;
  ProjectSearchEmptyKey key;
  std::string text;
} g_project_search_empty_cache;

std::string_view CachedProjectSearchEmptyText(const ProjectSearchState& ps) {
  auto& cache = g_project_search_empty_cache;
  if (cache.valid && cache.key.running == ps.running && cache.key.error == ps.error &&
      cache.key.query == ps.query.text()) {
    return cache.text;
  }
  if (!ps.error.empty()) {
    cache.text = "Search failed: ";
    cache.text += ps.error;
  } else if (ps.running) {
    cache.text.clear();
  } else if (ps.query.text().empty()) {
    cache.text = "Type to search the project.";
  } else {
    cache.text = "No matches for \"";
    cache.text += ps.query.text();
    cache.text += "\".";
  }
  cache.key.running = ps.running;
  cache.key.error = ps.error;
  cache.key.query = ps.query.text();
  cache.valid = true;
  return cache.text;
}

bool OccurrenceSeedCacheMatches(const editor::TextViewport& viewport,
                                std::uintptr_t viewport_key,
                                bool case_sensitive_flag) {
  return g_occurrence_seed_cache.viewport == viewport_key &&
         g_occurrence_seed_cache.document == viewport.document_identity() &&
         g_occurrence_seed_cache.content_revision == viewport.content_revision() &&
         g_occurrence_seed_cache.caret_line == viewport.cursor_line() &&
         g_occurrence_seed_cache.caret_column == viewport.cursor_column() &&
         g_occurrence_seed_cache.case_sensitive == case_sensitive_flag;
}

void RefillOccurrenceSeedCache(const editor::TextViewport& viewport,
                               std::uintptr_t viewport_key,
                               bool occurrences_case_sensitive) {
  auto& seed_cache = g_occurrence_seed_cache;
  seed_cache.viewport = viewport_key;
  seed_cache.document = viewport.document_identity();
  seed_cache.content_revision = viewport.content_revision();
  seed_cache.caret_line = viewport.cursor_line();
  seed_cache.caret_column = viewport.cursor_column();
  seed_cache.case_sensitive = occurrences_case_sensitive;
  seed_cache.has_seed = false;

  const auto seed = viewport.OccurrenceSeedSpanForHighlight();
  if (!seed.has_value() || seed->start.line != seed->end.line) {
    seed_cache.lowered_needle.clear();
    return;
  }

  std::size_t seed_line = seed->start.line;
  std::size_t seed_start = seed->start.column;
  std::size_t seed_end = seed->end.column;
  if (seed_start >= seed_end || seed_line >= viewport.lines().size() ||
      seed_end > viewport.lines().LineLength(seed_line)) {
    seed_cache.lowered_needle.clear();
    return;
  }

  seed_cache.has_seed = true;
  seed_cache.seed_line = seed_line;
  seed_cache.seed_start = seed_start;
  seed_cache.seed_end = seed_end;

  seed_cache.needle =
      viewport.lines().LineView(seed_line).substr(seed_start, seed_end - seed_start);

  seed_cache.lowered_needle.clear();
  if (!occurrences_case_sensitive) {
    util::ToLowerAsciiInto(seed_cache.needle, seed_cache.lowered_needle);
  }
}

struct VisibleLineVisualSpan {
  std::size_t line_index = 0;
  std::size_t first_visual = 0;
  std::size_t last_visual = 0;
};

bool OccurrenceScanCacheMatches(const editor::TextViewport& viewport,
                                std::uintptr_t viewport_key,
                                std::size_t visible_rows,
                                const std::string& needle_compare) {
  if (needle_compare.empty()) {
    return false;
  }
  const std::size_t scroll_line = viewport.scroll_line();
  return g_occurrence_scan_cache.viewport == viewport_key &&
         g_occurrence_scan_cache.document == viewport.document_identity() &&
         g_occurrence_scan_cache.content_revision == viewport.content_revision() &&
         g_occurrence_scan_cache.scroll_line == scroll_line &&
         g_occurrence_scan_cache.visible_rows == visible_rows &&
         g_occurrence_scan_cache.horizontal_scroll == viewport.horizontal_scroll() &&
         g_occurrence_scan_cache.visible_columns == viewport.visible_columns() &&
         g_occurrence_scan_cache.case_sensitive ==
             g_occurrence_seed_cache.case_sensitive &&
         g_occurrence_scan_cache.needle_key == needle_compare;
}

void RefillOccurrenceScanCache(const editor::TextViewport& viewport,
                               std::uintptr_t viewport_key,
                               std::size_t visible_rows,
                               std::size_t seed_line,
                               std::size_t seed_start,
                               std::size_t seed_end,
                               const std::string& needle,
                               const std::string& lowered_needle,
                               bool occurrences_case_sensitive) {
  auto& scan_cache = g_occurrence_scan_cache;
  scan_cache.viewport = viewport_key;
  scan_cache.document = viewport.document_identity();
  scan_cache.content_revision = viewport.content_revision();
  scan_cache.scroll_line = viewport.scroll_line();
  scan_cache.visible_rows = visible_rows;
  scan_cache.horizontal_scroll = viewport.horizontal_scroll();
  scan_cache.visible_columns = viewport.visible_columns();
  scan_cache.case_sensitive = occurrences_case_sensitive;
  scan_cache.needle_key = needle;

  scan_cache.ranges.clear();

  thread_local std::vector<VisibleLineVisualSpan> visible_line_spans_scratch;
  std::vector<VisibleLineVisualSpan>& visible_line_spans = visible_line_spans_scratch;
  visible_line_spans.clear();
  const std::size_t scroll = viewport.scroll_line();
  const std::size_t visual_total = viewport.visual_line_count();
  for (std::size_t row = 0; row < visible_rows; ++row) {
    const std::size_t visual_row_index = scroll + row;
    if (visual_row_index >= visual_total) {
      break;
    }
    const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
    if (!visible_line_spans.empty() &&
        visible_line_spans.back().line_index == row_meta.line_index) {
      visible_line_spans.back().first_visual =
          std::min(visible_line_spans.back().first_visual, row_meta.visual_start);
      visible_line_spans.back().last_visual =
          std::max(visible_line_spans.back().last_visual, row_meta.visual_end);
      continue;
    }
    visible_line_spans.push_back(VisibleLineVisualSpan{
        .line_index = row_meta.line_index,
        .first_visual = row_meta.visual_start,
        .last_visual = row_meta.visual_end,
    });
  }

  const auto& lines = viewport.lines();
  const std::string_view needle_view(needle.data(), needle.size());

  const auto emit = [&](std::size_t line_index, std::size_t start_column, std::size_t end_column,
                        bool primary) {
    if (start_column >= end_column) {
      return;
    }
    scan_cache.ranges.push_back(editor::OccurrenceRange{
        .line_index = line_index,
        .start_column = start_column,
        .end_column = end_column,
        .is_primary_seed = primary,
    });
  };
  const auto emit_run = [&](std::size_t line_index, std::size_t run_start, std::size_t run_end) {
    if (line_index != seed_line || run_end <= seed_start || run_start >= seed_end) {
      emit(line_index, run_start, run_end, false);
      return;
    }
    const std::size_t seed_part_start = std::max(run_start, seed_start);
    const std::size_t seed_part_end = std::min(run_end, seed_end);
    emit(line_index, run_start, seed_part_start, false);
    emit(line_index, seed_part_start, seed_part_end,
         seed_part_start == seed_start && seed_part_end == seed_end);
    emit(line_index, seed_part_end, run_end, false);
  };

  thread_local std::string lowered_haystack;
  auto append_occurrences = [&](std::size_t line_index, std::string_view haystack,
                                std::size_t haystack_base) {
    std::string_view text = haystack;
    std::string_view sought = needle_view;
    if (!occurrences_case_sensitive) {
      util::ToLowerAsciiInto(haystack, lowered_haystack);
      text = lowered_haystack;
      sought = lowered_needle;
    }
    for (std::size_t pos = 0; pos <= text.size();) {
      const std::size_t found = text.find(sought, pos);
      if (found == std::string_view::npos) {
        break;
      }
      std::size_t run_end = found + sought.size();
      for (;;) {
        const std::size_t last_overlapping = text.rfind(sought, run_end - 1);
        if (last_overlapping + sought.size() <= run_end) {
          break;
        }
        run_end = last_overlapping + sought.size();
      }
      emit_run(line_index, haystack_base + found, haystack_base + run_end);
      pos = run_end;
    }
  };

  const std::size_t window_pad = std::max<std::size_t>(needle.size(), 1);

  for (const VisibleLineVisualSpan& span : visible_line_spans) {
    if (span.line_index >= lines.size()) {
      continue;
    }
    const std::string_view line = lines.LineView(span.line_index);
    const std::size_t first_byte =
        viewport.TextColumnAtVisualColumn(span.line_index, span.first_visual);
    const std::size_t last_byte =
        viewport.TextColumnAtVisualColumn(span.line_index, span.last_visual);
    const std::size_t begin = first_byte > window_pad ? first_byte - window_pad : 0;
    const std::size_t end = std::min(line.size(), last_byte + window_pad);
    if (begin >= end) {
      continue;
    }
    append_occurrences(span.line_index, line.substr(begin, end - begin), begin);
  }
}

SidebarMode SidebarModeFromViewId(std::string_view view_id) {
  if (const SidebarViewSpec* builtin = FindBuiltinSidebarView(view_id); builtin != nullptr) {
    return builtin->mode;
  }
  return view_id.empty() ? SidebarMode::None : SidebarMode::Plugin;
}

void CollectWhitespaceGlyphRuns(const editor::TextViewport& viewport,
                                std::size_t visible_rows,
                                std::vector<editor::WhitespaceGlyphRun>* out,
                                std::vector<std::size_t>* out_row_offsets) {
  out->clear();
  out_row_offsets->clear();
  if (visible_rows == 0) {
    return;
  }
  out_row_offsets->reserve(visible_rows + 1);
  out_row_offsets->push_back(0);
  const auto& lines = viewport.lines();
  const std::size_t scroll_line = viewport.scroll_line();
  const std::size_t visual_total = viewport.visual_line_count();
  const std::size_t tab_size = viewport.tab_size();
  const auto finalize_remaining_rows = [&](std::size_t starting_row) {
    for (std::size_t r = starting_row; r < visible_rows; ++r) {
      out_row_offsets->push_back(out->size());
    }
  };
  if (visual_total == 0) {
    finalize_remaining_rows(0);
    return;
  }
  editor::WhitespaceWalkCursor walk_cursor;
  for (std::size_t row = 0; row < visible_rows; ++row) {
    const std::size_t visual_row_index = scroll_line + row;
    if (visual_row_index >= visual_total) {
      finalize_remaining_rows(row);
      return;
    }
    const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
    const std::size_t line_index = row_meta.line_index;
    if (line_index >= lines.size()) {
      out_row_offsets->push_back(out->size());
      continue;
    }
    const std::string_view line_text = lines.LineView(line_index);
    const std::size_t row_start_visual = row_meta.visual_start;
    const std::size_t row_end_visual = row_meta.visual_end;
    const editor::WhitespaceRowResume resume{
        &walk_cursor, line_index, viewport.PlainAsciiPrefixEnd(line_index, row_start_visual)};
    const editor::WhitespaceWalkStart walk_start =
        editor::ResolveWhitespaceWalkStart(line_text, row_start_visual, resume);
    std::size_t visual_col = walk_start.visual_col;
    std::size_t byte = walk_start.byte;
    const std::size_t walk_start_byte = byte;
    bool stopped_at_row_end = false;
    while (byte < line_text.size()) {
      const std::size_t cell_byte = byte;
      const char c = line_text[byte];
      const std::size_t cell_start = visual_col;
      visual_col = editor::TextLayout::AdvanceVisualColumnAt(cell_start, line_text, byte, tab_size,
                                                             &byte);
      const std::size_t cell_width = visual_col - cell_start;
      if (cell_start >= row_end_visual) {
        editor::RecordWhitespaceWalkStop(resume, cell_byte, cell_start);
        stopped_at_row_end = true;
        break;
      }
      if (cell_start < row_start_visual) {
        continue;
      }
      if (visual_col > row_end_visual) {
        continue;
      }
      editor::WhitespaceGlyphRun run{};
      run.visual_row_index = visual_row_index;
      run.row_visual_start = row_start_visual;
      run.row_visual_end = row_end_visual;
      run.cell_visual_start = cell_start;
      run.cell_visual_extent = cell_width;
      if (c == ' ') {
        run.is_tab_rule = false;
        out->push_back(run);
      } else if (c == '\t') {
        run.is_tab_rule = true;
        out->push_back(run);
      }
    }
    if (!stopped_at_row_end) {
      editor::InvalidateWhitespaceWalkCursor(resume);
    }
    util::AddPerformanceCounter(util::PerfCounterId::EditorWhitespaceMarkerWalkBytes,
                                byte - walk_start_byte);
    out_row_offsets->push_back(out->size());
  }
}

}

int ParseStickyScrollMaxDepthSetting(const std::optional<std::string>& value) {
  constexpr int kDefault = 3;
  if (!value.has_value() || value->empty()) {
    return kDefault;
  }
  const auto parsed = util::ParseInt(*value);
  if (!parsed.has_value()) {
    return kDefault;
  }
  return std::clamp(*parsed, 1, 8);
}

void ComputeStickyScrollLinesUncached(const editor::TextViewport& viewport,
                                      const editor::FoldingModel* folding_model,
                                      bool sticky_scroll_enabled,
                                      int sticky_max_depth,
                                      std::size_t pane_rows,
                                      std::vector<std::size_t>& out_opener_lines) {
  thread_local std::vector<editor::FoldRange> ancestors;
  thread_local std::vector<std::size_t> openers;
  out_opener_lines.clear();
  if (!sticky_scroll_enabled || folding_model == nullptr || folding_model->resolved_ranges().empty()) {
    return;
  }
  const int clamped_depth = std::clamp(sticky_max_depth, 1, 8);
  const std::size_t max_depth = static_cast<std::size_t>(clamped_depth);
  if (viewport.visual_line_count() == 0 || viewport.scroll_line() >= viewport.visual_line_count()) {
    return;
  }
  const std::size_t top_line = viewport.VisualRowLineIndex(viewport.scroll_line());
  ancestors.clear();
  folding_model->AppendFoldsContaining(top_line, &ancestors);
  const std::size_t visual_lines = viewport.visual_line_count();
  const bool at_the_bandless_bottom = pane_rows >= visual_lines || viewport.scroll_line() >= visual_lines - pane_rows;
  const std::size_t band_rows = std::min(max_depth, ancestors.size());
  const std::size_t deepest_band_scroll =
      visual_lines > pane_rows - std::min(pane_rows, band_rows) ? visual_lines - (pane_rows - std::min(pane_rows, band_rows))
                                                                 : 0;
  const std::size_t deepest_band_top =
      at_the_bandless_bottom ? viewport.VisualRowLineIndex(std::min(visual_lines - 1, deepest_band_scroll)) : top_line;
  openers.clear();
  for (const editor::FoldRange& range : ancestors) {
    if (range.opener_line < top_line && top_line <= range.closer_line && deepest_band_top <= range.closer_line) {
      openers.push_back(range.opener_line);
    }
  }
  if (openers.empty()) {
    return;
  }
  const std::size_t take = std::min(max_depth, openers.size());
  const auto start_it = openers.end() - static_cast<std::ptrdiff_t>(take);
  out_opener_lines.assign(start_it, openers.end());
}

RenderViewModelBuilder::RenderViewModelBuilder(const WorkspaceContext& context)
    : context_(context) {}

FrameSurfaceViewModel RenderViewModelBuilder::BuildFrameSurface(const WorkspaceLayout& layout) const {
  std::optional<FrameSurfaceViewModel::CompareSurfaceViewModel> compare_surface;
  const EditorGroup& focused = context_.current_project_state.focused_group();
  if (focused.has_active_tab()) {
    const TabEntry& active_tab = focused.active_tab();
    if (active_tab.kind == TabEntry::Kind::Compare || active_tab.kind == TabEntry::Kind::Merge) {
      compare_surface = FrameSurfaceViewModel::CompareSurfaceViewModel{
          .kind = active_tab.kind,
      };
    }
  }

  std::optional<EditorBannerViewModel> editor_banner;
  if (const std::optional<ActiveEditorBanner> banner = ActiveEditorBannerForTab(context_.current_project_state);
      banner.has_value()) {
    const std::string name = banner->path->filename().string();
    EditorBannerViewModel view_model;
    view_model.buttons = EditorBannerButtonsFor(banner->kind);
    view_model.tone = EditorBannerTone(banner->kind);
    view_model.dismissible = EditorBannerIsDismissible(banner->kind);
    switch (banner->kind) {
      case EditorBannerState::Kind::ExternalChange:
        view_model.message = name + " changed on disk: reload it, or keep your edits and save over it?";
        break;
      case EditorBannerState::Kind::ReloadedNotice:
        view_model.message = "Reloaded " + name + " from disk";
        break;
      case EditorBannerState::Kind::OpenFailed:
        view_model.message = banner->reason.empty() ? "Could not read " + name : std::string(banner->reason);
        break;
      case EditorBannerState::Kind::ReadOnly:
        view_model.message = "Failed to save " + name + ": the file is read-only";
        break;
      case EditorBannerState::Kind::MergeStaleIndex:
        view_model.message = "Git's conflict state for this file changed.";
        break;
      case EditorBannerState::Kind::MergeStaleResult:
        view_model.message = "The merge result changed on disk after this merge opened.";
        break;
      case EditorBannerState::Kind::HostDisconnected:
      case EditorBannerState::Kind::HostInstallFailed:
        break;
    }
    editor_banner = std::move(view_model);
  }

  std::optional<EditorBannerViewModel> host_banner;
  const editor::WelcomeRemoteStatus& remote = context_.current_project_state.remote_status;
  if (const std::optional<EditorBannerState::Kind> kind = HostBannerKind(remote); kind.has_value()) {
    host_banner = EditorBannerViewModel{
        .buttons = EditorBannerButtonsFor(*kind),
        .message = remote.host + " is disconnected" + (remote.link_error.empty() ? "" : ": " + remote.link_error) +
                   ". Edits stay in the mirror and are sent when it reconnects.",
        .tone = EditorBannerTone(*kind),
        .dismissible = EditorBannerIsDismissible(*kind),
    };
  }

  return FrameSurfaceViewModel{
      .layout = layout,
      .sidebar_visible = context_.current_project_state.sidebar.visible,
      .bottom_panel_visible =
          context_.current_project_state.panel.content != PanelContentKind::None,
      .compare_surface = compare_surface,
      .editor_banner = std::move(editor_banner),
      .host_banner = std::move(host_banner),
      .project_state = const_cast<ProjectWorkspaceState*>(&context_.current_project_state),
  };
}

namespace {

struct OverlayLabelRef {
  static constexpr std::size_t kDirect = static_cast<std::size_t>(-1);
  std::size_t offset = kDirect;
  std::size_t length = 0;
  std::string_view direct;

  static OverlayLabelRef Direct(std::string_view view) {
    OverlayLabelRef ref;
    ref.direct = view;
    return ref;
  }
  static OverlayLabelRef Owned(std::string& blob, std::string_view text) {
    OverlayLabelRef ref;
    ref.offset = blob.size();
    ref.length = text.size();
    blob.append(text);
    return ref;
  }
  std::string_view Resolve(const std::string& blob) const {
    if (offset == kDirect) {
      return direct;
    }
    return std::string_view(blob).substr(offset, length);
  }
};

OverlayLabelRef AddTruncatedLabel(const render::TextRenderer& tr, std::string& blob,
                                  std::string_view text, float max_width, bool stable) {
  const std::string_view shown = tr.TruncateToWidthEphemeralView(text, max_width);
  if (stable && shown.data() == text.data() && shown.size() == text.size()) {
    return OverlayLabelRef::Direct(text);
  }
  return OverlayLabelRef::Owned(blob, shown);
}

struct OverlayRowRef {
  std::string_view kind;
  OverlayLabelRef primary;
  OverlayLabelRef detail;
  OverlayLabelRef secondary;
  float detail_offset = 0.0f;
  float secondary_width = 0.0f;
  std::size_t spans_begin = 0;
  std::size_t spans_count = 0;
};

struct PickerRowText {
  std::string_view kind;
  std::string_view primary;
  std::string_view detail;
  std::string_view secondary;
};

struct PickerRowMatch {
  PickerMatchRule rule = PickerMatchRule::None;
  std::string_view folded_query;
};

constexpr std::string_view kCompletionKindWidest = "m";

std::string_view CompletionKindLetter(CompletionKind kind) {
  switch (kind) {
    case CompletionKind::Method:
      return "m";
    case CompletionKind::Function:
      return "f";
    case CompletionKind::Variable:
      return "v";
    case CompletionKind::Type:
      return "t";
    case CompletionKind::Keyword:
      return "k";
    case CompletionKind::Snippet:
      return "s";
    case CompletionKind::Other:
      break;
  }
  return "\u00b7";
}

std::string_view CompletionLabelName(std::string_view label) {
  const std::string_view trimmed = util::TrimAsciiWhitespaceView(label);
  const std::size_t paren = trimmed.find('(');
  return paren == std::string_view::npos || paren == 0 ? trimmed : trimmed.substr(0, paren);
}

std::string_view FirstSentence(std::string_view text) {
  const std::string_view trimmed = util::TrimAsciiWhitespaceView(text);
  const std::size_t newline = trimmed.find('\n');
  const std::size_t period = trimmed.find(". ");
  return util::TrimAsciiWhitespaceView(trimmed.substr(0, period < newline ? period + 1 : newline));
}

OverlayLabelRef QueryFieldText(const render::TextRenderer& tr, std::string& blob, bool focused,
                               const editor::SingleLineEditor& editor, float available_width) {
  if (focused) {
    if (std::string shown =
            ComputeSingleLineViewMetrics(tr, editor, "", available_width).displayed_text;
        !shown.empty()) {
      return OverlayLabelRef::Owned(blob, shown);
    }
  }
  const std::size_t offset = blob.size();
  blob.append(editor.text());
  OverlayLabelRef ref;
  ref.offset = offset;
  ref.length = blob.size() - offset;
  return ref;
}

void BuildFindWidgetInto(OverlayFindWidgetViewModel& fw_vm, std::string& blob,
                         const BufferSearchState& buffer_search, bool replace_mode,
                         TextInputSurface current_surface, const SDL_FRect& surface,
                         const render::TextRenderer& tr) {
  fw_vm.replace_mode = replace_mode;
  fw_vm.fw = ComputeBufferFindWidgetLayout(surface, fw_vm.replace_mode);
  fw_vm.search_focused = current_surface == TextInputSurface::BufferSearch ||
                         current_surface == TextInputSurface::BufferReplaceSearch;
  fw_vm.replace_focused = current_surface == TextInputSurface::BufferReplaceReplace;
  fw_vm.toggles[static_cast<std::size_t>(BufferFindToggle::MatchCase)] =
      FindWidgetToggleViewModel{.label = "Aa", .active = buffer_search.match_case};
  fw_vm.toggles[static_cast<std::size_t>(BufferFindToggle::WholeWord)] =
      FindWidgetToggleViewModel{.label = "ab", .active = buffer_search.whole_word};
  fw_vm.toggles[static_cast<std::size_t>(BufferFindToggle::Regex)] =
      FindWidgetToggleViewModel{.label = ".*", .active = buffer_search.regex};
  fw_vm.toggles[static_cast<std::size_t>(BufferFindToggle::InSelection)] =
      FindWidgetToggleViewModel{.label = "≡", .active = buffer_search.scope.has_value()};
  fw_vm.has_matches = !buffer_search.matches.empty();
  fw_vm.has_query = !buffer_search.query.text().empty();

  const auto field_ref = [&](const editor::SingleLineEditor& field, bool focused,
                             float field_width) {
    if (focused) {
      if (std::string shown =
              ComputeSingleLineViewMetrics(tr, field, "", std::max(1.0f, field_width - 12.0f))
                  .displayed_text;
          !shown.empty()) {
        return OverlayLabelRef::Owned(blob, shown);
      }
    }
    return OverlayLabelRef::Direct(field.text());
  };
  const OverlayLabelRef search_ref =
      field_ref(buffer_search.query, fw_vm.search_focused, fw_vm.fw.search_field.w);
  const OverlayLabelRef replace_ref =
      field_ref(buffer_search.replace_text, fw_vm.replace_focused, fw_vm.fw.replace_field.w);
  OverlayLabelRef count_ref;
  if (fw_vm.has_query) {
    const std::size_t offset = blob.size();
    if (fw_vm.has_matches) {
      AppendUnsigned(blob, buffer_search.selected_index + 1);
      blob += "/";
      AppendUnsigned(blob, buffer_search.matches.size());
    } else {
      blob += "0/0";
    }
    count_ref.offset = offset;
    count_ref.length = blob.size() - offset;
  }
  fw_vm.search_display_text = search_ref.Resolve(blob);
  fw_vm.replace_display_text = replace_ref.Resolve(blob);
  fw_vm.count_text = count_ref.Resolve(blob);
}

class ListOverlayBuilder {
 public:
  ListOverlayBuilder(OverlaySurfaceViewModel& out, const ProjectWorkspaceState& project,
                     TextInputSurface current_surface, const SDL_FRect& overlay_rect,
                     const render::TextRenderer& tr)
      : out_(out),
        project_(project),
        overlay_(project.overlay),
        current_surface_(current_surface),
        overlay_rect_(overlay_rect),
        tr_(tr),
        blob_(out.label_storage) {
    row_refs_.clear();
  }

  void Build() {
    total_rows_ = TotalRows();
    out_.list_layout = LayoutOverlayList(overlay_.mode, overlay_rect_, total_rows_, overlay_.scroll_row);
    out_.scroll_row = out_.list_layout.scroll_row;
    out_.total_rows = total_rows_;
    out_.selected_row = static_cast<int>(SelectedIndex());
    row_width_ = out_.list_layout.row_width;
    switch (overlay_.mode) {
      case OverlayMode::CommitPicker:
        CommitPicker();
        break;
      case OverlayMode::QuickPick:
        QuickPick();
        break;
      case OverlayMode::CommandPalette:
        CommandPalette();
        break;
      case OverlayMode::Completion:
        Completion();
        break;
      case OverlayMode::CodeActions:
        CodeActions();
        break;
      case OverlayMode::FileFinder:
      default:
        FileFinder();
        break;
    }
    Resolve();
  }

 private:
  std::size_t TotalRows() const {
    switch (overlay_.mode) {
      case OverlayMode::CommitPicker:
        return overlay_.workflow.compare_picker.matches.size();
      case OverlayMode::QuickPick:
        return overlay_.workflow.quick_pick.matches.size();
      case OverlayMode::CommandPalette:
        return overlay_.workflow.command_palette.matches.size();
      case OverlayMode::Completion:
        return overlay_.workflow.completion.VisibleCount();
      case OverlayMode::CodeActions:
        return overlay_.workflow.code_actions.items.size();
      case OverlayMode::FileFinder:
      default:
        return project_.file_finder.results().size();
    }
  }

  std::size_t SelectedIndex() const {
    switch (overlay_.mode) {
      case OverlayMode::CommitPicker:
        return overlay_.workflow.compare_picker.selected_index;
      case OverlayMode::QuickPick:
        return overlay_.workflow.quick_pick.selected_index;
      case OverlayMode::CommandPalette:
        return overlay_.workflow.command_palette.selected_index;
      case OverlayMode::Completion:
        return overlay_.workflow.completion.selected_index;
      case OverlayMode::CodeActions:
        return overlay_.workflow.code_actions.selected_index;
      case OverlayMode::FileFinder:
      default:
        return project_.file_finder.selected_index();
    }
  }

  template <typename EmitRow>
  void ForVisible(EmitRow&& emit_row) {
    const int visible_rows = out_.list_layout.visible_rows;
    for (int row = 0; row < visible_rows; ++row) {
      const std::size_t item_index =
          static_cast<std::size_t>(out_.scroll_row) + static_cast<std::size_t>(row);
      if (item_index >= total_rows_) {
        break;
      }
      emit_row(item_index);
    }
  }

  void EmitRow(std::string_view label, bool stable) {
    OverlayRowRef row_ref;
    row_ref.primary = AddTruncatedLabel(tr_, blob_, label, row_width_ - 16.0f, stable);
    row_refs_.push_back(row_ref);
  }

  template <typename RowAt>
  void EmitPickerRows(RowAt&& row_at, PickerRowMatch match) {
    ForVisible([&](std::size_t item_index) {
      const PickerRowText text = row_at(item_index);
      OverlayRowRef row_ref;
      if (!text.secondary.empty()) {
        const float primary_room = std::min(tr_.MeasureWidth(text.primary) + 22.0f, row_width_ * 0.5f);
        const float secondary_room = std::max(0.0f, row_width_ - primary_room - 12.0f);
        row_ref.secondary = AddTruncatedLabel(tr_, blob_, text.secondary, secondary_room, true);
        const std::string_view shown = row_ref.secondary.Resolve(blob_);
        row_ref.secondary_width = shown.empty() ? 0.0f : tr_.MeasureWidth(shown) + 12.0f;
      }
      row_ref.kind = text.kind;
      const float label_width = std::max(20.0f, row_width_ - 12.0f - row_ref.secondary_width - out_.kind_width);
      row_ref.primary = AddTruncatedLabel(tr_, blob_, text.primary, label_width, true);
      const std::string_view shown = row_ref.primary.Resolve(blob_);
      AddMatchSpans(row_ref, text.primary, shown, match);
      if (!text.detail.empty()) {
        row_ref.detail_offset = tr_.MeasureWidth(shown) + ui::kGapL;
        if (const float room = label_width - row_ref.detail_offset; room > 0.0f) {
          row_ref.detail = AddTruncatedLabel(tr_, blob_, text.detail, room, true);
        }
      }
      row_refs_.push_back(row_ref);
    });
  }

  void AddMatchSpans(OverlayRowRef& row_ref, std::string_view label, std::string_view shown,
                     PickerRowMatch match) {
    if (match.rule == PickerMatchRule::None || match.folded_query.empty()) {
      return;
    }
    std::vector<PickerMatchSpan>& spans = SpanScratch();
    spans.clear();
    AppendPickerMatchSpans(label, match.folded_query, match.rule, spans);
    const std::size_t kept = util::CommonPrefixBytes(label, shown);
    row_ref.spans_begin = out_.match_spans.size();
    std::size_t drawn_to = 0;
    for (const PickerMatchSpan& span : spans) {
      std::size_t start = std::max<std::size_t>(span.start, drawn_to);
      std::size_t end = std::min<std::size_t>(span.start + span.length, kept);
      if (start >= end) {
        continue;
      }
      while (start > drawn_to && util::IsUtf8ContinuationByte(static_cast<unsigned char>(shown[start]))) {
        --start;
      }
      while (end < kept && util::IsUtf8ContinuationByte(static_cast<unsigned char>(shown[end]))) {
        ++end;
      }
      out_.match_spans.push_back(OverlayMatchSpan{
          .start = static_cast<std::uint32_t>(start),
          .length = static_cast<std::uint32_t>(end - start),
          .x = tr_.MeasureWidth(shown.substr(0, start)),
          .width = tr_.MeasureWidth(shown.substr(start, end - start)),
      });
      drawn_to = end;
    }
    row_ref.spans_count = out_.match_spans.size() - row_ref.spans_begin;
  }

  static std::string_view FoldedQuery(std::string_view query, bool utf8) {
    std::string& folded = FoldScratch();
    if (utf8) {
      util::Utf8CaseFoldInto(query, folded);
    } else {
      util::ToLowerAsciiInto(query, folded);
    }
    return folded;
  }

  static constexpr std::string_view kPickerKeyHints = "Enter choose · Esc cancel";

  void FillPickerChrome(std::string_view mode_name, std::string_view context_label,
                        const editor::SingleLineEditor& query, TextInputSurface surface,
                        std::string_view count, std::string_view note,
                        std::string_view empty_label, bool empty_label_stable) {
    std::string& composed = HeaderScratch();
    composed.assign(count);
    if (!note.empty()) {
      AppendHintSegment(composed, note);
    }
    const float card_inner = std::max(1.0f, overlay_rect_.w - 2.0f * kPickerPad);
    const PickerLayout picker =
        LayoutPicker(overlay_rect_, composed.empty() ? 0.0f : tr_.MeasureWidth(composed));
    if (!composed.empty()) {
      count_ref_ = AddTruncatedLabel(tr_, blob_, composed, picker.count.w, false);
    }
    out_.count_rect = picker.count;
    out_.has_query_field = true;
    out_.query_surface = surface;
    out_.query_field = picker.input;
    const float text_width = std::max(1.0f, picker.input.w - 2.0f * kPickerQueryTextInset);
    query_ref_ = QueryFieldText(tr_, blob_, current_surface_ == surface, query, text_width);
    const std::optional<QuickOpenMode> mode = ShownQuickOpenMode(overlay_);
    const std::string_view typed = query.text();
    const std::string_view prefix =
        typed.substr(0, typed.size() - (mode.has_value() ? QueryAfterQuickOpenPrefix(typed, *mode) : typed).size());
    if (prefix.size() == typed.size()) {
      out_.query_placeholder_offset = prefix.empty() ? 0.0f : tr_.MeasureWidth(prefix);
      composed.assign(mode_name);
      if (!context_label.empty()) {
        AppendHintSegment(composed, context_label);
      }
      AppendHintSegment(composed, kPickerKeyHints);
      placeholder_ref_ = AddTruncatedLabel(tr_, blob_, composed,
                                           std::max(1.0f, text_width - out_.query_placeholder_offset), false);
    }
    if (total_rows_ == 0) {
      empty_ref_ = AddTruncatedLabel(tr_, blob_, empty_label, card_inner, empty_label_stable);
    }
  }

  void CommitPicker() {
    const ComparePickerState& picker = overlay_.workflow.compare_picker;
    std::string& scratch = ComposeScratch();
    scratch = picker.loading ? std::string("Loading history…")
                             : FormatEmptyState("matching revisions");
    FillPickerChrome(picker.title.empty() ? std::string_view("Compare against") : picker.title,
                     picker.context_label, picker.query, TextInputSurface::CommitPicker,
                     picker.summary_line, {}, scratch, false);
    EmitPickerRows([&](std::size_t i) {
      return PickerRowText{.primary = picker.matches[i].primary_label, .secondary = picker.matches[i].secondary_label};
    }, PickerRowMatch{});
  }

  void QuickPick() {
    const QuickPickState& picker = overlay_.workflow.quick_pick;
    std::string& scratch = ComposeScratch();
    scratch = FormatEmptyState("matching " + picker.noun);
    FillPickerChrome(
        picker.title.empty() ? std::string_view("Select Launch Configuration") : picker.title,
        std::string_view{}, picker.query, TextInputSurface::QuickPick, picker.summary_line, {},
        scratch, false);
    const PickerMatchRule rule = picker.kind == QuickPickKind::GoToLine ? PickerMatchRule::None
                                 : picker.server_filtered              ? PickerMatchRule::Fuzzy
                                                                       : PickerMatchRule::Substring;
    EmitPickerRows([&](std::size_t i) {
      return PickerRowText{.primary = picker.matches[i].primary_label, .secondary = picker.matches[i].secondary_label};
    }, PickerRowMatch{.rule = rule, .folded_query = FoldedQuery(QuickPickFilterText(picker), false)});
  }

  void CommandPalette() {
    const CommandPaletteState& palette = overlay_.workflow.command_palette;
    std::string& scratch = ComposeScratch();
    scratch = FormatEmptyState("matching commands");
    FillPickerChrome(palette.title,
                     std::string_view{}, palette.query, TextInputSurface::CommandPalette,
                     palette.summary_line, {}, scratch, false);
    EmitPickerRows([&](std::size_t i) {
      const CommandPaletteItem& item = palette.items[palette.matches[i]];
      return PickerRowText{.primary = item.primary_label, .secondary = item.secondary_label};
    }, PickerRowMatch{.rule = PickerMatchRule::EveryWord,
                      .folded_query = FoldedQuery(CommandPaletteQueryText(palette), false)});
  }

  void Completion() {
    const CompletionSessionState& completion = overlay_.workflow.completion;
    out_.kind_width = tr_.MeasureWidth(kCompletionKindWidest) + ui::kGapM;
    EmitPickerRows([&](std::size_t i) {
      const CompletionSessionItem& item = completion.VisibleItem(i);
      return PickerRowText{.kind = CompletionKindLetter(item.kind),
                           .primary = CompletionLabelName(item.label),
                           .secondary = item.detail};
    }, PickerRowMatch{.rule = PickerMatchRule::Completion, .folded_query = completion.query});
    if (completion.visible.empty()) {
      return;
    }
    const CompletionSessionItem& selected =
        completion.VisibleItem(std::min(completion.selected_index, completion.visible.size() - 1));
    std::string& footer = ComposeScratch();
    footer.assign(util::TrimAsciiWhitespaceView(selected.label));
    AppendHintSegment(footer, FirstSentence(selected.documentation));
    out_.footer_rect = OverlayListFooterRect(overlay_.mode, overlay_rect_);
    footer_ref_ = AddTruncatedLabel(tr_, blob_, footer, out_.footer_rect.w - 2.0f * kOverlayInset, false);
  }

  void CodeActions() {
    const CodeActionSessionState& actions = overlay_.workflow.code_actions;
    if (!actions.error.empty()) {
      error_ref_ = AddTruncatedLabel(tr_, blob_, actions.error, overlay_rect_.w - 36.0f, true);
      out_.error_at_title_row = true;
    }
    ForVisible([&](std::size_t item_index) {
      EmitRow(actions.items[item_index].title, true);
    });
  }

  void FileFinder() {
    const auto& finder = project_.file_finder;
    const auto& results = finder.results();
    std::string& scratch = ComposeScratch();
    scratch.clear();
    AppendFilteredCountSummary(scratch, results.size(), finder.indexed_file_count(), "files");
    const std::string& compare_title = overlay_.workflow.file_finder_compare_title;
    FillPickerChrome(compare_title.empty() ? std::string_view("Go to file")
                                           : std::string_view(compare_title),
                     std::string_view{}, finder.query_state(), TextInputSurface::FileFinder,
                     scratch, ScanIncompleteNote(finder.index_scan_status()),
                     "No matching files", true);
    const std::string_view folded = FoldedQuery(project::SplitFileFinderQuery(finder.query()).path, true);
    const std::size_t slash = folded.rfind('/');
    const std::string_view name_query = slash == std::string_view::npos ? folded : folded.substr(slash + 1);
    EmitPickerRows([&](std::size_t i) {
      const std::string_view path = results[i].path_string;
      const std::size_t split = path.rfind('/');
      if (split == std::string_view::npos) {
        return PickerRowText{.primary = path};
      }
      return PickerRowText{.primary = path.substr(split + 1), .detail = path.substr(0, split)};
    }, PickerRowMatch{.rule = PickerMatchRule::Fuzzy, .folded_query = name_query});
  }

  void Resolve() {
    out_.title = title_ref_.Resolve(blob_);
    out_.query_display_text = query_ref_.Resolve(blob_);
    out_.query_placeholder = placeholder_ref_.Resolve(blob_);
    out_.count_text = count_ref_.Resolve(blob_);
    out_.error_line = error_ref_.Resolve(blob_);
    out_.empty_label = empty_ref_.Resolve(blob_);
    out_.footer = footer_ref_.Resolve(blob_);
    out_.rows.reserve(row_refs_.size());
    for (const OverlayRowRef& row_ref : row_refs_) {
      out_.rows.push_back(OverlayListRowViewModel{
          .kind = row_ref.kind,
          .primary = row_ref.primary.Resolve(blob_),
          .matches = std::span<const OverlayMatchSpan>(out_.match_spans).subspan(row_ref.spans_begin,
                                                                                 row_ref.spans_count),
          .detail = row_ref.detail.Resolve(blob_),
          .detail_offset = row_ref.detail_offset,
          .secondary = row_ref.secondary.Resolve(blob_),
          .secondary_width = row_ref.secondary_width,
      });
    }
  }

  static std::string& ComposeScratch() {
    thread_local std::string scratch;
    return scratch;
  }

  static std::string& HeaderScratch() {
    thread_local std::string scratch;
    return scratch;
  }

  static std::string& FoldScratch() {
    thread_local std::string scratch;
    return scratch;
  }

  static std::vector<PickerMatchSpan>& SpanScratch() {
    thread_local std::vector<PickerMatchSpan> scratch;
    return scratch;
  }

  OverlaySurfaceViewModel& out_;
  const ProjectWorkspaceState& project_;
  const OverlayState& overlay_;
  TextInputSurface current_surface_;
  const SDL_FRect& overlay_rect_;
  const render::TextRenderer& tr_;
  std::string& blob_;
  std::size_t total_rows_ = 0;
  float row_width_ = 0.0f;
  OverlayLabelRef title_ref_;
  OverlayLabelRef query_ref_;
  OverlayLabelRef placeholder_ref_;
  OverlayLabelRef count_ref_;
  OverlayLabelRef error_ref_;
  OverlayLabelRef empty_ref_;
  OverlayLabelRef footer_ref_;
  static thread_local std::vector<OverlayRowRef> row_refs_;
};

thread_local std::vector<OverlayRowRef> ListOverlayBuilder::row_refs_;

}

void RenderViewModelBuilder::BuildOverlaySurfaceInto(OverlaySurfaceViewModel& out,
                                                     const WorkspaceLayout& layout,
                                                     const SDL_FRect& overlay_rect,
                                                     const render::TextRenderer& tr) const {
  const OverlayState& overlay = context_.current_project_state.overlay;
  const TextInputSurface current_surface = context_.text_input.active_surface;

  out.visible = overlay.visible;
  out.mode = overlay.mode;
  out.current_surface = current_surface;
  out.scroll_row = overlay.scroll_row;
  out.buffer_search_query_text = overlay.workflow.buffer_search.query.text();
  out.caret_anchored = OverlayIsCaretPopup(overlay.mode);
  out.overlay_rect = overlay_rect;
  out.total_rows = 0;
  out.selected_row = 0;
  out.title = {};
  out.has_query_field = false;
  out.query_surface = TextInputSurface::None;
  out.query_field = {};
  out.query_display_text = {};
  out.query_placeholder = {};
  out.query_placeholder_offset = 0.0f;
  out.count_rect = {};
  out.count_text = {};
  out.error_line = {};
  out.error_at_title_row = false;
  out.empty_label = {};
  out.kind_width = 0.0f;
  out.footer_rect = {};
  out.footer = {};
  out.rows.clear();
  out.match_spans.clear();
  out.label_storage.clear();
  out.find_widget = OverlayFindWidgetViewModel{};
  if (!out.visible) {
    out.list_layout = ScrollableListLayout{};
    return;
  }
  if (overlay.mode == OverlayMode::BufferSearch || overlay.mode == OverlayMode::BufferReplace) {
    BuildFindWidgetInto(out.find_widget, out.label_storage, overlay.workflow.buffer_search,
                        overlay.mode == OverlayMode::BufferReplace, current_surface,
                        FocusedGroupSurface(layout, context_.current_project_state.editor_split,
                                            context_.current_project_state.clamped_focused_group_index()),
                        tr);
    out.list_layout = ScrollableListLayout{};
    return;
  }
  ListOverlayBuilder(out, context_.current_project_state, current_surface, overlay_rect, tr)
      .Build();
}

TextInputSurfaceViewModel RenderViewModelBuilder::BuildTextInputSurface() const {
  return TextInputSurfaceViewModel{
      .current_surface = context_.text_input.active_surface,
      .prompt_input = &context_.prompts.surface.input,
      .buffer_search_query = &context_.current_project_state.overlay.workflow.buffer_search.query,
      .buffer_search_replace =
          &context_.current_project_state.overlay.workflow.buffer_search.replace_text,
      .project_search_edit_buffer =
          &context_.current_project_state.overlay.workflow.project_search.edit_buffer,
      .commit_picker_query = &context_.current_project_state.overlay.workflow.compare_picker.query,
      .quick_pick_query =
          &context_.current_project_state.overlay.workflow.quick_pick.query,
      .command_palette_query =
          &context_.current_project_state.overlay.workflow.command_palette.query,
      .file_finder_query = &context_.current_project_state.file_finder.query_state(),
  };
}

SidebarSurfaceViewModel RenderViewModelBuilder::BuildSidebarSurface() const {
  const auto& project_search = context_.current_project_state.overlay.workflow.project_search;
  const bool editing_query =
      project_search.editing && project_search.edit_field == ProjectSearchEditField::Query;
  const bool editing_replace =
      project_search.editing && project_search.edit_field == ProjectSearchEditField::Replace;
  const std::string_view query_text =
      editing_query ? project_search.edit_buffer.text() : project_search.query.text();
  const std::string_view replace_text =
      editing_replace ? project_search.edit_buffer.text() : project_search.replace_text.text();

  constexpr std::string_view kQueryPlaceholder = "Search in project";
  constexpr std::string_view kReplacePlaceholder = "Replace in project";
  const std::string_view query_fallback_text =
      query_text.empty() ? kQueryPlaceholder : query_text;
  const std::string_view replace_fallback_text =
      replace_text.empty() ? kReplacePlaceholder : replace_text;

  constexpr std::string_view kIncludePlaceholder = "files to include";
  constexpr std::string_view kExcludePlaceholder = "files to exclude";
  const std::string_view include_text =
      project_search.editing && project_search.edit_field == ProjectSearchEditField::Include
          ? project_search.edit_buffer.text()
          : project_search.include_globs.text();
  const std::string_view exclude_text =
      project_search.editing && project_search.edit_field == ProjectSearchEditField::Exclude
          ? project_search.edit_buffer.text()
          : project_search.exclude_globs.text();
  const std::string_view include_fallback_text =
      include_text.empty() ? kIncludePlaceholder : include_text;
  const std::string_view exclude_fallback_text =
      exclude_text.empty() ? kExcludePlaceholder : exclude_text;

  const SidebarMode mode = SidebarModeFromViewId(context_.current_project_state.sidebar.view_id);
  const std::string_view project_search_status_text =
      mode == SidebarMode::Search ? CachedProjectSearchStatus(project_search) : std::string_view{};
  const std::string_view project_search_empty_text =
      mode == SidebarMode::Search && project_search.results.empty()
          ? CachedProjectSearchEmptyText(project_search)
          : std::string_view{};
  std::shared_ptr<const GitSidebarPresentation> git_presentation;
  const GitSidebarViewModel* git_sidebar = nullptr;
  const std::vector<GitSidebarLine>* git_sidebar_lines = nullptr;
  if (mode == SidebarMode::Git && context_.current_project_state.sidebar.visible) {
    git_presentation = SharedGitSidebarPresentation(context_.current_project_state.sidebar.git,
                                                    context_.current_project_state.root,
                                                    context_.current_project_state.branch_review);
    git_sidebar = &git_presentation->view_model;
    git_sidebar_lines = &git_presentation->lines;
  }

  return SidebarSurfaceViewModel{
      .visible = context_.current_project_state.sidebar.visible,
      .mode = mode,
      .scroll_row = context_.current_project_state.sidebar.scroll_row,
      .project_search_editing =
          context_.current_project_state.overlay.workflow.project_search.editing,
      .query_fallback_text = query_fallback_text,
      .replace_fallback_text = replace_fallback_text,
      .include_fallback_text = include_fallback_text,
      .exclude_fallback_text = exclude_fallback_text,
      .project_search_scope_expanded = project_search.scope_expanded,
      .project_search_status_text = project_search_status_text,
      .project_search_empty_text = project_search_empty_text,
      .git_presentation = std::move(git_presentation),
      .git_sidebar = git_sidebar,
      .git_sidebar_lines = git_sidebar_lines,
      .commit_field_owns_caret =
          context_.text_input.active_surface == TextInputSurface::CommitSubject ||
          context_.text_input.active_surface == TextInputSurface::CommitBody,
      .project_state = const_cast<ProjectWorkspaceState*>(&context_.current_project_state),
  };
}

DebugPaneSurfaceViewModel RenderViewModelBuilder::BuildDebugPaneSurface() const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  const DebugPaneState& pane = state.debug_pane;
  return DebugPaneSurfaceViewModel{
      .visible = pane.visible,
      .mode = pane.mode,
      .focus = state.surface.focus,
      .execution = &state.debug_execution,
      .variables = &state.debug_variables,
      .watch = &state.debug_watch,
      .breakpoints = &state.debug_breakpoints_panel,
      .breakpoints_selected_row = pane.breakpoints_selected_row,
  };
}

void RenderViewModelBuilder::BuildEditorInsetGaps(editor::EditorViewModel& out,
                                                  const editor::TextViewport& viewport,
                                                  std::size_t visible_rows,
                                                  editor::InsetGapFeatureFlags inset_flags,
                                                  float line_height) const {
  out.code_lens_above = inset_flags.code_lens_above;
  const auto* pres = context_.current_project_state.plugin_presentation_if_present();
  if (pres == nullptr) {
    out.row_gaps = {};
    out.row_gap_contents = {};
    return;
  }
  editor::InsetGapOptions gap_options{.inline_surfaces = inset_flags.inline_surfaces,
                                      .code_lens_above = inset_flags.code_lens_above,
                                      .code_lens_height = line_height};
  thread_local editor::GhostTextInset ghost_inset;
  if (inset_flags.ghost_text && pres->ghost_text.has_value() &&
      !pres->ghost_text->lines.empty() &&
      util::SamePathNormalized(viewport.path(), pres->ghost_text->path)) {
    const auto& ghost = *pres->ghost_text;
    const std::size_t vrow = viewport.VisualRowForLine(ghost.anchor_line);
    if (editor::VisualRowInWindow(vrow, viewport.scroll_line(), visible_rows,
                                  viewport.visual_line_count())) {
      out.ghost_text_tail = editor::EditorViewModel::GhostTextTail{vrow, ghost.lines.front()};
      if (ghost.lines.size() > 1) {
        ghost_inset.below_lines = std::span<const std::string>(ghost.lines).subspan(1);
        gap_options.ghost_anchor_line = ghost.anchor_line;
        gap_options.ghost_height = static_cast<float>(ghost.lines.size() - 1) * line_height;
        gap_options.ghost_content = &ghost_inset;
      }
    }
  }

  thread_local std::vector<editor::RowGap> gaps;
  thread_local std::vector<editor::RowGapContent> contents;
  editor::BuildRowGapsForWindow(pres->surfaces, pres->decorations, viewport, visible_rows,
                                gap_options, gaps, contents);
  out.row_gaps = std::span<const editor::RowGap>(gaps.data(), gaps.size());
  out.row_gap_contents = std::span<const editor::RowGapContent>(contents.data(), contents.size());
}

std::span<const std::size_t> RenderViewModelBuilder::StickyScrollLines(
    const editor::TextViewport& viewport,
    const editor::FoldingModel* folding_model,
    bool sticky_scroll_enabled,
    int sticky_max_depth,
    std::size_t pane_rows) {
  if (!sticky_scroll_enabled || folding_model == nullptr || folding_model->resolved_ranges().empty()) {
    return {};
  }
  const std::uintptr_t viewport_key = reinterpret_cast<std::uintptr_t>(&viewport);
  const std::size_t scroll_line = viewport.scroll_line();
  const std::uint64_t fold_revision = folding_model->revision();
  const std::size_t visual_lines = viewport.visual_line_count();
  const bool cache_hit = g_sticky_scroll_cache.viewport == viewport_key &&
                         g_sticky_scroll_cache.scroll_line == scroll_line &&
                         g_sticky_scroll_cache.pane_rows == pane_rows &&
                         g_sticky_scroll_cache.visual_lines == visual_lines &&
                         g_sticky_scroll_cache.fold_revision == fold_revision &&
                         g_sticky_scroll_cache.enabled == sticky_scroll_enabled &&
                         g_sticky_scroll_cache.max_depth == sticky_max_depth;
  if (!cache_hit) {
    ++g_sticky_scroll_misses;
    g_sticky_scroll_cache.viewport = viewport_key;
    g_sticky_scroll_cache.scroll_line = scroll_line;
    g_sticky_scroll_cache.pane_rows = pane_rows;
    g_sticky_scroll_cache.visual_lines = visual_lines;
    g_sticky_scroll_cache.fold_revision = fold_revision;
    g_sticky_scroll_cache.enabled = sticky_scroll_enabled;
    g_sticky_scroll_cache.max_depth = sticky_max_depth;
    ComputeStickyScrollLinesUncached(viewport, folding_model, sticky_scroll_enabled, sticky_max_depth, pane_rows,
                                     g_sticky_scroll_cache.lines);
  } else {
    ++g_sticky_scroll_hits;
  }
  return std::span<const std::size_t>(g_sticky_scroll_cache.lines);
}

void RenderViewModelBuilder::BuildEditorViewModelInto(
    editor::EditorViewModel& out,
    const editor::TextViewport& viewport,
    std::size_t visible_rows,
    const editor::FoldingModel* folding_model,
    bool occurrences_highlight_enabled,
    bool occurrences_case_sensitive,
    bool sticky_scroll_enabled,
    int sticky_max_depth,
    bool render_whitespace_enabled,
    bool debug_enabled,
    const editor::BreakpointStore* breakpoints,
    const DebugExecutionView* debug_execution,
    editor::InsetGapFeatureFlags inset_flags,
    float line_height) const {
  util::AddPerformanceCounter(util::PerfCounterId::RenderBuildEditorViewModelCalls);
  out.fold_gutter_marks.clear();
  out.breakpoint_gutter_marks.clear();
  out.execution_line_index.reset();
  out.sticky_lines = {};
  out.occurrence_ranges = {};
  out.row_gaps = {};
  out.row_gap_contents = {};
  out.ghost_text_tail.reset();
  out.whitespace_glyph_runs.clear();
  out.whitespace_row_offsets.clear();

  out.code_lens_above = false;
  {
    util::PerformanceTrace::Scope insets_scope("RenderViewModelBuilder::Editor::InsetGaps");
    BuildEditorInsetGaps(out, viewport, visible_rows, inset_flags, line_height);
  }

  {
  util::PerformanceTrace::Scope gutter_scope("RenderViewModelBuilder::Editor::GutterMarks");
  if (folding_model != nullptr && !folding_model->resolved_ranges().empty()) {
    out.fold_gutter_marks.reserve(visible_rows);
    for (std::size_t row = 0; row < visible_rows; ++row) {
      const std::size_t visual_row_index = viewport.scroll_line() + row;
      if (visual_row_index >= viewport.visual_line_count()) {
        break;
      }
      const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
      if (viewport.soft_wrap() && row_meta.visual_start != 0) {
        continue;
      }
      if (!folding_model->FoldStartingAt(row_meta.line_index).has_value()) {
        continue;
      }
      out.fold_gutter_marks.push_back(editor::FoldGutterMark{
          .line_index = row_meta.line_index,
          .visual_row_index = visual_row_index,
          .collapsed = folding_model->IsCollapsedAtOpener(row_meta.line_index),
      });
    }
  }

  if (debug_enabled && breakpoints != nullptr && !viewport.is_placeholder()) {
    if (const std::vector<editor::Breakpoint>* file =
            breakpoints->FindByPathKey(viewport.path_key());
        file != nullptr && !file->empty()) {
      out.breakpoint_gutter_marks.reserve(file->size());
      for (std::size_t row = 0; row < visible_rows; ++row) {
        const std::size_t visual_row_index = viewport.scroll_line() + row;
        if (visual_row_index >= viewport.visual_line_count()) {
          break;
        }
        const auto row_meta = viewport.WrappedVisualRowLayout(visual_row_index);
        if (viewport.soft_wrap() && row_meta.visual_start != 0) {
          continue;
        }
        const auto bp = std::lower_bound(
            file->begin(), file->end(), row_meta.line_index,
            [](const editor::Breakpoint& b, std::size_t line) { return b.line < line; });
        if (bp == file->end() || bp->line != row_meta.line_index) {
          continue;
        }
        out.breakpoint_gutter_marks.push_back(editor::BreakpointGutterMark{
            .line_index = row_meta.line_index,
            .visual_row_index = visual_row_index,
            .enabled = bp->enabled,
            .verified = bp->verified,
            .has_condition = bp->condition.has_value() || bp->hit_condition.has_value(),
            .is_logpoint = bp->log_message.has_value(),
        });
      }
    }
  }

  if (debug_enabled && debug_execution != nullptr && debug_execution->HasLocation() &&
      !viewport.is_placeholder()) {
    if (util::SamePathNormalized(viewport.path(), debug_execution->FocusedPath())) {
      out.execution_line_index = debug_execution->FocusedLine();
    }
  }

  }

  {
    util::PerformanceTrace::Scope sticky_scope("RenderViewModelBuilder::Editor::StickyLines");
    out.sticky_lines = StickyScrollLines(viewport, folding_model, sticky_scroll_enabled, sticky_max_depth,
                                         viewport.visible_lines() + viewport.sticky_band_rows());
  }

  if (render_whitespace_enabled && !viewport.is_placeholder()) {
    util::PerformanceTrace::Scope ws_scope("RenderViewModelBuilder::Editor::Whitespace");
    CollectWhitespaceGlyphRuns(viewport, visible_rows, &out.whitespace_glyph_runs,
                                &out.whitespace_row_offsets);
  }

  if (!occurrences_highlight_enabled || viewport.is_placeholder()) {
    return;
  }
  out.occurrence_ranges = OccurrenceRanges(viewport, visible_rows, occurrences_case_sensitive);
}

std::span<const editor::OccurrenceRange> RenderViewModelBuilder::OccurrenceRanges(
    const editor::TextViewport& viewport, std::size_t visible_rows, bool occurrences_case_sensitive) const {
  util::PerformanceTrace::Scope occurrences_scope(
      "RenderViewModelBuilder::Editor::Occurrences");

  if (viewport.CaretIsFromActiveTextEdit() && !viewport.selection_range().has_value()) {
    return {};
  }

  const ProjectWorkspaceState::SemanticOccurrenceHighlights& semantic =
      context_.current_project_state.semantic_occurrences;
  if (semantic.CoversCaret(viewport.path(), viewport.document_identity(), viewport.content_revision(),
                           viewport.cursor_line(),
                           viewport.cursor_column())) {
    return std::span<const editor::OccurrenceRange>(semantic.ranges);
  }

  const std::uintptr_t viewport_key = reinterpret_cast<std::uintptr_t>(&viewport);

  const bool seed_cache_hit =
      OccurrenceSeedCacheMatches(viewport, viewport_key, occurrences_case_sensitive);
  if (!seed_cache_hit) {
    ++g_occurrence_seed_misses;
    RefillOccurrenceSeedCache(viewport, viewport_key, occurrences_case_sensitive);
  } else {
    ++g_occurrence_seed_hits;
  }

  if (!g_occurrence_seed_cache.has_seed) {
    return {};
  }

  const auto& seed_cache = g_occurrence_seed_cache;

  bool scan_hit = OccurrenceScanCacheMatches(viewport, viewport_key, visible_rows,
                                             seed_cache.needle);
  if (!scan_hit) {
    ++g_occurrence_scan_misses;
    RefillOccurrenceScanCache(viewport,
                              viewport_key,
                              visible_rows,
                              seed_cache.seed_line,
                              seed_cache.seed_start,
                              seed_cache.seed_end,
                              seed_cache.needle,
                              seed_cache.lowered_needle,
                              occurrences_case_sensitive);
  } else {
    ++g_occurrence_scan_hits;
  }

  return std::span<const editor::OccurrenceRange>(g_occurrence_scan_cache.ranges);
}

editor::EditorViewModel RenderViewModelBuilder::BuildEditorViewModel(
    const editor::TextViewport& viewport,
    std::size_t visible_rows,
    const editor::FoldingModel* folding_model,
    bool occurrences_highlight_enabled,
    bool occurrences_case_sensitive,
    bool sticky_scroll_enabled,
    int sticky_max_depth,
    bool render_whitespace_enabled) const {
  editor::EditorViewModel vm;
  BuildEditorViewModelInto(vm,
                           viewport,
                           visible_rows,
                           folding_model,
                           occurrences_highlight_enabled,
                           occurrences_case_sensitive,
                           sticky_scroll_enabled,
                           sticky_max_depth,
                           render_whitespace_enabled);
  return vm;
}

BottomPanelSurfaceViewModel RenderViewModelBuilder::BuildBottomPanelSurface() const {
  const TabDragState& drag = context_.interaction_state.tab_drag;
  const TabSlideState& slide = context_.interaction_state.tab_slide;
  const std::span<const float> panel_offsets = slide.OffsetsFor(TabDragKind::Terminal, 0);
  const bool sliding = !panel_offsets.empty();
  const PanelState& panel = context_.current_project_state.panel;
  const editor::SurfaceContent* plugin_surface = nullptr;
  if (panel.content == PanelContentKind::PluginSurface) {
    if (const auto* pres = context_.current_project_state.plugin_presentation_if_present();
        pres != nullptr) {
      plugin_surface = pres->surfaces.Find(panel.surface_owner, panel.surface_id);
    }
  }
  std::string_view empty_label;
  if (panel.content == PanelContentKind::Terminal) {
    empty_label = "No terminal session — use + on the tab strip, or Terminal › New Terminal.";
  } else if (panel.content == PanelContentKind::Output) {
    empty_label = "No output yet — this channel fills in as tools run.";
  }
  return BottomPanelSurfaceViewModel{
      .content = panel.content,
      .height = panel.height,
      .output_channel_id = panel.output.channel_id,
      .project_root = &context_.current_project_state.root,
      .focus = context_.current_project_state.surface.focus,
      .tab_drag =
          BottomPanelTabDragViewModel{
              .active = drag.dragging && drag.kind == TabDragKind::Terminal,
              .source_index = drag.source_index,
              .pointer_x = drag.pointer_x,
              .grab_offset_x = drag.grab_offset_x,
              .sliding = sliding,
              .offsets = panel_offsets,
          },
      .plugin_surface = plugin_surface,
      .plugin_surface_scroll_y = static_cast<float>(panel.surface_scroll_y),
      .empty_label = empty_label,
  };
}

HoverPopupViewModel RenderViewModelBuilder::BuildHoverPopup(bool has_active_target,
                                                           bool modal_open) const {
  const OverlayState& overlay = context_.current_project_state.overlay;
  bool list_overlay = false;
  if (overlay.visible) {
    switch (overlay.mode) {
      case OverlayMode::FileFinder:
      case OverlayMode::CommitPicker:
      case OverlayMode::QuickPick:
      case OverlayMode::CommandPalette:
      case OverlayMode::Completion:
      case OverlayMode::CodeActions:
        list_overlay = true;
        break;
      case OverlayMode::BufferSearch:
      case OverlayMode::BufferReplace:
        break;
    }
  }
  const bool covered = modal_open || list_overlay || context_.prompts.surface_visible ||
                       context_.prompts.dirty_visible;
  return HoverPopupViewModel{
      .visible = has_active_target && !covered,
      .has_active_target = has_active_target,
  };
}

HoverTargetsViewModel RenderViewModelBuilder::BuildHoverTargets(bool debug_hover_enabled) const {
  const auto* pres = context_.current_project_state.plugin_presentation_if_present();
  return HoverTargetsViewModel{
      .hover_enabled = true,
      .diagnostics_store = &context_.current_project_state.diagnostics_store,
      .decoration_store = pres != nullptr ? &pres->decorations : nullptr,
      .debug_execution =
          debug_hover_enabled ? &context_.current_project_state.debug_execution : nullptr,
      .debug_hover = debug_hover_enabled ? &context_.current_project_state.debug_hover : nullptr,
  };
}

NotificationsViewModel RenderViewModelBuilder::BuildNotifications(
    const NotificationService& service,
    const SDL_FRect& status_bar,
    const render::TextRenderer& text_renderer) const {
  NotificationsViewModel vm;
  const auto& active = service.Active();
  const float line_height = text_renderer.LineHeight();
  const float budget = NotificationToastTextBudget(status_bar.w);
  float bottom = NotificationStackBottom(status_bar);
  for (std::size_t stack_position = 0;
       stack_position < active.size() && vm.entries.size() < vm.entries.capacity();
       ++stack_position) {
    const std::size_t index = active.size() - 1 - stack_position;
    const NotificationService::Notification& notification = active[index];
    NotificationEntryViewModel entry{
        .index = index,
        .tone = notification.tone,
        .message = notification.message,
        .progress = notification.progress.has_value()
                        ? std::optional<float>(std::clamp(*notification.progress, 0.0f, 1.0f))
                        : std::nullopt,
        .focused = notification.focused,
    };

    const std::size_t button_count = notification.actions.size();
    float buttons_width = 0.0f;
    std::array<float, NotificationService::MaxActions()> label_widths{};
    if (button_count > 0) {
      const float gaps = kNotificationButtonGap * static_cast<float>(button_count - 1);
      const float share = std::max(
          0.0f, (budget - gaps) / static_cast<float>(button_count) - kNotificationButtonPadX * 2.0f);
      for (std::size_t i = 0; i < button_count; ++i) {
        label_widths[i] = std::min(text_renderer.MeasureWidth(notification.actions[i].label), share);
        buttons_width += label_widths[i] + kNotificationButtonPadX * 2.0f;
      }
      buttons_width += gaps;
    }
    const float message_width = text_renderer.MeasureWidth(notification.message);
    const float content_width = std::max(message_width, buttons_width);
    std::string_view rest = notification.message;
    while (!rest.empty() && entry.lines.size() + 1 < entry.lines.capacity() &&
           text_renderer.MeasureWidth(rest) > budget) {
      std::size_t cut = 0;
      for (std::size_t space = rest.find(' '); space != std::string_view::npos;
           space = rest.find(' ', space + 1)) {
        if (text_renderer.MeasureWidth(rest.substr(0, space)) > budget) {
          break;
        }
        cut = space;
      }
      if (cut == 0) {
        break;
      }
      entry.lines.push_back(rest.substr(0, cut));
      rest.remove_prefix(cut + 1);
    }
    if (!rest.empty() || entry.lines.empty()) {
      entry.lines.push_back(rest);
    }
    entry.layout = NotificationToastLayoutAt(status_bar, line_height, bottom, content_width,
                                             button_count > 0, entry.lines.size());

    float x = entry.layout.buttons.x + entry.layout.buttons.w - buttons_width;
    for (std::size_t i = 0; i < button_count; ++i) {
      const float width = label_widths[i] + kNotificationButtonPadX * 2.0f;
      entry.buttons.push_back(NotificationButtonViewModel{
          .label = notification.actions[i].label,
          .label_width = label_widths[i],
          .rect = SDL_FRect{x, entry.layout.buttons.y, width, entry.layout.buttons.h},
          .hovered = notification.hovered_action == i,
          .focused = notification.focused_action == i,
      });
      x += width + kNotificationButtonGap;
    }

    bottom = entry.layout.rect.y - kNotificationToastGap;
    vm.entries.push_back(entry);
  }
  return vm;
}

std::optional<NotificationHit> NotificationHitAt(const NotificationsViewModel& vm, float x,
                                                 float y) {
  const auto contains = [x, y](const SDL_FRect& rect) {
    return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
  };
  for (const NotificationEntryViewModel& entry : vm.entries) {
    if (!contains(entry.layout.rect)) {
      continue;
    }
    NotificationHit hit{.index = entry.index};
    for (std::size_t i = 0; i < entry.buttons.size(); ++i) {
      if (contains(entry.buttons[i].rect)) {
        hit.action = i;
        break;
      }
    }
    return hit;
  }
  return std::nullopt;
}

namespace {

std::string PathLeafName(const std::filesystem::path& path) {
  std::filesystem::path leaf = path;
  if (!leaf.has_filename() && leaf.has_parent_path()) {
    leaf = leaf.parent_path();
  }
  std::string name = leaf.filename().string();
  return name.empty() ? path.string() : name;
}

std::vector<editor::WelcomeRecent> BuildRecentFileRows(const std::filesystem::path& project_root,
                                                       std::span<const std::filesystem::path> paths) {
  std::vector<editor::WelcomeRecent> rows;
  rows.reserve(paths.size());
  for (const std::filesystem::path& path : paths) {
    if (path.empty()) {
      continue;
    }
    const std::filesystem::path folder = std::filesystem::path(RelativePathLabel(project_root, path)).parent_path();
    rows.push_back(editor::WelcomeRecent{
        .name = PathLeafName(path),
        .path_display = folder.generic_string(),
        .path = path,
    });
  }
  return rows;
}

std::vector<editor::WelcomeRecent> BuildRecentProjectRows(std::span<const project::ProjectId> ids) {
  std::vector<editor::WelcomeRecent> rows;
  rows.reserve(ids.size());
  for (const project::ProjectId& id : ids) {
    if (id.empty()) {
      continue;
    }
    rows.push_back(editor::WelcomeRecent{
        .name = id.Label(),
        .path_display = id.Location(),
        .path = id.IoRoot(),
        .remote_folder = id.IsRemote() ? id.Location() : std::string(),
    });
  }
  return rows;
}

std::string LabelWithChord(std::string label, ActionId id) {
  if (const ActionSpec* spec = FindWorkspaceActionSpec(id);
      spec != nullptr && !spec->accelerator.empty()) {
    label += "  (" + std::string(spec->accelerator) + ")";
  }
  return label;
}

}

const editor::WelcomeViewModel& RenderViewModelBuilder::BuildWelcomeView(
    const RecentsService& recents) const {
  const std::filesystem::path& cache_root = context_.current_project_state.root;
  const std::uint64_t recents_instance = recents.instance_id();
  const std::uint64_t recents_revision = recents.revision();
  const std::uint64_t remote_revision = context_.current_project_state.remote_status_revision;
  if (g_welcome_view_cache.valid && g_welcome_view_cache.recents_instance == recents_instance &&
      g_welcome_view_cache.recents_revision == recents_revision &&
      g_welcome_view_cache.remote_revision == remote_revision && g_welcome_view_cache.root == cache_root) {
    ++g_welcome_view_hits;
    return g_welcome_view_cache.model;
  }
  ++g_welcome_view_misses;
  g_welcome_view_cache.valid = true;
  g_welcome_view_cache.recents_instance = recents_instance;
  g_welcome_view_cache.recents_revision = recents_revision;
  g_welcome_view_cache.remote_revision = remote_revision;
  g_welcome_view_cache.root = cache_root;
  editor::WelcomeViewModel& vm = g_welcome_view_cache.model;
  vm = editor::WelcomeViewModel{};
  thread_local std::uint64_t generation = 0;
  vm.generation = ++generation;
  vm.shortcuts_heading = "Keyboard Shortcuts";

  static constexpr std::array<ActionId, 9> kWelcomeShortcutActions = {
      ActionId::OpenCommandPalette, ActionId::Files,    ActionId::ProjectSearch,
      ActionId::Search,             ActionId::Save,     ActionId::SidebarToggle,
      ActionId::OpenSettings,       ActionId::CloseActiveTab,
      ActionId::AddCursorAtNextMatch,
  };
  for (ActionId id : kWelcomeShortcutActions) {
    const ActionSpec* spec = FindWorkspaceActionSpec(id);
    if (spec == nullptr || spec->accelerator.empty() || spec->label.empty()) {
      continue;
    }
    vm.shortcuts.push_back(editor::WelcomeShortcut{
        .keys = std::string(spec->accelerator),
        .label = std::string(spec->label),
    });
  }

  const std::filesystem::path& root = context_.current_project_state.root;
  if (root.empty()) {
    vm.kind = editor::WelcomeKind::NoProject;
    vm.title = "Welcome to microide";
    vm.subtitle = "Open a folder to start, or pick up where you left off.";
    vm.start_heading = "Start";
    vm.recents_heading = "Recent";
    vm.empty_recents_label = "No recent projects yet.";
    vm.open_folder_label = LabelWithChord("Open Folder…", ActionId::ProjectOpen);
    vm.open_remote_folder_label = LabelWithChord("Open Folder on Host…", ActionId::RemoteOpenFolder);
    vm.recent_projects = BuildRecentProjectRows(recents.ExistingRecentProjects());
    return vm;
  }

  vm.kind = editor::WelcomeKind::ProjectHome;
  vm.title = context_.current_project_state.id.Label();
  vm.subtitle = "Open a file, or jump back into a recent one.";
  vm.actions_heading = "Actions";
  vm.recent_files_heading = "Recent files";
  vm.empty_recent_files_label = "No files opened in this project yet.";
  vm.new_file_label = LabelWithChord("New File", ActionId::Tab);
  vm.open_file_label = LabelWithChord("Open File…", ActionId::Open);
  vm.find_in_project_label = LabelWithChord("Find in Project…", ActionId::ProjectSearch);
  vm.recent_files =
      BuildRecentFileRows(root, recents.ExistingRecentFilesFor(root, editor::kWelcomeRecentFileLimit));
  vm.remote = context_.current_project_state.remote_status;
  vm.retry_label = "Retry";
  return vm;
}

StatusBarViewModel RenderViewModelBuilder::BuildStatusBar(const WorkspaceLayout& layout,
                                                          const StatusBarService& service) const {
  StatusBarViewModel vm;
  vm.visible = layout.status_bar.w > 0.0f && layout.status_bar.h > 0.0f;
  vm.rect = layout.status_bar;
  vm.layout_mode = layout.layout_mode;
  if (!vm.visible) {
    return vm;
  }
  const auto& snapshot = service.Snapshot();
  const auto add_segment = [&](StatusBarSegmentId id, StatusBarSegmentList& target) {
    const auto& seg = snapshot[static_cast<std::size_t>(id)];
    if (!seg.visible || seg.text.empty()) {
      return;
    }
    StatusBarSegmentViewModel& segment = target.emplace_back(StatusBarSegmentViewModel{
        .id = id,
        .text = seg.text,
        .tooltip = seg.tooltip,
        .clickable = seg.clickable(),
        .command = seg.command,
        .command_arg = seg.command_arg,
        .menu = seg.menu,
        .tone = seg.tone,
        .dirty = seg.dirty,
    });
    if (seg.run_count == 0) {
      segment.runs.push_back(StatusRunView{.text = seg.text});
      return;
    }
    for (std::size_t i = 0; i < seg.run_count && i < kMaxStatusRuns; ++i) {
      segment.runs.push_back(
          StatusRunView{.glyph = seg.runs[i].glyph, .tone = seg.runs[i].tone, .text = seg.runs[i].text});
    }
  };
  add_segment(StatusBarSegmentId::Remote, vm.left_segments);
  add_segment(StatusBarSegmentId::Branch, vm.left_segments);
  add_segment(StatusBarSegmentId::Worktrees, vm.left_segments);
  add_segment(StatusBarSegmentId::StartupMode, vm.left_segments);
  add_segment(StatusBarSegmentId::Language, vm.left_segments);
  add_segment(StatusBarSegmentId::Indent, vm.left_segments);
  add_segment(StatusBarSegmentId::Encoding, vm.left_segments);
  add_segment(StatusBarSegmentId::LineEnding, vm.left_segments);
  add_segment(StatusBarSegmentId::Message, vm.right_segments);
  add_segment(StatusBarSegmentId::LineColumn, vm.right_segments);
  add_segment(StatusBarSegmentId::Problems, vm.right_segments);
  add_segment(StatusBarSegmentId::Lsp, vm.right_segments);
  return vm;
}

namespace {

constexpr float kSettingsPad = ui::kGapL;
constexpr float kSettingsHeaderH = 38.0f;
constexpr float kSettingsFilterH = 26.0f;
constexpr float kSettingsFilterTextInset = ui::kGapM;
constexpr float kSettingsCatRowH = 28.0f;
constexpr float kSettingsRowPadTop = 6.0f;
constexpr float kSettingsRowPadBottom = ui::kGapM;
constexpr float kSettingsScrollbarMargin = ui::kGapL + ui::kGapS;
constexpr float kSettingsHelpPadX = ui::kGapL;
constexpr float kSettingsHelpPadRight = ui::kGapL;
constexpr float kSettingsHelpPadY = ui::kGapL;
constexpr float kSettingsHelpColumnGap = ui::kGapL;
constexpr float kSettingsHelpEntryGap = ui::kGapM;
constexpr float kSettingsFooterH = 24.0f;
constexpr float kSettingsBtnW = 24.0f;
constexpr float kSettingsBtnH = 22.0f;
constexpr float kSettingsValueSlotW = 100.0f;
constexpr float kSettingsSegW = 132.0f;
constexpr float kSettingsTextEditW = 180.0f;
constexpr float kSettingsCheckBox = 18.0f;

std::string_view SettingsSectionSubtitle(std::string_view category) {
  if (category == "Editor") return "Text editing, indentation, saving, and fonts";
  if (category == "Appearance") return "Theme, interface scale, layout, and chrome";
  if (category == "Terminal") return "Integrated terminal shell and appearance";
  if (category == "Diagnostics") return "How problems are surfaced";
  if (category == "LSP") return "Language server features and capabilities";
  if (category == "Debugger") return "Debug adapter integration";
  if (category == "Plugins") return "Installed plugins and their toggles";
  if (category == "Control") return "External control channel for automation";
  if (category == "Workspace") return "Project files, sessions, and tabs";
  if (category == "Sidebar") return "Sidebar appearance";
  if (category == "General") return "Miscellaneous settings";
  return {};
}

std::string_view SettingsSubsectionLabel(std::string_view group) {
  const std::size_t arrow = group.find(" → ");
  if (arrow == std::string_view::npos) {
    return {};
  }
  return group.substr(arrow + std::string_view(" → ").size());
}
constexpr float kSettingsControlGap = ui::kGapM;
constexpr float kShortcutsMinLabelWidth = 9.0f * ui::kRowHeight;
constexpr float kShortcutsMaxChordWidth = 11.0f * ui::kRowHeight;
constexpr float kShortcutsMaxWhenWidth = 16.0f * ui::kRowHeight;
constexpr float kSettingsTitleInset = ui::kGapL + 2.0f * ui::kGapXs;
constexpr float kSettingsMinLabelW = 48.0f;

void LayoutHelpAboutOverlay(SettingsOverlayViewModel& vm, const SettingsViewService& service,
                            const render::TextRenderer& text_renderer) {
  vm.title = "Help / About";
  vm.filter_placeholder = "Type to filter commands and shortcuts…";
  vm.help_rows = std::span<const HelpAboutRow>(service.HelpRows());

  const float content_x = vm.rect.x + kSettingsHelpPadX;
  const float content_right = vm.rect.x + vm.rect.w - kSettingsHelpPadRight;
  const float inner_width = std::max(1.0f, content_right - content_x);
  float label_column = 0.0f;
  for (const HelpAboutRow& row : vm.help_rows) {
    label_column = std::max(label_column, text_renderer.MeasureWidth(row.label));
  }
  vm.help_label_column = std::min(std::max(label_column, 100.0f), inner_width * 0.40f);
  vm.help_detail_x = content_x + vm.help_label_column + kSettingsHelpColumnGap;
  vm.help_detail_width = std::max(40.0f, content_right - vm.help_detail_x);
  vm.help_entry_gap = kSettingsHelpEntryGap;

  const float list_top = vm.filter_rect.y + vm.filter_rect.h + kSettingsHelpPadY;
  const float list_bottom = vm.footer_rect.y - kSettingsHelpPadY;
  const float available_height = std::max(0.0f, list_bottom - list_top);
  vm.help_list_rect = MakeRect(vm.rect.x, list_top, vm.rect.w, std::max(1.0f, available_height));

  const float line_height = text_renderer.LineHeight();
  const int total_rows = static_cast<int>(vm.help_rows.size());
  float accumulated = 0.0f;
  int fit = 0;
  for (int i = total_rows - 1; i >= 0; --i) {
    int wrapped_lines = 0;
    text_renderer.ForEachWrappedLine(vm.help_rows[static_cast<std::size_t>(i)].detail, vm.help_detail_width,
                                     [&](std::string_view) { ++wrapped_lines; });
    accumulated += static_cast<float>(std::max(1, wrapped_lines)) * line_height + vm.help_entry_gap;
    if (accumulated > available_height) {
      break;
    }
    ++fit;
  }
  vm.visible_rows = std::max(1, fit);
  vm.max_scroll = std::max(0, total_rows - vm.visible_rows);
  vm.scroll_row = std::clamp(vm.scroll_row, 0, vm.max_scroll);
  if (vm.max_scroll > 0) {
    vm.scrollbar =
        MakeVerticalScrollbarGeometry(vm.help_list_rect, static_cast<float>(total_rows),
                                      static_cast<float>(vm.visible_rows), static_cast<float>(vm.scroll_row), false);
  }
}

class SettingsControlPlacer {
 public:
  SettingsControlPlacer(float band_top, float band_h, float content_left, float content_right)
      : line_top_(band_top),
        band_h_(band_h),
        content_left_(content_left),
        content_right_(content_right),
        cursor_(content_right),
        leftmost_(content_right) {}

  SDL_FRect Place(float width, float height) {
    const float w = std::min(width, std::max(0.0f, content_right_ - content_left_));
    wrapped_ = wrapped_ || w < width;
    if (cursor_ - w < content_left_ && cursor_ < content_right_) {
      line_top_ += band_h_ + kSettingsControlGap;
      cursor_ = content_right_;
      wrapped_ = true;
    }
    const float x = cursor_ - w;
    cursor_ = x - kSettingsControlGap;
    leftmost_ = std::min(leftmost_, x);
    return MakeRect(x, line_top_ + (band_h_ - height) * 0.5f, w, height);
  }

  bool fits_one_band() const { return !wrapped_; }
  float leftmost() const { return leftmost_; }
  float bottom() const { return line_top_ + band_h_; }

 private:
  float line_top_;
  float band_h_;
  float content_left_;
  float content_right_;
  float cursor_;
  float leftmost_;
  bool wrapped_ = false;
};

SettingsControlPlacer LayoutSettingsRowControls(SettingsRowViewModel& rvm, const SettingsOverlayRow& row,
                                                SettingsControlPlacer placer, const SettingsViewService& service,
                                                const render::TextRenderer& text_renderer) {
  rvm.reset_rect = {};
  SettingsControlViewModel& control = rvm.control;
  control = {};
  control.kind = row.control_kind;
  control.display_value = row.value_display;
  switch (row.control_kind) {
    case SettingsControlKind::Checkbox: {
      control.checkbox_rect = placer.Place(kSettingsCheckBox, kSettingsCheckBox);
      control.checkbox_on = !util::IsFalseyToken(row.value);
      break;
    }
    case SettingsControlKind::Segmented: {
      control.value_rect = placer.Place(kSettingsSegW, kSettingsBtnH);
      break;
    }
    case SettingsControlKind::TextEdit: {
      control.value_rect = placer.Place(kSettingsTextEditW, kSettingsBtnH);
      if (service.EditingValue() && service.EditingRowId() == row.id) {
        control.editing = true;
        control.display_value = service.ValueEditor().text();
        control.edit_caret = service.ValueEditor().caret();
      }
      break;
    }
    case SettingsControlKind::Stepper: {
      const SDL_FRect strip = placer.Place(2.0f * kSettingsBtnW + kSettingsValueSlotW, kSettingsBtnH);
      const float button_w = std::min(kSettingsBtnW, strip.w * 0.5f);
      control.dec_rect = MakeRect(strip.x, strip.y, button_w, strip.h);
      control.inc_rect = MakeRect(strip.x + strip.w - button_w, strip.y, button_w, strip.h);
      control.value_rect = MakeRect(strip.x + button_w, strip.y, strip.w - 2.0f * button_w, strip.h);
      break;
    }
    case SettingsControlKind::None:
      break;
  }

  if (control.kind == SettingsControlKind::Segmented || control.kind == SettingsControlKind::Stepper ||
      control.kind == SettingsControlKind::TextEdit) {
    if (control.kind == SettingsControlKind::TextEdit && control.display_value.empty() && !control.editing) {
      control.shown_value = "(default)";
      control.value_is_placeholder = true;
    } else {
      control.shown_value = text_renderer.TruncateToWidth(control.display_value, control.value_rect.w - 12.0f);
    }
    if (control.editing) {
      const std::size_t caret = std::min(control.edit_caret, control.display_value.size());
      control.caret_offset_x = text_renderer.MeasureWidth(control.display_value.substr(0, caret));
    }
  }

  if (row.modified) {
    rvm.reset_rect = placer.Place(ui::kGlyphButtonWidth, ui::kGlyphButtonHeight);
  }
  return placer;
}

}

SettingsViewPlacement RenderViewModelBuilder::PlaceSettingsView(const WorkspaceLayout& layout,
                                                               const SettingsViewService& service) const {
  if (service.HelpVisible()) {
    return SettingsViewPlacement{.visible = true,
                                 .in_tab = false,
                                 .rect = ComputeHelpAboutSurfaceRect(layout.overlay_anchor, layout.full)};
  }
  const ProjectWorkspaceState& state = context_.current_project_state;
  const std::optional<std::size_t> tab_group = GroupShowingTool(state, TabEntry::Kind::Settings);
  if (!tab_group.has_value()) {
    return {};
  }
  return SettingsViewPlacement{
      .visible = true, .in_tab = true, .rect = FocusedGroupSurface(layout, state.editor_split, *tab_group)};
}

std::optional<SDL_FRect> RenderViewModelBuilder::ShortcutsTabRect(const WorkspaceLayout& layout) const {
  const ProjectWorkspaceState& state = context_.current_project_state;
  const std::optional<std::size_t> group = GroupShowingTool(state, TabEntry::Kind::Shortcuts);
  if (!group.has_value()) {
    return std::nullopt;
  }
  return FocusedGroupSurface(layout, state.editor_split, *group);
}

ShortcutsTabViewModel RenderViewModelBuilder::BuildShortcutsTab(const WorkspaceLayout& layout,
                                                                const ShortcutsViewService& service,
                                                                const render::TextRenderer& text_renderer) const {
  ShortcutsTabViewModel vm;
  const std::optional<SDL_FRect> rect = ShortcutsTabRect(layout);
  if (!rect.has_value()) {
    return vm;
  }
  vm.visible = true;
  vm.rect = *rect;
  const float pad = ui::kGapL;
  vm.header_rect = MakeRect(vm.rect.x, vm.rect.y, vm.rect.w, ui::kHeaderHeight);
  vm.filter_rect = MakeRect(vm.rect.x + pad, vm.rect.y + ui::kHeaderHeight + ui::kGapS,
                            std::max(0.0f, vm.rect.w - 2.0f * pad), ui::kControlHeight);
  vm.columns_rect = MakeRect(vm.rect.x, vm.filter_rect.y + vm.filter_rect.h + ui::kGapS, vm.rect.w, ui::kRowHeight);
  const float list_top = vm.columns_rect.y + vm.columns_rect.h;
  vm.list_rect = MakeRect(vm.rect.x, list_top, vm.rect.w, std::max(0.0f, vm.rect.y + vm.rect.h - list_top));

  const editor::SingleLineEditor& editor = service.QueryEditor();
  vm.query_empty = editor.text().empty();
  if (!vm.query_empty) {
    const float available = std::max(0.0f, vm.filter_rect.w - 2.0f * ui::kGapM);
    if (text_renderer.MeasureWidth(editor.text()) <= available) {
      vm.query_display = editor.text();
      vm.query_caret_x = text_renderer.MeasureWidth(
          std::string_view(editor.text()).substr(0, std::min(editor.caret(), editor.text().size())));
    } else {
      SingleLineViewMetrics metrics = ComputeSingleLineViewMetrics(text_renderer, editor, "", available);
      vm.query_display = std::move(metrics.displayed_text);
      vm.query_caret_x = metrics.cursor_x;
    }
  }

  const std::size_t total = service.Rows().size();
  vm.match_count = static_cast<int>(service.Matches().size());
  vm.count_text = vm.query_empty ? std::to_string(total) + " shortcuts"
                                 : std::to_string(vm.match_count) + " of " + std::to_string(total);

  const float content_w = std::max(0.0f, vm.rect.w - 2.0f * pad - ui::kGapL);
  const float column_gap = ui::kGapL;
  vm.chord_width = std::clamp(content_w * 0.22f, 0.0f, kShortcutsMaxChordWidth);
  vm.when_width = content_w >= 2.0f * kShortcutsMinLabelWidth ? std::clamp(content_w * 0.3f, 0.0f, kShortcutsMaxWhenWidth) : 0.0f;
  vm.label_width = std::max(0.0f, content_w - vm.chord_width - vm.when_width -
                                      (vm.when_width > 0.0f ? 2.0f : 1.0f) * column_gap);
  vm.chord_x = vm.rect.x + pad + vm.label_width + column_gap;
  vm.when_x = vm.chord_x + vm.chord_width + column_gap;

  vm.visible_rows = std::max(1, static_cast<int>(vm.list_rect.h / ui::kRowHeight));
  vm.first_row = std::clamp(service.Scroll(), 0, std::max(0, vm.match_count - vm.visible_rows));
  const int end = std::min(vm.match_count, vm.first_row + vm.visible_rows);
  vm.rows.reserve(static_cast<std::size_t>(std::max(0, end - vm.first_row)));
  for (int i = vm.first_row; i < end; ++i) {
    const ShortcutRow& row = *service.MatchAt(i);
    vm.rows.push_back(ShortcutRowViewModel{
        .label = row.label,
        .chord = row.chord,
        .when = row.when,
        .rect = MakeRect(vm.list_rect.x, vm.list_rect.y + static_cast<float>(i - vm.first_row) * ui::kRowHeight,
                         vm.list_rect.w, ui::kRowHeight),
        .selected = i == service.Selected(),
    });
  }
  if (vm.match_count > vm.visible_rows) {
    vm.scrollbar = MakeVerticalScrollbarGeometry(vm.list_rect, static_cast<float>(vm.match_count),
                                                 static_cast<float>(vm.visible_rows),
                                                 static_cast<float>(vm.first_row), false);
  }
  if (vm.match_count == 0) {
    vm.empty_label = "No shortcut matches the filter.";
  }
  return vm;
}

SettingsOverlayViewModel RenderViewModelBuilder::BuildSettingsOverlay(
    const WorkspaceLayout& layout,
    const SettingsViewService& service,
    const render::TextRenderer& text_renderer) const {
  SettingsOverlayViewModel vm;
  const SettingsViewPlacement placement = PlaceSettingsView(layout, service);
  vm.visible = placement.visible;
  vm.in_tab = placement.in_tab;
  vm.mode = service.HelpVisible() ? SettingsOverlayMode::HelpAbout : SettingsOverlayMode::Settings;
  vm.rect = placement.rect;
  vm.header_rect = MakeRect(vm.rect.x, vm.rect.y, vm.rect.w, kSettingsHeaderH);
  vm.scroll_row = service.ScrollRow();
  vm.focused_pane = service.FocusedPane();
  vm.query = service.Query();
  vm.query_empty = service.Query().empty();
  if (!vm.visible) {
    return vm;
  }

  vm.footer_rect = MakeRect(vm.rect.x + 1.0f, vm.rect.y + vm.rect.h - kSettingsFooterH - 1.0f,
                            vm.rect.w - 2.0f, kSettingsFooterH);
  {
    const bool help = vm.mode == SettingsOverlayMode::HelpAbout;
    const std::size_t shown = service.VisibleRowCount();
    vm.footer_summary = BuildFilteredCountSummary(shown, service.TotalRowCount(),
                                                  help ? "shortcuts" : "settings");
    if (shown == 0) {
      vm.empty_label = help ? "No command or shortcut matches this filter."
                            : "No setting matches this filter.";
    }
  }
  vm.footer_hint = vm.mode == SettingsOverlayMode::HelpAbout
                       ? "Up/Down scroll · Esc close"
                       : "Tab pane · Up/Down move · Enter edit";

  vm.filter_rect = MakeRect(vm.rect.x + kSettingsPad, vm.rect.y + kSettingsHeaderH + 4.0f,
                            vm.rect.w - 2.0f * kSettingsPad, kSettingsFilterH);
  if (vm.mode == SettingsOverlayMode::Settings) {
    vm.modified_only = service.ModifiedOnly();
    const float toggle_w = text_renderer.MeasureWidth(kSettingsModifiedOnlyLabel) + 2.0f * ui::kGapL;
    if (vm.filter_rect.w - toggle_w - ui::kGapM >= toggle_w) {
      vm.filter_rect.w -= toggle_w + ui::kGapM;
      vm.modified_only_rect = MakeRect(vm.filter_rect.x + vm.filter_rect.w + ui::kGapM,
                                       vm.filter_rect.y + (vm.filter_rect.h - ui::kControlHeight) * 0.5f, toggle_w,
                                       ui::kControlHeight);
    }
  }
  if (!vm.query_empty) {
    const editor::SingleLineEditor& editor = service.QueryEditor();
    const float available = std::max(0.0f, vm.filter_rect.w - 2.0f * kSettingsFilterTextInset);
    if (text_renderer.MeasureWidth(vm.query) <= available) {
      vm.query_display_view = vm.query;
      vm.query_caret_x = text_renderer.MeasureWidth(
          vm.query.substr(0, std::min(editor.caret(), vm.query.size())));
    } else {
      SingleLineViewMetrics metrics =
          ComputeSingleLineViewMetrics(text_renderer, editor, "", available);
      vm.query_display_storage = std::move(metrics.displayed_text);
      vm.query_display_owned = true;
      vm.query_caret_x = metrics.cursor_x;
    }
  }

  if (vm.mode == SettingsOverlayMode::HelpAbout) {
    LayoutHelpAboutOverlay(vm, service, text_renderer);
    return vm;
  }

  vm.title = "Settings";
  vm.filter_placeholder = "Type to filter settings…";
  {
    constexpr std::array<std::pair<SettingScope, std::string_view>, 2> kScopes{
        {{SettingScope::User, "User"}, {SettingScope::Project, "Project"}}};
    float right = vm.header_rect.x + vm.header_rect.w - kSettingsPad;
    for (std::size_t i = kScopes.size(); i-- > 0;) {
      const float w = text_renderer.MeasureWidth(kScopes[i].second) + 2.0f * ui::kGapL;
      right -= w;
      vm.scope_segments[i] = SettingsScopeSegmentViewModel{
          .scope = kScopes[i].first,
          .label = kScopes[i].second,
          .rect = MakeRect(right, vm.header_rect.y + (vm.header_rect.h - ui::kControlHeight) * 0.5f, w,
                           ui::kControlHeight),
          .chosen = service.WriteScope() == kScopes[i].first,
      };
    }
    const float title_right = vm.header_rect.x + kSettingsTitleInset + text_renderer.MeasureWidth(vm.title);
    if (right < title_right + ui::kGapL) {
      for (SettingsScopeSegmentViewModel& segment : vm.scope_segments) {
        segment.rect = {};
      }
    }
  }

  const float content_top = vm.filter_rect.y + vm.filter_rect.h + 8.0f;
  const float content_bottom = vm.footer_rect.y - kSettingsPad;
  const float content_height = std::max(0.0f, content_bottom - content_top);
  const float left_w = std::clamp(vm.rect.w * 0.26f, 150.0f, 240.0f);
  vm.left_pane_rect = MakeRect(vm.rect.x, content_top, left_w, content_height);

  const float section_line_height = text_renderer.LineHeight();
  const float section_header_h =
      kSettingsRowPadTop + 2.0f * section_line_height + kSettingsRowPadBottom;
  vm.section_header_rect =
      MakeRect(vm.rect.x + left_w, content_top, vm.rect.w - left_w, section_header_h);
  if (service.SelectedCategory() >= 0 &&
      service.SelectedCategory() < static_cast<int>(service.Categories().size())) {
    vm.section_title =
        service.Categories()[static_cast<std::size_t>(service.SelectedCategory())];
    vm.section_subtitle = SettingsSectionSubtitle(vm.section_title);
  }
  vm.right_pane_rect = MakeRect(vm.rect.x + left_w, content_top + section_header_h,
                                vm.rect.w - left_w,
                                std::max(0.0f, content_height - section_header_h));

  const std::vector<std::string>& categories = service.Categories();
  const int category_count = static_cast<int>(categories.size());
  vm.category_visible_rows =
      std::max(1, static_cast<int>(content_height / kSettingsCatRowH));
  vm.category_max_scroll = std::max(0, category_count - vm.category_visible_rows);
  vm.category_scroll_row = std::clamp(service.CategoryScrollRow(), 0, vm.category_max_scroll);
  const float category_scroll_offset =
      static_cast<float>(vm.category_scroll_row) * kSettingsCatRowH;
  vm.categories.reserve(categories.size());
  for (std::size_t i = 0; i < categories.size(); ++i) {
    SettingsCategoryViewModel cat;
    cat.label = categories[i];
    cat.rect = MakeRect(vm.left_pane_rect.x,
                        vm.left_pane_rect.y + static_cast<float>(i) * kSettingsCatRowH -
                            category_scroll_offset,
                        vm.left_pane_rect.w, kSettingsCatRowH);
    cat.selected = static_cast<int>(i) == service.SelectedCategory();
    cat.count_text = std::to_string(service.RowCountInCategory(static_cast<int>(i)));
    vm.categories.push_back(std::move(cat));
  }
  if (vm.category_max_scroll > 0) {
    vm.category_scrollbar = MakeVerticalScrollbarGeometry(
        vm.left_pane_rect, static_cast<float>(category_count),
        static_cast<float>(vm.category_visible_rows),
        static_cast<float>(vm.category_scroll_row), false);
  }

  std::vector<const SettingsOverlayRow*> cat_rows;
  for (int i = 0;; ++i) {
    const SettingsOverlayRow* row = service.RowAtVisibleIndex(service.SelectedCategory(), i);
    if (row == nullptr) {
      break;
    }
    cat_rows.push_back(row);
  }
  const int total = static_cast<int>(cat_rows.size());

  const float line_height = text_renderer.LineHeight();
  const float head_band = kSettingsRowPadTop + 2.0f * line_height + kSettingsRowPadBottom;
  const float row_w = vm.right_pane_rect.w - kSettingsScrollbarMargin;
  const float content_right = vm.right_pane_rect.x + row_w - kSettingsPad;

  vm.rows.reserve(static_cast<std::size_t>(total));
  std::vector<float> heights;
  heights.reserve(static_cast<std::size_t>(total));
  float natural_y = vm.right_pane_rect.y;
  std::string_view prev_subsection;
  for (int i = 0; i < total; ++i) {
    const SettingsOverlayRow& row = *cat_rows[static_cast<std::size_t>(i)];
    SettingsRowViewModel rvm;
    rvm.id = row.id;
    rvm.label = row.label;
    rvm.description = row.description;
    rvm.row_in_category = i;
    rvm.selected = i == service.SelectedRow();
    rvm.modified = row.modified;

    const std::string_view subsection = SettingsSubsectionLabel(row.group);
    const bool new_subsection = !subsection.empty() && subsection != prev_subsection;
    prev_subsection = subsection;
    const float subheader_h = new_subsection ? line_height : 0.0f;
    if (new_subsection) {
      rvm.group_subheader = subsection;
    }
    const float head_top = natural_y + subheader_h;

    rvm.row_rect = MakeRect(vm.right_pane_rect.x, head_top, row_w, head_band);
    if (rvm.modified) {
      rvm.dot_rect = MakeRect(rvm.row_rect.x, head_top + kSettingsRowPadTop, kSettingsPad, line_height);
    }
    const float text_x = rvm.row_rect.x + kSettingsPad;
    const SettingsControlPlacer beside_label = LayoutSettingsRowControls(
        rvm, row, SettingsControlPlacer(head_top, head_band, text_x + kSettingsMinLabelW, content_right), service,
        text_renderer);
    const bool controls_below = !beside_label.fits_one_band();
    rvm.label_right = controls_below ? content_right : beside_label.leftmost();

    float row_h = head_band;
    if (controls_below) {
      const float band_top = head_top + row_h - kSettingsRowPadBottom + kSettingsControlGap;
      const SettingsControlPlacer below_text = LayoutSettingsRowControls(
          rvm, row, SettingsControlPlacer(band_top, kSettingsBtnH, text_x, content_right), service, text_renderer);
      row_h = below_text.bottom() + kSettingsRowPadBottom - head_top;
    }
    rvm.row_rect.h = row_h;
    rvm.advance_height = row_h + subheader_h;
    heights.push_back(row_h + subheader_h);
    natural_y += row_h + subheader_h;
    vm.rows.push_back(std::move(rvm));
  }

  int fit_from_bottom = 0;
  float acc = 0.0f;
  for (int i = total - 1; i >= 0; --i) {
    acc += heights[static_cast<std::size_t>(i)];
    if (acc > vm.right_pane_rect.h) {
      break;
    }
    ++fit_from_bottom;
  }
  vm.max_scroll = std::clamp(total - fit_from_bottom, 0, std::max(0, total - 1));
  const int scroll = std::clamp(vm.scroll_row, 0, vm.max_scroll);
  vm.scroll_row = scroll;

  float scroll_offset = 0.0f;
  for (int i = 0; i < scroll; ++i) {
    scroll_offset += heights[static_cast<std::size_t>(i)];
  }
  SDL_FRect editing_value_rect{};
  bool has_editing_row = false;
  for (SettingsRowViewModel& rvm : vm.rows) {
    if (scroll_offset != 0.0f) {
      rvm.row_rect.y -= scroll_offset;
      rvm.reset_rect.y -= scroll_offset;
      rvm.dot_rect.y -= scroll_offset;
      rvm.control.checkbox_rect.y -= scroll_offset;
      rvm.control.dec_rect.y -= scroll_offset;
      rvm.control.inc_rect.y -= scroll_offset;
      rvm.control.value_rect.y -= scroll_offset;
    }
    if (rvm.control.editing) {
      editing_value_rect = rvm.control.value_rect;
      has_editing_row = true;
    }
  }

  const float rows_content_bottom = vm.right_pane_rect.y + vm.right_pane_rect.h;
  float visible_y = vm.right_pane_rect.y;
  int visible = 0;
  for (int i = scroll; i < total; ++i) {
    const float bottom = visible_y + heights[static_cast<std::size_t>(i)];
    if (bottom > rows_content_bottom + 0.5f) {
      break;
    }
    ++visible;
    visible_y = bottom;
  }
  vm.visible_rows = std::max(1, visible);
  if (vm.max_scroll > 0) {
    vm.scrollbar = MakeVerticalScrollbarGeometry(
        vm.right_pane_rect, static_cast<float>(total), static_cast<float>(vm.visible_rows),
        static_cast<float>(scroll), false);
  }

  if (service.EditingFonts() && has_editing_row) {
    const std::vector<std::string_view>& filtered = service.FilteredFontFamilies();
    const int family_count = static_cast<int>(filtered.size());
    const int highlight = service.PickerHighlight();
    const int choose_file_index = family_count;
    constexpr int kMaxVisibleFamilies = SettingsViewService::kPickerVisibleFamilies;
    constexpr float kPickerRowH = 22.0f;
    constexpr float kPickerPad = ui::kGapXs;

    const int start =
        std::clamp(service.PickerScroll(), 0, std::max(0, family_count - kMaxVisibleFamilies));
    const int end = std::min(family_count, start + kMaxVisibleFamilies);
    const int visible_family_rows = end - start;
    const int total_rows = visible_family_rows + 1;

    const float card_w = std::max(editing_value_rect.w, 220.0f);
    const float card_h = static_cast<float>(total_rows) * kPickerRowH + kPickerPad * 2.0f;
    const float top = vm.rect.y + 4.0f;
    const float bottom = vm.rect.y + vm.rect.h - 4.0f;
    const float below_y = editing_value_rect.y + editing_value_rect.h + 2.0f;
    const float above_y = editing_value_rect.y - 2.0f - card_h;
    const float card_y = below_y + card_h <= bottom ? below_y
                         : above_y >= top           ? above_y
                                                    : std::max(top, bottom - card_h);
    const float card_min_x = vm.rect.x + 4.0f;
    const float card_x = std::clamp(editing_value_rect.x, card_min_x,
                                    std::max(card_min_x, vm.rect.x + vm.rect.w - card_w - 4.0f));

    SettingsPickerViewModel& picker = vm.value_picker;
    picker.visible = true;
    picker.rect = MakeRect(card_x, card_y, card_w, card_h);
    picker.max_scroll = std::max(0, family_count - kMaxVisibleFamilies);
    if (family_count > kMaxVisibleFamilies) {
      const SDL_FRect families_rect = MakeRect(
          card_x, card_y + kPickerPad, card_w,
          static_cast<float>(visible_family_rows) * kPickerRowH);
      picker.scrollbar = MakeVerticalScrollbarGeometry(
          families_rect, static_cast<float>(family_count),
          static_cast<float>(kMaxVisibleFamilies), static_cast<float>(start), false);
    }
    picker.items.reserve(static_cast<std::size_t>(total_rows));
    float item_y = card_y + kPickerPad;
    for (int i = start; i < end; ++i) {
      picker.items.push_back(SettingsPickerItemViewModel{
          .text = filtered[static_cast<std::size_t>(i)],
          .rect = MakeRect(card_x, item_y, card_w, kPickerRowH),
          .highlighted = i == highlight,
          .is_choose_file = false,
          .dropdown_index = i,
      });
      item_y += kPickerRowH;
    }
    picker.items.push_back(SettingsPickerItemViewModel{
        .text = "Choose file…",
        .rect = MakeRect(card_x, item_y, card_w, kPickerRowH),
        .highlighted = highlight == choose_file_index,
        .is_choose_file = true,
        .dropdown_index = choose_file_index,
    });
  }
  return vm;
}

void RenderViewModelBuilder::ResetOccurrenceCachesForTesting() {
  g_occurrence_seed_cache = {};
  g_occurrence_scan_cache.viewport = 0;
  g_occurrence_scan_cache.content_revision = 0;
  g_occurrence_scan_cache.scroll_line = 0;
  g_occurrence_scan_cache.visible_rows = 0;
  g_occurrence_scan_cache.case_sensitive = false;
  g_occurrence_scan_cache.needle_key.clear();
  g_occurrence_scan_cache.ranges.clear();
  g_occurrence_seed_hits = 0;
  g_occurrence_seed_misses = 0;
  g_occurrence_scan_hits = 0;
  g_occurrence_scan_misses = 0;
}

void RenderViewModelBuilder::ResetStickyScrollCacheForTesting() {
  g_sticky_scroll_cache = {};
  g_sticky_scroll_hits = 0;
  g_sticky_scroll_misses = 0;
}

std::uint64_t RenderViewModelBuilder::StickyScrollCacheHitsForTesting() {
  return g_sticky_scroll_hits;
}

std::uint64_t RenderViewModelBuilder::StickyScrollCacheMissesForTesting() {
  return g_sticky_scroll_misses;
}

void RenderViewModelBuilder::ResetWelcomeViewCacheForTesting() {
  g_welcome_view_cache = {};
  g_welcome_view_hits = 0;
  g_welcome_view_misses = 0;
}

std::uint64_t RenderViewModelBuilder::WelcomeViewCacheHitsForTesting() {
  return g_welcome_view_hits;
}

std::uint64_t RenderViewModelBuilder::WelcomeViewCacheMissesForTesting() {
  return g_welcome_view_misses;
}

std::uint64_t RenderViewModelBuilder::OccurrenceSeedCacheHitsForTesting() {
  return g_occurrence_seed_hits;
}

std::uint64_t RenderViewModelBuilder::OccurrenceSeedCacheMissesForTesting() {
  return g_occurrence_seed_misses;
}

std::uint64_t RenderViewModelBuilder::OccurrenceScanCacheHitsForTesting() {
  return g_occurrence_scan_hits;
}

std::uint64_t RenderViewModelBuilder::OccurrenceScanCacheMissesForTesting() {
  return g_occurrence_scan_misses;
}

}
