#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"

#include <optional>

#include "workspace/ListSelection.h"
#include "workspace/state/ToolTab.h"
#include "workspace/services/SettingsViewService.h"
#include "workspace/services/ShortcutsViewService.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"

namespace microide::workspace {

bool KeyInputCoordinator::HandleToolTabChord(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  const bool chord = (modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0 ||
                     (event.key >= SDLK_F1 && event.key <= SDLK_F12);
  return chord && HandleGlobalKeyDown(event, modifiers, false);
}

bool KeyInputCoordinator::HandleSettingsTabKeyDown(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  return HandleToolTabChord(event, modifiers) || HandleSettingsOverlayKeyDown(event, modifiers);
}

bool KeyInputCoordinator::HandleMarkdownViewKeyDown(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if ((modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0) {
    return false;
  }
  MarkdownViewService& view = services_.markdown_view;
  const std::uint64_t id = state_.editor_groups[state_.focused_group_index].active_tab().stable_id;
  const bool shift = (modifiers & SDL_KMOD_SHIFT) != 0;
  switch (event.key) {
    case SDLK_UP:
      view.ScrollLines(id, -1);
      return true;
    case SDLK_DOWN:
      view.ScrollLines(id, 1);
      return true;
    case SDLK_PAGEUP:
      view.ScrollPages(id, -1);
      return true;
    case SDLK_PAGEDOWN:
      view.ScrollPages(id, 1);
      return true;
    case SDLK_SPACE:
      view.ScrollPages(id, shift ? -1 : 1);
      return true;
    case SDLK_HOME:
      view.ScrollTo(id, 0.0f);
      return true;
    case SDLK_END:
      view.ScrollTo(id, view.MaxScroll(id));
      return true;
    default:
      return false;
  }
}

bool KeyInputCoordinator::HandleShortcutsTabKeyDown(const SDL_KeyboardEvent& event, SDL_Keymod modifiers) {
  if (HandleToolTabChord(event, modifiers)) {
    return true;
  }
  ShortcutsViewService& view = services_.shortcuts_view;
  if (event.key == SDLK_ESCAPE) {
    if (!view.Query().empty()) {
      view.ClearQuery();
    }
  } else if (event.key == SDLK_PAGEUP || event.key == SDLK_PAGEDOWN) {
    view.MoveSelection(event.key == SDLK_PAGEDOWN ? view.VisibleRows() : -view.VisibleRows());
  } else if (const auto delta = ListNavigationKeyDelta(event.key, view.Matches().size()); delta.has_value()) {
    view.MoveSelection(*delta);
  } else if (event.key != SDLK_RETURN && event.key != SDLK_KP_ENTER) {
    services_.text_input.HandleSingleLineKeyDown(event, modifiers);
  }
  EnsureRedraw([this]() { operations_.request_frame(); });
  return true;
}

bool KeyInputCoordinator::HandleSettingsOverlayKeyDown(const SDL_KeyboardEvent& event,
                                                       SDL_Keymod modifiers) {
  const auto overlay_redraw = [&]() {
    EnsureRedraw([this]() { operations_.request_frame(); });
  };

  if (services_.settings_view.EditingValue()) {
    const bool picker =
        services_.settings_view.EditingFonts();
    if (event.key == SDLK_RETURN || event.key == SDLK_KP_ENTER) {
      operations_.settings_commit_value_edit();
    } else if (event.key == SDLK_ESCAPE) {
      operations_.settings_cancel_value_edit();
    } else if (picker && (event.key == SDLK_DOWN || event.key == SDLK_UP)) {
      operations_.settings_picker_move(event.key == SDLK_DOWN ? 1 : -1);
    } else {
      services_.text_input.HandleSingleLineKeyDown(event, modifiers);
      if (picker) {
        services_.settings_view.ResetPickerHighlight();
      }
    }
    overlay_redraw();
    return true;
  }

  if (event.key == SDLK_ESCAPE) {
    if (!services_.settings_view.Query().empty()) {
      operations_.clear_settings_filter();
    }
    overlay_redraw();
    return true;
  }

  constexpr int kFilterPane = 0;
  constexpr int kCategoryPane = 1;
  constexpr int kValuePane = 2;

  if (event.key == SDLK_TAB) {
    operations_.settings_cycle_focus((modifiers & SDL_KMOD_SHIFT) != 0 ? -1 : 1);
    overlay_redraw();
    return true;
  }

  const int pane = operations_.settings_focused_pane();
  if (pane == kFilterPane) {
    if (event.key == SDLK_DOWN || event.key == SDLK_UP) {
      operations_.settings_focus_pane(kValuePane);
      operations_.settings_move_row(event.key == SDLK_DOWN ? 1 : -1);
    } else {
      services_.text_input.HandleSingleLineKeyDown(event, modifiers);
    }
    overlay_redraw();
    return true;
  }

  if (pane == kCategoryPane) {
    if (const auto delta =
            ListNavigationKeyDelta(event.key, operations_.settings_pane_item_count(kCategoryPane));
        delta.has_value()) {
      operations_.settings_move_category(*delta);
      overlay_redraw();
      return true;
    }
    switch (event.key) {
      case SDLK_RIGHT:
      case SDLK_RETURN:
      case SDLK_KP_ENTER:
        operations_.settings_focus_pane(kValuePane);
        break;
      case SDLK_LEFT:
        operations_.settings_focus_pane(kFilterPane);
        break;
      default:
        break;
    }
    overlay_redraw();
    return true;
  }

  if (const auto delta =
          ListNavigationKeyDelta(event.key, operations_.settings_pane_item_count(kValuePane));
      delta.has_value()) {
    operations_.settings_move_row(*delta);
    overlay_redraw();
    return true;
  }
  switch (event.key) {
    case SDLK_RIGHT:
    case SDLK_EQUALS:
    case SDLK_PLUS:
    case SDLK_KP_PLUS:
      operations_.settings_step_selected(1);
      break;
    case SDLK_LEFT:
    case SDLK_MINUS:
    case SDLK_KP_MINUS:
      operations_.settings_step_selected(-1);
      break;
    case SDLK_SPACE:
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
      operations_.settings_toggle_or_activate_selected();
      break;
    case SDLK_DELETE:
      operations_.settings_reset_selected();
      break;
    default:
      break;
  }
  overlay_redraw();
  return true;
}

}
