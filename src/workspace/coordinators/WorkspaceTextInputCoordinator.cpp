#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "editor/SingleLineKeyHandler.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/shell/WorkspaceShell.h"
#include "util/InvokeIfSet.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/QuickPickService.h"
#include "workspace/services/AssistService.h"
#include "workspace/services/ShortcutsViewService.h"
#include "workspace/debug/DebugPaneSections.h"

namespace microide::workspace {

namespace {
}

TextInputCoordinator::TextInputCoordinator(ProjectWorkspaceState& state,
                                           PromptState& prompts,
                                           MenuSurfaceState& menu_state,
                                           TextInputState& text_input_state,
                                           Services services,
                                           Operations operations)
    : state_(state),
      prompts_(prompts),
      menu_state_(menu_state),
      text_input_state_(text_input_state),
      services_(services),
      operations_(std::move(operations)) {}

void TextInputCoordinator::SyncTextInputSurface(SDL_Window* window) {
  const TextInputSurface current_surface = operations_.current_text_input_surface();
  if (current_surface == text_input_state_.active_surface) {
    return;
  }

  for (const TextInputSurface surface : {text_input_state_.active_surface, current_surface}) {
    if (surface != TextInputSurface::Editor && surface != TextInputSurface::Terminal) {
      RequestSurfaceRedraw(surface);
    }
  }
  text_input_state_.active_surface = current_surface;
  text_input_state_.composition = TextCompositionState{};
  SDL_Window* target_window = window != nullptr ? window : SDL_GetKeyboardFocus();
  if (target_window != nullptr) {
    SDL_ClearComposition(target_window);
  }
}

bool TextInputCoordinator::CompositionConsumesKey(SDL_Keycode key, SDL_Keymod modifiers) const {
  if (text_input_state_.composition.text.empty() ||
      text_input_state_.composition.surface != operations_.current_text_input_surface() ||
      (modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
    return false;
  }

  switch (key) {
    case SDLK_SPACE:
    case SDLK_BACKSPACE:
    case SDLK_DELETE:
    case SDLK_ESCAPE:
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_TAB:
    case SDLK_UP:
    case SDLK_DOWN:
    case SDLK_LEFT:
    case SDLK_RIGHT:
    case SDLK_HOME:
    case SDLK_END:
    case SDLK_PAGEUP:
    case SDLK_PAGEDOWN:
      return true;
    default:
      return false;
  }
}

void TextInputCoordinator::RequestSurfaceRedraw(TextInputSurface surface) {
  switch (surface) {
    case TextInputSurface::PromptInput:
      operations_.request_frame();
      break;
    case TextInputSurface::DebugVariableEdit:
      operations_.request_frame();
      break;
    case TextInputSurface::SidebarSearchQuery:
    case TextInputSurface::SidebarSearchReplace:
    case TextInputSurface::SidebarSearchInclude:
    case TextInputSurface::SidebarSearchExclude:
    case TextInputSurface::CommitSubject:
    case TextInputSurface::CommitBody:
      operations_.request_frame();
      break;
    case TextInputSurface::FileFinder:
    case TextInputSurface::BufferSearch:
    case TextInputSurface::BufferReplaceSearch:
    case TextInputSurface::BufferReplaceReplace:
    case TextInputSurface::CommitPicker:
    case TextInputSurface::QuickPick:
    case TextInputSurface::CommandPalette:
    case TextInputSurface::SettingsQuery:
    case TextInputSurface::SettingsValueEdit:
    case TextInputSurface::ShortcutsQuery:
    case TextInputSurface::NotesFilter:
      operations_.request_frame();
      break;
    case TextInputSurface::Editor:
      operations_.request_frame();
      break;
    case TextInputSurface::TerminalFind:
      operations_.request_frame();
      break;
    case TextInputSurface::None:
    case TextInputSurface::Terminal:
      break;
  }
}

bool TextInputCoordinator::SwitchQuickOpenMode(std::string_view query) {
  return operations_.switch_quick_open_mode && operations_.switch_quick_open_mode(query);
}

editor::SingleLineEditor* TextInputCoordinator::ActiveSingleLineTextState() {
  switch (operations_.current_text_input_surface()) {
    case TextInputSurface::PromptInput:
      return &prompts_.surface.input;
    case TextInputSurface::CommitPicker:
      return &state_.overlay.workflow.compare_picker.query;
    case TextInputSurface::QuickPick:
      return &state_.overlay.workflow.quick_pick.query;
    case TextInputSurface::CommandPalette:
      return &state_.overlay.workflow.command_palette.query;
    case TextInputSurface::BufferSearch:
    case TextInputSurface::BufferReplaceSearch:
      return &state_.overlay.workflow.buffer_search.query;
    case TextInputSurface::BufferReplaceReplace:
      return &state_.overlay.workflow.buffer_search.replace_text;
    case TextInputSurface::FileFinder:
      return &state_.file_finder.query_state();
    case TextInputSurface::SettingsQuery:
      return operations_.settings_query_editor ? operations_.settings_query_editor() : nullptr;
    case TextInputSurface::SettingsValueEdit:
      return operations_.settings_value_editor ? operations_.settings_value_editor() : nullptr;
    case TextInputSurface::ShortcutsQuery:
      return &services_.shortcuts_view.QueryEditor();
    case TextInputSurface::NotesFilter:
      return &state_.sidebar.notes_filter.query;
    case TextInputSurface::TerminalFind:
      return operations_.terminal_find_query_editor ? operations_.terminal_find_query_editor()
                                                    : nullptr;
    case TextInputSurface::SidebarSearchQuery:
    case TextInputSurface::SidebarSearchReplace:
    case TextInputSurface::SidebarSearchInclude:
    case TextInputSurface::SidebarSearchExclude:
      return &state_.overlay.workflow.project_search.edit_buffer;
    case TextInputSurface::DebugVariableEdit:
      return EditedDebugValue(state_) != nullptr ? &EditedDebugValue(state_)->EditBuffer() : nullptr;
    case TextInputSurface::CommitSubject:
      return &state_.sidebar.git.commit_workflow.subject;
    case TextInputSurface::CommitBody:
    case TextInputSurface::None:
    case TextInputSurface::Editor:
    case TextInputSurface::Terminal:
      return nullptr;
  }
  return nullptr;
}

bool TextInputCoordinator::ClearActiveSingleLineText() {
  editor::SingleLineEditor* text = ActiveSingleLineTextState();
  if (text == nullptr || text->text().empty()) {
    return false;
  }
  text->SetText({});
  RequestSingleLineTextRedraw(operations_.current_text_input_surface(), true);
  return true;
}

const editor::SingleLineEditor* TextInputCoordinator::ActiveSingleLineTextState() const {
  return const_cast<TextInputCoordinator*>(this)->ActiveSingleLineTextState();
}

void TextInputCoordinator::RequestSingleLineTextRedraw(TextInputSurface surface,
                                                       bool text_changed) {
  switch (surface) {
    case TextInputSurface::PromptInput:
      operations_.request_frame();
      break;
    case TextInputSurface::CommitPicker:
      if (text_changed) {
        services_.compare_merge.interactions().RefreshPicker();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::QuickPick:
      if (text_changed && SwitchQuickOpenMode(state_.overlay.workflow.quick_pick.query.text())) {
        break;
      }
      if (text_changed) {
        services_.quick_pick.Refilter();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::CommandPalette:
      if (text_changed && SwitchQuickOpenMode(state_.overlay.workflow.command_palette.query.text())) {
        break;
      }
      if (text_changed) {
        operations_.refresh_command_palette();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::BufferSearch:
    case TextInputSurface::BufferReplaceSearch:
      if (text_changed) {
        operations_.refresh_buffer_search();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::BufferReplaceReplace:
      operations_.request_frame();
      break;
    case TextInputSurface::TerminalFind:
      if (text_changed && operations_.refresh_terminal_find) {
        operations_.refresh_terminal_find();
      }
      operations_.request_frame();
      break;
    case TextInputSurface::FileFinder:
      if (text_changed && SwitchQuickOpenMode(state_.file_finder.query())) {
        break;
      }
      if (text_changed) {
        state_.file_finder.Refresh();
        operations_.reset_overlay_scroll();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::SettingsQuery:
      if (text_changed && operations_.refresh_settings_overlay) {
        operations_.refresh_settings_overlay();
      } else {
        operations_.request_frame();
      }
      break;
    case TextInputSurface::SettingsValueEdit:
      operations_.request_frame();
      break;
    case TextInputSurface::ShortcutsQuery:
      if (text_changed) {
        services_.shortcuts_view.SyncQueryFromEditor();
      }
      operations_.request_frame();
      break;
    case TextInputSurface::NotesFilter:
      if (text_changed) {
        services_.notes.Search().SetFilter(state_.sidebar.notes_filter.query.text());
      }
      operations_.request_frame();
      break;
    case TextInputSurface::SidebarSearchQuery:
    case TextInputSurface::SidebarSearchInclude:
    case TextInputSurface::SidebarSearchExclude:
      if (text_changed) {
        state_.overlay.workflow.project_search.search_on_type_due_ms =
            SDL_GetTicks() + ProjectSearchState::kSearchOnTypeDebounceMs;
      }
      operations_.request_frame();
      break;
    case TextInputSurface::SidebarSearchReplace:
    case TextInputSurface::CommitSubject:
    case TextInputSurface::CommitBody:
      operations_.request_frame();
      break;
    case TextInputSurface::DebugVariableEdit:
      operations_.request_frame();
      break;
    case TextInputSurface::None:
    case TextInputSurface::Editor:
    case TextInputSurface::Terminal:
      break;
  }
}

bool TextInputCoordinator::HandleTextEditing(const SDL_TextEditingEvent& event) {
  if (menu_state_.menu_bar_open || menu_state_.tree_context_menu.open) {
    if (!text_input_state_.composition.text.empty()) {
      operations_.request_frame();
    }
    text_input_state_.composition = TextCompositionState{};
    return true;
  }

  SyncTextInputSurface(nullptr);
  const TextInputSurface surface = operations_.current_text_input_surface();
  if (surface == TextInputSurface::None || surface == TextInputSurface::Terminal) {
    if (!text_input_state_.composition.text.empty()) {
      operations_.request_frame();
    }
    text_input_state_.composition = TextCompositionState{};
    return false;
  }

  if (event.text == nullptr || event.text[0] == '\0') {
    if (!text_input_state_.composition.text.empty()) {
      RequestSurfaceRedraw(surface);
    }
    text_input_state_.composition = TextCompositionState{};
    return true;
  }

  text_input_state_.composition.surface = surface;
  text_input_state_.composition.text = event.text;
  text_input_state_.composition.start = event.start;
  text_input_state_.composition.length = event.length;
  RequestSurfaceRedraw(surface);
  return true;
}

bool TextInputCoordinator::HandleTextInput(const SDL_TextInputEvent& event) {
  if (text_input_state_.swallow_next_text_input) {
    text_input_state_.swallow_next_text_input = false;
    return true;
  }
  if (menu_state_.menu_bar_open || menu_state_.tree_context_menu.open) {
    return true;
  }
  if (event.text == nullptr || event.text[0] == '\0' || prompts_.dirty_visible) {
    return false;
  }

  return InsertTextAtActiveSurface(event.text);
}

bool TextInputCoordinator::InsertTextAtActiveSurface(std::string_view input,
                                                     bool distribute_across_carets) {
  if (input.empty()) {
    return false;
  }

  SyncTextInputSurface(nullptr);
  text_input_state_.composition = TextCompositionState{};
  const TextInputSurface surface = operations_.current_text_input_surface();
  if (editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
      text_state != nullptr) {
    if (!text_state->Insert(input)) {
      return false;
    }
    RequestSingleLineTextRedraw(surface, true);
    return true;
  }
  switch (surface) {
    case TextInputSurface::PromptInput:
    case TextInputSurface::FileFinder:
    case TextInputSurface::BufferSearch:
    case TextInputSurface::BufferReplaceSearch:
    case TextInputSurface::BufferReplaceReplace:
    case TextInputSurface::CommitPicker:
    case TextInputSurface::QuickPick:
    case TextInputSurface::CommandPalette:
    case TextInputSurface::SettingsQuery:
    case TextInputSurface::SettingsValueEdit:
    case TextInputSurface::ShortcutsQuery:
    case TextInputSurface::SidebarSearchQuery:
    case TextInputSurface::SidebarSearchReplace:
    case TextInputSurface::SidebarSearchInclude:
    case TextInputSurface::SidebarSearchExclude:
    case TextInputSurface::DebugVariableEdit:
    case TextInputSurface::CommitSubject:
    case TextInputSurface::TerminalFind:
    case TextInputSurface::NotesFilter:
      return false;
    case TextInputSurface::CommitBody: {
      editor::TextViewport& body = state_.sidebar.git.commit_workflow.body;
      ClearCommitBodyHint(body);
      body.InsertText(input);
      operations_.reset_caret_blink();
      operations_.request_frame();
      return true;
    }
    case TextInputSurface::Editor:
      if (operations_.active_editable_viewport() == nullptr) {
        return false;
      }
      {
        editor::TextViewport* viewport = operations_.active_editable_viewport();
        if (viewport == nullptr) {
          return false;
        }
        const auto follow_completion = [this, input, distribute_across_carets] {
          services_.assist.AfterTyping(distribute_across_carets ? std::string_view{} : input);
        };
        if (services_.assist.snippets().TryInsertText(viewport, input)) {
          follow_completion();
          return true;
        }
        if (distribute_across_carets) {
          viewport->PasteText(input);
        } else {
          viewport->InsertText(input);
        }
        util::InvokeIfSet(operations_.mark_active_editor_folding_dirty);
        if (auto* compare_tab = operations_.active_compare_tab();
            compare_tab != nullptr && viewport == &compare_tab->right_viewport) {
          operations_.refresh_compare_tab_derived_state(*compare_tab);
          operations_.sync_compare_selection_from_viewport(*compare_tab, true);
        }
        if (auto* merge_tab = operations_.active_merge_tab();
            merge_tab != nullptr && viewport == &merge_tab->result_viewport) {
          operations_.update_merge_tracking_after_viewport_edit(*merge_tab);
        }
        operations_.reset_caret_blink();
        operations_.note_active_editable_edit();
        follow_completion();
        return true;
      }
    case TextInputSurface::Terminal:
      if (auto* terminal_tab = operations_.active_terminal_pane(); terminal_tab != nullptr) {
        operations_.clear_terminal_selection();
        terminal_tab->follow_tail = true;
        operations_.append_terminal_pending_input(input);
        terminal_tab->session.SendBytes(input);
        operations_.request_frame();
        return true;
      }
      return false;
    case TextInputSurface::None:
      return false;
  }
  return false;
}

bool TextInputCoordinator::HandleSingleLineKeyDown(const SDL_KeyboardEvent& event,
                                                   SDL_Keymod modifiers) {
  editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
  if (text_state == nullptr) {
    return false;
  }

  const std::string before_text = text_state->text();
  const TextInputSurface surface = operations_.current_text_input_surface();
  const bool handled = editor::SingleLineKeyHandler::HandleKeyDown(
      *text_state, event.key, modifiers,
      editor::SingleLineKeyHandler::Clipboard{
          .write_text = [this](const std::string& text) {
            (void)operations_.write_clipboard_text(text);
          },
          .read_text = [this]() { return operations_.read_clipboard_text(); },
      });

  if (!handled) {
    return false;
  }
  const bool text_changed = text_state->text() != before_text;
  RequestSingleLineTextRedraw(surface, text_changed);
  if (text_state->HasSelection()) {
    operations_.write_primary_selection_text(text_state->SelectedText());
  }
  return true;
}

bool TextInputCoordinator::HasSelectionAtActiveSingleLineSurface() const {
  const editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
  return text_state != nullptr && text_state->HasSelection();
}

bool TextInputCoordinator::HasActiveSingleLineTextSurface() const {
  return ActiveSingleLineTextState() != nullptr;
}

std::string TextInputCoordinator::SelectedTextAtActiveSingleLineSurface() const {
  const editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
  return text_state != nullptr ? text_state->SelectedText() : std::string{};
}

bool TextInputCoordinator::SelectAllAtActiveSingleLineSurface() {
  editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
  if (text_state == nullptr) {
    return false;
  }
  if (!text_state->SelectAll()) {
    RequestSingleLineTextRedraw(operations_.current_text_input_surface(), false);
    return false;
  }
  RequestSingleLineTextRedraw(operations_.current_text_input_surface(), false);
  return true;
}

bool TextInputCoordinator::CutSelectionAtActiveSingleLineSurface() {
  editor::SingleLineEditor* text_state = ActiveSingleLineTextState();
  if (text_state == nullptr) {
    return false;
  }
  const std::string selected = text_state->SelectedText();
  if (selected.empty() || !operations_.write_clipboard_text(selected)) {
    return false;
  }
  operations_.write_primary_selection_text(selected);
  if (!text_state->DeleteSelection()) {
    return false;
  }
  RequestSingleLineTextRedraw(operations_.current_text_input_surface(), true);
  return true;
}


}
