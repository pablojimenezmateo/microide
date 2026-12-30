#pragma once

#include <string>
#include <vector>

#include "render/Theme.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/WorkspaceOutputChannels.h"
#include "workspace/WorkspaceTabStripChrome.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/SystemClipboard.h"
#include "workspace/coordinators/WorkspaceCompareInteractionCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspaceDiffTabCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarCoordinator.h"
#include "workspace/coordinators/WorkspaceTabCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/debug/DebugService.h"
#include "workspace/git/GitOperationService.h"
#include "workspace/git/GitRepositoryService.h"
#include "workspace/persistence/SettingsStore.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/services/AssistService.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/NotificationService.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/QuickPickService.h"
#include "workspace/services/ShortcutsViewService.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/services/ThemeService.h"

namespace microide::tests {

struct ActionContextTestServices {
  ActionContextTestServices(workspace::ProjectCatalogState& catalog,
                            workspace::ProjectWorkspaceState& state, float& ui_scale)
      : terminal_panel(state, {}),
        editor_tabs(workspace::TabCoordinator(catalog, state, file_writes, {})),
        text_input(state, prompts, menus, text_input_state,
                   {.compare_merge = compare_merge,
                    .quick_pick = quick_pick,
                    .assist = assist,
                    .terminal_panel = terminal_panel,
                    .shortcuts_view = shortcuts_view,
                    .notes = notes},
                   {}),
        persistence(workspace_context, themes, ui_scale, settings, {}),
        sidebar(workspace::SidebarCoordinator(state, prompts, menus, project_root, plugin_runtime,
                                              {.compare_merge = compare_merge, .notes = notes, .git_operations = git_operations},
                                              {})),
        compare_merge(workspace::DiffTabCoordinator(state, {}),
                      workspace::CompareInteractionCoordinator(state, {})),
        compare_review(state, prompts,
                       {.active_compare_tab =
                            [this]() { return review_active_tab ? review_active_tab() : nullptr; },
                        .persist = [this]() { ++review_persists; }}),
        debug_pane(state, {}),
        menu_coordinator(menus, {}),
        clipboard(workspace::SystemClipboard::Backend{}),
        prompt_surfaces(state, prompts, {.request_frame = [] {}}) {}

  workspace::WorkspaceActionContext::Services Services() {
    return {.assist = assist,
            .debug = debug,
            .terminal_panel = terminal_panel,
            .editor_tabs = editor_tabs,
            .text_input = text_input,
            .quick_pick = quick_pick,
            .notifications = notifications,
            .persistence = persistence,
            .themes = themes,
            .output_channels = output_channels,
            .sidebar = sidebar,
            .compare_merge = compare_merge,
            .compare_review = compare_review,
            .debug_pane = debug_pane,
            .menus = menu_coordinator,
            .clipboard = clipboard,
            .plugins = plugin_runtime,
            .tab_strips = tab_strips,
            .notes = notes,
            .note_reminders = note_reminders,
            .notes_sync = notes_sync,
            .prompt_surfaces = prompt_surfaces,
            .git_repository = git_repository};
  }

  workspace::WorkspaceTabStripChrome tab_strips;
  workspace::PromptState prompts;
  workspace::MenuSurfaceState menus;
  workspace::TextInputState text_input_state;
  workspace::WorkspaceContext workspace_context;
  render::Theme theme;
  workspace::ThemeService themes{theme, {}};
  workspace::SettingsStore settings;
  std::filesystem::path project_root;
  workspace::WorkspacePluginRuntime plugin_runtime;
  workspace::WorkspaceOutputChannels output_channels;
  std::function<workspace::CompareTabState*()> review_active_tab;
  int review_persists = 0;

  project::ProjectBackgroundExecutor background_executor;
  workspace::GitRepositoryService git_repository{background_executor};
  workspace::GitOperationService git_operations{background_executor};
  workspace::AssistService assist;
  workspace::DebugService debug;
  workspace::ShortcutsViewService shortcuts_view;
  workspace::TerminalPanelService terminal_panel;
  project::FileWriteService file_writes;
  project::FileReadService file_reads;
  workspace::NotesService notes{file_writes, file_reads, {.prompt_surfaces = prompt_surfaces}, {}};
  workspace::NoteReminderService note_reminders{{}, {}};
  workspace::NotesSyncService notes_sync{{}};
  workspace::EditorTabService editor_tabs;
  workspace::TextInputCoordinator text_input;
  workspace::QuickPickService quick_pick;
  workspace::NotificationService notifications;
  workspace::PersistenceCoordinator persistence;
  workspace::SidebarService sidebar;
  workspace::CompareMergeService compare_merge;
  workspace::CompareReviewService compare_review;
  workspace::DebugPaneService debug_pane;
  workspace::MenuCoordinator menu_coordinator;
  workspace::SystemClipboard clipboard;
  workspace::PromptSurfaceService prompt_surfaces;
};

}
