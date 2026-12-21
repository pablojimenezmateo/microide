#include "workspace/state/WorkspaceAgentState.h"
#include "workspace/PickerLayout.h"
#include "workspace/PopupFrame.h"
#include "workspace/UiMetrics.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/state/ToolTab.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>

#include "project/GitRepositoryMetadataTracker.h"
#include "project/NotesLibrary.h"
#include "project/GitMetadataSource.h"
#include "util/PathMatch.h"
#include "workspace/git/GitRepositoryService.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/WorkspaceProjectSearchPresentation.h"
#include "workspace/render/RenderViewModelBuilder.h"

namespace microide::workspace {

const std::string& WorkspaceShell::BreadcrumbLabel() const {
  return Breadcrumb(context_.current_project_state.clamped_focused_group_index()).label;
}

const BreadcrumbText& WorkspaceShell::Breadcrumb(std::size_t group_index) const {
  static const std::filesystem::path kEmptyPath;
  const std::vector<EditorGroup>& groups = context_.current_project_state.editor_groups;
  const std::size_t slot = group_index < groups.size() && group_index < kMaxEditorGroups
                               ? group_index
                               : context_.current_project_state.clamped_focused_group_index();
  BreadcrumbLabelCache& cache = breadcrumb_label_cache_[std::min(slot, kMaxEditorGroups - 1)];
  int mode = 0;
  bool placeholder = false;
  const std::filesystem::path* path = &kEmptyPath;
  std::string_view left;
  std::string_view right;
  const EditorGroup& group = groups[std::min(slot, groups.size() - 1)];
  const TabEntry* active = group.active_tab_index < group.open_tabs.size()
                               ? &group.active_tab()
                               : nullptr;
  if (active != nullptr && active->kind == TabEntry::Kind::Compare) {
    if (!active->compare.has_value()) {
      cache.valid = false;
      cache.text = BreadcrumbText{};
      cache.text.label = "compare";
      return cache.text;
    }
    mode = 1;
    path = &active->compare->path;
    left = active->compare->left_label;
    right = active->compare->right_label;
  } else if (active != nullptr && active->kind == TabEntry::Kind::Merge) {
    if (!active->merge.has_value()) {
      cache.valid = false;
      cache.text = BreadcrumbText{};
      cache.text.label = "merge";
      return cache.text;
    }
    mode = 2;
    path = &active->merge->output_path;
    left = active->merge->incoming_label;
    right = active->merge->current_label;
  } else if (active != nullptr && active->kind == TabEntry::Kind::MarkdownView &&
             project::notes::IsNote(active->path)) {
    mode = 4;
    path = &active->path;
  } else if (active != nullptr && IsToolTab(active->kind)) {
    mode = 3;
    left = active->title;
  } else {
    const editor::TextViewport* viewport = GroupActiveViewport(group);
    mode = 0;
    if (viewport != nullptr) {
      path = &viewport->path();
      placeholder = viewport->is_placeholder();
      mode = project::notes::IsNote(*path) ? 4 : 0;
    }
  }

  const std::filesystem::path& root = context_.current_project_state.root;
  if (cache.valid && cache.mode == mode && cache.placeholder == placeholder &&
      cache.root == root && cache.path == *path && cache.left_label == left &&
      cache.right_label == right) {
    return cache.text;
  }

  switch (mode) {
    case 1:
      cache.text = BuildCompareBreadcrumb(root, *path, left, right);
      break;
    case 2:
      cache.text = BuildMergeBreadcrumb(root, *path, left, right);
      break;
    case 3:
      cache.text = BreadcrumbText{};
      cache.text.label = left;
      break;
    case 4:
      if (const std::optional<NoteLabel> note = NoteLabelOf(*path)) {
        cache.text = BreadcrumbText{.level_separator = kHierarchySeparator};
        cache.text.label.append(kNotesPlaceName);
        for (const std::string& folder : note->folders) {
          cache.text.label.append(kHierarchySeparator).append(folder);
        }
        cache.text.label.append(kHierarchySeparator).append(note->name);
        break;
      }
      [[fallthrough]];
    default: {
      std::string label = context_.current_project_state.launcher().DisplayPathOf(*path);
      if (label.empty()) {
        label = BuildEditorBreadcrumbLabel(root, *path, placeholder);
      }
      cache.text = BreadcrumbText{};
      cache.text.path = label;
      cache.text.label = std::move(label);
      break;
    }
  }
  cache.valid = true;
  cache.mode = mode;
  cache.placeholder = placeholder;
  cache.root = root;
  cache.path = *path;
  cache.left_label = left;
  cache.right_label = right;
  return cache.text;
}

std::string WorkspaceShell::ProjectLabel() const {
  const project::ProjectId& id = context_.current_project_state.id;
  return id.empty() ? "microide" : id.Label();
}

namespace {

const ProjectWorkspaceState* BackgroundProjectEntry(const WorkspaceContext& context, std::size_t index) {
  const bool front = !context.current_project_state.root.empty() && index == context.project_catalog.active_index;
  return front || index >= context.project_catalog.entries.size() ? nullptr
                                                                  : context.project_catalog.entries[index].get();
}

}

std::string WorkspaceShell::ProjectTabDisplayTitle(std::size_t index) const {
  if (index >= context_.project_catalog.entries.size()) {
    return {};
  }
  const project::ProjectId& id = context_.ProjectCatalogId(index);
  return id.empty() ? "Welcome" : id.Label();
}

std::string WorkspaceShell::ProjectTabTooltipLabel(std::size_t index) const {
  if (index >= context_.project_catalog.entries.size()) {
    return {};
  }
  const project::ProjectId& id = context_.ProjectCatalogId(index);
  std::string label = id.empty() ? "Welcome" : id.Location();
  const ProjectWorkspaceState* const shown = index == context_.project_catalog.active_index
                                                 ? &context_.current_project_state
                                                 : context_.project_catalog.entries[index].get();
  if (id.IsRemote()) {
    label += "\n" + RemoteStatusSummary(shown != nullptr ? shown->remote_status : editor::WelcomeRemoteStatus{});
  }
  if (const ProjectWorkspaceState* project = BackgroundProjectEntry(context_, index);
      project != nullptr && TerminalPanelService::HasUnseenTerminalActivity(*project)) {
    label += "\nA terminal printed or rang since you left";
  }
  if (shown != nullptr && TerminalTabsNeedYou(shown->terminal_tabs)) {
    label += "\nA program in a terminal needs you";
  }
  return label;
}

SDL_FRect WorkspaceShell::FindWidgetAnchorRect(const SDL_FRect& fallback) const {
  if (const auto layout = CurrentWorkspaceLayout(); layout.has_value()) {
    if (const SDL_FRect surface = ActiveTabSurface(*layout); surface.w > 0.0f && surface.h > 0.0f) {
      return surface;
    }
  }
  return fallback;
}

SDL_FRect WorkspaceShell::ComputeOverlayRect(const SDL_FRect& editor_area) const {
  const OverlayState& overlay = context_.current_project_state.overlay;
  if (OverlayIsCaretPopup(overlay.mode)) {
    return CaretListPopupRect(overlay.caret_anchor.value_or(SDL_FRect{editor_area.x, editor_area.y, 0.0f, 0.0f}),
                              OverlayItemCount(), OverlayListStartOffset(), OverlayListFooterHeight(overlay.mode),
                              editor_text_renderer_.CharWidth(),
                              editor_area);
  }
  if (overlay.mode == OverlayMode::BufferSearch || overlay.mode == OverlayMode::BufferReplace) {
    return ComputeFindWidgetRect(FindWidgetAnchorRect(editor_area),
                                 overlay.mode == OverlayMode::BufferReplace);
  }
  const auto layout = CurrentWorkspaceLayout();
  return PickerCardRect(layout.has_value() ? PickerAnchorRect(*layout) : editor_area,
                        OverlayItemCount());
}

void WorkspaceShell::RefreshStatusBar() {
  std::string_view startup_mode_text;
  std::string_view startup_mode_tooltip;
  if (startup_options_.safe_mode) {
    startup_mode_text = "Safe mode";
    startup_mode_tooltip =
        "Plugins are off and nothing was restored. What was stored for the projects opened here, unsaved text "
        "included, is left as it was: their settings, tabs and unsaved text of this run are not kept";
  } else if (startup_options_.disable_plugins) {
    startup_mode_text = "Plugins off";
    startup_mode_tooltip = "User-scope plugins and plugin syntax are disabled";
  }

  status_bar_model_service_.Refresh(
      status_bar_service_,
      StatusBarModelService::Operations{
          .git_availability =
              [this](const std::filesystem::path& project_root) {
                return project::GitMetadataFor(context_.current_project_state.launcher())
                    .Availability(project_root);
              },
          .read_head_branch =
              [this](const std::filesystem::path& project_root) {
                return project::ReadHeadBranchName(
                    project_root,
                    project::GitMetadataFor(context_.current_project_state.launcher()));
              },
          .lsp_footer = [this](std::string& text, std::string& tooltip) {
            return lsp_service_.FooterLspStatus(text, tooltip);
          },
          .startup_mode_text = startup_mode_text,
          .startup_mode_tooltip = startup_mode_tooltip,
      },
      context_.current_project_state, StatusBarSourceViewport());
}

const editor::TextViewport* WorkspaceShell::StatusBarSourceViewport() const {
  if (const editor::TextViewport* navigable = ActiveNavigableViewport(); navigable != nullptr) {
    return navigable->is_placeholder() ? nullptr : navigable;
  }
  const editor::TextViewport* active = ActiveEditorViewport();
  return active != nullptr && !active->is_placeholder() ? active : nullptr;
}

}
