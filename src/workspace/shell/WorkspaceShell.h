#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "compare/CompareModel.h"
#include "compare/MergeModel.h"
#include "editor/EditorViewRenderer.h"
#include "editor/HighlightPrefetchService.h"
#include "editor/TextViewport.h"
#include "workspace/WorkspaceCursorKind.h"
#include "plugin/PluginHost.h"
#include "platform/FileIndexWatcher.h"
#include "project/DirectoryTree.h"
#include "project/FileFinder.h"
#include "project/GitBlameService.h"
#include "project/ProjectBackgroundExecutor.h"
#include "project/FileIndex.h"
#include "project/GitRepositoryMetadataTracker.h"
#include "project/ProjectChangeCoalescer.h"
#include "project/GitCompareService.h"
#include "project/ProjectSearchService.h"
#include "render/SurfaceTextureCache.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "terminal/TerminalSession.h"
#include "workspace/CompareInput.h"
#include "workspace/EditorHoverTypes.h"
#include "workspace/assist/SignatureHelpView.h"
#include "workspace/EditorPreferenceSettings.h"
#include "workspace/HoverTooltip.h"
#include "workspace/TabHeader.h"
#include "workspace/PanelHeader.h"
#include "workspace/SidebarRail.h"
#include "workspace/ProjectReplaceOutcome.h"
#include "workspace/SystemClipboard.h"
#include "workspace/render/SingleLineViewMetrics.h"
#include "workspace/DiffSurfaceLayout.h"
#include "workspace/MenuPopupGeometry.h"
#include "workspace/state/EditorGroupTabs.h"
#include "workspace/MergeTrackedConflicts.h"
#include "workspace/BreadcrumbLayout.h"
#include "workspace/WorkspaceLayout.h"
#include "workspace/actions/WorkspaceActionAvailability.h"
#include "workspace/shell/ShellGlueCache.h"
#include "workspace/actions/WorkspaceActionTypes.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/registries/WorkspaceKeybindingRegistry.h"
#include "workspace/registries/WorkspaceFormatterRegistry.h"
#include "workspace/WorkspaceSaveParticipants.h"
#include "workspace/registries/WorkspaceCompletionRegistry.h"
#include "workspace/registries/WorkspaceCodeActionRegistry.h"
#include "workspace/registries/WorkspaceToolRegistry.h"
#include "workspace/lsp/WorkspaceLspManager.h"
#include "workspace/WorkspaceTestController.h"
#include "workspace/registries/WorkspaceScmRegistry.h"
#include "workspace/registries/WorkspaceAnnotationRegistry.h"
#include "workspace/registries/WorkspaceFileIconRegistry.h"
#include "workspace/PluginEditorEventTracker.h"
#include "workspace/WorkspaceVirtualDocument.h"
#include "workspace/WorkspaceEventResult.h"
#include "workspace/services/AssistService.h"
#include "workspace/services/LiveDockService.h"
#include "workspace/services/WorkspaceEditService.h"
#include "workspace/control/ControlChannelService.h"
#include "workspace/control/ControlSpec.h"
#include "workspace/debug/DebugService.h"
#include "workspace/lsp/LspService.h"
#include "workspace/services/EditorBlameOverlayService.h"
#include "workspace/state/CrashSafetyFlushSchedule.h"
#include "workspace/state/WorkspaceInteractionState.h"
#include "workspace/state/WorkspaceMenuState.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/services/LayoutModeService.h"
#include "workspace/git/AutomaticGitRefreshPacer.h"
#include "workspace/git/GitRepositoryService.h"
#include "workspace/git/CommitWorkflowService.h"
#include "workspace/git/GitOperationService.h"
#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/render/NotificationLayout.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/SavePreparation.h"
#include "workspace/services/NotificationService.h"
#include "project/FileIoServices.h"
#include "workspace/services/SaveFormatterService.h"
#include "workspace/git/PatchApplyService.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/RecentsService.h"
#include "workspace/services/QuickPickService.h"
#include "workspace/services/SettingsViewService.h"
#include "workspace/services/ThemeService.h"
#include "workspace/services/ShortcutsViewService.h"
#include "workspace/persistence/SettingsStore.h"
#include "workspace/services/StatusBarModelService.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/services/TabStripService.h"
#include "workspace/services/TerminalFindService.h"
#include "workspace/WorkspaceTabStripChrome.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/WorkspaceOutputChannels.h"
#include "workspace/WorkspaceLanguageContract.h"
#include "workspace/WorkspacePluginReloadRequest.h"
#include "workspace/WorkspacePluginRuntime.h"
#include "workspace/state/WorkspaceProjectDialogState.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "workspace/debug/DebugPaneSections.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/WorkspaceProjectSearchRuntime.h"
#include "workspace/state/WorkspacePromptState.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "terminal/TerminalRowPlan.h"
#include "workspace/render/TextInputVisual.h"
#include "workspace/registries/WorkspaceStatusRegistry.h"
#include "workspace/state/WorkspaceSidebarState.h"
#include "workspace/WorkspaceStartupOptions.h"
#include "workspace/WorkspaceTerminalSelection.h"
#include "workspace/state/WorkspaceTextInputState.h"

namespace microide::workspace {

struct SaveAllOutcome;
class WorkspaceActionContext;
class PromptSurfaceService;
class ProjectCatalogService;
class MarkdownViewService;
class NotesService;
class PersistenceCoordinator;
class CommandLineCoordinator;
class MenuCoordinator;
class KeyInputCoordinator;
class TextInputCoordinator;
class TabCoordinator;
using EditorTabService = TabCoordinator;
class PathMutationCoordinator;
class LifecycleCoordinator;
class DirtyPromptCoordinator;
class CompareInteractionCoordinator;
class DiffTabCoordinator;
class CompareMergeService;
class CompareReviewService;
class TerminalPanelService;
class SidebarCoordinator;
using SidebarService = SidebarCoordinator;
class ChromeMouseCoordinator;
class EditorMouseCoordinator;
class CompareMouseCoordinator;
class MergeMouseCoordinator;
class TabMouseCoordinator;
class SidebarMouseCoordinator;
class PanelMouseCoordinator;
class DebugPaneMouseCoordinator;

struct HoverRow;

struct BreadcrumbLabelCache {
  bool valid = false;
  int mode = 0;
  bool placeholder = false;
  std::filesystem::path root;
  std::filesystem::path path;
  std::string left_label;
  std::string right_label;
  BreadcrumbText text;
};

enum class FloatingSurfaces { Popups, EverythingOpaque };

class WorkspaceShell {
#include "workspace/shell/WorkspaceShellMembers.inc"
};

}
