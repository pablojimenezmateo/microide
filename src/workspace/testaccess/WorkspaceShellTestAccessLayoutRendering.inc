  static std::optional<SDL_FRect> ActiveTextInputArea(WorkspaceShell& shell) {
    const auto layout = shell.CurrentWorkspaceLayout();
    if (!layout.has_value()) {
      return std::nullopt;
    }
    std::optional<SDL_FRect> pane_rect;
    for (const EditorPaneLayout& pane : shell.ComputeEditorPaneLayouts(*layout)) {
      if (pane.active) {
        pane_rect = pane.rect;
      }
    }
    const auto visual = shell.BuildActiveTextInputVisual(*layout, pane_rect);
    return visual.has_value() ? std::optional<SDL_FRect>(visual->area) : std::nullopt;
  }
  static bool ProjectTabStripVisible(WorkspaceShell& shell) {
    return shell.ProjectTabStripVisible();
  }
  static std::string ProjectTabBadgeText(WorkspaceShell& shell, std::size_t index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    for (const WorkspaceShell::VisibleStripTab& tab :
         shell.tab_strip_chrome_.ComputeVisibleProjectTabs(layout.project_tab_strip)) {
      if (tab.index == index) {
        return tab.badge_text;
      }
    }
    return {};
  }
  static bool ProjectTabShowsBadge(WorkspaceShell& shell, std::size_t index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    for (const WorkspaceShell::VisibleStripTab& tab :
         shell.tab_strip_chrome_.ComputeVisibleProjectTabs(layout.project_tab_strip)) {
      if (tab.index == index) {
        return tab.show_badge;
      }
    }
    return false;
  }
  static SDL_Color ProjectTabBadgeColor(WorkspaceShell& shell, std::size_t index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    for (const WorkspaceShell::VisibleStripTab& tab :
         shell.tab_strip_chrome_.ComputeVisibleProjectTabs(layout.project_tab_strip)) {
      if (tab.index == index) {
        return tab.badge_color;
      }
    }
    return SDL_Color{};
  }
  static SDL_FRect EditorTabRect(WorkspaceShell& shell, std::size_t index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    for (const WorkspaceShell::VisibleStripTab& tab : shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(shell.context_.current_project_state.focused_group_index, layout.tab_strip)) {
      if (tab.index == index) {
        return tab.rect;
      }
    }
    return {};
  }
  static std::vector<WorkspaceShell::VisibleStripTab> VisibleEditorTabs(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(shell.context_.current_project_state.focused_group_index, layout.tab_strip);
  }
  static SDL_FRect GroupTabStripRect(WorkspaceShell& shell, std::size_t group_index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto group_rects = shell.ComputeEditorGroupRectsForState(layout);
    return group_index < group_rects.groups.size() ? group_rects.groups[group_index].tab_strip
                                                    : SDL_FRect{};
  }
  static SDL_FRect GroupEditorSurfaceRect(WorkspaceShell& shell, std::size_t group_index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto group_rects = shell.ComputeEditorGroupRectsForState(layout);
    return group_index < group_rects.groups.size() ? group_rects.groups[group_index].editor_surface
                                                   : SDL_FRect{};
  }
  static SDL_FRect MergeHeaderOverflowButton(WorkspaceShell& shell) {
    return shell.ComputeMergeHeader(ActiveTabSurface(shell), *shell.ActiveMergeTab()).toolbar.overflow_button;
  }
  static SDL_FRect ActiveTabSurface(WorkspaceShell& shell) {
    return shell.ActiveTabSurface(CurrentLayout(shell));
  }
  static microide::util::InlineVector<microide::workspace::EditorSplitDividerRect,
                                      microide::workspace::kMaxEditorGroups - 1>
  EditorSplitDividerRects(WorkspaceShell& shell) {
    return shell.ComputeEditorGroupRectsForState(CurrentLayout(shell)).dividers;
  }
  static microide::workspace::WorkspaceLayoutInputs CurrentLayoutInputs(const WorkspaceShell& shell) {
    return shell.CurrentLayoutInputs(static_cast<float>(shell.window_presentation_.logical_width),
                                     static_cast<float>(shell.window_presentation_.logical_height));
  }
  static microide::workspace::EditorGroupRectsLayout EditorGroupRectsFor(
      WorkspaceShell& shell, const WorkspaceLayout& layout) {
    return shell.ComputeEditorGroupRectsForState(layout);
  }
  static void SetSidebarVisible(WorkspaceShell& shell, bool visible) {
    shell.context_.current_project_state.sidebar.visible = visible;
  }
  static bool BottomPanelVisible(const WorkspaceShell& shell) { return shell.BottomPanelVisible(); }
  static void RequestPreparedFrame(WorkspaceShell& shell) { shell.RequestPreparedFrame(); }
  static void HideBottomPanel(WorkspaceShell& shell) {
    shell.context_.current_project_state.panel.content = WorkspaceShell::PanelContentKind::None;
  }
  static void SetStatusBarVisible(WorkspaceShell& shell, bool visible) {
    shell.layout_mode_service_.SetStatusBarVisible(visible);
  }
  static void SetLayoutModeOverride(WorkspaceShell& shell,
                                    microide::workspace::LayoutModeInputs::Override override) {
    shell.layout_mode_service_.SetUserOverride(override);
  }
  static void SetDebugPaneWidth(WorkspaceShell& shell, float width) {
    shell.context_.current_project_state.debug_pane.width = width;
  }
  static std::vector<WorkspaceShell::VisibleStripTab> VisibleEditorTabsOfGroup(WorkspaceShell& shell,
                                                                               std::size_t group_index) {
    return shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(group_index, GroupTabStripRect(shell, group_index));
  }
  static SDL_FRect GroupEditorTabRect(WorkspaceShell& shell, std::size_t group_index,
                                      std::size_t tab_index) {
    const SDL_FRect strip = GroupTabStripRect(shell, group_index);
    for (const WorkspaceShell::VisibleStripTab& tab :
         shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(group_index, strip)) {
      if (tab.index == tab_index) {
        return tab.rect;
      }
    }
    return {};
  }
  static std::vector<std::string> EditorTabDisplayTitles(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    std::vector<std::string> titles;
    for (const WorkspaceShell::VisibleStripTab& tab : shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(shell.context_.current_project_state.focused_group_index, layout.tab_strip)) {
      titles.push_back(tab.display_title);
    }
    return titles;
  }
  static WorkspaceShell::TabStripOverflowControls EditorTabOverflowControls(
      WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto& visible = shell.tab_strip_chrome_.ComputeVisibleTabsForGroup(shell.context_.current_project_state.focused_group_index, layout.tab_strip);
    return shell.tab_strip_chrome_.ComputeTabOverflowControlsForGroup(shell.context_.current_project_state.focused_group_index, layout.tab_strip, visible);
  }
  static bool ScrollEditorTabStrip(WorkspaceShell& shell, int direction) {
    return shell.tab_strip_chrome_.ScrollEditorTabStripForGroup(shell.context_.current_project_state.focused_group_index, direction);
  }
  static bool ScrollProjectTabStrip(WorkspaceShell& shell, int direction) {
    return shell.tab_strip_chrome_.ScrollProjectTabStrip(direction);
  }
  static std::string TabDisplayTitle(WorkspaceShell& shell, std::size_t index) {
    return shell.TabDisplayTitle(index);
  }
  static std::string TabTooltipLabel(WorkspaceShell& shell, std::size_t index) {
    return shell.TabTooltipLabel(index);
  }
  static std::string HoveredTooltipLabel(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto tooltip = shell.HoveredTooltip(layout);
    return tooltip.has_value() ? tooltip->text : std::string{};
  }
  static std::optional<SDL_FRect> HoveredTooltipRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto tooltip = shell.HoveredTooltip(layout);
    return tooltip.has_value() ? std::optional<SDL_FRect>(tooltip->rect) : std::nullopt;
  }
  static std::vector<WorkspaceShell::VisibleStatusItem> VisibleStatusItems(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.ComputeVisibleStatusItems(layout.breadcrumb);
  }
  static std::vector<std::string> WrapHoverPopupText(const WorkspaceShell& shell,
                                                     std::string_view text,
                                                     float max_width,
                                                     std::size_t max_lines) {
    return WrapEditorHoverPopupText(shell.text_renderer_, text, max_width, max_lines);
  }
  static const LiveDockState& LiveDock(const WorkspaceShell& shell) { return shell.context_.live_dock; }
  static bool LiveDockExpanded(const WorkspaceShell& shell) { return LiveDockService::Expanded(shell.context_); }
  static git_sidebar_header::SectionActions GitSectionActionRects(WorkspaceShell& shell) {
    const auto section = shell.GitSectionActionsOnScreen(CurrentLayout(shell).sidebar);
    return section.has_value() ? section->actions : git_sidebar_header::SectionActions{};
  }
  static git_sidebar_header::ChangesHeader GitChangesHeaderRects(WorkspaceShell& shell) {
    return shell.GitChangesHeader(CurrentLayout(shell).sidebar);
  }
  struct PaintedEmptyRow {
    std::string sentence;
    std::string action;
    SDL_FRect action_rect{};
  };
  static std::vector<PaintedEmptyRow> PaintedEmptyRows(const WorkspaceShell& shell) {
    std::vector<PaintedEmptyRow> rows;
    const auto add = [&](std::string_view sentence, const std::optional<EmptyStateAction>& action,
                         const EmptyStateRowLayout& layout) {
      rows.push_back(PaintedEmptyRow{.sentence = std::string(sentence),
                                     .action = action.has_value() && layout.action.has_value()
                                                   ? std::string(action->label)
                                                   : std::string(),
                                     .action_rect = layout.action.value_or(SDL_FRect{})});
    };
    const PreparedFrameState& frame = shell.frame_state_;
    if (frame.sidebar_list.visible && frame.sidebar_list.empty.shown) {
      add(frame.sidebar_list.empty.sentence, frame.sidebar_list.empty.action, frame.sidebar_list.empty.layout);
    }
    if (frame.sidebar_list.visible) {
      for (const PreparedFrameState::SidebarListRowPaint& row : frame.sidebar_list.rows) {
        if (row.empty_layout.has_value()) {
          add(std::string_view(frame.sidebar_list.text).substr(row.primary_at, row.primary_length), row.empty_action,
              *row.empty_layout);
        }
      }
    }
    if (frame.search_sidebar.visible && frame.search_sidebar.empty.shown) {
      add(frame.search_sidebar.empty.sentence, frame.search_sidebar.empty.action, frame.search_sidebar.empty.layout);
    }
    if (frame.git_panel.visible) {
      for (const auto& row : frame.git_panel.rows) {
        if (row.kind == GitSidebarLine::Kind::Empty) {
          add(row.label, row.empty_action, row.empty_layout);
        }
      }
    }
    return rows;
  }
  static std::string PaintedSearchStatus(const WorkspaceShell& shell) {
    return std::string(shell.frame_state_.search_sidebar.status);
  }
  static std::vector<std::string> PaintedGitPanelLines(const WorkspaceShell& shell) {
    std::vector<std::string> lines;
    for (const auto& line : shell.frame_state_.git_panel.lines) {
      lines.emplace_back(line.text);
    }
    return lines;
  }
  static std::string PaintedGitEntryMarks(const WorkspaceShell& shell) {
    std::string marks;
    for (const auto& row : shell.frame_state_.git_panel.rows) {
      if (row.kind == GitSidebarLine::Kind::Entry) {
        marks += std::string(row.label) + (row.reviewed ? "=checked " : "=plain ");
      }
    }
    return marks;
  }
  static bool GitSectionActionsPainted(const WorkspaceShell& shell) {
    for (const auto& row : shell.frame_state_.git_panel.rows) {
      if (row.stage_all.w > 0.0f) {
        return true;
      }
    }
    return false;
  }
  static SDL_FRect PanelHeaderItemRect(WorkspaceShell& shell, ActionId action) {
    const PanelHeader header = shell.SidebarPanelHeader(CurrentLayout(shell));
    for (const PlacedToolbarItem& placed : header.toolbar.placed) {
      if (header.items[placed.item].action == action) {
        return placed.rect;
      }
    }
    return SDL_FRect{};
  }
  static PanelHeader SidebarPanelHeader(WorkspaceShell& shell) { return shell.SidebarPanelHeader(CurrentLayout(shell)); }
  static SDL_FRect PanelHeaderBackRect(WorkspaceShell& shell) {
    return shell.SidebarPanelHeader(CurrentLayout(shell)).back;
  }
  static SDL_FRect PanelHeaderOverflowRect(WorkspaceShell& shell) {
    return shell.SidebarPanelHeader(CurrentLayout(shell)).toolbar.overflow_button;
  }
  static std::optional<SDL_FRect> GitSidebarOutgoingBaseButtonRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.GitSidebarOutgoingBaseButtonRect(layout.sidebar);
  }
  static bool ToggleGitSidebarFolder(WorkspaceShell& shell, std::string_view label) {
    for (const auto& line : shell.BuildGitSidebarLines()) {
      if (line.kind == GitSidebarLine::Kind::Directory && line.label == label) {
        const std::string key = line.tree_node_key;
        return shell.ToggleGitSidebarDirectoryCollapsed(key);
      }
    }
    return false;
  }
  static std::vector<std::string> GitSidebarLineLabels(WorkspaceShell& shell) {
    std::vector<std::string> labels;
    for (const auto& line : shell.BuildGitSidebarLines()) {
      labels.push_back(line.display_label);
    }
    return labels;
  }
  static SDL_FRect GitSidebarEntryRowRect(WorkspaceShell& shell, std::size_t entry_index) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto& lines = shell.BuildGitSidebarLines();
    auto list_layout = shell.ComputeGitSidebarListLayout(layout.sidebar, lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (lines[i].entry_index < 0 || static_cast<std::size_t>(lines[i].entry_index) != entry_index) {
        continue;
      }
      shell.context_.current_project_state.sidebar.scroll_row =
          RevealScrollableListIndex(list_layout, static_cast<int>(i));
      list_layout = shell.ComputeGitSidebarListLayout(layout.sidebar, lines.size());
      return ScrollableListRowRect(list_layout, static_cast<int>(i) - list_layout.scroll_row);
    }
    return {};
  }
  static SDL_FRect ActiveEditorPaneRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    if (!shell.ActiveTabIsEditor()) {
      return {};
    }
    shell.SyncActiveEditorTab();
    auto* editor_tab = shell.ActiveEditorTab();
    if (editor_tab == nullptr) {
      return {};
    }
    const auto panes = shell.ComputeEditorPaneLayouts(layout);
    for (const auto& pane : panes) {
      if (pane.active) {
        return pane.rect;
      }
    }
    return layout.editor_surface;
  }
  static SDL_FRect InactiveEditorPaneRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    if (!shell.ActiveTabIsEditor()) {
      return {};
    }
    shell.SyncActiveEditorTab();
    auto* editor_tab = shell.ActiveEditorTab();
    if (editor_tab == nullptr) {
      return {};
    }
    const auto panes = shell.ComputeEditorPaneLayouts(layout);
    for (const auto& pane : panes) {
      if (!pane.active) {
        return pane.rect;
      }
    }
    return {};
  }
  static microide::editor::EditorViewMetrics ActiveEditorMetrics(WorkspaceShell& shell) {
    const SDL_FRect pane = ActiveEditorPaneRect(shell);
    return microide::editor::EditorViewRenderer::ComputeMetrics(shell.editor_text_renderer_,
                                                                *shell.ActiveEditorViewport(),
                                                                pane);
  }
  static std::vector<std::string> PaneViewportPaths(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto panes = shell.ComputeEditorPaneLayouts(layout);
    std::vector<std::string> paths;
    paths.reserve(panes.size());
    for (const auto& pane : panes) {
      const microide::editor::TextViewport* viewport = shell.ViewportForPane(pane);
      paths.push_back(viewport != nullptr ? viewport->path().generic_string() : std::string{});
    }
    return paths;
  }
  static microide::editor::TextViewport* InactiveEditorPaneViewport(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto panes = shell.ComputeEditorPaneLayouts(layout);
    for (const auto& pane : panes) {
      if (!pane.active) {
        return shell.ViewportForPane(pane);
      }
    }
    return nullptr;
  }
  static microide::editor::EditorViewMetrics InactiveEditorPaneMetrics(WorkspaceShell& shell) {
    const SDL_FRect pane = InactiveEditorPaneRect(shell);
    microide::editor::TextViewport* viewport = InactiveEditorPaneViewport(shell);
    if (viewport == nullptr) {
      return {};
    }
    return microide::editor::EditorViewRenderer::ComputeMetrics(shell.editor_text_renderer_, *viewport,
                                                                pane);
  }
  static std::size_t ActiveEditorStickyScrollRows(WorkspaceShell& shell,
                                                  microide::editor::TextViewport& viewport,
                                                  const SDL_FRect& pane) {
    auto setting_enabled = [&](std::string_view id, bool default_value) -> bool {
      return SettingFlagEnabled(shell.GetSettingValue(id), default_value);
    };
    const bool fold_enabled = setting_enabled("editor.fold.enabled", true);
    const bool sticky_setting = setting_enabled("editor.fold.sticky_scroll.enabled", true);
    const int sticky_max_depth =
        ParseStickyScrollMaxDepthSetting(shell.GetSettingValue("editor.fold.sticky_scroll.max_depth"));
    const microide::editor::EditorViewMetrics base_metrics =
        microide::editor::EditorViewRenderer::ComputeMetrics(shell.editor_text_renderer_, viewport, pane, 0);
    viewport.SetViewportSize(base_metrics.visible_rows, base_metrics.visible_columns);
    microide::editor::FoldingModel* folding_model =
        fold_enabled ? shell.EnsureActiveFoldingModelFresh() : nullptr;
    const bool sticky_active = fold_enabled && sticky_setting && folding_model != nullptr;
    std::vector<std::size_t> sticky_lines;
    ComputeStickyScrollLinesUncached(viewport, folding_model, sticky_active, sticky_max_depth,
                                     base_metrics.visible_rows, sticky_lines);
    return sticky_lines.size();
  }
  static microide::editor::EditorViewMetrics ActiveEditorRenderMetrics(WorkspaceShell& shell) {
    const SDL_FRect pane = ActiveEditorPaneRect(shell);
    auto* viewport = shell.ActiveEditorViewport();
    if (viewport == nullptr) {
      return {};
    }
    const std::size_t sticky_rows = ActiveEditorStickyScrollRows(shell, *viewport, pane);
    const microide::editor::EditorViewMetrics metrics =
        microide::editor::EditorViewRenderer::ComputeMetrics(shell.editor_text_renderer_, *viewport, pane,
                                                             sticky_rows);
    viewport->SetViewportSize(metrics.visible_rows, metrics.visible_columns);
    return metrics;
  }
  static std::optional<SDL_FRect> ActiveEditorLineRect(WorkspaceShell& shell, std::size_t line) {
    const SDL_FRect pane = ActiveEditorPaneRect(shell);
    const editor::TextViewport* viewport = shell.ActiveEditorViewport();
    if (viewport == nullptr || line >= viewport->line_count()) {
      return std::nullopt;
    }
    const editor::EditorViewMetrics metrics = ActiveEditorRenderMetrics(shell);
    const std::size_t scroll = viewport->scroll_line();
    const std::size_t first = std::max(viewport->VisualRowForLine(line), scroll);
    const std::size_t end = std::min(line + 1 >= viewport->line_count() ? viewport->visual_line_count()
                                                                         : viewport->VisualRowForLine(line + 1),
                                     scroll + metrics.visible_rows);
    if (end <= first) {
      return std::nullopt;
    }
    const auto row_top = [&](std::size_t row) {
      return ShownRowTop(shell.context_.current_project_state, *viewport, metrics,
                         [&shell](std::string_view id) { return shell.GetSettingValue(id); }, row - scroll);
    };
    const float top = row_top(first);
    return MakeRect(pane.x, top, pane.w, row_top(end - 1) + metrics.line_height - top);
  }
  static EditorBarsPaint PreparedEditorBars(WorkspaceShell& shell, std::size_t group) {
    return shell.frame_state_.editor_pane_paint[group].bars;
  }
  static std::optional<ScrollSurfaceLayout> ActiveEditorScrollLayout(WorkspaceShell& shell,
                                                                     const SDL_FRect& rect) {
    editor::TextViewport* viewport = shell.ActiveEditorViewport();
    if (viewport == nullptr) {
      return std::nullopt;
    }
    const editor::EditorViewMetrics metrics = editor::EditorViewRenderer::ComputeMetrics(
        shell.editor_text_renderer_, *viewport, rect, 0, shell.LineNumbersEnabled());
    return shell.ComputeEditorScrollLayout(rect, *viewport, metrics);
  }
  static std::optional<SDL_FRect> ActiveCompareRowRangeRect(WorkspaceShell& shell,
                                                            std::size_t start_row,
                                                            std::size_t end_row) {
    return shell.CurrentCompareRowRangeRect(start_row, end_row);
  }
  static float TextCharWidth(WorkspaceShell& shell) { return shell.editor_text_renderer_.CharWidth(); }
  static float TextLineHeight(WorkspaceShell& shell) { return shell.editor_text_renderer_.LineHeight(); }
  static float ChromeTextLineHeight(WorkspaceShell& shell) { return shell.text_renderer_.LineHeight(); }
  static float ChromeTextWidth(WorkspaceShell& shell, std::string_view text) {
    return shell.text_renderer_.MeasureWidth(text);
  }
  static std::size_t LiveTextBackendCount(WorkspaceShell& shell) {
    return shell.text_renderer_.backend_pool()->LiveBackendCount();
  }
  static bool ApplyGitBlameResults(WorkspaceShell& shell) {
    return shell.git_blame_service_.ApplyReadyResults();
  }
  static std::optional<microide::editor::EditorBlameOverlay> ActiveEditorBlameOverlay(
      WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    if (!shell.ActiveTabIsEditor()) {
      return std::nullopt;
    }
    auto* editor_tab = shell.ActiveEditorTab();
    if (editor_tab == nullptr) {
      return std::nullopt;
    }
    microide::editor::TextViewport* viewport = shell.ActiveEditorViewport();
    if (viewport == nullptr) {
      return std::nullopt;
    }
    const auto panes = shell.ComputeEditorPaneLayouts(layout);
    for (const auto& pane : panes) {
      if (pane.active) {
        return shell.editor_blame_overlay_service_.BuildEditorOverlay(
            shell.context_.current_project_state.root, shell.editor_text_renderer_, shell.git_blame_service_,
            *viewport, pane.rect, 520.0f, ActiveEditorStickyScrollRows(shell, *viewport, pane.rect),
            shell.LineNumbersEnabled());
      }
    }
    return viewport->is_placeholder()
               ? shell.editor_blame_overlay_service_.BuildEditorOverlay(
                     shell.context_.current_project_state.root, shell.editor_text_renderer_, shell.git_blame_service_,
                     *viewport, layout.editor_surface, 520.0f, 0, shell.LineNumbersEnabled())
               : std::nullopt;
  }
  static std::optional<microide::editor::EditorBlameOverlay> ActiveCompareBlameOverlay(
      WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    if (!shell.ActiveTabIsCompare()) {
      return std::nullopt;
    }
    auto& compare = ActiveCompare(shell);
    const SDL_FRect pane = shell.ActiveTabSurface(layout);
    const auto surface = shell.ComputeCompareSurfaceLayout(pane, compare);
    return shell.editor_blame_overlay_service_.BuildCompareOverlay(
        shell.context_.current_project_state.root, shell.editor_text_renderer_, shell.git_blame_service_,
        compare,
        EditorBlameOverlayService::CompareOverlayLayout{
            .pane_rect = MakeRect(surface.right_x, pane.y, surface.gutter_width + surface.right_width,
                                  std::max(0.0f, pane.h - (surface.show_horizontal ? 12.0f : 0.0f))),
            .right_x = surface.right_x,
            .gutter_width = surface.gutter_width,
            .right_width = surface.right_width,
            .rows_y = surface.rows_y,
            .line_height = surface.line_height,
            .visible_rows = surface.visible_rows,
            .visible_columns = surface.visible_columns,
        },
        [&compare](std::size_t line_index, std::size_t line_visual_columns)
            -> std::optional<EditorBlameOverlayService::CompareBlameAnchor> {
          const CompareRightLineAnchor anchor =
              CompareRightLineBlameAnchor(compare, line_index, line_visual_columns);
          if (!anchor.valid) {
            return std::nullopt;
          }
          return EditorBlameOverlayService::CompareBlameAnchor{
              .visual_row = anchor.visual_row,
              .end_column = anchor.end_column,
          };
        });
  }
  static std::optional<microide::editor::EditorBlameOverlay> ActiveMergeBlameOverlay(
      WorkspaceShell& shell) {
    if (!shell.ActiveTabIsMerge()) {
      return std::nullopt;
    }
    auto& merge = ActiveMerge(shell);
    return shell.editor_blame_overlay_service_.BuildEditorOverlay(
        shell.context_.current_project_state.root, shell.editor_text_renderer_, shell.git_blame_service_,
        merge.result_viewport, ActiveMergeResultRect(shell), 280.0f, 0, shell.LineNumbersEnabled());
  }
  static const std::optional<microide::editor::EditorBlameOverlay>& VisibleBlameOverlay(
      const WorkspaceShell& shell) {
    return shell.editor_blame_overlay_service_.VisibleOverlay();
  }
  static void SetVisibleEditorBlameOverlay(
      WorkspaceShell& shell,
      std::optional<microide::editor::EditorBlameOverlay> overlay) {
    shell.editor_blame_overlay_service_.SetVisibleOverlay(std::move(overlay));
  }
  static std::optional<SDL_FRect> ActiveEditorHoverPopupRect(WorkspaceShell& shell) {
    const auto popup = shell.ActiveEditorHoverPopupLayout();
    return popup.has_value() ? std::make_optional(popup->rect) : std::nullopt;
  }
  static CardPaint ActiveEditorHoverCard(WorkspaceShell& shell) {
    CardPaint card;
    if (const auto popup = shell.ActiveEditorHoverPopupLayout(); popup.has_value()) {
      shell.LayOutEditorHoverCard(*popup, card);
    }
    return card;
  }
  static std::optional<std::string> ActiveEditorDiagnosticHoverMessage(WorkspaceShell& shell) {
    const auto popup = shell.ActiveEditorHoverPopupLayout();
    return popup.has_value() && popup->diagnostic.has_value()
               ? std::make_optional(popup->diagnostic->message)
               : std::nullopt;
  }
  static std::optional<std::string> ActiveEditorPluginHoverContent(WorkspaceShell& shell) {
    const auto popup = shell.ActiveEditorHoverPopupLayout();
    return popup.has_value() && popup->plugin_hover.has_value()
               ? std::make_optional(popup->plugin_hover->content)
               : std::nullopt;
  }
  static std::optional<SDL_FRect> ActiveEditorBlamePopupRect(WorkspaceShell& shell) {
    const auto popup = shell.ActiveEditorBlamePopupLayout();
    return popup.has_value() ? std::make_optional(popup->rect) : std::nullopt;
  }
  static void ShowOverlay(WorkspaceShell& shell, WorkspaceShell::OverlayMode mode) { shell.ShowOverlay(mode); }
  static void ClearEditorHoverTargetForTest(WorkspaceShell& shell) {
    shell.active_editor_hover_target_.reset();
  }
  static void SetPluginHoverTargetForTest(WorkspaceShell& shell, const SDL_FRect& anchor, std::string title,
                                          std::string content) {
    EditorHoverTarget target;
    target.kind = EditorHoverTarget::Kind::Plugin;
    target.anchor_rect = anchor;
    target.plugin_hover = plugin::PluginHost::HoverResult{.title = std::move(title), .content = std::move(content)};
    shell.active_editor_hover_target_ = std::move(target);
  }
  static std::optional<SDL_FRect> ActiveEditorBlamePopupCopyShaRect(WorkspaceShell& shell) {
    const auto popup = shell.ActiveEditorBlamePopupLayout();
    return popup.has_value() ? std::make_optional(popup->copy_sha_rect) : std::nullopt;
  }
  static SDL_FRect ActiveTerminalTabRect(WorkspaceShell& shell) {
    return TerminalTabRect(shell, shell.context_.current_project_state.active_terminal_tab_index);
  }
  static std::vector<std::string> BottomPanelTerminalLabels(WorkspaceShell& shell) {
    std::vector<std::string> labels;
    for (const BottomPanelTabModel& tab : shell.tab_strip_service_.BuildBottomPanelTabs(
             shell.context_.current_project_state, shell.output_channels_.Channels())) {
      if (tab.kind == BottomPanelTabKind::Terminal) {
        labels.push_back(tab.label);
      }
    }
    return labels;
  }
  static std::vector<bool> BottomPanelTerminalMarks(WorkspaceShell& shell) {
    std::vector<bool> marks;
    for (const BottomPanelTabModel& tab : shell.tab_strip_service_.BuildBottomPanelTabs(
             shell.context_.current_project_state, shell.output_channels_.Channels())) {
      if (tab.kind == BottomPanelTabKind::Terminal) {
        marks.push_back(tab.attention);
      }
    }
    return marks;
  }
  static std::vector<WorkspaceShell::VisibleStripTab> VisibleBottomPanelTabs(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.tab_strip_service_.ComputeVisibleBottomPanelTabs(
        shell.context_.current_project_state, workspace::BottomPanelHeaderRect(layout),
        shell.layout_mode_service_.CurrentMode(),
        [&shell](std::string_view text) { return shell.text_renderer_.MeasureWidth(text); },
        shell.output_channels_.Channels());
  }
  static std::vector<std::string> BottomPanelTabDisplayTitles(WorkspaceShell& shell) {
    std::vector<std::string> labels;
    for (const WorkspaceShell::VisibleStripTab& tab : VisibleBottomPanelTabs(shell)) {
      labels.push_back(tab.display_title);
    }
    return labels;
  }
  static SDL_FRect BottomPanelHeaderRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return workspace::BottomPanelHeaderRect(layout);
  }
  static std::optional<SDL_FRect> WindowControlButtonRect(
      WorkspaceShell& shell,
      WorkspaceShell::WindowControlButtonId id) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto buttons = shell.ComputeVisibleWindowControlButtons(layout.menu_bar);
    for (const auto& button : buttons) {
      if (button.id == id) {
        return button.rect;
      }
    }
    return std::nullopt;
  }
  static std::optional<SDL_FRect> MinimizeButtonRect(WorkspaceShell& shell) {
    return WindowControlButtonRect(shell, WorkspaceShell::WindowControlButtonId::Minimize);
  }
  static int CachedCursorValue(const WorkspaceShell& shell) {
    return static_cast<int>(shell.cursor_kind_);
  }
  static bool MousePositionValid(const WorkspaceShell& shell) {
    return shell.last_mouse_position_valid_;
  }
  static bool ConsumePendingRedraw(WorkspaceShell& shell) {
    return shell.ConsumePendingRenderInvalidation().HasAnyRedraw();
  }
  static WorkspaceShell::RenderInvalidation TakePendingRenderInvalidation(WorkspaceShell& shell) {
    return shell.ConsumePendingRenderInvalidation();
  }
  static void QueueUnrelatedDamage(WorkspaceShell& shell, const SDL_FRect& rect) {
    shell.RequestRedrawRect(rect);
  }
  static bool CachedCursorIsDefault(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::Default;
  }
  static bool CachedCursorIsNsResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::NsResize;
  }
  static bool CachedCursorIsEwResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::EwResize;
  }
  static bool CachedCursorIsPointer(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::Pointer;
  }
  static bool CachedCursorIsText(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::Text;
  }
  static bool CursorKindAtIs(WorkspaceShell& shell,
                             float x,
                             float y,
                             WorkspaceShell::CursorKind expected) {
    return shell.CursorKindForPosition(x, y) == expected;
  }
  static bool CursorKindAtIsDefault(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::Default;
  }
  static bool CursorKindAtIsText(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::Text;
  }
  static bool CursorKindAtIsNsResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::NsResize;
  }
  static bool CursorKindAtIsEwResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::EwResize;
  }
  static bool CursorKindAtIsPointer(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::Pointer;
  }
  static bool CursorKindAtIsNResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::NResize;
  }
  static bool CursorKindAtIsEResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::EResize;
  }
  static bool CursorKindAtIsSResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::SResize;
  }
  static bool CursorKindAtIsWResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::WResize;
  }
  static bool CursorKindAtIsNeResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::NeResize;
  }
  static bool CursorKindAtIsSeResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::SeResize;
  }
  static bool CursorKindAtIsSwResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::SwResize;
  }
  static bool CursorKindAtIsNwResize(WorkspaceShell& shell, float x, float y) {
    return shell.CursorKindForPosition(x, y) == WorkspaceShell::CursorKind::NwResize;
  }
  static bool CachedCursorIsNResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::NResize;
  }
  static bool CachedCursorIsEResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::EResize;
  }
  static bool CachedCursorIsSResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::SResize;
  }
  static bool CachedCursorIsWResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::WResize;
  }
  static bool CachedCursorIsNeResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::NeResize;
  }
  static bool CachedCursorIsSeResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::SeResize;
  }
  static bool CachedCursorIsSwResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::SwResize;
  }
  static bool CachedCursorIsNwResize(const WorkspaceShell& shell) {
    return shell.cursor_kind_ == WorkspaceShell::CursorKind::NwResize;
  }
  static int CursorKindAtValue(WorkspaceShell& shell, float x, float y) {
    return static_cast<int>(shell.CursorKindForPosition(x, y));
  }
  static void UpdateMouseCursor(WorkspaceShell& shell, float x, float y) {
    shell.UpdateMouseCursor(x, y, false, false);
  }
  static void InvalidateCursorKindFingerprint(WorkspaceShell& shell) {
    shell.InvalidateCursorKindFingerprint();
  }
  static void CloseTerminalTab(WorkspaceShell& shell, std::size_t index) {
    shell.MakeTerminalPanelService().CloseTerminalTab(index);
  }
  static void NoteLayoutInputsChanged(WorkspaceShell& shell) { shell.NoteLayoutInputsChanged(); }
  static const OverlaySurfaceViewModel& RebuildOverlayViewModel(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    if (!shell.clip_cached_overlay_vm_.has_value()) {
      shell.clip_cached_overlay_vm_.emplace();
    }
    RenderViewModelBuilder(shell.context_).BuildOverlaySurfaceInto(
        *shell.clip_cached_overlay_vm_, layout, shell.ComputeOverlayRect(layout.overlay_anchor), shell.text_renderer_);
    return *shell.clip_cached_overlay_vm_;
  }
  static SDL_FRect TerminalTabRect(WorkspaceShell& shell, std::size_t index) {
    const auto& models = shell.tab_strip_service_.BuildBottomPanelTabs(shell.context_.current_project_state,
                                                                       shell.output_channels_.Channels());
    for (const WorkspaceShell::VisibleStripTab& tab : VisibleBottomPanelTabs(shell)) {
      if (tab.index < models.size() && models[tab.index].kind == BottomPanelTabKind::Terminal &&
          models[tab.index].terminal_index == index) {
        return tab.rect;
      }
    }
    return {};
  }
