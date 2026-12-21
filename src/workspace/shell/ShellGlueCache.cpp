#include "workspace/services/RemoteHostService.h"
#include "workspace/shell/ShellGlueCache.h"

#include "workspace/actions/WorkspaceActionServices.h"
#include "workspace/markdown/MarkdownViewService.h"
#include "workspace/coordinators/WorkspaceChromeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceCompareMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceEditorMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"
#include "workspace/coordinators/WorkspaceLifecycleCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspaceMergeMouseCoordinator.h"
#include "workspace/coordinators/WorkspacePanelMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTabMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/CompareReviewService.h"
#include "workspace/services/EditorTabService.h"
#include "platform/WallClockAlarm.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NoteReminderSyncService.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/ProjectCatalogService.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/TerminalPanelService.h"

namespace microide::workspace {

ShellGlueCache::ShellGlueCache() = default;
ShellGlueCache::~ShellGlueCache() = default;

}
