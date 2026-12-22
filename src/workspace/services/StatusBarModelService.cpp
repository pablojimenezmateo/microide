#include "workspace/services/StatusBarModelService.h"

#include "workspace/git/GitSidebarCommandCenter.h"

#include <algorithm>
#include <initializer_list>
#include <string_view>

#include "editor/RuntimeSyntaxRegistry.h"
#include "util/PerformanceCounters.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

using Segment = StatusBarService::StatusBarSegmentUpdate;

void SetNumbered(std::string& text, std::string_view before, std::size_t number, std::string_view after = {}) {
  text.assign(before);
  util::AppendUnsigned(text, number);
  text.append(after);
}

std::string_view FirstNamed(std::initializer_list<std::string_view> names) {
  const auto named = std::ranges::find_if(names, [](std::string_view name) { return !name.empty(); });
  return named != names.end() ? *named : std::string_view();
}

bool HasGitSnapshot(const GitSidebarState& git) {
  return git.repo_available || !git.branch_label.empty() || !git.base_ref.empty() || !git.base_label.empty() ||
         !git.entries.empty();
}

}

void StatusBarModelService::Refresh(StatusBarService& status_bar_service, const Operations& operations,
                                    const ProjectWorkspaceState& project_state,
                                    const editor::TextViewport* active_viewport) {
  util::AddPerformanceCounter(util::PerfCounterId::FrameRefreshStatusBarCalls);
  RefreshGitSegments(status_bar_service, operations, project_state);
  status_bar_service.SetSegment(StatusBarSegmentId::StartupMode,
                                Segment{.text = operations.startup_mode_text,
                                        .tooltip = operations.startup_mode_tooltip.empty()
                                                       ? operations.startup_mode_text
                                                       : operations.startup_mode_tooltip,
                                        .visible = !operations.startup_mode_text.empty()});
  RefreshEditorSegments(status_bar_service, active_viewport, project_state.editor_preferences);
  SetProblemsSegment(status_bar_service, project_state.diagnostics_store.ErrorCount(),
                     project_state.diagnostics_store.WarningCount());
  SetLspSegment(status_bar_service, operations, active_viewport != nullptr);
  status_bar_service.SetSegment(
      StatusBarSegmentId::Message,
      Segment{.text = message_.text, .visible = !message_.text.empty(), .tone = message_.tone});
}

void StatusBarModelService::RefreshGitSegments(StatusBarService& bar, const Operations& operations,
                                               const ProjectWorkspaceState& project) {
  bar.ClearSegment(StatusBarSegmentId::Branch);
  bar.ClearSegment(StatusBarSegmentId::Worktrees);
  if (project.root.empty()) {
    normalized_root_.Reset();
    return;
  }
  const std::filesystem::path& root = normalized_root_.Get(project.root, [&](std::filesystem::path& normalized) {
    normalized = project.root.lexically_normal();
    worktree_changes_.Reset();
  });
  const GitSidebarState& git = project.sidebar.git;
  if (!ProbeRepository(operations, git, root)) {
    return;
  }
  SetBranchSegment(bar, BranchName(operations, git, root), HasWorktreeChanges(project));
  SetWorktreesSegment(bar, git.worktree_count);
}

bool StatusBarModelService::ProbeRepository(const Operations& operations, const GitSidebarState& git,
                                            const std::filesystem::path& root) {
  if (!git.refresh_error.empty()) {
    git_availability_ = project::GitAvailability::Unknown;
  } else if (git.repo_available) {
    git_availability_ = project::GitAvailability::Repository;
  } else {
    git_availability_ = marker_probe_.Get(std::tie(root, git.repository_marker_generation),
                                          [&](project::GitAvailability& availability) {
                                            availability = operations.git_availability
                                                               ? operations.git_availability(root)
                                                               : project::GitAvailability::Unknown;
                                          });
  }
  return git_availability_ == project::GitAvailability::Repository;
}

bool StatusBarModelService::HasWorktreeChanges(const ProjectWorkspaceState& project) {
  const GitSidebarState& git = project.sidebar.git;
  const bool in_snapshot =
      worktree_changes_.Get(std::tuple(git.snapshot_generation, git.entries.size()), [&](bool& changed) {
        changed = std::ranges::any_of(git.entries,
                                      [](const GitSidebarEntry& entry) { return IsGitWorkflowSection(entry.section); });
      });
  return in_snapshot || (!HasGitSnapshot(git) && project.directory_tree.has_dirty_files());
}

std::string_view StatusBarModelService::BranchName(const Operations& operations, const GitSidebarState& git,
                                                   const std::filesystem::path& root) {
  std::string_view name = FirstNamed({git.branch_label, git.base_label, git.base_ref});
  if (name.empty() && operations.read_head_branch) {
    name = head_branch_.Get(std::tie(root, git.repository_marker_generation), [&](std::string& branch) {
      branch = operations.read_head_branch(root).value_or(std::string{});
    });
  }
  return name.empty() ? "detached" : name;
}

void StatusBarModelService::SetBranchSegment(StatusBarService& bar, std::string_view branch, bool dirty) {
  const BranchText& text = branch_text_.Get(std::tie(branch, dirty), [&](BranchText& made) {
    made.label.assign(branch);
    if (dirty) {
      made.label.append(", uncommitted changes");
    }
    made.tooltip.assign(made.label);
    AppendHintSegment(made.tooltip, "Open Changes");
  });
  Segment segment{.text = text.label,
                  .tooltip = text.tooltip,
                  .command = "sidebar-show",
                  .command_arg = "git",
                  .visible = true,
                  .dirty = dirty};
  segment.runs[0] = {.glyph = StatusGlyph::Branch, .text = std::string_view(text.label).substr(0, branch.size())};
  segment.run_count = 1;
  bar.SetSegment(StatusBarSegmentId::Branch, segment);
}

void StatusBarModelService::SetWorktreesSegment(StatusBarService& bar, std::size_t count) {
  if (count <= 1) {
    return;
  }
  const std::string& text =
      worktrees_text_.Get(count, [&](std::string& made) { SetNumbered(made, "", count, " worktrees"); });
  bar.SetSegment(StatusBarSegmentId::Worktrees,
                 Segment{.text = text, .tooltip = "Switch Worktree…", .command = "git-worktrees", .visible = true});
}

void StatusBarModelService::RefreshEditorSegments(StatusBarService& bar, const editor::TextViewport* viewport,
                                                  const EditorPreferences& preferences) {
  for (const StatusBarSegmentId id : {StatusBarSegmentId::LineColumn, StatusBarSegmentId::Indent,
                                      StatusBarSegmentId::Language, StatusBarSegmentId::Encoding,
                                      StatusBarSegmentId::LineEnding}) {
    bar.ClearSegment(id);
  }
  if (viewport == nullptr) {
    line_column_text_.Reset();
    return;
  }
  SetLineColumnSegment(bar, *viewport);
  SetIndentSegment(bar, *viewport, preferences);
  SetLanguageSegment(bar, viewport->language_id());
  SetEncodingSegment(bar, *viewport);
  SetLineEndingSegment(bar, *viewport);
}

void StatusBarModelService::SetLineColumnSegment(StatusBarService& bar, const editor::TextViewport& viewport) {
  const CaretPlace place{&viewport, viewport.cursor_line(), viewport.cursor_column(), viewport.content_revision(),
                         viewport.tab_size()};
  const std::string& text = line_column_text_.Get(place, [&](std::string& made) {
    SetNumbered(made, "Ln ", viewport.cursor_line() + 1, ", Col ");
    util::AppendUnsigned(made, viewport.cursor_visual_column() + 1);
  });
  bar.SetSegment(StatusBarSegmentId::LineColumn,
                 Segment{.text = text, .tooltip = "Go to line/column", .command = "goto", .visible = true});
}

void StatusBarModelService::SetIndentSegment(StatusBarService& bar, const editor::TextViewport& viewport,
                                             const EditorPreferences& preferences) {
  if (viewport.soft_tabs() == preferences.soft_tabs && viewport.tab_size() == preferences.tab_size) {
    return;
  }
  const std::string& text =
      indent_text_.Get(std::tuple(viewport.soft_tabs(), viewport.tab_size()), [&](std::string& made) {
        SetNumbered(made, viewport.soft_tabs() ? "Spaces: " : "Tabs: ", viewport.tab_size());
      });
  bar.SetSegment(StatusBarSegmentId::Indent, Segment{.text = text,
                                                     .tooltip = "Select indentation",
                                                     .command = "indentation",
                                                     .visible = true});
}

void StatusBarModelService::SetLanguageSegment(StatusBarService& bar, const std::string& filetype) {
  if (filetype.empty()) {
    return;
  }
  const std::string& tooltip = language_tooltip_.Get(filetype, [&](std::string& made) {
    made.assign("Language: ");
    made.append(filetype);
  });
  bar.SetSegment(StatusBarSegmentId::Language,
                 Segment{.text = filetype == "unknown" ? std::string_view("Plain Text") : std::string_view(filetype),
                         .tooltip = tooltip,
                         .command = "language-mode",
                         .visible = true});
}

void StatusBarModelService::SetEncodingSegment(StatusBarService& bar, const editor::TextViewport& viewport) {
  using Encoding = editor::TextViewport::TextEncoding;
  const Encoding encoding = viewport.encoding();
  if ((encoding == Encoding::UTF8 || encoding == Encoding::ASCII) && !viewport.has_utf8_bom()) {
    return;
  }
  const std::string& label = encoding_label_.Get(std::tuple(encoding, viewport.has_utf8_bom()),
                                                 [&](std::string& made) { made = viewport.EncodingLabel(); });
  bar.SetSegment(StatusBarSegmentId::Encoding, Segment{.text = label, .tooltip = "File encoding", .visible = true});
}

void StatusBarModelService::SetLineEndingSegment(StatusBarService& bar, const editor::TextViewport& viewport) {
  const bool mixed = viewport.has_mixed_line_endings();
  if (viewport.line_ending() == editor::TextViewport::LineEnding::LF && !mixed) {
    return;
  }
  const std::string& label = line_ending_label_.Get(std::tuple(viewport.line_ending(), mixed),
                                                    [&](std::string& made) { made = viewport.LineEndingLabel(); });
  bar.SetSegment(StatusBarSegmentId::LineEnding, Segment{.text = label,
                                                         .tooltip = "Select End of Line Sequence",
                                                         .command = "line-ending",
                                                         .visible = true});
}

void StatusBarModelService::SetProblemsSegment(StatusBarService& bar, std::size_t errors, std::size_t warnings) {
  if (errors == 0 && warnings == 0) {
    bar.ClearSegment(StatusBarSegmentId::Problems);
    return;
  }
  const ProblemsText& text = problems_text_.Get(std::tuple(errors, warnings), [&](ProblemsText& made) {
    made.text = ProblemsSegmentText(errors, warnings);
    SetNumbered(made.errors, "", errors);
    SetNumbered(made.warnings, "", warnings);
  });
  Segment segment{.text = text.text,
                  .tooltip = "Open Problems",
                  .command = "sidebar-show",
                  .command_arg = "problems",
                  .visible = true,
                  .tone = errors > 0 ? StatusTone::Error : StatusTone::Warning};
  if (errors > 0) {
    segment.runs[segment.run_count++] = {.glyph = StatusGlyph::Error, .tone = StatusTone::Error, .text = text.errors};
  }
  if (warnings > 0) {
    segment.runs[segment.run_count++] = {
        .glyph = StatusGlyph::Warning, .tone = StatusTone::Warning, .text = text.warnings};
  }
  bar.SetSegment(StatusBarSegmentId::Problems, segment);
}

void StatusBarModelService::SetLspSegment(StatusBarService& bar, const Operations& operations, bool editor_shown) {
  const bool shown = editor_shown && operations.lsp_footer && operations.lsp_footer(lsp_text_, lsp_tooltip_);
  bar.SetSegment(StatusBarSegmentId::Lsp, shown ? Segment{.text = lsp_text_,
                                                          .tooltip = lsp_tooltip_,
                                                          .visible = true,
                                                          .tone = StatusTone::Warning}
                                                : Segment{});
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
