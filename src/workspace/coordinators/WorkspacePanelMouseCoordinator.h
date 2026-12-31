#pragma once

#include <functional>
#include <filesystem>
#include <optional>
#include <vector>

#include "workspace/state/WorkspaceInteractionState.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/shell/WorkspaceShell.h"
#include "terminal/TerminalSelection.h"

namespace microide::workspace {

class TerminalPanelService;
class MenuCoordinator;

class PanelMouseCoordinator {
 public:
  struct Services {
    TerminalPanelService& terminal_panel;
    MenuCoordinator& menus;
  };

  struct Operations {
    std::function<bool()> bottom_panel_visible;
    std::function<SDL_FRect(const WorkspaceLayout&)> bottom_panel_resize_handle_rect;
    std::function<WorkspaceShell::LogSurfaceLayout(const WorkspaceLayout&, std::size_t)>
        compute_bottom_panel_log_layout;
    std::function<std::size_t()> bottom_panel_line_count;
    std::function<void(int, std::size_t, int)> set_bottom_panel_scroll_row;
    std::function<SDL_FRect(const WorkspaceLayout&)> bottom_panel_content_rect;
    std::function<bool(float, float)> terminal_find_mouse_down;
    std::function<bool(std::string_view)> open_external_url;
    std::function<std::optional<terminal::TerminalSelectionPoint>(int,
                                                           int,
                                                           const std::vector<terminal::TerminalLine>&,
                                                           std::size_t)>
        terminal_selection_position_for_point;
    std::function<std::optional<WorkspaceLayout>()> current_workspace_layout;
    std::function<std::optional<terminal::TerminalSelectionPoint>(int, int)> terminal_viewport_position_for_point;
    std::function<terminal::TerminalSession::MouseButton(Uint8)> terminal_mouse_button_for_sdl;
    std::function<const std::vector<std::string>*()> output_channel_entries;
    std::function<void(const std::filesystem::path&)> open_file;
    std::function<bool(const std::filesystem::path&, const CaretReveal&)> open_file_at;
    std::function<std::optional<SDL_FRect>()> current_window_rect;
    std::function<float(float, float)> clamp_bottom_panel_height;
    std::function<const editor::SurfaceContent*()> active_plugin_surface;
    std::function<void(const std::string&)> execute_command;
  };

  struct FilePlace {
    std::filesystem::path path;
    std::size_t line = 0;
    std::size_t column = 0;
  };

  PanelMouseCoordinator(ProjectWorkspaceState& state,
                        InteractionState& interaction_state,
                        Services services,
                        Operations operations);

  bool HandleResizeButtonDown(const SDL_Event& event, const WorkspaceLayout& layout);
  bool HandleButtonDown(const SDL_Event& event, const WorkspaceLayout& layout);
  bool HandleButtonUp(const SDL_Event& event);
  void ReleaseProgramButtons();
  bool HandleDrag(const SDL_Event& event, const WorkspaceLayout& layout);
  bool HandleMotion(const SDL_Event& event);
  bool HandleWheel(const SDL_Event& event,
                   const WorkspaceLayout& layout,
                   int vertical_ticks);

  void ScrollPanelRows(const WorkspaceLayout& layout, int row_delta);
  int ScrollSpanRows(const WorkspaceLayout& layout);

 private:
  struct PanelPress {
    float x = 0.0f;
    float y = 0.0f;
    Uint8 button = 0;
    Uint8 clicks = 0;
    bool left() const { return button == SDL_BUTTON_LEFT; }
  };

  bool GrabTerminalDivider(const PanelPress& press, const WorkspaceLayout& layout);
  int GrabScrollbar(const ScrollbarGeometry& scrollbar, float y, int max_scroll);
  bool GrabRowScrollbar(const PanelPress& press, const WorkspaceLayout& layout);
  const editor::SurfaceContent* ShownPluginSurface() const;
  bool GrabPluginSurfaceScrollbar(const PanelPress& press, const WorkspaceLayout& layout);
  void PressPluginSurface(const PanelPress& press, const WorkspaceLayout& layout);
  bool PressTerminalOtherButton(const PanelPress& press);
  void PastePrimarySelection();
  void OpenFileAt(const FilePlace& place);
  bool OpenTerminalLink(const PanelPress& press);
  void StartTerminalSelection(TerminalPaneState& pane, const PanelPress& press, const WorkspaceLayout& layout,
                              bool in_content);
  void SelectFrom(TerminalPaneState& pane, const PanelPress& press, const terminal::TerminalSelectionPoint& position,
                  const terminal::TerminalLine* line) const;
  bool OpenOutputReference(const PanelPress& press, const WorkspaceLayout& layout);
  float PanelPixelsPerScrollRow(const WorkspaceLayout& layout);
  bool PressInProgram(const SDL_Event& event);
  bool ReleaseInProgram(const SDL_Event& event);
  void SendProgramRelease(Uint8 button);
  bool ProgramOwnsPointer(const TerminalPaneState& pane) const;
  TerminalPaneState* ActivePanelTerminalPane();

  ProjectWorkspaceState& state_;
  InteractionState& interaction_state_;
  Services services_;
  Operations operations_;
};

}
