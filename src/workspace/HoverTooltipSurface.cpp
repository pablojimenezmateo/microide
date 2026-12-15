#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include <algorithm>
#include <string_view>

#include "workspace/MenuPopupGeometry.h"
#include "workspace/UiMetrics.h"
#include "workspace/git/GitSidebarCommandCenter.h"
#include "workspace/git/GitSidebarHeaderLayout.h"
#include "workspace/ProjectSearchPanelLayout.h"
#include "workspace/SidebarRail.h"
#include "workspace/ToolbarTooltip.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/render/CompareReviewControls.h"
#include "workspace/render/RenderViewModelBuilder.h"
#include "workspace/render/GitSidebarPaint.h"
#include "workspace/render/SettingsCardPaint.h"
#include "workspace/render/SidebarListPaint.h"
#include "workspace/render/TreeSidebarPaint.h"
#include "workspace/services/StatusBarService.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

using namespace detail;

namespace {

struct TooltipHit {
  std::string text;
  SDL_FRect anchor{};

  explicit operator bool() const { return !text.empty(); }
};

constexpr std::string_view kFindPrevTooltip = "Previous Match (Shift+Enter)";
constexpr std::string_view kFindNextTooltip = "Next Match (Enter)";
constexpr std::string_view kFindCloseTooltip = "Close (Escape)";
constexpr std::string_view kFindReplaceTooltip = "Replace (Enter)";
constexpr std::string_view kFindReplaceAllTooltip = "Replace All (Ctrl+Enter)";
constexpr std::string_view kFindShowReplaceTooltip = "Show Replace (Ctrl+H)";
constexpr std::string_view kFindHideReplaceTooltip = "Hide Replace";

TooltipHit Hit(std::string_view text, const SDL_FRect& anchor) {
  return TooltipHit{.text = std::string(text), .anchor = anchor};
}

TooltipHit SidebarRailTooltip(const SidebarRailLayout& rail,
                              std::span<const ResolvedKeybinding> bindings,
                              float x,
                              float y) {
  const std::optional<std::size_t> hit = rail.ItemAt(x, y);
  if (!hit.has_value()) {
    return {};
  }
  const RailItem& item = rail.items[*hit];
  if (item.kind == RailItemKind::Settings) {
    return Hit(ToolbarTooltipText(ActionId::OpenSettings, bindings), item.rect);
  }
  return Hit(SidebarViewTooltipText(item.label, item.view_id, bindings), item.rect);
}

TooltipHit BottomPanelHeaderTooltip(const TabStripService& tab_strips, LayoutMode mode, const SDL_FRect& panel,
                                    bool maximized, float x, float y) {
  const SDL_FRect header = MakeRect(panel.x, panel.y, panel.w, ui::kHeaderHeight);
  if (!Contains(header, x, y)) {
    return {};
  }
  if (const SDL_FRect rect = tab_strips.BottomPanelTerminalNewTabRect(mode, header); Contains(rect, x, y)) {
    return Hit("New Terminal (Ctrl+Shift+`)", rect);
  }
  if (const SDL_FRect maximize = tab_strips.BottomPanelMaximizeButtonRect(mode, header); Contains(maximize, x, y)) {
    return Hit(maximized ? "Restore Panel Size (Ctrl+Shift+J)" : "Maximize Panel (Ctrl+Shift+J)", maximize);
  }
  return {};
}

TooltipHit DebugToolbarTooltip(const DebugToolbarLayout& toolbar, bool session_stopped, float x, float y) {
  if (const std::optional<std::size_t> i = toolbar.ButtonAt(x, y); i.has_value()) {
    return Hit(DebugToolbarButtonTooltip(toolbar.kinds[*i], session_stopped), toolbar.buttons[*i]);
  }
  return {};
}

TooltipHit StatusBarTooltip(const StatusBarViewModel& status_vm, const render::TextRenderer& text_renderer, float x,
                            float y) {
  TooltipHit found;
  ForEachStatusBarSegmentRect(status_vm, text_renderer,
                              [&](const StatusBarSegmentViewModel& segment, const SDL_FRect& rect) {
                                if (found || segment.tooltip.empty() || !Contains(rect, x, y)) {
                                  return;
                                }
                                found = Hit(segment.tooltip, rect);
                              });
  return found;
}

TooltipHit ToolbarTooltip(const ToolbarLayout& toolbar,
                          std::span<const ToolbarItem> items,
                          std::span<const ResolvedKeybinding> bindings,
                          float x,
                          float y) {
  if (toolbar.OverflowButtonContains(x, y)) {
    return Hit("More Actions", toolbar.overflow_button);
  }
  const std::optional<std::size_t> item = toolbar.ItemAt(x, y);
  if (!item.has_value() || *item >= items.size()) {
    return {};
  }
  const std::optional<SDL_FRect> rect = toolbar.RectOf(*item);
  if (!rect.has_value()) {
    return {};
  }
  return Hit(ToolbarTooltipText(items[*item].action, bindings), *rect);
}

TooltipHit PanelHeaderTooltip(const PanelHeader& header,
                              std::span<const ResolvedKeybinding> bindings,
                              float x,
                              float y) {
  if (Contains(header.back, x, y)) {
    return Hit(ToolbarTooltipText(ActionId::SidebarBack, bindings), header.back);
  }
  return ToolbarTooltip(header.toolbar, header.items, bindings, x, y);
}

TooltipHit GitSidebarHeaderTooltip(const git_sidebar_header::ChangesHeader& header,
                                   const std::optional<git_sidebar_header::SectionActionRow>& section,
                                   const GitSidebarState& git, std::string_view commit_blocked_reason,
                                   std::span<const ResolvedKeybinding> bindings, float x, float y) {
  if (Contains(header.branch_chip, x, y)) {
    return TooltipHit{.text = JoinHintSegments({"Checkout branch", BuildGitUpstreamSummary(git)}),
                      .anchor = header.branch_chip};
  }
  if (Contains(header.commit_button, x, y)) {
    return git.commit_workflow.open || commit_blocked_reason.empty()
               ? Hit(ToolbarTooltipText(ActionId::GitCommit, bindings), header.commit_button)
               : TooltipHit{.text = JoinHintSegments({"Commit", commit_blocked_reason}), .anchor = header.commit_button};
  }
  if (section.has_value()) {
    if (Contains(section->actions.stage_all, x, y)) {
      return Hit(ToolbarTooltipText(ActionId::GitStageAll, bindings), section->actions.stage_all);
    }
    if (Contains(section->actions.discard_all, x, y)) {
      return Hit(ToolbarTooltipText(ActionId::GitDiscardAll, bindings), section->actions.discard_all);
    }
  }
  return {};
}

TooltipHit ProjectSearchPanelTooltip(const SDL_FRect& sidebar,
                                     const project::ProjectSearchOptions& options,
                                     bool scope_expanded, float x, float y) {
  if (const SDL_FRect rect = project_search_panel::ModeButtonRect(sidebar); Contains(rect, x, y)) {
    return Hit(options.pattern_mode == project::ProjectSearchPatternMode::Regex
                   ? "Pattern: regex (click or Alt+R for literal)"
                   : "Pattern: literal (click or Alt+R for regex)",
               rect);
  }
  if (const SDL_FRect rect = project_search_panel::CaseButtonRect(sidebar); Contains(rect, x, y)) {
    return Hit(options.case_mode == project::ProjectSearchCaseMode::Sensitive
                   ? "Case: sensitive (click or Alt+C to cycle)"
               : options.case_mode == project::ProjectSearchCaseMode::Insensitive
                   ? "Case: insensitive (click or Alt+C to cycle)"
                   : "Case: smart (click or Alt+C to cycle)",
               rect);
  }
  if (const SDL_FRect rect = project_search_panel::HiddenButtonRect(sidebar); Contains(rect, x, y)) {
    return Hit(options.show_hidden ? "Searching hidden files (click or Alt+H to skip)"
                                   : "Skipping hidden files (click or Alt+H to include)",
               rect);
  }
  if (const SDL_FRect rect = project_search_panel::ScopeButtonRect(sidebar); Contains(rect, x, y)) {
    return Hit(scope_expanded ? "Hide files to include/exclude" : "Show files to include/exclude",
               rect);
  }
  if (const SDL_FRect rect = project_search_panel::ReplaceAllButtonRect(sidebar);
      Contains(rect, x, y)) {
    return Hit("Replace All (Ctrl+Alt+Enter in the replace field)", rect);
  }
  return {};
}

TooltipHit FindWidgetTooltip(const FindWidgetLayout& fw,
                             std::span<const std::string_view> toggle_tooltips, float x, float y) {
  if (!Contains(fw.widget, x, y)) {
    return {};
  }
  for (std::size_t i = 0; i < fw.toggle_count && i < toggle_tooltips.size(); ++i) {
    if (Contains(fw.toggle_buttons[i], x, y)) {
      return Hit(toggle_tooltips[i], fw.toggle_buttons[i]);
    }
  }
  if (Contains(fw.disclosure, x, y)) {
    return Hit(fw.replace_mode ? kFindHideReplaceTooltip : kFindShowReplaceTooltip, fw.disclosure);
  }
  if (Contains(fw.prev_button, x, y)) {
    return Hit(kFindPrevTooltip, fw.prev_button);
  }
  if (Contains(fw.next_button, x, y)) {
    return Hit(kFindNextTooltip, fw.next_button);
  }
  if (Contains(fw.close_button, x, y)) {
    return Hit(kFindCloseTooltip, fw.close_button);
  }
  if (fw.replace_mode && Contains(fw.replace_button, x, y)) {
    return Hit(kFindReplaceTooltip, fw.replace_button);
  }
  if (fw.replace_mode && Contains(fw.replace_all_button, x, y)) {
    return Hit(kFindReplaceAllTooltip, fw.replace_all_button);
  }
  return {};
}

}

std::optional<HoverTooltip> WorkspaceShell::HoveredTooltip(const WorkspaceLayout& layout) const {
  const auto place = [&](const TooltipHit& found) -> std::optional<HoverTooltip> {
    if (!found) {
      return std::nullopt;
    }
    TooltipLayout card = BuildTooltipLayout(text_renderer_, found.text, std::max(160.0f, layout.full.w - 24.0f));
    return HoverTooltip{
        .text = std::move(card.text),
        .rect = PlaceTooltipCard(found.anchor, card.rect.w, card.rect.h, layout.full),
    };
  };
  if (last_mouse_position_valid_ && MenuSurfaceCapturingMouse()) {
    const MenuSurfaceState& menus = context_.menu_state;
    const auto disabled_reason = [&](std::span<const MenuItemSpec> items,
                                     const std::optional<SDL_FRect>& popup) -> TooltipHit {
      const std::optional<PopupRowGeometry> row =
          popup.has_value() ? HitTestPopupRow(items, *popup, last_mouse_x_, last_mouse_y_) : std::nullopt;
      if (!row.has_value() || row->separator || IsMenuItemEnabled(items[row->index])) {
        return {};
      }
      const ActionId action = items[row->index].action;
      const std::string_view lsp_reason =
          LspMenuActionDisabledReason(action, PluginServesLspMenuAction(action), MenuLspReadiness());
      return Hit(lsp_reason.empty() ? MakeActionAvailability().DisabledReason(action) : lsp_reason, row->rect);
    };
    TooltipHit found;
    if (menus.tree_context_menu.open) {
      found = disabled_reason(menus.tree_context_menu.items, frame_state_.context_menu_rect);
    }
    if (!found && menus.active_submenu_id != MenuId::None) {
      found = disabled_reason(MenuItems(menus.active_submenu_id), frame_state_.menu_submenu_rect);
    }
    if (!found && menus.menu_bar_open && menus.active_menu_id != MenuId::None) {
      found = disabled_reason(MenuItems(menus.active_menu_id), frame_state_.menu_popup_rect);
    }
    return place(found);
  }
  if (!last_mouse_position_valid_ || MenuSurfaceCapturingMouse() || context_.prompts.surface_visible ||
      context_.prompts.dirty_visible) {
    return std::nullopt;
  }
  if (context_.interaction_state.tab_drag.dragging) {
    return std::nullopt;
  }
  const float x = last_mouse_x_;
  const float y = last_mouse_y_;

  const auto strip_hit = [&](const SDL_FRect& strip, auto&& compute_tabs) -> TooltipHit {
    if (!Contains(strip, x, y)) {
      return {};
    }
    for (const VisibleStripTab& tab : compute_tabs()) {
      if (Contains(tab.rect, x, y)) {
        return Hit(tab.tooltip_label, tab.rect);
      }
    }
    return {};
  };

  const bool over_floating_sidebar = OverFloatingSidebarPanel(layout, x, y);
  TooltipHit found =
      strip_hit(layout.project_tab_strip, [&]() -> const std::vector<VisibleStripTab>& {
        return tab_strip_chrome_.ComputeVisibleProjectTabs(layout.project_tab_strip);
      });
  if (!found && !over_floating_sidebar && !context_.current_project_state.root.empty()) {
    const EditorGroupRectsLayout rects = ComputeEditorGroupRectsForState(layout);
    for (std::size_t group = 0; group < rects.groups.size() && !found; ++group) {
      const SDL_FRect& strip = rects.groups[group].tab_strip;
      found = strip_hit(strip, [&]() -> const std::vector<VisibleStripTab>& {
        return tab_strip_chrome_.ComputeVisibleTabsForGroup(group, strip);
      });
    }
  }

  if (!found && !over_floating_sidebar && Contains(layout.breadcrumb, x, y)) {
    for (const VisibleStatusItem& item : ComputeVisibleStatusItems(layout.breadcrumb)) {
      if (item.hovered && !item.item.tooltip.empty()) {
        found = Hit(item.item.tooltip, item.rect);
        break;
      }
    }
  }

  if (!found && !over_floating_sidebar) {
    if (const std::optional<CutRowLabel> cut =
            CutSettingsRowText(frame_state_.settings_card, settings_view_service_, SDL_FPoint{x, y}, text_renderer_)) {
      found = Hit(std::string(cut->label) + std::string(kFactSeparator) + std::string(cut->detail), cut->row);
    }
  }

  if (!found && context_.current_project_state.sidebar.visible && Contains(layout.sidebar_rail, x, y)) {
    found = SidebarRailTooltip(SidebarRail(layout), ResolvedKeybindings(), x, y);
  }
  if (!found && context_.current_project_state.sidebar.visible &&
      Contains(layout.sidebar, x, y)) {
    const SidebarMode mode = ActiveSidebarMode();
    found = PanelHeaderTooltip(SidebarPanelHeader(layout), ResolvedKeybindings(), x, y);
    if (!found && mode == SidebarMode::Git) {
      const auto& git = context_.current_project_state.sidebar.git;
      found = GitSidebarHeaderTooltip(
          GitChangesHeader(layout.sidebar), GitSectionActionsOnScreen(layout.sidebar), git,
          CachedGitSidebarPresentation(git, context_.current_project_state.root,
                                       context_.current_project_state.branch_review)
              .view_model.commit_blocked_reason,
          ResolvedKeybindings(), x, y);
    }
    if (!found && mode == SidebarMode::Search) {
      found = ProjectSearchPanelTooltip(
          layout.sidebar, context_.current_project_state.overlay.workflow.project_search.options,
          ProjectSearchScopeExpanded(), x, y);
    }
    const InteractionState& interaction = context_.interaction_state;
    const bool dragging = interaction.drag_target != DragTarget::None || interaction.path_drag.dragging;
    if (!found && !dragging) {
      const SDL_FPoint point{x, y};
      std::optional<CutRowLabel> cut = CutTreeSidebarRowLabel(frame_state_.tree_sidebar, point, text_renderer_);
      if (!cut.has_value()) {
        cut = CutGitSidebarRowLabel(frame_state_.git_panel, point, text_renderer_);
      }
      for (const PreparedFrameState::SidebarListPaint* list :
           {&frame_state_.sidebar_list, &frame_state_.sidebar_dock.roster}) {
        if (!cut.has_value()) {
          cut = CutSidebarListRowLabel(*list, point, text_renderer_);
        }
      }
      if (cut.has_value()) {
        found = cut->detail.empty() ? Hit(cut->label, cut->row)
                                    : Hit(std::string(cut->label) + std::string(kFactSeparator) +
                                              std::string(cut->detail),
                                          cut->row);
      }
    }
  }

  if (over_floating_sidebar && !found) {
    return std::nullopt;
  }
  if (!found) {
    const OverlayState& overlay = context_.current_project_state.overlay;
    if (overlay.visible && (overlay.mode == OverlayMode::BufferSearch ||
                            overlay.mode == OverlayMode::BufferReplace)) {
      static constexpr std::array<std::string_view, kBufferFindToggleCount> kEditorToggles = {
          "Match Case (Alt+C)",
          "Match Whole Word (Alt+W)",
          "Use Regular Expression (Alt+R)",
          "Find in Selection (Alt+L)",
      };
      found = FindWidgetTooltip(
          ComputeBufferFindWidgetLayout(ActiveTabSurface(layout),
                                        overlay.mode == OverlayMode::BufferReplace),
          kEditorToggles, x, y);
    }
  }
  if (!found && BottomPanelVisible()) {
    found = BottomPanelHeaderTooltip(tab_strip_service_, layout_mode_service_.CurrentMode(), layout.bottom_panel,
                                     layout.panel_maximized, x, y);
  }
  if (!found && BottomPanelShowsTerminal() && terminal_find_service_.visible()) {
    static constexpr std::array<std::string_view, kTerminalFindToggleCount> kTerminalToggles = {
        "Match Case (Alt+C)", "Match Whole Word (Alt+W)"};
    found = FindWidgetTooltip(
        ComputeTerminalFindWidgetLayout(ActiveTerminalBodyRect(layout), layout), kTerminalToggles,
        x, y);
  }

  if (!found) {
    found = DebugToolbarTooltip(PlaceDebugToolbar(layout).Shown(), IsDebugSessionStopped(), x, y);
  }
  if (!found && Contains(layout.status_bar, x, y)) {
    found = StatusBarTooltip(RenderViewModelBuilder(context_).BuildStatusBar(layout, status_bar_service_),
                             text_renderer_, x, y);
  }

  if (!found && ActiveTabIsMerge()) {
    const SDL_FRect view_surface = ActiveTabSurface(layout);
    if (const MergeTabState* merge_tab = ActiveMergeTab(); merge_tab != nullptr && Contains(view_surface, x, y)) {
      const MergeHeader header = ComputeMergeHeader(view_surface, *merge_tab);
      found = ToolbarTooltip(header.toolbar, header.Items(), ResolvedKeybindings(), x, y);
    }
  }
  if (!found && ActiveTabIsCompare()) {
    const SDL_FRect view_surface = ActiveTabSurface(layout);
    if (const CompareTabState* compare_tab = ActiveCompareTab();
        compare_tab != nullptr && Contains(view_surface, x, y)) {
      const CompareHeader header = ComputeCompareHeader(view_surface, *compare_tab);
      found = ToolbarTooltip(header.toolbar, header.Items(), ResolvedKeybindings(), x, y);
      const CompareControlGeometry geometry =
          MakeCompareControlGeometry(view_surface, ComputeCompareSurfaceLayout(view_surface, *compare_tab));
      if (const std::optional<CompareControlHit> hit =
              found ? std::nullopt : CompareControlAt(editor_text_renderer_, geometry, *compare_tab, x, y);
          hit.has_value() &&
          (hit->kind == CompareHoverKind::HunkToggleReviewed || hit->kind == CompareHoverKind::HunkComment)) {
        const bool reviewed =
            CompareHunkReviewStatus(*compare_tab, hit->hunk) == compare::BranchReviewMarkerStatus::Reviewed;
        const ActionId action = hit->kind == CompareHoverKind::HunkComment ? ActionId::EditBranchReviewNote
                                : reviewed ? ActionId::UnmarkBranchHunkReviewed
                                           : ActionId::MarkBranchHunkReviewed;
        found = Hit(ToolbarTooltipText(action, ResolvedKeybindings()), hit->rect);
      }
      if (!found) {
        if (const std::optional<CompareClippedNote> note =
                CompareClippedNoteAt(editor_text_renderer_, geometry, *compare_tab, x, y)) {
          found = Hit(note->text, note->block);
        }
      }
    }
  }

  return place(found);
}

}
