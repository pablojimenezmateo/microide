#include "workspace/shell/WorkspaceShell.h"

#include "workspace/PickerLayout.h"
#include "workspace/ProjectSearchPanelLayout.h"
#include "workspace/SidebarMetrics.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "editor/SingleLineEditor.h"
#include "util/PerformanceTrace.h"
#include "util/StringUtil.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/render/SingleLineViewMetrics.h"
#include "workspace/state/ToolTab.h"
#include "workspace/debug/DebugPaneSections.h"

namespace microide::workspace {

namespace {

constexpr float kSingleLineInputTextPadX = ui::kGapM;

void PlaceCaret(editor::SingleLineEditor& state, std::size_t byte_offset, bool extend) {
  const std::size_t clamped = std::min(byte_offset, state.text().size());
  if (extend) {
    state.ExtendSelectionTo(clamped);
    return;
  }
  state.SetSelectionAnchor(std::nullopt);
  state.SetCaret(clamped);
}

std::size_t ByteOffsetAt(const render::TextRenderer& text_renderer, const WorkspaceShell::SingleLineInput& input,
                         float x) {
  const float available = std::max(1.0f, input.frame.w - 2.0f * kSingleLineInputTextPadX);
  return SingleLineByteOffsetAt(text_renderer, *input.editor, {}, available,
                                x - input.frame.x - kSingleLineInputTextPadX);
}

TextInputSurface OverlayInputSurface(OverlayMode mode) {
  switch (mode) {
    case OverlayMode::FileFinder:
      return TextInputSurface::FileFinder;
    case OverlayMode::BufferSearch:
      return TextInputSurface::BufferSearch;
    case OverlayMode::BufferReplace:
      return TextInputSurface::BufferReplaceSearch;
    case OverlayMode::CommitPicker:
      return TextInputSurface::CommitPicker;
    case OverlayMode::QuickPick:
      return TextInputSurface::QuickPick;
    case OverlayMode::CommandPalette:
      return TextInputSurface::CommandPalette;
    case OverlayMode::Completion:
    case OverlayMode::CodeActions:
      break;
  }
  return TextInputSurface::None;
}

}

std::optional<WorkspaceShell::SingleLineInput> WorkspaceShell::OverlayInputOn(TextInputSurface surface,
                                                                             const WorkspaceLayout& layout) {
  auto& state = context_.current_project_state;
  const bool replace_field = surface == TextInputSurface::BufferReplaceReplace;
  if (!state.overlay.visible ||
      OverlayInputSurface(state.overlay.mode) != (replace_field ? TextInputSurface::BufferReplaceSearch : surface)) {
    return std::nullopt;
  }
  auto& workflow = state.overlay.workflow;
  const auto picker = [&](editor::SingleLineEditor& query) {
    return SingleLineInput{surface, LayoutPicker(ComputeOverlayRect(layout.overlay_anchor), 0.0f).input, &query};
  };
  switch (surface) {
    case TextInputSurface::FileFinder:
      return picker(state.file_finder.query_state());
    case TextInputSurface::CommitPicker:
      return picker(workflow.compare_picker.query);
    case TextInputSurface::QuickPick:
      return picker(workflow.quick_pick.query);
    case TextInputSurface::CommandPalette:
      return picker(workflow.command_palette.query);
    default:
      break;
  }
  const FindWidgetLayout widget =
      ComputeBufferFindWidgetLayout(ActiveTabSurface(layout), state.overlay.mode == OverlayMode::BufferReplace);
  return replace_field ? SingleLineInput{surface, widget.replace_field, &workflow.buffer_search.replace_text}
                       : SingleLineInput{surface, widget.search_field, &workflow.buffer_search.query};
}

std::optional<WorkspaceShell::SingleLineInput> WorkspaceShell::SidebarInputOn(TextInputSurface surface,
                                                                             const WorkspaceLayout& layout) {
  auto& state = context_.current_project_state;
  if (!state.sidebar.visible) {
    return std::nullopt;
  }
  const SidebarMode mode = ActiveSidebarMode();
  if (surface == TextInputSurface::NotesFilter) {
    return NotesFilterShown(mode, !state.root.empty())
               ? std::optional(SingleLineInput{surface, NotesFilterRect(layout.sidebar), &state.sidebar.notes_filter.query})
               : std::nullopt;
  }
  if (surface == TextInputSurface::CommitSubject) {
    auto& workflow = state.sidebar.git.commit_workflow;
    return mode == SidebarMode::Git && workflow.open
               ? std::optional(SingleLineInput{surface, workflow.subject_field_rect, &workflow.subject})
               : std::nullopt;
  }
  if (mode != SidebarMode::Search) {
    return std::nullopt;
  }
  auto& search = state.overlay.workflow.project_search;
  for (const auto& field : project_search_panel::SidebarSearchFieldRects(layout.sidebar, search.scope_expanded)) {
    if (field.surface == surface) {
      return SingleLineInput{surface, field.rect, &search.edit_buffer};
    }
  }
  return std::nullopt;
}

std::optional<WorkspaceShell::SingleLineInput> WorkspaceShell::SingleLineInputOn(TextInputSurface surface,
                                                                                const WorkspaceLayout& layout) {
  ProjectWorkspaceState& state = context_.current_project_state;
  switch (surface) {
    case TextInputSurface::PromptInput:
      return context_.prompts.surface_visible && context_.prompts.surface.kind == PromptSurfaceState::Kind::TextInput
                 ? std::optional(SingleLineInput{surface, PromptGeometry(layout).input, &context_.prompts.surface.input})
                 : std::nullopt;
    case TextInputSurface::FileFinder:
    case TextInputSurface::BufferSearch:
    case TextInputSurface::BufferReplaceSearch:
    case TextInputSurface::BufferReplaceReplace:
    case TextInputSurface::CommitPicker:
    case TextInputSurface::QuickPick:
    case TextInputSurface::CommandPalette:
      return OverlayInputOn(surface, layout);
    case TextInputSurface::SidebarSearchQuery:
    case TextInputSurface::SidebarSearchReplace:
    case TextInputSurface::SidebarSearchInclude:
    case TextInputSurface::SidebarSearchExclude:
    case TextInputSurface::NotesFilter:
    case TextInputSurface::CommitSubject:
      return SidebarInputOn(surface, layout);
    case TextInputSurface::TerminalFind:
      return terminal_find_service_.visible() && BottomPanelShowsTerminal()
                 ? std::optional(SingleLineInput{
                       surface, ComputeTerminalFindWidgetLayout(ActiveTerminalBodyRect(layout), layout).search_field,
                       &terminal_find_service_.query()})
                 : std::nullopt;
    case TextInputSurface::ShortcutsQuery:
      return frame_state_.shortcuts_tab.vm.visible
                 ? std::optional(SingleLineInput{surface, frame_state_.shortcuts_tab.vm.filter_rect,
                                                 &shortcuts_view_service_.QueryEditor()})
                 : std::nullopt;
    case TextInputSurface::SettingsQuery:
      return SingleLineInput{surface, frame_state_.settings_card.vm.filter_rect, &settings_view_service_.QueryEditor()};
    case TextInputSurface::SettingsValueEdit:
      return SingleLineInput{surface, EditedSettingValueRect(frame_state_.settings_card.vm),
                             &settings_view_service_.ValueEditor()};
    case TextInputSurface::DebugVariableEdit: {
      DebugValueTreePane* const edited = EditedDebugValue(state);
      return edited != nullptr && frame_state_.debug_pane.visible
                 ? std::optional(SingleLineInput{
                       surface, frame_state_.debug_pane.edits[DebugPaneSectionIndex(state.debug_pane.mode)].field,
                       &edited->EditBuffer()})
                 : std::nullopt;
    }
    case TextInputSurface::CommitBody:
    case TextInputSurface::None:
    case TextInputSurface::Editor:
    case TextInputSurface::Terminal:
      break;
  }
  return std::nullopt;
}

std::optional<WorkspaceShell::SingleLineInput> WorkspaceShell::SingleLineInputAt(const WorkspaceLayout& layout,
                                                                                float x, float y) {
  const auto first_under_the_pointer =
      [&](std::initializer_list<TextInputSurface> surfaces) -> std::optional<SingleLineInput> {
    for (const TextInputSurface surface : surfaces) {
      const std::optional<SingleLineInput> input = SingleLineInputOn(surface, layout);
      if (input.has_value() && input->frame.w > 0.0f && Contains(input->frame, x, y)) {
        return input;
      }
    }
    return std::nullopt;
  };
  if (context_.prompts.dirty_visible) {
    return std::nullopt;
  }
  if (context_.prompts.surface_visible) {
    return first_under_the_pointer({TextInputSurface::PromptInput});
  }
  if (const OverlayState& overlay = context_.current_project_state.overlay; overlay.visible) {
    if (Contains(ComputeOverlayRect(layout.overlay_anchor), x, y)) {
      return first_under_the_pointer({OverlayInputSurface(overlay.mode), TextInputSurface::BufferReplaceReplace});
    }
    if (OverlayIsModal(overlay.mode)) {
      return std::nullopt;
    }
  }
  if (const std::optional<SingleLineInput> in_the_sidebar = first_under_the_pointer(
          {TextInputSurface::SidebarSearchQuery, TextInputSurface::SidebarSearchReplace,
           TextInputSurface::SidebarSearchInclude, TextInputSurface::SidebarSearchExclude,
           TextInputSurface::NotesFilter, TextInputSurface::CommitSubject});
      in_the_sidebar.has_value() || OverFloatingSidebarPanel(layout, x, y)) {
    return in_the_sidebar;
  }
  if (const SettingsPickerViewModel& picker = frame_state_.settings_card.vm.value_picker;
      picker.visible && Contains(picker.rect, x, y)) {
    return std::nullopt;
  }
  return first_under_the_pointer({TextInputSurface::TerminalFind, TextInputSurface::ShortcutsQuery,
                                  TextInputSurface::SettingsValueEdit, TextInputSurface::SettingsQuery,
                                  TextInputSurface::DebugVariableEdit});
}

void WorkspaceShell::FocusSingleLineInput(TextInputSurface surface) {
  auto& state = context_.current_project_state;
  const auto edit_search_field = [&](ProjectSearchEditField field) {
    const auto& search = state.overlay.workflow.project_search;
    if (search.editing && search.edit_field == field) {
      return;
    }
    if (search.editing) {
      CommitProjectSearchEdit();
    }
    BeginProjectSearchEdit(field);
  };
  const auto focus_tool_tab = [&](TabEntry::Kind kind) {
    if (const std::optional<std::size_t> group = GroupShowingTool(state, kind)) {
      (void)MakeEditorTabService().FocusEditorGroupAt(*group);
    }
    state.surface.focus = FocusTarget::Editor;
  };
  switch (surface) {
    case TextInputSurface::TerminalFind:
      terminal_find_service_.SetFocused(true);
      state.surface.focus = FocusTarget::Panel;
      return;
    case TextInputSurface::ShortcutsQuery:
      focus_tool_tab(TabEntry::Kind::Shortcuts);
      return;
    case TextInputSurface::SettingsQuery:
      focus_tool_tab(TabEntry::Kind::Settings);
      if (settings_view_service_.EditingValue()) {
        settings_view_service_.CancelValueEdit();
      }
      settings_view_service_.SetFocusedPane(SettingsPane::Filter);
      return;
    case TextInputSurface::SettingsValueEdit:
      focus_tool_tab(TabEntry::Kind::Settings);
      return;
    case TextInputSurface::DebugVariableEdit:
      state.surface.focus = FocusTarget::DebugPane;
      return;
    case TextInputSurface::BufferReplaceSearch:
      state.overlay.buffer_search_field = BufferSearchField::Search;
      break;
    case TextInputSurface::BufferReplaceReplace:
      state.overlay.buffer_search_field = BufferSearchField::Replace;
      break;
    case TextInputSurface::SidebarSearchQuery:
      edit_search_field(ProjectSearchEditField::Query);
      break;
    case TextInputSurface::SidebarSearchReplace:
      edit_search_field(ProjectSearchEditField::Replace);
      break;
    case TextInputSurface::SidebarSearchInclude:
      edit_search_field(ProjectSearchEditField::Include);
      break;
    case TextInputSurface::SidebarSearchExclude:
      edit_search_field(ProjectSearchEditField::Exclude);
      break;
    case TextInputSurface::NotesFilter:
      state.sidebar.notes_filter.editing = true;
      break;
    case TextInputSurface::CommitSubject:
      state.sidebar.git.commit_workflow.focus_field = CommitWorkflowFocusField::Subject;
      break;
    case TextInputSurface::PromptInput:
      return;
    default:
      break;
  }
  const bool in_the_overlay = state.overlay.visible && (surface == OverlayInputSurface(state.overlay.mode) ||
                                                        surface == TextInputSurface::BufferReplaceReplace);
  state.surface.focus = in_the_overlay ? FocusTarget::Overlay : FocusTarget::Sidebar;
}

bool WorkspaceShell::HandleSingleLineInputMouseDown(const SDL_Event& event,
                                                     const WorkspaceLayout& layout) {
  if (event.button.button != SDL_BUTTON_LEFT) {
    return false;
  }

  const OverlayState& overlay = context_.current_project_state.overlay;
  const bool modal_up = context_.prompts.surface_visible ||
                        (overlay.visible && OverlayIsModal(overlay.mode));
  if (auto& workflow = context_.current_project_state.sidebar.git.commit_workflow;
      !modal_up && context_.current_project_state.sidebar.visible &&
      ActiveSidebarMode() == SidebarMode::Git && workflow.open &&
      workflow.body_field_rect.w > 0.0f &&
      Contains(workflow.body_field_rect, static_cast<float>(event.button.x),
               static_cast<float>(event.button.y))) {
    workflow.focus_field = CommitWorkflowFocusField::Body;
    context_.current_project_state.surface.focus = FocusTarget::Sidebar;
    editor::TextViewport& body = workflow.body;
    const float line_height = std::max(1.0f, text_renderer_.LineHeight());
    const float char_width = std::max(1.0f, text_renderer_.CharWidth());
    const float text_x = workflow.body_field_rect.x + 6.0f;
    const float top_y = workflow.body_field_rect.y + 3.0f;
    const std::size_t line_count = body.line_count();
    const int row = static_cast<int>((static_cast<float>(event.button.y) - top_y) / line_height);
    const std::size_t line =
        line_count == 0
            ? 0
            : std::min(line_count - 1,
                       body.scroll_line() + static_cast<std::size_t>(std::max(0, row)));
    const std::size_t visual_col = static_cast<std::size_t>(
        std::max(0.0f, (static_cast<float>(event.button.x) - text_x) / char_width) + 0.5f);
    body.MoveCursorToVisualColumn(line, visual_col, false);
    if (event.button.clicks >= 3) {
      body.SelectLineAtCursor();
    } else if (event.button.clicks == 2) {
      body.SelectWordOrRunAtCursor();
    }
    ResetCaretBlink();
    return true;
  }

  util::PerformanceTrace::Scope perf_scope("WorkspaceShell::HandleSingleLineInputMouseDown");
  const std::optional<SingleLineInput> input = SingleLineInputAt(layout, event.button.x, event.button.y);
  if (!input.has_value()) {
    return false;
  }
  if (overlay.visible && overlay.mode == OverlayMode::Completion) {
    DismissOverlay();
  }
  FocusSingleLineInput(input->surface);

  editor::SingleLineEditor& editor = *input->editor;
  const std::size_t byte = ByteOffsetAt(text_renderer_, *input, event.button.x);
  if (event.button.clicks >= 3) {
    editor.SelectAll();
  } else if (event.button.clicks == 2) {
    PlaceCaret(editor, byte, false);
    (void)editor.SelectWordAt(byte);
  } else {
    PlaceCaret(editor, byte, (context_.interaction_state.key_modifiers & SDL_KMOD_SHIFT) != 0);
    context_.interaction_state.drag_target = DragTarget::SingleLineSelection;
    context_.interaction_state.single_line_drag_surface = input->surface;
  }

  ResetCaretBlink();
  return true;
}

bool WorkspaceShell::HandleSingleLineInputDrag(const SDL_Event& event,
                                                const WorkspaceLayout& layout) {
  InteractionState& interaction = context_.interaction_state;
  if (interaction.drag_target != DragTarget::SingleLineSelection) {
    return false;
  }
  const std::optional<SingleLineInput> input = (event.motion.state & SDL_BUTTON_LMASK) != 0
                                                   ? SingleLineInputOn(interaction.single_line_drag_surface, layout)
                                                   : std::nullopt;
  if (!input.has_value() || input->frame.w <= 0.0f) {
    interaction.drag_target = DragTarget::None;
    interaction.single_line_drag_surface = TextInputSurface::None;
    return false;
  }
  input->editor->ExtendSelectionTo(ByteOffsetAt(text_renderer_, *input, event.motion.x));
  ResetCaretBlink();
  return true;
}

}
