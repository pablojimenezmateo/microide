#pragma once

#include <cstdint>

#include <filesystem>
#include <functional>
#include <optional>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>

#include "editor/RuntimeSyntaxRegistry.h"
#include "editor/TextViewport.h"
#include "project/GitCommandUtil.h"
#include "util/Memo.h"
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

  using ProjectAtMarker = std::tuple<std::filesystem::path, std::uint64_t>;
  using CaretPlace = std::tuple<const editor::TextViewport*, std::size_t, std::size_t, std::uint64_t, std::size_t>;

  struct BranchText {
    std::string label;
    std::string tooltip;
  };
  struct ProblemsText {
    std::string text;
    std::string errors;
    std::string warnings;
  };

  void RefreshGitSegments(StatusBarService& bar, const Operations& operations, const ProjectWorkspaceState& project);
  bool ProbeRepository(const Operations& operations, const GitSidebarState& git, const std::filesystem::path& root);
  bool HasWorktreeChanges(const ProjectWorkspaceState& project);
  std::string_view BranchName(const Operations& operations, const GitSidebarState& git,
                              const std::filesystem::path& root);
  void SetBranchSegment(StatusBarService& bar, std::string_view branch, bool dirty);
  void SetWorktreesSegment(StatusBarService& bar, std::size_t count);

  void RefreshEditorSegments(StatusBarService& bar, const editor::TextViewport* viewport,
                             const EditorPreferences& preferences);
  void SetLineColumnSegment(StatusBarService& bar, const editor::TextViewport& viewport);
  void SetIndentSegment(StatusBarService& bar, const editor::TextViewport& viewport,
                        const EditorPreferences& preferences);
  void SetLanguageSegment(StatusBarService& bar, const std::string& filetype);
  void SetEncodingSegment(StatusBarService& bar, const editor::TextViewport& viewport);
  void SetLineEndingSegment(StatusBarService& bar, const editor::TextViewport& viewport);
  void SetProblemsSegment(StatusBarService& bar, std::size_t errors, std::size_t warnings);
  void SetLspSegment(StatusBarService& bar, const Operations& operations, bool editor_shown);

  project::GitAvailability git_availability_ = project::GitAvailability::Unknown;
  util::Memo<std::filesystem::path, std::filesystem::path> normalized_root_;
  util::Memo<ProjectAtMarker, project::GitAvailability> marker_probe_;
  util::Memo<ProjectAtMarker, std::string> head_branch_;
  util::Memo<std::tuple<std::uint64_t, std::size_t>, bool> worktree_changes_;
  util::Memo<std::tuple<std::string, bool>, BranchText> branch_text_;
  util::Memo<std::size_t, std::string> worktrees_text_;
  util::Memo<CaretPlace, std::string> line_column_text_;
  util::Memo<std::tuple<bool, std::size_t>, std::string> indent_text_;
  util::Memo<std::string, std::string> language_tooltip_;
  util::Memo<std::tuple<editor::TextViewport::TextEncoding, bool>, std::string> encoding_label_;
  util::Memo<std::tuple<editor::TextViewport::LineEnding, bool>, std::string> line_ending_label_;
  util::Memo<std::tuple<std::size_t, std::size_t>, ProblemsText> problems_text_;
  std::string lsp_text_;
  std::string lsp_tooltip_;
};

std::string ProblemsSegmentText(std::size_t errors, std::size_t warnings);

}
