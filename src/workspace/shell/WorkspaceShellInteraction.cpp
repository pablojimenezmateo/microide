#include "workspace/services/TerminalPanelService.h"
#include "workspace/state/ToolTab.h"
#include "workspace/shell/WorkspaceShell.h"

#include "workspace/WorkspacePathUtils.h"

#include <cctype>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "editor/FoldingModel.h"
#include "editor/LineSpan.h"
#include "editor/TextViewport.h"
#include "util/StringUtil.h"

namespace microide::workspace {

namespace {

bool IsBlankOrWhitespace(std::string_view text) {
  for (const char ch : text) {
    if (util::IsAsciiSpace(static_cast<unsigned char>(ch)) == 0) {
      return false;
    }
  }
  return true;
}

std::string JoinLineRange(editor::LineSpan lines,
                          std::size_t first,
                          std::size_t last_inclusive) {
  std::string joined;
  const std::size_t clamped_last = std::min(last_inclusive, lines.empty() ? 0 : lines.size() - 1);
  for (std::size_t line = first; line <= clamped_last && line < lines.size(); ++line) {
    if (line > first) {
      joined.push_back('\n');
    }
    joined += lines[line];
  }
  return joined;
}

}

void WorkspaceShell::MoveFileFinderSelection(int delta) {
  context_.current_project_state.file_finder.MoveSelection(delta);
  if (context_.current_project_state.overlay.visible) {
    const auto layout = CurrentWorkspaceLayout();
    if (!layout.has_value()) {
      return;
    }
    RevealOverlaySelection(ComputeOverlayRect(layout->overlay_anchor));
  }
  RequestPreparedFrame();
}

WorkspaceShell::TextInputSurface WorkspaceShell::CurrentTextInputSurface() const {
  if (context_.prompts.dirty_visible) {
    return TextInputSurface::None;
  }

  if (context_.prompts.surface_visible) {
    return context_.prompts.surface.kind == PromptSurfaceState::Kind::TextInput
               ? TextInputSurface::PromptInput
               : TextInputSurface::None;
  }

  if (MenuSurfaceCapturingMouse()) {
    return TextInputSurface::None;
  }

  if (context_.current_project_state.overlay.visible) {
    const bool overlay_focused =
        context_.current_project_state.surface.focus == FocusTarget::Overlay;
    switch (context_.current_project_state.overlay.mode) {
      case OverlayMode::BufferSearch:
        if (overlay_focused) {
          return TextInputSurface::BufferSearch;
        }
        break;
      case OverlayMode::BufferReplace:
        if (overlay_focused) {
          return context_.current_project_state.overlay.buffer_search_field ==
                         BufferSearchField::Search
                     ? TextInputSurface::BufferReplaceSearch
                     : TextInputSurface::BufferReplaceReplace;
        }
        break;
      case OverlayMode::CommitPicker:
        return TextInputSurface::CommitPicker;
      case OverlayMode::QuickPick:
        return TextInputSurface::QuickPick;
      case OverlayMode::CommandPalette:
        return TextInputSurface::CommandPalette;
      case OverlayMode::Completion:
        return ActiveEditableViewport() != nullptr ? TextInputSurface::Editor
                                                   : TextInputSurface::None;
      case OverlayMode::CodeActions:
        return TextInputSurface::None;
      case OverlayMode::FileFinder:
      default:
        return TextInputSurface::FileFinder;
    }
  }

  if (ToolTabHasFocus(context_.current_project_state, TabEntry::Kind::Shortcuts)) {
    return TextInputSurface::ShortcutsQuery;
  }

  if (ToolTabHasFocus(context_.current_project_state, TabEntry::Kind::Settings)) {
    if (settings_view_service_.EditingValue()) {
      return TextInputSurface::SettingsValueEdit;
    }
    return settings_view_service_.FocusedPane() == SettingsPane::Filter ? TextInputSurface::SettingsQuery
                                                                         : TextInputSurface::None;
  }

  if (context_.current_project_state.surface.focus == FocusTarget::Sidebar && context_.current_project_state.sidebar.visible &&
      ActiveSidebarMode() == SidebarMode::Search &&
      context_.current_project_state.overlay.workflow.project_search.editing) {
    switch (context_.current_project_state.overlay.workflow.project_search.edit_field) {
      case ProjectSearchEditField::Replace:
        return TextInputSurface::SidebarSearchReplace;
      case ProjectSearchEditField::Include:
        return TextInputSurface::SidebarSearchInclude;
      case ProjectSearchEditField::Exclude:
        return TextInputSurface::SidebarSearchExclude;
      case ProjectSearchEditField::Query:
      default:
        return TextInputSurface::SidebarSearchQuery;
    }
  }

  if (const ProjectWorkspaceState& state = context_.current_project_state;
      state.surface.focus == FocusTarget::Sidebar && state.sidebar.visible && state.sidebar.notes_filter.editing &&
      NotesFilterShown(ActiveSidebarMode(), !state.root.empty())) {
    return TextInputSurface::NotesFilter;
  }

  if (context_.current_project_state.surface.focus == FocusTarget::Sidebar &&
      context_.current_project_state.sidebar.visible && ActiveSidebarMode() == SidebarMode::Git &&
      context_.current_project_state.sidebar.git.commit_workflow.open) {
    return context_.current_project_state.sidebar.git.commit_workflow.focus_field ==
                   CommitWorkflowFocusField::Subject
               ? TextInputSurface::CommitSubject
               : TextInputSurface::CommitBody;
  }

  if (context_.current_project_state.surface.focus == FocusTarget::Editor && ActiveEditableViewport() != nullptr) {
    return TextInputSurface::Editor;
  }

  if (context_.current_project_state.surface.focus == FocusTarget::DebugPane &&
      context_.current_project_state.debug_pane.mode == DebugPaneMode::Variables &&
      context_.current_project_state.debug_variables.IsEditing()) {
    return TextInputSurface::DebugVariableEdit;
  }

  if (context_.current_project_state.surface.focus == FocusTarget::Panel) {
    if (BottomPanelShowsTerminal() && ActiveTerminalPane() != nullptr) {
      return terminal_find_service_.focused() ? TextInputSurface::TerminalFind
                                              : TextInputSurface::Terminal;
    }
  }

  return TextInputSurface::None;
}

bool WorkspaceShell::WriteClipboardText(std::string_view text) const {
  if (text.empty()) {
    return false;
  }
  return clipboard_.Write(text);
}

bool WorkspaceShell::WritePrimarySelectionText(std::string_view text) const {
  if (text.empty()) {
    return false;
  }
  if (primary_selection_text_writer_) {
    return primary_selection_text_writer_(text);
  }
  return SDL_SetPrimarySelectionText(std::string(text).c_str());
}

std::optional<std::string> WorkspaceShell::ReadPrimarySelectionText() const {
  if (primary_selection_text_reader_) {
    return primary_selection_text_reader_();
  }

  char* selection_text = SDL_GetPrimarySelectionText();
  if (selection_text == nullptr) {
    return std::nullopt;
  }

  std::string copied_text(selection_text);
  SDL_free(selection_text);
  return copied_text;
}

void WorkspaceShell::SyncPrimarySelectionWithActiveEditor() {
  const editor::TextViewport* viewport = ActiveNavigableViewport();
  if (viewport == nullptr || !viewport->has_selection()) {
    return;
  }

  const std::string text = viewport->SelectedText();
  if (!text.empty()) {
    WritePrimarySelectionText(text);
  }
}

void WorkspaceShell::SyncPrimarySelectionWithTerminalSelection() {
  if (!TerminalPanelService::HasSelection(context_.current_project_state)) {
    return;
  }

  const std::string text = TerminalPanelService::SelectedText(context_.current_project_state);
  if (!text.empty()) {
    WritePrimarySelectionText(text);
  }
}

std::optional<std::string> WorkspaceShell::SelectionTextWithContext() {
  editor::TextViewport* viewport = ActiveNavigableViewport();
  if (viewport == nullptr) {
    return std::nullopt;
  }

  std::string body;
  std::size_t start_line = 0;
  std::size_t end_line = 0;

  const std::optional<editor::SelectionRange> range = viewport->selection_range();
  if (range.has_value() && viewport->has_selection()) {
    body = viewport->SelectedText();
    if (body.empty()) {
      return std::nullopt;
    }
    start_line = range->start.line;
    end_line = range->end.line;
    if (range->end.column == 0 && range->end.line > range->start.line) {
      --end_line;
    }
  } else {
    const editor::LineSpan lines = viewport->lines();
    const std::size_t cursor = viewport->cursor_line();
    if (cursor >= lines.size()) {
      return std::nullopt;
    }
    start_line = cursor;
    end_line = cursor;
    if (IsBlankOrWhitespace(lines[cursor])) {
      const editor::FoldingModel* folding_model = EnsureActiveFoldingModelFresh();
      const std::optional<editor::FoldRange> fold =
          folding_model != nullptr ? folding_model->InnermostFoldContaining(cursor)
                                    : std::nullopt;
      if (fold.has_value()) {
        start_line = fold->opener_line;
        end_line = std::min(fold->closer_line, lines.empty() ? 0 : lines.size() - 1);
      }
    }
    body = JoinLineRange(lines, start_line, end_line);
  }

  const std::filesystem::path path = viewport->path().lexically_normal();
  std::string path_label = RelativePathLabel(context_.current_project_state.root, path);
  if (path_label.empty()) {
    path_label = path.empty() ? "Untitled" : path.string();
  }

  std::string result;
  if (const editor::FoldingModel* folding_model = EnsureActiveFoldingModelFresh();
      folding_model != nullptr) {
    const std::optional<editor::FoldRange> enclosing =
        folding_model->InnermostFoldContaining(start_line);
    if (enclosing.has_value() && enclosing->opener_line < start_line &&
        enclosing->opener_line < viewport->lines().size()) {
      const std::string opener =
          util::TrimAsciiWhitespace(viewport->lines().LineView(enclosing->opener_line));
      if (!opener.empty()) {
        result += "// context: ";
        result += opener;
        result.push_back('\n');
      }
    }
  }

  result += PathLineReference(path_label, start_line, end_line);
  result.push_back('\n');
  result += body;
  return result;
}

}
