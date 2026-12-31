#include "workspace/coordinators/WorkspacePathMutationCoordinator.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <vector>

#include "workspace/debug/DebugService.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/WorkspacePathUtils.h"
#include "util/InvokeIfSet.h"
#include "util/Log.h"
#include "workspace/state/SaveContinuationState.h"
#include "workspace/services/SidebarService.h"

namespace microide::workspace {

std::vector<PathMutationCoordinator::DirtyPathTarget> PathMutationCoordinator::DirtyPathTargetsForPath(
    const std::filesystem::path& path) const {
  const std::filesystem::path normalized_path = util::NormalizedPath(path);
  std::vector<DirtyPathTarget> targets;
  const auto& state = CurrentProjectState();
  for (std::size_t g = 0; g < state.editor_groups.size(); ++g) {
    const auto& open_tabs = state.editor_groups[g].open_tabs;
    for (std::size_t i = 0; i < open_tabs.size(); ++i) {
      const TabEntry& tab = open_tabs[i];
      if (tab.kind == TabEntry::Kind::Editor && tab.editor_state.has_value()) {
        const auto& editor_state = *tab.editor_state;
        if (!editor_state.content_pending() && !editor_state.viewport.path().empty() &&
            editor_state.viewport.dirty() &&
            util::PathEqualsOrWithinNormalized(editor_state.viewport.path(), normalized_path)) {
          targets.push_back(DirtyPathTarget{
              .kind = DirtyPathTarget::Kind::EditorView,
              .group_index = g,
              .tab_index = i,
          });
        }
        continue;
      }

      if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
          tab.compare->right_editable && tab.compare->right_viewport.dirty() &&
          util::PathEqualsOrWithinNormalized(tab.compare->right_path, normalized_path)) {
        targets.push_back(DirtyPathTarget{
            .kind = DirtyPathTarget::Kind::CompareTab,
            .group_index = g,
            .tab_index = i,
        });
        continue;
      }

      if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
          tab.merge->result_viewport.dirty() &&
          (util::PathEqualsOrWithinNormalized(tab.merge->base_path, normalized_path) ||
           util::PathEqualsOrWithinNormalized(tab.merge->incoming_path, normalized_path) ||
           util::PathEqualsOrWithinNormalized(tab.merge->current_path, normalized_path) ||
           util::PathEqualsOrWithinNormalized(tab.merge->output_path, normalized_path))) {
        targets.push_back(DirtyPathTarget{
            .kind = DirtyPathTarget::Kind::MergeTab,
            .group_index = g,
            .tab_index = i,
        });
      }
    }
  }
  return targets;
}

bool PathMutationCoordinator::CompareTabAffectedByPath(
    const TabEntry& tab, const std::filesystem::path& normalized_path) {
  return tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
         util::PathEqualsOrWithinNormalized(tab.compare->path, normalized_path);
}

bool PathMutationCoordinator::MergeTabAffectedByPath(
    const TabEntry& tab, const std::filesystem::path& normalized_path) {
  return tab.kind == TabEntry::Kind::Merge && tab.merge.has_value() &&
         (util::PathEqualsOrWithinNormalized(tab.merge->base_path, normalized_path) ||
          util::PathEqualsOrWithinNormalized(tab.merge->incoming_path, normalized_path) ||
          util::PathEqualsOrWithinNormalized(tab.merge->current_path, normalized_path) ||
          util::PathEqualsOrWithinNormalized(tab.merge->output_path, normalized_path));
}

bool PathMutationCoordinator::HasDirtyEditorTabsForPath(const std::filesystem::path& path,
                                                        std::string* blocking_label) const {
  const std::vector<DirtyPathTarget> targets = DirtyPathTargetsForPath(path);
  if (targets.empty()) {
    return false;
  }
  if (blocking_label != nullptr) {
    const auto& groups = CurrentProjectState().editor_groups;
    const DirtyPathTarget& first = targets.front();
    if (first.group_index < groups.size() &&
        first.tab_index < groups[first.group_index].open_tabs.size()) {
      *blocking_label = groups[first.group_index].open_tabs[first.tab_index].title;
    }
  }
  return true;
}

bool PathMutationCoordinator::ResolveDirtyTabsForPath(
    const std::filesystem::path& path,
    DirtyPromptState::Kind prompt_kind,
    DirtyPathResolution resolution) {
  auto& state = CurrentProjectState();
  const std::vector<DirtyPathTarget> dirty_targets = DirtyPathTargetsForPath(path);
  if (dirty_targets.empty()) {
    return true;
  }

  if (resolution == DirtyPathResolution::RequirePrompt) {
    prompt_surfaces_.ShowDirtyPathPrompt(prompt_kind, dirty_targets.size(), path);
    return false;
  }

  if (resolution == DirtyPathResolution::Save) {
    bool saved_any = false;
    std::vector<std::uint64_t> deferred_tab_ids;
    DocumentsSeen saved;
    for (const DirtyPathTarget& target : dirty_targets) {
      if (target.group_index >= state.editor_groups.size() ||
          target.tab_index >= state.editor_groups[target.group_index].open_tabs.size()) {
        continue;
      }

      auto& group = state.editor_groups[target.group_index];
      auto& tab = group.open_tabs[target.tab_index];
      if (!saved.Add(tab)) {
        continue;
      }
      if (target.kind == DirtyPathTarget::Kind::CompareTab) {
        if (tab.kind != TabEntry::Kind::Compare || !tab.compare.has_value() ||
            !tab.compare->right_viewport.dirty()) {
          continue;
        }
        if (!editor_tabs_.SaveGroupTab(target.group_index, target.tab_index, SaveMode::Blocking)) {
          return false;
        }
        saved_any = true;
        continue;
      }
      if (target.kind == DirtyPathTarget::Kind::MergeTab) {
        if (tab.kind != TabEntry::Kind::Merge || !tab.merge.has_value()) {
          continue;
        }
        if (!tab.merge->result_viewport.dirty()) {
          continue;
        }
        if (!editor_tabs_.SaveGroupTab(target.group_index, target.tab_index, SaveMode::Blocking)) {
          return false;
        }
        saved_any = true;
        continue;
      }

      if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value()) {
        continue;
      }

      if (target.group_index == state.clamped_focused_group_index() &&
          target.tab_index == group.active_tab_index) {
        editor_tabs_.SyncActiveEditorTab();
      }

      auto& editor_state = *tab.editor_state;
      editor::TextViewport* viewport = &editor_state.viewport;
      if (editor_state.content_pending() || viewport->path().empty() || !viewport->dirty()) {
        continue;
      }

      if (!editor_tabs_.SaveGroupTab(target.group_index, target.tab_index, SaveMode::Deferred)) {
        return false;
      }
      if (editor_state.save_pending()) {
        deferred_tab_ids.push_back(EnsureTabStableId(tab));
        continue;
      }
      saved_any = true;

      editor_state.RememberViewState();
    }
    if (saved_any) {
      state.directory_tree.Refresh();
      util::InvokeIfSet(operations_.request_automatic_git_sidebar_refresh);
    }
    if (!deferred_tab_ids.empty()) {
      context_.save_continuations.Add(SaveContinuation{
          .kind = SaveContinuation::Kind::PathMutation,
          .waiting_tab_ids = std::move(deferred_tab_ids),
          .project_root = state.root,
          .path_mutation = context_.prompts.surface,
      });
      if (context_.prompts.dirty_visible) {
        prompt_surfaces_.DismissDirtyPrompt(false);
      }
      prompt_surfaces_.DismissPromptSurface(false);
      return false;
    }
  }

  return true;
}

void PathMutationCoordinator::ResumeDeferredPathMutation(PromptSurfaceState pending) {
  if (SaveContinuationTraceEnabled()) {
    util::Log(std::format("microide save-continuation: resume path={} button={} surface_visible={} dirty_visible={}",
                          pending.path.string(), pending.selected_button, context_.prompts.surface_visible ? 1 : 0,
                          context_.prompts.dirty_visible ? 1 : 0));
  }
  if (context_.prompts.surface_visible || context_.prompts.dirty_visible) {
    if (operations_.notify) {
      operations_.notify(NotificationService::Tone::Warning,
                         "Saved; the rename/delete was not applied because another prompt "
                         "is open -- run it again");
    }
    return;
  }
  context_.prompts.surface = std::move(pending);
  context_.prompts.surface_visible = true;
  ConfirmPromptSurface(DirtyPathResolution::RequirePrompt);
}

void PathMutationCoordinator::RefreshDiagnosticsAfterMutation() {
  operations_.refresh_problems_sidebar();
  operations_.queue_editor_hover_refresh();
  operations_.request_frame();
}

void PathMutationCoordinator::RetargetDiagnosticsForRename(
    const std::filesystem::path& old_path,
    const std::filesystem::path& new_path) {
  if (CurrentProjectState().diagnostics_store.RetargetPathPrefix(old_path, new_path)) {
    RefreshDiagnosticsAfterMutation();
  }
}

void PathMutationCoordinator::ClearDiagnosticsForPath(const std::filesystem::path& path) {
  if (CurrentProjectState().diagnostics_store.ClearPathPrefix(path)) {
    RefreshDiagnosticsAfterMutation();
  }
}

void PathMutationCoordinator::RetargetPluginDecorationsForRename(
    const std::filesystem::path& old_path,
    const std::filesystem::path& new_path) {
  auto& state = CurrentProjectState();
  if (state.plugin_presentation_if_present() == nullptr) {
    return;
  }
  auto& presentation = state.EnsurePluginPresentation();
  bool changed = presentation.decorations.RetargetPathPrefix(old_path, new_path);
  changed = presentation.surfaces.RetargetPathPrefix(old_path, new_path) || changed;
  if (changed) {
    operations_.request_frame();
  }
  state.MaybeReleasePluginPresentation();
}

void PathMutationCoordinator::ClearPluginDecorationsForPath(const std::filesystem::path& path) {
  auto& state = CurrentProjectState();
  if (state.plugin_presentation_if_present() == nullptr) {
    return;
  }
  auto& presentation = state.EnsurePluginPresentation();
  bool changed = presentation.decorations.ClearPathPrefix(path);
  changed = presentation.surfaces.ClearPathPrefix(path) || changed;
  if (changed) {
    operations_.request_frame();
  }
  state.MaybeReleasePluginPresentation();
}

void PathMutationCoordinator::ReconcileAfterExternalRename(
    const std::filesystem::path& old_path, const std::filesystem::path& new_path) {
  RetargetPathStateForRename(old_path, new_path, true);
}

void PathMutationCoordinator::RetargetPathStateForRename(const std::filesystem::path& old_path,
                                                         const std::filesystem::path& new_path,
                                                         bool preserve_unsaved_state) {
  RetargetOpenTabsForRename(old_path, new_path, preserve_unsaved_state);
  RetargetDiagnosticsForRename(old_path, new_path);
  RetargetPluginDecorationsForRename(old_path, new_path);
  services_.debug.FollowBreakpointsThroughRename(old_path, new_path);
  operations_.clear_editor_blame();
}

void PathMutationCoordinator::ReconcileAfterExternalDelete(const std::filesystem::path& path) {
  CloseOpenTabsForPath(path);
  ClearDiagnosticsForPath(path);
  ClearPluginDecorationsForPath(path);
  operations_.clear_editor_blame();
}

void PathMutationCoordinator::RefreshViewsAfterExternalMutation(
    const std::filesystem::path& preferred_tree_path) {
  RefreshProjectViewsAfterMutation(preferred_tree_path);
}

void PathMutationCoordinator::RefreshProjectViewsAfterMutation(
    const std::filesystem::path& preferred_tree_path) {
  operations_.refresh_project_files();
  auto& state = CurrentProjectState();
  std::error_code preferred_exists_error;
  if (!preferred_tree_path.empty() &&
      std::filesystem::exists(preferred_tree_path, preferred_exists_error) &&
      !preferred_exists_error) {
    state.directory_tree.SelectPath(preferred_tree_path);
  } else if (!state.root.empty()) {
    state.directory_tree.SelectPath(state.root);
  }
  services_.sidebar.RevealSelectedTreeLine();
  if (!state.overlay.workflow.project_search.query.text().empty()) {
    operations_.refresh_project_search();
  }
}

}
