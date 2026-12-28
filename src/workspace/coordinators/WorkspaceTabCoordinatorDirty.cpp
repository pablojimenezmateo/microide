#include "workspace/coordinators/WorkspaceTabCoordinator.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <vector>

#include "util/PathMatch.h"

namespace microide::workspace {

bool TabCoordinator::IsDirty(std::size_t index) const {
  return index < state_.focused_group().open_tabs.size() &&
         TabCountsAsUnsaved(state_.focused_group().open_tabs[index]);
}

bool TabCoordinator::CloseWouldDiscardEdits(std::size_t index) const {
  if (!IsDirty(index)) {
    return false;
  }
  const TabEntry& closing = state_.focused_group().open_tabs[index];
  const editor::TextViewport* closing_view = LoadedBufferViewOf(closing);
  if (closing_view == nullptr) {
    return true;
  }
  for (const EditorGroup& group : state_.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      const editor::TextViewport* view = &tab == &closing ? nullptr : LoadedBufferViewOf(tab);
      if (view != nullptr && view->SharesDocumentWith(*closing_view)) {
        return false;
      }
    }
  }
  return true;
}

bool TabCoordinator::HasDirtyTabForProject(std::size_t project_index) const {
  return ProjectHasDirtyTab(project_catalog_, state_, project_index);
}

namespace {

const ProjectWorkspaceState* ProjectStateAt(const ProjectCatalogState& catalog,
                                            const ProjectWorkspaceState& current_project,
                                            std::size_t project_index) {
  if (project_index >= catalog.entries.size()) {
    return nullptr;
  }
  return !current_project.root.empty() && project_index == catalog.active_index
             ? &current_project
             : catalog.entries[project_index].get();
}

std::vector<GroupTabRef> CollectGroupTabs(const ProjectWorkspaceState& project, bool (*selects)(const TabEntry&)) {
  std::vector<GroupTabRef> selected;
  for (std::size_t g = 0; g < project.editor_groups.size(); ++g) {
    const EditorGroup& group = project.editor_groups[g];
    for (std::size_t i = 0; i < group.open_tabs.size(); ++i) {
      if (selects(group.open_tabs[i])) {
        selected.push_back(GroupTabRef{g, i});
      }
    }
  }
  return selected;
}

std::vector<GroupTabRef> CollectDirtyGroupTabs(const ProjectWorkspaceState& project) {
  return CollectGroupTabs(project, TabCountsAsUnsaved);
}

}

bool TabCoordinator::ProjectHasDirtyTab(const ProjectCatalogState& catalog,
                                        const ProjectWorkspaceState& current_project,
                                        std::size_t project_index) {
  const ProjectWorkspaceState* project = ProjectStateAt(catalog, current_project, project_index);
  return project != nullptr && std::ranges::any_of(project->editor_groups, [](const EditorGroup& group) {
    return std::ranges::any_of(group.open_tabs, TabCountsAsUnsaved);
  });
}

std::vector<GroupTabRef> TabCoordinator::DirtyGroupTabs() const {
  return CollectDirtyGroupTabs(state_);
}

std::vector<GroupTabRef> TabCoordinator::ModifiedGroupTabs() const {
  return CollectGroupTabs(state_, TabEntryIsDirty);
}

void TabCoordinator::SaveModifiedTabs(SaveMode mode, const std::function<bool(const TabEntry&)>& selects) {
  std::vector<const void*> saved_documents;
  for (const GroupTabRef& ref : ModifiedGroupTabs()) {
    const TabEntry& tab = state_.editor_groups[ref.group_index].open_tabs[ref.tab_index];
    if (!selects(tab)) {
      continue;
    }
    if (const editor::TextViewport* view = LoadedBufferViewOf(tab); view != nullptr) {
      if (std::find(saved_documents.begin(), saved_documents.end(), view->document_identity()) !=
          saved_documents.end()) {
        continue;
      }
      saved_documents.push_back(view->document_identity());
    }
    SaveGroupTab(ref.group_index, ref.tab_index, mode);
  }
}

void TabCoordinator::WriteModifiedNotes() {
  SaveModifiedTabs(SaveMode::Autosave, TabAutosavesRegardlessOfSetting);
}

void TabCoordinator::WriteModifiedNotesUnder(const std::vector<std::filesystem::path>& paths) {
  SaveModifiedTabs(SaveMode::Autosave, [&paths](const TabEntry& tab) {
    return TabAutosavesRegardlessOfSetting(tab) &&
           std::ranges::any_of(paths, [&tab](const std::filesystem::path& path) {
             return util::PathEqualsOrWithinNormalized(tab.path, path);
           });
  });
}

std::vector<GroupTabRef> TabCoordinator::DirtyGroupTabsForProject(std::size_t project_index) const {
  const ProjectWorkspaceState* project = ProjectStateAt(project_catalog_, state_, project_index);
  return project == nullptr ? std::vector<GroupTabRef>{} : CollectDirtyGroupTabs(*project);
}

}
