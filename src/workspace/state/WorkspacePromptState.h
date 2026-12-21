#pragma once

#include <optional>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "compare/BranchReviewStateTypes.h"
#include "compare/CompareReviewTypes.h"
#include "editor/EditTypes.h"
#include "editor/SingleLineEditor.h"
#include "workspace/RemoteServerStopText.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

enum class DirtyPathResolution {
  RequirePrompt,
  Save,
  Discard,
};

struct DirtyPromptState {
  enum class Kind {
    CloseTab,
    CloseTabs,
    CloseProject,
    Quit,
    RenamePath,
    DeletePath,
  };

  Kind kind = Kind::CloseTab;
  std::size_t tab_index = 0;
  std::size_t project_index = 0;
  std::vector<std::size_t> target_tabs;
  std::vector<std::size_t> dirty_tabs;
  std::size_t dirty_count = 0;
  std::filesystem::path path;
  int selected_action = 0;
  std::uint64_t tab_id = 0;
  std::vector<std::uint64_t> target_tab_ids;
  std::vector<std::uint64_t> dirty_tab_ids;
};

struct PromptModelRows {
  std::size_t first = 0;
  std::size_t last = 0;
};

struct PromptSurfaceState {
  enum class Kind {
    None,
    TextInput,
    Confirm,
  };

  enum class Action {
    CreateFile,
    CreateDirectory,
    RenamePath,
    DeletePath,
    DiscardGitChanges,
    DiscardGitEntry,
    DiscardPatchPreview,
    SetGitOutgoingBaseRef,
    OpenExternalUrl,
    ConfirmCommitAmend,
    ConfirmCommitNoVerify,
    ConfirmCommitWarnings,
    SetBreakpointCondition,
    SetBreakpointHitCondition,
    SetBreakpointLogMessage,
    AddWatchExpression,
    EditWatchExpression,
    EvaluateReplInput,
    RenameSymbol,
    ConfirmRenameSave,
    SaveAs,
    RemoteFolder,
    ConfirmProjectReplaceAll,
    CommandArguments,
    ConfirmCommand,
    ReviewComment,
    About,
    NewNote,
    NewNoteFolder,
    RenameNote,
    NoteReminder,
    ConfirmStopServer,
  };

  Kind kind = Kind::None;
  Action action = Action::CreateFile;
  std::filesystem::path path;
  std::size_t target_line = 0;
  std::optional<editor::SelectionRange> in_place_anchor;
  editor::SingleLineEditor input;
  std::string detail;
  std::string refusal;
  std::string refused_input;
  std::string command_name;
  std::string provider_id;
  std::string request_id;
  std::string tool_call_id;
  std::string tool_id;
  std::string capability_scope;
  int button_count = 2;
  int selected_button = 0;
  std::vector<std::string> completions;
  compare::BranchReviewTargetIdentity review_target;
  std::optional<compare::BranchReviewHunkIdentity> review_hunk;
  std::optional<compare::BranchReviewHunkIdentity> review_replaced_hunk;
  std::optional<compare::BranchReviewLineSpan> review_lines;
  std::optional<PromptModelRows> review_rows;
  std::string review_title;
  std::optional<ServerStopRequest> server_stop;
  std::string server_stop_title;
};

inline std::string_view ShownPromptRefusal(const PromptSurfaceState& surface) {
  return !surface.refusal.empty() && surface.input.text() == surface.refused_input ? std::string_view(surface.refusal)
                                                                                    : std::string_view{};
}

struct PromptState {
  bool dirty_visible = false;
  FocusTarget dirty_previous_focus = FocusTarget::Editor;
  DirtyPromptState dirty;
  bool surface_visible = false;
  FocusTarget surface_previous_focus = FocusTarget::Editor;
  PromptSurfaceState surface;
};

inline FocusTarget FocusBeneathPrompts(const PromptState& prompts, FocusTarget focus) {
  if (focus == FocusTarget::Overlay && prompts.dirty_visible) {
    focus = prompts.dirty_previous_focus;
  }
  if (focus == FocusTarget::Overlay && prompts.surface_visible) {
    focus = prompts.surface_previous_focus;
  }
  return focus;
}

}
