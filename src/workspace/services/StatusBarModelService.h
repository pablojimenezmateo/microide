#pragma once

#include <cstdint>

#include <filesystem>
#include <functional>
#include <optional>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "editor/RuntimeSyntaxRegistry.h"
#include "project/GitCommandUtil.h"
#include "editor/TextViewport.h"
#include "workspace/services/LayoutModeService.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

class StatusBarModelService {
 public:
  struct Operations {
    std::function<project::GitAvailability(const std::filesystem::path&)> git_availability;
    std::function<std::optional<std::string>(const std::filesystem::path&)> read_head_branch;
    std::function<bool(std::string&, std::string&)> lsp_footer;
    std::string_view startup_mode_text;
    std::string_view startup_mode_tooltip;
  };

  static constexpr std::uint64_t kMessageLifetimeMs = 2000;

  project::GitAvailability GitAvailability() const { return git_availability_; }
  void Refresh(StatusBarService& status_bar_service,
               const Operations& operations,
               const ProjectWorkspaceState& project_state,
               const editor::TextViewport* active_viewport);

  void PostMessage(std::string_view text, StatusTone tone, std::uint64_t now_ms);
  void HoldMessage(std::string_view text);
  [[nodiscard]] bool ExpireMessage(std::uint64_t now_ms);
  std::string_view message_text() const { return message_.text; }
  std::optional<std::uint64_t> MessageDelayMs(std::uint64_t now_ms) const;

 private:
  struct TransientMessage {
    std::string text;
    StatusTone tone = StatusTone::Default;
    std::optional<std::uint64_t> expiry_ms;
  };
  TransientMessage message_;

  struct HeadBranchCache {
    std::filesystem::path project_root;
    std::uint64_t marker_generation = 0;
    std::string branch;
    bool valid = false;
  };

  struct BranchSegmentCache {
    std::string branch;
    bool dirty = false;
    std::string label;
    std::string tooltip;
    bool valid = false;
  };

  struct MarkerProbeCache {
    std::filesystem::path project_root;
    std::uint64_t marker_generation = 0;
    project::GitAvailability availability = project::GitAvailability::Unknown;
    bool valid = false;
  };

  HeadBranchCache head_branch_cache_;
  MarkerProbeCache marker_probe_cache_;
  project::GitAvailability git_availability_ = project::GitAvailability::Unknown;

  struct GitSnapshotDerivedCache {
    std::filesystem::path raw_root;
    std::filesystem::path normalized_root;
    std::uint64_t snapshot_generation = 0;
    std::size_t entry_count = 0;
    bool has_worktree_changes = false;
    bool worktree_scan_valid = false;
  };
  GitSnapshotDerivedCache git_derived_cache_;

  struct EditorSegmentsCache {
    const editor::TextViewport* viewport = nullptr;
    std::size_t cursor_line = 0;
    std::size_t cursor_column = 0;
    std::uint64_t content_revision = 0;
    std::size_t line_column_tab_size = 0;
    bool soft_tabs = false;
    std::size_t tab_size = 0;
    std::size_t errors = 0;
    std::size_t warnings = 0;
    std::string line_column_text;
    std::string indent_text;
    std::string problems_text;
    std::string error_count_text;
    std::string warning_count_text;
    std::string language_tooltip_source;
    std::string language_tooltip;
    std::optional<std::pair<editor::TextViewport::TextEncoding, bool>> encoding_key;
    std::string encoding_label;
    std::optional<std::pair<editor::TextViewport::LineEnding, bool>> line_ending_key;
    std::string line_ending_label;
    std::string lsp_text;
    std::string lsp_tooltip;
  };

  BranchSegmentCache branch_segment_cache_;
  struct WorktreeSegmentCache {
    std::size_t count = 0;
    std::string text;
  } worktree_segment_cache_;
  EditorSegmentsCache editor_segments_cache_;
};

std::string ProblemsSegmentText(std::size_t errors, std::size_t warnings);

}
