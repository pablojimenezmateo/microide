#include "workspace/services/StatusBarModelService.h"

#include "workspace/git/GitSidebarCommandCenter.h"

#include <algorithm>
#include <string_view>

#include "editor/RuntimeSyntaxRegistry.h"
#include "util/PerformanceCounters.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

void StatusBarModelService::Refresh(StatusBarService& status_bar_service,
                                    const Operations& operations,
                                    const ProjectWorkspaceState& project_state,
                                    const editor::TextViewport* active_viewport) {
  util::AddPerformanceCounter(util::PerfCounterId::FrameRefreshStatusBarCalls);

  StatusBarService::StatusBarSegmentUpdate branch_segment;
  StatusBarService::StatusBarSegmentUpdate worktrees_segment;
  if (!project_state.root.empty()) {
    if (git_derived_cache_.raw_root != project_state.root) {
      git_derived_cache_.raw_root = project_state.root;
      git_derived_cache_.normalized_root = project_state.root.lexically_normal();
      git_derived_cache_.worktree_scan_valid = false;
    }
    const std::filesystem::path& project_root = git_derived_cache_.normalized_root;
    const auto& git_state = project_state.sidebar.git;
    const bool has_git_snapshot = git_state.repo_available || !git_state.branch_label.empty() ||
                                  !git_state.base_ref.empty() || !git_state.base_label.empty() ||
                                  !git_state.entries.empty();
    if (!git_derived_cache_.worktree_scan_valid ||
        git_derived_cache_.snapshot_generation != git_state.snapshot_generation ||
        git_derived_cache_.entry_count != git_state.entries.size()) {
      git_derived_cache_.snapshot_generation = git_state.snapshot_generation;
      git_derived_cache_.entry_count = git_state.entries.size();
      git_derived_cache_.has_worktree_changes = std::any_of(
          git_state.entries.begin(), git_state.entries.end(), [](const GitSidebarEntry& entry) {
            return IsGitWorkflowSection(entry.section);
          });
      git_derived_cache_.worktree_scan_valid = true;
    }
    const bool snapshot_has_worktree_changes = git_derived_cache_.has_worktree_changes;
    const bool tree_has_worktree_changes =
        !has_git_snapshot && project_state.directory_tree.has_dirty_files();
    const bool has_worktree_changes = snapshot_has_worktree_changes || tree_has_worktree_changes;
    const bool refresh_failed = !git_state.refresh_error.empty();
    bool repo_available = git_state.repo_available && !refresh_failed;
    if (!refresh_failed && !git_state.repo_available) {
      if (!marker_probe_cache_.valid ||
          marker_probe_cache_.project_root != project_root ||
          marker_probe_cache_.marker_generation != git_state.repository_marker_generation) {
        marker_probe_cache_.project_root = project_root;
        marker_probe_cache_.marker_generation = git_state.repository_marker_generation;
        marker_probe_cache_.availability = operations.git_availability
                                               ? operations.git_availability(project_root)
                                               : project::GitAvailability::Unknown;
        marker_probe_cache_.valid = true;
      }
      repo_available = marker_probe_cache_.availability == project::GitAvailability::Repository;
    }
    git_availability_ = repo_available   ? project::GitAvailability::Repository
                         : refresh_failed ? project::GitAvailability::Unknown
                                          : marker_probe_cache_.availability;
    if (repo_available) {
      std::string_view branch_label = git_state.branch_label;
      if (branch_label.empty()) {
        branch_label = git_state.base_label;
      }
      if (branch_label.empty()) {
        branch_label = git_state.base_ref;
      }
      if (branch_label.empty() && operations.read_head_branch) {
        if (!head_branch_cache_.valid || head_branch_cache_.project_root != project_root ||
            head_branch_cache_.marker_generation != git_state.repository_marker_generation) {
          head_branch_cache_.project_root = project_root;
          head_branch_cache_.marker_generation = git_state.repository_marker_generation;
          head_branch_cache_.branch = operations.read_head_branch(project_root).value_or(std::string{});
          head_branch_cache_.valid = true;
        }
        branch_label = head_branch_cache_.branch;
      }
      if (branch_label.empty()) {
        branch_label = "detached";
      }
      if (!branch_segment_cache_.valid || branch_segment_cache_.branch != branch_label ||
          branch_segment_cache_.dirty != has_worktree_changes) {
        branch_segment_cache_.branch.assign(branch_label);
        branch_segment_cache_.dirty = has_worktree_changes;
        branch_segment_cache_.label.assign(branch_label);
        if (has_worktree_changes) {
          branch_segment_cache_.label.append(", uncommitted changes");
        }
        branch_segment_cache_.tooltip.assign(branch_segment_cache_.label);
        AppendHintSegment(branch_segment_cache_.tooltip, "Open Changes");
        branch_segment_cache_.valid = true;
      }
      branch_segment.text = branch_segment_cache_.label;
      branch_segment.tooltip = branch_segment_cache_.tooltip;
      branch_segment.visible = true;
      branch_segment.command = "sidebar-show";
      branch_segment.command_arg = "git";
      branch_segment.dirty = has_worktree_changes;
      branch_segment.runs[0] = {.glyph = StatusGlyph::Branch, .text = branch_segment_cache_.branch};
      branch_segment.run_count = 1;
    }
    if (repo_available && git_state.worktree_count > 1) {
      if (worktree_segment_cache_.count != git_state.worktree_count) {
        worktree_segment_cache_.count = git_state.worktree_count;
        worktree_segment_cache_.text.clear();
        util::AppendUnsigned(worktree_segment_cache_.text, git_state.worktree_count);
        worktree_segment_cache_.text.append(" worktrees");
      }
      worktrees_segment.text = worktree_segment_cache_.text;
      worktrees_segment.tooltip = "Switch Worktree…";
      worktrees_segment.command = "git-worktrees";
      worktrees_segment.visible = true;
    }
  }
  if (project_state.root.empty()) {
    branch_segment_cache_ = {};
    git_derived_cache_ = {};
  }
  status_bar_service.SetSegment(StatusBarSegmentId::Branch, branch_segment);
  StatusBarService::StatusBarSegmentUpdate startup_mode_segment;
  if (!operations.startup_mode_text.empty()) {
    startup_mode_segment.text = operations.startup_mode_text;
    startup_mode_segment.tooltip = operations.startup_mode_tooltip.empty() ? operations.startup_mode_text
                                                                           : operations.startup_mode_tooltip;
    startup_mode_segment.visible = true;
  }
  status_bar_service.SetSegment(StatusBarSegmentId::StartupMode, startup_mode_segment);
  status_bar_service.SetSegment(StatusBarSegmentId::Worktrees, worktrees_segment);

  if (active_viewport != nullptr) {
    const editor::TextViewport* const viewport = active_viewport;
    if (editor_segments_cache_.viewport != viewport ||
        editor_segments_cache_.cursor_line != viewport->cursor_line() ||
        editor_segments_cache_.cursor_column != viewport->cursor_column() ||
        editor_segments_cache_.content_revision != viewport->content_revision() ||
        editor_segments_cache_.line_column_tab_size != viewport->tab_size()) {
      editor_segments_cache_.viewport = viewport;
      editor_segments_cache_.line_column_tab_size = viewport->tab_size();
      editor_segments_cache_.cursor_line = viewport->cursor_line();
      editor_segments_cache_.cursor_column = viewport->cursor_column();
      editor_segments_cache_.content_revision = viewport->content_revision();
      std::string& line_column_text = editor_segments_cache_.line_column_text;
      line_column_text.clear();
      line_column_text.append("Ln ");
      util::AppendUnsigned(line_column_text, viewport->cursor_line() + 1);
      line_column_text.append(", Col ");
      util::AppendUnsigned(line_column_text, viewport->cursor_visual_column() + 1);
    }
    StatusBarService::StatusBarSegmentUpdate line_col;
    line_col.text = editor_segments_cache_.line_column_text;
    line_col.tooltip = "Go to line/column";
    line_col.command = "goto";
    line_col.visible = true;
    status_bar_service.SetSegment(StatusBarSegmentId::LineColumn, line_col);

    StatusBarService::StatusBarSegmentUpdate indent;
    const EditorPreferences& preferences = project_state.editor_preferences;
    if (viewport->soft_tabs() != preferences.soft_tabs || viewport->tab_size() != preferences.tab_size) {
      if (editor_segments_cache_.indent_text.empty() || editor_segments_cache_.soft_tabs != viewport->soft_tabs() ||
          editor_segments_cache_.tab_size != viewport->tab_size()) {
        editor_segments_cache_.soft_tabs = viewport->soft_tabs();
        editor_segments_cache_.tab_size = viewport->tab_size();
        std::string& indent_text = editor_segments_cache_.indent_text;
        indent_text.clear();
        indent_text.append(viewport->soft_tabs() ? "Spaces: " : "Tabs: ");
        util::AppendUnsigned(indent_text, viewport->tab_size());
      }
      indent.text = editor_segments_cache_.indent_text;
      indent.tooltip = "Select indentation";
      indent.command = "indentation";
      indent.visible = true;
    }
    status_bar_service.SetSegment(StatusBarSegmentId::Indent, indent);

    StatusBarService::StatusBarSegmentUpdate language;
    const std::string& filetype = viewport->language_id();
    if (!filetype.empty()) {
      if (editor_segments_cache_.language_tooltip_source != filetype) {
        editor_segments_cache_.language_tooltip_source = filetype;
        editor_segments_cache_.language_tooltip.clear();
        editor_segments_cache_.language_tooltip.reserve(filetype.size() + 10);
        editor_segments_cache_.language_tooltip.append("Language: ");
        editor_segments_cache_.language_tooltip.append(filetype);
      }
      language.text = filetype == "unknown" ? std::string_view("Plain Text") : std::string_view(filetype);
      language.tooltip = editor_segments_cache_.language_tooltip;
      language.command = "language-mode";
      language.visible = true;
    }
    status_bar_service.SetSegment(StatusBarSegmentId::Language, language);

    StatusBarService::StatusBarSegmentUpdate encoding;
    const bool utf8 = viewport->encoding() == editor::TextViewport::TextEncoding::UTF8 ||
                      viewport->encoding() == editor::TextViewport::TextEncoding::ASCII;
    if (!utf8 || viewport->has_utf8_bom()) {
      const std::pair key{viewport->encoding(), viewport->has_utf8_bom()};
      if (editor_segments_cache_.encoding_key != key) {
        editor_segments_cache_.encoding_key = key;
        editor_segments_cache_.encoding_label = viewport->EncodingLabel();
      }
      encoding.text = editor_segments_cache_.encoding_label;
      encoding.tooltip = "File encoding";
      encoding.visible = true;
    }
    status_bar_service.SetSegment(StatusBarSegmentId::Encoding, encoding);

    StatusBarService::StatusBarSegmentUpdate line_ending;
    if (viewport->line_ending() != editor::TextViewport::LineEnding::LF || viewport->has_mixed_line_endings()) {
      const std::pair key{viewport->line_ending(), viewport->has_mixed_line_endings()};
      if (editor_segments_cache_.line_ending_key != key) {
        editor_segments_cache_.line_ending_key = key;
        editor_segments_cache_.line_ending_label = viewport->LineEndingLabel();
      }
      line_ending.text = editor_segments_cache_.line_ending_label;
      line_ending.tooltip = "Select End of Line Sequence";
      line_ending.command = "line-ending";
      line_ending.visible = true;
    }
    status_bar_service.SetSegment(StatusBarSegmentId::LineEnding, line_ending);
  } else {
    editor_segments_cache_.viewport = nullptr;
    editor_segments_cache_.line_column_text.clear();
    editor_segments_cache_.indent_text.clear();
    editor_segments_cache_.encoding_key.reset();
    editor_segments_cache_.line_ending_key.reset();
    status_bar_service.ClearSegment(StatusBarSegmentId::LineColumn);
    status_bar_service.ClearSegment(StatusBarSegmentId::Indent);
    status_bar_service.ClearSegment(StatusBarSegmentId::Language);
    status_bar_service.ClearSegment(StatusBarSegmentId::Encoding);
    status_bar_service.ClearSegment(StatusBarSegmentId::LineEnding);
  }

  StatusBarService::StatusBarSegmentUpdate problems;
  {
    const std::size_t errors = project_state.diagnostics_store.ErrorCount();
    const std::size_t warnings = project_state.diagnostics_store.WarningCount();
    if (errors > 0 || warnings > 0) {
      if (editor_segments_cache_.errors != errors || editor_segments_cache_.warnings != warnings ||
          editor_segments_cache_.problems_text.empty()) {
        editor_segments_cache_.errors = errors;
        editor_segments_cache_.warnings = warnings;
        editor_segments_cache_.problems_text = ProblemsSegmentText(errors, warnings);
        editor_segments_cache_.error_count_text.clear();
        util::AppendUnsigned(editor_segments_cache_.error_count_text, errors);
        editor_segments_cache_.warning_count_text.clear();
        util::AppendUnsigned(editor_segments_cache_.warning_count_text, warnings);
      }
      problems.text = editor_segments_cache_.problems_text;
      problems.tooltip = "Open Problems";
      problems.command = "sidebar-show";
      problems.command_arg = "problems";
      problems.visible = true;
      problems.tone = errors > 0 ? StatusTone::Error : StatusTone::Warning;
      if (errors > 0) {
        problems.runs[problems.run_count++] = {
            .glyph = StatusGlyph::Error, .tone = StatusTone::Error, .text = editor_segments_cache_.error_count_text};
      }
      if (warnings > 0) {
        problems.runs[problems.run_count++] = {.glyph = StatusGlyph::Warning,
                                               .tone = StatusTone::Warning,
                                               .text = editor_segments_cache_.warning_count_text};
      }
    } else {
      editor_segments_cache_.errors = 0;
      editor_segments_cache_.warnings = 0;
      editor_segments_cache_.problems_text.clear();
    }
  }
  status_bar_service.SetSegment(StatusBarSegmentId::Problems, problems);

  StatusBarService::StatusBarSegmentUpdate lsp;
  if (active_viewport != nullptr && operations.lsp_footer &&
      operations.lsp_footer(editor_segments_cache_.lsp_text, editor_segments_cache_.lsp_tooltip)) {
    lsp.tone = StatusTone::Warning;
    lsp.text = editor_segments_cache_.lsp_text;
    lsp.tooltip = editor_segments_cache_.lsp_tooltip;
    lsp.visible = true;
  }
  status_bar_service.SetSegment(StatusBarSegmentId::Lsp, lsp);

  status_bar_service.SetSegment(StatusBarSegmentId::Message,
                                StatusBarService::StatusBarSegmentUpdate{.text = message_.text,
                                                                         .visible = !message_.text.empty(),
                                                                         .tone = message_.tone});
}

void StatusBarModelService::PostMessage(std::string_view text, StatusTone tone, std::uint64_t now_ms) {
  message_.text.assign(text);
  message_.tone = tone;
  message_.expiry_ms = now_ms + kMessageLifetimeMs;
}

void StatusBarModelService::HoldMessage(std::string_view text) {
  if (!text.empty()) {
    message_ = TransientMessage{.text = std::string(text), .tone = StatusTone::Default, .expiry_ms = std::nullopt};
  } else if (!message_.expiry_ms.has_value()) {
    message_.text.clear();
  }
}

bool StatusBarModelService::ExpireMessage(std::uint64_t now_ms) {
  if (message_.text.empty() || !message_.expiry_ms.has_value() || now_ms < *message_.expiry_ms) {
    return false;
  }
  message_.text.clear();
  return true;
}

std::optional<std::uint64_t> StatusBarModelService::MessageDelayMs(std::uint64_t now_ms) const {
  if (message_.text.empty() || !message_.expiry_ms.has_value()) {
    return std::nullopt;
  }
  return *message_.expiry_ms <= now_ms ? 0 : *message_.expiry_ms - now_ms;
}

std::string ProblemsSegmentText(std::size_t errors, std::size_t warnings) {
  return std::to_string(errors) + (errors == 1 ? " error, " : " errors, ") + std::to_string(warnings) +
         (warnings == 1 ? " warning" : " warnings");
}

}
