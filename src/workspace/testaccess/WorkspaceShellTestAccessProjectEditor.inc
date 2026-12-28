  static void SetProjectRoot(WorkspaceShell& shell, const std::filesystem::path& root) {
    shell.context_.current_project_state.root = root.lexically_normal();
    shell.context_.current_project_state.id =
        microide::project::ProjectId::ForLocal(shell.context_.current_project_state.root);
    shell.context_.current_project_state.directory_tree.SetRoot(shell.context_.current_project_state.root);
    shell.context_.current_project_state.file_index.SetRoot(shell.context_.current_project_state.root);
    shell.context_.current_project_state.file_index.Refresh();
    shell.context_.current_project_state.file_finder.SetIndex(&shell.context_.current_project_state.file_index);
    shell.context_.current_project_state.sidebar.visible = true;
    shell.context_.current_project_state.sidebar.view_id = "tree";
    shell.context_.current_project_state.surface.focus = WorkspaceShell::FocusTarget::Sidebar;
  }
  static void PerfPrimeGitRepository(WorkspaceShell& shell, const std::filesystem::path& root) {
    shell.project_background_executor_.Cancel();
    shell.git_repository_service_.Reset();
    shell.context_.current_project_state.root = root.lexically_normal();
    shell.context_.current_project_state.sidebar.git.refreshing = false;
    shell.context_.current_project_state.sidebar.git.entries.clear();
    shell.context_.current_project_state.sidebar.visible = true;
    shell.context_.current_project_state.sidebar.view_id = "git";
    shell.context_.current_project_state.surface.focus = WorkspaceShell::FocusTarget::Sidebar;
  }
  static void PerfGatherGitSidebarRefreshSync(WorkspaceShell& shell) {
    shell.context_.current_project_state.sidebar.git.refreshing = true;
    shell.git_repository_service_.RunRefreshSynchronouslyForTesting(
        shell.context_.current_project_state.root,
        shell.context_.current_project_state.launcher(), GitSidebarRefreshScope::Full,
        shell.context_.current_project_state.sidebar.git.outgoing_base_choice,
        shell.context_.current_project_state.sidebar.git.tree_git_badges_materialized);
  }
  static void PerfApplyGitSidebarRefresh(WorkspaceShell& shell) { shell.ConsumeGitSidebarRefresh(); }
  static void PerfRunGitSidebarRefreshSync(WorkspaceShell& shell) {
    PerfGatherGitSidebarRefreshSync(shell);
    PerfApplyGitSidebarRefresh(shell);
  }
  static void SettleGitSidebarRefresh(WorkspaceShell& shell) {
    shell.project_background_executor_.Cancel();
    PerfRunGitSidebarRefreshSync(shell);
  }

  static void DrainProjectBackgroundExecutor(WorkspaceShell& shell) {
    std::promise<void> ran;
    std::future<void> ran_future = ran.get_future();
    shell.project_background_executor_.Post([&ran]() { ran.set_value(); });
    ran_future.wait();
  }

  static std::shared_ptr<std::promise<void>> HoldProjectBackgroundExecutor(WorkspaceShell& shell) {
    auto release = std::make_shared<std::promise<void>>();
    shell.project_background_executor_.Post([released = release->get_future().share()]() { released.wait(); });
    return release;
  }

  static void ScanForFileIndexRefresh(WorkspaceShell& shell) {
    shell.RequestFileIndexRefresh();
    DrainProjectBackgroundExecutor(shell);
  }
  static void LandFileIndexRefresh(WorkspaceShell& shell) { shell.file_index_refresh_mailbox_.Drain(); }

  static void ForceFileIndexRefreshAndDrain(WorkspaceShell& shell) {
    ScanForFileIndexRefresh(shell);
    LandFileIndexRefresh(shell);
  }

  static void OpenSingleEditorTab(WorkspaceShell& shell, const std::filesystem::path& path) {
    editor::TextViewport opened_view;
    if (!opened_view.OpenFile(path)) {
      throw std::runtime_error("failed to open editor fixture: " + path.string());
    }
    shell.ApplyEditorPreferences(opened_view);
    shell.ApplyDetectedIndentOnOpen(opened_view);
    shell.context_.current_project_state.focused_group().welcome_surface.viewport = opened_view;
    shell.context_.current_project_state.focused_group().open_tabs.push_back(WorkspaceShell::TabEntry{
        .kind = WorkspaceShell::TabEntry::Kind::Editor,
        .path = path.lexically_normal(),
        .title = path.filename().string(),
        .editor_state = MakeEditorTabState(opened_view),
        .deferred_handle = std::nullopt,
        .compare = std::nullopt,
        .merge = std::nullopt,
    });
    shell.context_.current_project_state.focused_group().active_tab_index = 0;
    shell.context_.current_project_state.surface.focus = WorkspaceShell::FocusTarget::Editor;
  }

  static editor::TextViewport& ActiveEditor(WorkspaceShell& shell) {
    return *shell.ActiveEditorViewport();
  }

  static editor::TextViewport& FocusedGroupTabEditor(WorkspaceShell& shell,
                                                     std::size_t tab_index) {
    return shell.context_.current_project_state.focused_group()
        .open_tabs[tab_index]
        .editor_state->viewport;
  }
  static std::size_t FocusedGroupOpenTabCount(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().open_tabs.size();
  }
  static std::filesystem::path FocusedGroupTabPath(const WorkspaceShell& shell,
                                                   std::size_t tab_index) {
    return shell.context_.current_project_state.focused_group().open_tabs[tab_index].path;
  }

  static void SamplePluginEditorEvents(WorkspaceShell& shell) {
    shell.SamplePluginEditorEvents();
  }

  static void PublishGhostText(WorkspaceShell& shell, std::string_view owner,
                               const plugin::PluginHost::GhostTextRequest& request) {
    shell.PublishPluginGhostText(owner, request);
  }
  static void ClearGhostText(WorkspaceShell& shell, std::string_view owner) {
    shell.ClearPluginGhostText(owner);
  }
  static bool AcceptGhostText(WorkspaceShell& shell) { return shell.AcceptGhostText(); }
  static void DismissGhostText(WorkspaceShell& shell) { shell.DismissGhostText(); }
  static void InvalidateGhostTextIfStale(WorkspaceShell& shell) {
    shell.InvalidateGhostTextIfStale();
  }
  static const ProjectWorkspaceState::PluginEditorPresentation::GhostText* GhostText(
      const WorkspaceShell& shell) {
    return shell.context_.current_project_state.ghost_text_if_present();
  }
  static render::SurfaceTextureCache& RasterCache(WorkspaceShell& shell) {
    return shell.surface_texture_cache_;
  }
  static project::ProjectBackgroundExecutor& MediaExecutor(WorkspaceShell& shell) {
    return shell.media_background_executor_;
  }
  static bool HasPluginPresentation(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.plugin_presentation_if_present() != nullptr;
  }
  static void PublishPluginDecorationsForTest(WorkspaceShell& shell, std::string_view owner,
                                              const std::filesystem::path& path,
                                              editor::PluginDecorationData data) {
    (void)shell.context_.current_project_state.EnsurePluginPresentation().decorations.ReplaceForOwnerFile(
        owner, path, std::move(data));
  }
  static bool DispatchDuePluginEditorEvents(WorkspaceShell& shell) {
    return shell.DispatchDuePluginEditorEvents();
  }

  static void ApplyEditorPreferences(WorkspaceShell& shell, editor::TextViewport& viewport) {
    shell.ApplyEditorPreferences(viewport);
  }
  static void ApplyEditorPreferencesToAllTabs(WorkspaceShell& shell) {
    shell.ApplyEditorPreferencesToAllTabs();
  }

  static editor::FoldingModel* EnsureActiveFoldingModelFresh(WorkspaceShell& shell) {
    return shell.EnsureActiveFoldingModelFresh();
  }
  static workspace::DapManager& DapManagerForTesting(WorkspaceShell& shell) { return shell.CurrentDapManager(); }
  static workspace::LspManager& LspManagerForTesting(WorkspaceShell& shell) {
    return shell.CurrentLspManager();
  }
  static void TogglePluginEnabled(WorkspaceShell& shell, std::string_view plugin_id) {
    shell.TogglePluginEnabled(plugin_id);
  }
  static void RetireCurrentProjectLspServers(WorkspaceShell& shell) {
    shell.lsp_service_.RetireCurrentProjectServers();
  }
  static std::size_t LspSyncedDocumentCount(const WorkspaceShell& shell) {
    return shell.lsp_service_.synced_document_count();
  }
  static std::size_t LspRetiringClientCount(const WorkspaceShell& shell) {
    return shell.lsp_service_.RetiringClientCountForTesting();
  }
  static bool ActiveEditorHasSelection(const WorkspaceShell& shell) {
    const editor::TextViewport* viewport = shell.ActiveEditorViewport();
    return viewport != nullptr && viewport->selection_range().has_value();
  }
  static std::string ActiveEditorSelectedText(WorkspaceShell& shell) {
    return shell.ActiveEditorViewport()->SelectedText();
  }
  static const editor::TextViewport* ActiveNavigableViewport(WorkspaceShell& shell) {
    return shell.ActiveNavigableViewport();
  }
  static std::size_t ActiveEditorViewportScrollLine(WorkspaceShell& shell) {
    const editor::TextViewport* viewport = shell.ActiveEditorViewport();
    return viewport != nullptr ? viewport->scroll_line() : 0;
  }
  static WorkspaceShell::CompareTabState& ActiveCompare(WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab().compare.value();
  }
  static editor::TextViewport* EditorViewportForPath(WorkspaceShell& shell,
                                                     const std::filesystem::path& path) {
    for (auto& group : shell.context_.current_project_state.editor_groups) {
      for (auto& tab : group.open_tabs) {
        if (tab.editor_state.has_value() &&
            util::SameAsNormalizedPath(tab.editor_state->viewport.path(), path)) {
          return &tab.editor_state->viewport;
        }
      }
    }
    return nullptr;
  }
  static editor::TextViewport* ActiveEditorOrNull(WorkspaceShell& shell) {
    auto& group = shell.context_.current_project_state.focused_group();
    if (group.active_tab_index >= group.open_tabs.size()) {
      return nullptr;
    }
    auto& editor_tab = group.active_tab().editor_state;
    return editor_tab.has_value() ? &editor_tab->viewport : nullptr;
  }
  static WorkspaceShell::CompareTabState* ActiveCompareOrNull(WorkspaceShell& shell) {
    auto& group = shell.context_.current_project_state.focused_group();
    if (group.active_tab_index >= group.open_tabs.size()) {
      return nullptr;
    }
    auto& compare = group.active_tab().compare;
    return compare.has_value() ? &*compare : nullptr;
  }
  static const std::vector<TabEntry>& FocusedGroupTabs(WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().open_tabs;
  }
  static WorkspaceShell::CompareTabState* GroupActiveCompareOrNull(WorkspaceShell& shell,
                                                                   std::size_t group_index) {
    auto& groups = shell.context_.current_project_state.editor_groups;
    if (group_index >= groups.size() || !groups[group_index].has_active_tab()) {
      return nullptr;
    }
    auto& compare = groups[group_index].active_tab().compare;
    return compare.has_value() ? &*compare : nullptr;
  }
  static void MarkCompareTabsStaleForPath(WorkspaceShell& shell,
                                          const std::filesystem::path& path) {
    shell.MarkCompareTabsStaleForPath(path);
  }
  static void RefreshActiveCompareDerivedState(WorkspaceShell& shell) {
    shell.RefreshCompareTabDerivedState(ActiveCompare(shell));
  }
  static WorkspaceShell::MergeTabState& ActiveMerge(WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab().merge.value();
  }
  static void InvalidateStaleMergeTabs(WorkspaceShell& shell) { shell.InvalidateStaleMergeTabs(); }
  static void InvalidateMergeTabsForPath(WorkspaceShell& shell,
                                         const std::filesystem::path& path) {
    shell.InvalidateMergeTabsForPath(path);
  }
  static WorkspaceShell::MergeTabState* ActiveMergeOrNull(WorkspaceShell& shell) {
    auto& group = shell.context_.current_project_state.focused_group();
    if (group.active_tab_index >= group.open_tabs.size()) {
      return nullptr;
    }
    auto& merge = group.active_tab().merge;
    return merge.has_value() ? &*merge : nullptr;
  }
  static bool ActiveMergeHasSelection(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab()
        .merge->result_viewport.selection_range()
        .has_value();
  }
  static std::string ActiveMergeSelectedText(WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab().merge->result_viewport.SelectedText();
  }
  static void ApplyMergeChoice(WorkspaceShell& shell, microide::compare::MergeChoice choice) {
    shell.ApplyMergeChoice(choice);
  }
  static void ResetMergeHunk(WorkspaceShell& shell) { shell.ResetMergeHunk(); }
  static void ToggleMergeBasePane(WorkspaceShell& shell) {
    shell.MakeCompareMergeService().interactions().ToggleMergeBasePane();
  }
  static void MarkMergeResolved(WorkspaceShell& shell) {
    shell.MakeCompareMergeService().interactions().MarkMergeResolved();
  }
  static void RefreshMergeTabDerivedState(WorkspaceShell& shell) {
    shell.RefreshMergeTabDerivedState(ActiveMerge(shell));
  }
  static const std::optional<WorkspaceShell::MergeHoverState>& ActiveMergeHoverState(
      const WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab().merge->hover_state;
  }
  static bool ActiveMergeHoverIsIncomingConflict(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group().active_tab().merge->hover_state.has_value() &&
           shell.context_.current_project_state.focused_group().active_tab().merge->hover_state->kind ==
               WorkspaceShell::MergeHoverState::Kind::IncomingConflict;
  }
  static microide::compare::MergeChoice ActiveMergeHoverPreviewChoice(const WorkspaceShell& shell) {
    const auto& hover = shell.context_.current_project_state.focused_group().active_tab().merge->hover_state;
    return hover.has_value() ? hover->preview_choice : microide::compare::MergeChoice::Base;
  }
  static WorkspaceLayout CurrentLayout(WorkspaceShell& shell) {
    return shell.CurrentWorkspaceLayout().value();
  }
  static workspace::MergeSurfaceLayout ActiveMergeSurfaceLayout(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.ComputeMergeSurfaceLayout(shell.ActiveTabSurface(layout), ActiveMerge(shell));
  }
  static ScrollSurfaceLayout ActiveMergeScrollLayout(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto surface = shell.ComputeMergeSurfaceLayout(shell.ActiveTabSurface(layout), ActiveMerge(shell));
    return ComputeMergeScrollLayout(shell.ActiveTabSurface(layout), surface, ActiveMerge(shell));
  }
  static workspace::MergeInteractionLayout ActiveMergeInteractionLayout(WorkspaceShell& shell) {
    auto& merge = ActiveMerge(shell);
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto surface = shell.ComputeMergeSurfaceLayout(shell.ActiveTabSurface(layout), merge);
    const auto scroll = ComputeMergeScrollLayout(shell.ActiveTabSurface(layout), surface, merge);
    merge.scroll_row = scroll.vertical_scroll;
    merge.horizontal_scroll = scroll.horizontal_scroll;
    ScrollMergePanesTogether(merge);
    return shell.BuildMergeInteractionLayout(shell.ActiveTabSurface(layout), surface, merge);
  }
  static workspace::CompareSurfaceLayout ActiveCompareSurfaceLayout(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.ComputeCompareSurfaceLayout(shell.ActiveTabSurface(layout), ActiveCompare(shell));
  }
  static std::size_t ActiveComparePresentationRowCount(WorkspaceShell& shell) {
    return CompareTabPresentationRowCount(ActiveCompare(shell));
  }
  static std::size_t ActiveCompareVisualRowCount(WorkspaceShell& shell) {
    (void)ActiveCompareSurfaceLayout(shell);
    return CompareTabVisualRowCount(ActiveCompare(shell));
  }
  static bool ActiveCompareWrapActive(WorkspaceShell& shell) {
    (void)ActiveCompareSurfaceLayout(shell);
    return ActiveCompare(shell).wrap_layout.active();
  }
  static std::size_t ActiveCompareVisualRowForPresentationRow(WorkspaceShell& shell,
                                                              std::size_t presentation_row) {
    (void)ActiveCompareSurfaceLayout(shell);
    return ComparePresentationRowToVisualRow(ActiveCompare(shell), presentation_row);
  }
  static std::size_t ActiveComparePresentationRowForVisualRow(WorkspaceShell& shell,
                                                              std::size_t visual_row) {
    (void)ActiveCompareSurfaceLayout(shell);
    return CompareVisualRowToPresentationRow(ActiveCompare(shell), visual_row);
  }
  static std::size_t ActiveMergeVisualRowCount(WorkspaceShell& shell) {
    (void)ActiveMergeSurfaceLayout(shell);
    return MergeTotalVisualRowCount(ActiveMerge(shell));
  }
  static bool ActiveMergeWrapActive(WorkspaceShell& shell) {
    (void)ActiveMergeSurfaceLayout(shell);
    return ActiveMerge(shell).wrap_layout.active();
  }
  static compare::ComparePresentationRowKind ActiveComparePresentationRowKind(
      WorkspaceShell& shell,
      std::size_t presentation_row) {
    const compare::ComparePresentationRow* row =
        CompareTabPresentationRowAt(ActiveCompare(shell), presentation_row);
    return row != nullptr ? row->kind : compare::ComparePresentationRowKind::Metadata;
  }
  static std::pair<std::size_t, std::size_t> ActiveCompareCollapsedRunIdentity(
      WorkspaceShell& shell,
      std::size_t presentation_row) {
    const compare::ComparePresentationRow* row =
        CompareTabPresentationRowAt(ActiveCompare(shell), presentation_row);
    if (row == nullptr) {
      return {0, 0};
    }
    return {row->collapsed_run_start_model_row, row->collapsed_run_length};
  }
  static std::optional<CompareHoverKind> ActiveCompareHoverKind(const WorkspaceShell& shell) {
    const auto& compare =
        shell.context_.current_project_state.focused_group().active_tab().compare;
    return compare.has_value() && compare->hover_state.has_value()
               ? std::optional<CompareHoverKind>(compare->hover_state->kind)
               : std::nullopt;
  }
  static CollapsedContextActionRects ActiveCompareCollapsedContextActionRects(
      WorkspaceShell& shell,
      std::size_t presentation_row) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    auto& compare = ActiveCompare(shell);
    const auto surface = shell.ComputeCompareSurfaceLayout(shell.ActiveTabSurface(layout), compare);
    const int visible_row =
        static_cast<int>(ComparePresentationRowToVisualRow(compare, presentation_row)) -
        compare.scroll_row;
    if (visible_row < 0 || visible_row >= surface.visible_rows) {
      return {};
    }
    const compare::ComparePresentationRow* row =
        CompareTabPresentationRowAt(compare, presentation_row);
    if (row == nullptr || row->kind != compare::ComparePresentationRowKind::CollapsedContext) {
      return {};
    }
    const SDL_FRect block_rect = CompareCollapsedContextBlockRect(
        shell.ActiveTabSurface(layout), surface.rows_y, surface.line_height, surface.show_vertical,
        visible_row);
    return BuildCollapsedContextActionRects(shell.editor_text_renderer_, block_rect,
                                            row->previous_hunk_index >= 0,
                                            row->next_hunk_index >= 0);
  }
  static SDL_FRect ActiveCompareEditableRect(WorkspaceShell& shell) {
    auto& compare = ActiveCompare(shell);
    const auto surface = ActiveCompareSurfaceLayout(shell);
    return shell.BuildCompareRightInteractionLayout(surface, compare).rect;
  }
  static SDL_FRect ActiveMergeResultRect(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto surface = ActiveMergeSurfaceLayout(shell);
    return ComputeMergeResultViewportRect(shell.ActiveTabSurface(layout), surface.center_x, surface.rows_y,
                                          surface.gutter_width, surface.center_width,
                                          surface.show_horizontal);
  }
  static SDL_FRect MergeSourceAcceptRect(WorkspaceShell& shell,
                                         std::size_t conflict_index,
                                         bool incoming) {
    auto& merge = ActiveMerge(shell);
    const auto surface = ActiveMergeSurfaceLayout(shell);
    const auto interaction = ActiveMergeInteractionLayout(shell);
    const auto& conflict = MergeVisualConflicts(merge)[conflict_index];
    return shell.BuildMergeSourceActionButtonRect(surface, interaction, merge, conflict, incoming);
  }
  static std::array<SDL_FRect, 4> MergeResultActionRects(WorkspaceShell& shell,
                                                         std::size_t conflict_index) {
    auto& merge = ActiveMerge(shell);
    const auto surface = ActiveMergeSurfaceLayout(shell);
    const auto interaction = ActiveMergeInteractionLayout(shell);
    const auto& conflict = merge.conflicts[conflict_index];
    return BuildMergeResultActionButtonRects(surface, interaction, conflict);
  }
  static workspace::MergeHeader ActiveMergeHeader(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.ComputeMergeHeader(shell.ActiveTabSurface(layout), ActiveMerge(shell));
  }

  static void PrepareRenamePrompt(WorkspaceShell& shell,
                                  const std::filesystem::path& path,
                                  std::string input) {
    shell.OpenPromptSurface(WorkspaceShell::PromptSurfaceState::Action::RenamePath,
                            WorkspaceShell::PromptSurfaceState::Kind::TextInput, path,
                            std::move(input));
  }

  static void PrepareDeletePrompt(WorkspaceShell& shell, const std::filesystem::path& path) {
    shell.OpenPromptSurface(WorkspaceShell::PromptSurfaceState::Action::DeletePath,
                            WorkspaceShell::PromptSurfaceState::Kind::Confirm, path);
  }
  static void PrepareDiscardAllGitPrompt(WorkspaceShell& shell) {
    shell.MakeSidebarService().OpenDiscardAllGitPrompt();
  }

  static WorkspaceShell::PromptSurfaceState& CurrentPromptSurface(WorkspaceShell& shell) {
    return shell.context_.prompts.surface;
  }
  static void ConfirmPromptSurface(WorkspaceShell& shell) {
    shell.ConfirmPromptSurface();
    SettleFileWrites(shell);
  }
  static void ConfirmPromptSurfaceSavingDirtyBuffers(WorkspaceShell& shell) {
    shell.ConfirmPromptSurface(DirtyPathResolution::Save);
    SettleFileWrites(shell);
  }
  static void ConfirmPromptSurface(WorkspaceShell& shell, int selected_button) {
    shell.context_.prompts.surface.selected_button = selected_button;
    shell.ConfirmPromptSurface();
    SettleFileWrites(shell);
  }
  static bool OpenWorkingTreeComparisonUnsettled(WorkspaceShell& shell, const std::filesystem::path& path,
                                                 const std::string& left_ref, const std::string& left_label) {
    return shell.OpenWorkingTreeComparison(path, left_ref, left_label);
  }
  static bool OpenWorkingTreeComparison(WorkspaceShell& shell, const std::filesystem::path& path,
                                        const std::string& left_ref, const std::string& left_label) {
    const bool opened = shell.OpenWorkingTreeComparison(path, left_ref, left_label);
    SettleCompareLoads(shell);
    return opened;
  }
  static bool OpenComparePickerForPath(WorkspaceShell& shell,
                                       const std::filesystem::path& path) {
    return shell.OpenComparePickerForPath(path, {});
  }
  static void SetComparePickerFileHistoryProvider(
      WorkspaceShell& shell,
      std::function<project::GitFileHistoryResult(const std::filesystem::path&,
                                                  const std::filesystem::path&)>
          provider) {
    shell.compare_picker_file_history_provider_ = std::move(provider);
  }
  static bool ComparePickerLoading(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.overlay.workflow.compare_picker.loading;
  }
  static std::size_t ComparePickerItemCount(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.overlay.workflow.compare_picker.items.size();
  }
  static std::vector<std::string> ComparePickerMatchRefs(const WorkspaceShell& shell) {
    std::vector<std::string> refs;
    for (const auto& item :
         shell.context_.current_project_state.overlay.workflow.compare_picker.matches) {
      refs.push_back(item.ref);
    }
    return refs;
  }
  static void SetComparePickerSelection(WorkspaceShell& shell, std::size_t index) {
    shell.context_.current_project_state.overlay.workflow.compare_picker.selected_index = index;
  }
  static void ActivateComparePickerSelection(WorkspaceShell& shell) {
    shell.MakeCompareMergeService().interactions().OpenSelectedCommit();
    SettleCompareLoads(shell);
  }
  static void StageCompareHunk(WorkspaceShell& shell) { shell.StageCompareHunk(); }
  static void UnstageCompareHunk(WorkspaceShell& shell) { shell.UnstageCompareHunk(); }
  static void StageCompareSelectedLines(WorkspaceShell& shell) {
    shell.StageCompareSelectedLines();
  }
  static bool OpenBranchHeadComparisonUnsettled(WorkspaceShell& shell, const std::filesystem::path& path,
                                                const std::string& left_ref, const std::string& left_label,
                                                const std::string& right_ref, const std::string& right_label) {
    return shell.OpenBranchHeadComparison(path, left_ref, left_label, right_ref, right_label);
  }
  static bool OpenBranchHeadComparison(WorkspaceShell& shell,
                                       const std::filesystem::path& path,
                                       const std::string& left_ref,
                                       const std::string& left_label,
                                       const std::string& right_ref,
                                       const std::string& right_label) {
    const bool opened = shell.OpenBranchHeadComparison(path, left_ref, left_label, right_ref, right_label);
    SettleCompareLoads(shell);
    return opened;
  }
  static bool OpenMergeEditor(WorkspaceShell& shell,
                              const std::filesystem::path& base_path,
                              const std::filesystem::path& incoming_path,
                              const std::filesystem::path& current_path,
                              const std::filesystem::path& output_path) {
    return shell.OpenMergeEditor(base_path, incoming_path, current_path, output_path);
  }
  static bool OpenProjectTab(WorkspaceShell& shell,
                             const std::filesystem::path& project_root,
                             bool restore_persistence = false,
                             bool log_feedback = false) {
    return shell.OpenProjectTab(project_root, restore_persistence, log_feedback);
  }
  static void SetWindowSize(WorkspaceShell& shell, int width, int height) {
    shell.window_presentation_.logical_width = width;
    shell.window_presentation_.logical_height = height;
    shell.NoteLayoutInputsChanged();
  }
  static std::size_t PrepareFrameLayoutComputeCount(const WorkspaceShell& shell) {
    return shell.prepare_frame_layout_compute_count_;
  }
  static void ResetPrepareFrameLayoutComputeCount(WorkspaceShell& shell) {
    shell.prepare_frame_layout_compute_count_ = 0;
  }
  static void SetWindowChromeEnabled(WorkspaceShell& shell,
                                     bool enabled,
                                     bool maximized = false,
                                     bool fullscreen = false) {
    shell.window_presentation_.chrome = WorkspaceShell::WindowChromeState{
        .custom_enabled = enabled,
        .maximized = maximized,
        .fullscreen = fullscreen,
    };
  }
  static void SetLayoutMode(WorkspaceShell& shell, microide::workspace::LayoutMode mode) {
    shell.layout_mode_service_.SetCurrentMode(mode);
  }
  static void RenderFrame(WorkspaceShell& shell) {
    shell.Render(nullptr, shell.window_presentation_.logical_width,
                 shell.window_presentation_.logical_height);
  }
  static void RenderFrameWithRenderer(WorkspaceShell& shell, SDL_Renderer* renderer) {
    shell.Render(renderer, shell.window_presentation_.logical_width,
                 shell.window_presentation_.logical_height);
  }
  static bool ExecuteProjectOpenFromMenu(WorkspaceShell& shell) {
    return ActionCoordinator(shell.MakeActionContext()).Execute(
        WorkspaceShell::ActionId::ProjectOpen, {}, WorkspaceShell::ActionSource::Menu);
  }
  static bool ExecuteActionFromMenu(WorkspaceShell& shell, WorkspaceShell::ActionId id) {
    const bool handled = ActionCoordinator(shell.MakeActionContext()).Execute(id, {}, WorkspaceShell::ActionSource::Menu);
    SettleFileWrites(shell);
    return handled;
  }
  static bool ExecuteProjectOpenFromCommand(WorkspaceShell& shell) {
    return ActionCoordinator(shell.MakeActionContext()).Execute(
        WorkspaceShell::ActionId::ProjectOpen, {}, WorkspaceShell::ActionSource::Command);
  }
  static void ResetProjectScopedState(WorkspaceShell& shell, bool show_welcome) {
    shell.ResetProjectScopedState(show_welcome);
  }
  static bool ExecuteFilesFromShortcut(WorkspaceShell& shell) {
    return ActionCoordinator(shell.MakeActionContext()).Execute(WorkspaceShell::ActionId::Files, {},
                                            WorkspaceShell::ActionSource::Shortcut);
  }
  static void SetFileFinderQuery(WorkspaceShell& shell, std::string query) {
    shell.context_.current_project_state.file_finder.SetQuery(std::move(query));
  }
  static void SetClipboardTextReader(
      WorkspaceShell& shell,
      std::function<std::optional<std::string>()> reader) {
    shell.clipboard_.SetReaderForTesting(std::move(reader));
  }
  static bool PasteClipboardIntoTerminal(WorkspaceShell& shell) {
    return shell.MakeTextInputCoordinator().PasteClipboardIntoTerminal();
  }
  static void SetClipboardPngReader(WorkspaceShell& shell,
                                    std::function<std::optional<std::string>()> reader) {
    shell.clipboard_.SetPngReaderForTesting(std::move(reader));
  }
  static void SetClipboardTextWriter(WorkspaceShell& shell,
                                     std::function<bool(std::string_view)> writer) {
    shell.clipboard_.SetWriterForTesting(std::move(writer));
  }
  static void SetPrimarySelectionTextReader(
      WorkspaceShell& shell,
      std::function<std::optional<std::string>()> reader) {
    shell.primary_selection_text_reader_ = std::move(reader);
  }
  static void SetPrimarySelectionTextWriter(
      WorkspaceShell& shell,
      std::function<bool(std::string_view)> writer) {
    shell.primary_selection_text_writer_ = std::move(writer);
  }
  static void SetExternalUrlOpener(WorkspaceShell& shell,
                                   std::function<bool(std::string_view)> opener) {
    shell.external_url_opener_ = std::move(opener);
  }
  static void SetDesktopOpener(
      WorkspaceShell& shell,
      std::function<bool(const std::filesystem::path&)> opener) {
    shell.desktop_opener_ = std::move(opener);
  }
  static bool OpenWithDesktop(WorkspaceShell& shell, const std::filesystem::path& path) {
    return shell.OpenWithDesktop(path);
  }
  static void SetProjectOpenDialogLauncher(
      WorkspaceShell& shell,
      std::function<bool(WorkspaceShell&, const std::filesystem::path&)> launcher) {
    shell.project_dialog_state_.launcher = std::move(launcher);
  }
  static void QueueProjectOpenDialogSelection(WorkspaceShell& shell,
                                              const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(shell.project_dialog_state_.mutex);
    shell.project_dialog_state_.pending_result = microide::workspace::PendingDialogResult{
        .ready = true,
        .cancelled = false,
        .selected_path = path.lexically_normal(),
        .error_message = {},
    };
  }
  static void QueueProjectOpenDialogCancel(WorkspaceShell& shell) {
    std::lock_guard<std::mutex> lock(shell.project_dialog_state_.mutex);
    shell.project_dialog_state_.pending_result = microide::workspace::PendingDialogResult{
        .ready = true,
        .cancelled = true,
        .selected_path = {},
        .error_message = {},
    };
  }
  static void QueueProjectOpenDialogFailure(WorkspaceShell& shell, std::string reason) {
    std::lock_guard<std::mutex> lock(shell.project_dialog_state_.mutex);
    shell.project_dialog_state_.pending_result = microide::workspace::PendingDialogResult{
        .ready = true,
        .cancelled = false,
        .selected_path = {},
        .error_message = std::move(reason),
    };
  }
  static void ConsumePendingProjectOpenDialogResult(WorkspaceShell& shell) {
    shell.ConsumePendingProjectOpenDialogResult();
  }
  static void SetOpenFileDialogLauncher(
      WorkspaceShell& shell,
      std::function<bool(WorkspaceShell&, const std::filesystem::path&)> launcher) {
    shell.open_file_dialog_state_.launcher = std::move(launcher);
  }
  static std::string LaunchNativeFilePicker(WorkspaceShell& shell) {
    std::string error;
    (void)shell.OpenNativeFilePicker(&error);
    return error;
  }
  static bool OpenFileDialogActive(const WorkspaceShell& shell) {
    return shell.open_file_dialog_state_.active;
  }
  static void QueueOpenFileDialogSelection(WorkspaceShell& shell,
                                           const std::filesystem::path& path) {
    std::lock_guard<std::mutex> lock(shell.open_file_dialog_state_.mutex);
    shell.open_file_dialog_state_.pending_result = microide::workspace::PendingDialogResult{
        .ready = true,
        .cancelled = false,
        .selected_path = path.lexically_normal(),
        .error_message = {},
    };
  }
  static void ConsumePendingOpenFileDialogResult(WorkspaceShell& shell) {
    shell.ConsumePendingOpenFileDialogResult();
  }
  static Uint32 DialogWakeEventType(const WorkspaceShell& shell) {
    return shell.project_open_dialog_event_type_;
  }
  static bool SwitchProject(WorkspaceShell& shell,
                            std::size_t index,
                            bool log_feedback = false) {
    return shell.SwitchProject(index, log_feedback);
  }
  static bool OpenFileAt(WorkspaceShell& shell, const std::filesystem::path& path, const CaretReveal& reveal) {
    return shell.OpenFileAt(path, reveal);
  }
  static void RequestCloseProject(WorkspaceShell& shell, std::size_t index) {
    shell.RequestCloseProject(index);
  }
  static void RequestCloseTab(WorkspaceShell& shell, std::size_t index) {
    shell.RequestCloseTab(index);
  }
  static void CloseTab(WorkspaceShell& shell, std::size_t index) {
    shell.CloseTab(index);
    SettleFileWrites(shell);
  }
  static void CloseProject(WorkspaceShell& shell, std::size_t index) { shell.CloseProject(index); }
  static std::uint64_t ClosedTabHeapReleasesDue(const WorkspaceShell& shell) {
    return shell.glue_->closed_tab_heap.releases_due();
  }
  static void OpenFile(WorkspaceShell& shell, const std::filesystem::path& path) {
    shell.OpenFile(path);
  }
  static bool OpenFileInNewTab(WorkspaceShell& shell, const std::filesystem::path& path) {
    return shell.OpenFileInNewTab(path);
  }
  static bool ApplyLspWorkspaceEdit(WorkspaceShell& shell,
                                    const std::vector<microide::workspace::CodeActionEdit>& edits,
                                    bool* out_any_rejected = nullptr) {
    return shell.workspace_edit_service_.ApplyLspEdit(edits, out_any_rejected);
  }
  static bool SplitEditorGroup(WorkspaceShell& shell,
                               microide::workspace::EditorSplitOrientation orientation) {
    return shell.SplitEditorGroup(orientation);
  }
  static bool FocusOtherEditorGroup(WorkspaceShell& shell) {
    return shell.FocusOtherEditorGroup();
  }
  static bool CloseEditorGroup(WorkspaceShell& shell) { return shell.CloseEditorGroup(); }
  static bool FocusEditorGroupInDirection(WorkspaceShell& shell,
                                          microide::workspace::EditorGroupDirection direction) {
    return shell.MakeEditorTabService().FocusEditorGroupInDirection(direction);
  }
  static bool MoveEditorGroupInDirection(WorkspaceShell& shell,
                                         microide::workspace::EditorGroupDirection direction) {
    return shell.MakeEditorTabService().MoveEditorGroupInDirection(direction);
  }
  static std::size_t EditorGroupCount(WorkspaceShell& shell) { return shell.EditorGroupCount(); }
  static std::size_t CountOpenBufferViews(WorkspaceShell& shell,
                                          const std::filesystem::path& path) {
    return shell.CountOpenBufferViews(path);
  }
  static bool DiskSignatureMatchesOpenView(WorkspaceShell& shell,
                                           const std::filesystem::path& path) {
    return shell.MakeEditorTabService().DiskSignatureMatchesOpenView(path);
  }
  static WorkspaceShell::CompareTabState& ActiveCompareInGroup(WorkspaceShell& shell,
                                                               std::size_t group_index) {
    return *shell.context_.current_project_state.editor_groups.at(group_index).active_tab().compare;
  }
  static std::size_t FocusedGroupIndex(WorkspaceShell& shell) {
    return shell.context_.current_project_state.focused_group_index;
  }
  static void FocusEditorGroup(WorkspaceShell& shell, std::size_t group_index) {
    if (group_index >= shell.context_.current_project_state.editor_groups.size()) {
      throw std::runtime_error("no such editor group");
    }
    shell.context_.current_project_state.focused_group_index = group_index;
  }
  static microide::workspace::EditorSplitOrientation GroupSplitOrientation(WorkspaceShell& shell) {
    const auto& tree = shell.context_.current_project_state.editor_split;
    return tree.node(tree.root()).orientation;
  }
  static const microide::workspace::EditorSplitTree& EditorSplit(WorkspaceShell& shell) {
    return shell.context_.current_project_state.editor_split;
  }
  static bool ResizeRootSplitDivider(WorkspaceShell& shell, std::size_t boundary,
                                     float first_share) {
    auto& split = shell.context_.current_project_state.editor_split;
    return split.ResizeDivider(split.root(), boundary, first_share);
  }
  static bool MoveTabToNewGroup(WorkspaceShell& shell,
                                std::size_t from_group,
                                std::size_t from_index,
                                std::size_t target_group,
                                microide::workspace::EditorSplitOrientation orientation,
                                bool insert_before) {
    return shell.MakeEditorTabService().MoveTabToNewGroup(from_group, from_index, target_group,
                                                          orientation, insert_before);
  }
  static bool MoveTabToGroup(WorkspaceShell& shell,
                             std::size_t from_group,
                             std::size_t from_index,
                             std::size_t to_group,
                             std::size_t to_slot) {
    return shell.MakeEditorTabService().MoveTabToGroup(from_group, from_index, to_group, to_slot);
  }
  static const editor::TextViewport* GroupTabViewport(WorkspaceShell& shell, std::size_t gi,
                                                      std::size_t ti) {
    const auto& tab = shell.context_.current_project_state.editor_groups[gi].open_tabs[ti];
    if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() &&
        tab.compare->right_editable) {
      return &tab.compare->right_viewport;
    }
    if (tab.kind != TabEntry::Kind::Editor || !tab.editor_state.has_value() ||
        tab.editor_state->content_pending()) {
      return nullptr;
    }
    return &tab.editor_state->viewport;
  }
  static std::size_t GroupActiveTabIndex(WorkspaceShell& shell, std::size_t gi) {
    return shell.context_.current_project_state.editor_groups[gi].active_tab_index;
  }
  static std::size_t GroupTabCount(WorkspaceShell& shell, std::size_t gi) {
    return shell.context_.current_project_state.editor_groups[gi].open_tabs.size();
  }
  struct DerivedCacheResidency {
    editor::TextViewportDerivedCacheBytes viewports;
    std::size_t folding_models = 0;
    std::size_t editor_tabs = 0;

    std::size_t total() const { return viewports.total() + folding_models; }
  };
  static DerivedCacheResidency EditorDerivedCacheResidency(const WorkspaceShell& shell) {
    DerivedCacheResidency out;
    for (const auto& group : shell.context_.current_project_state.editor_groups) {
      for (const auto& tab : group.open_tabs) {
        if (!tab.editor_state.has_value()) {
          continue;
        }
        ++out.editor_tabs;
        const editor::TextViewportDerivedCacheBytes bytes =
            tab.editor_state->viewport.DerivedCacheBytes();
        out.viewports.layout_cache += bytes.layout_cache;
        out.viewports.highlight_tokens += bytes.highlight_tokens;
        out.viewports.highlight_states += bytes.highlight_states;
        out.viewports.caret_caches += bytes.caret_caches;
        out.viewports.undo_history += bytes.undo_history;
        if (tab.editor_state->folding_model != nullptr) {
          out.folding_models += tab.editor_state->folding_model->ApproximateResidentBytes();
        }
      }
    }
    const auto publish = [](util::PerfCounterId id, std::size_t value) {
      util::AddPerformanceCounter(id, static_cast<std::uint64_t>(value));
    };
    publish(util::PerfCounterId::EditorTabDerivedCacheBytes, out.total());
    publish(util::PerfCounterId::EditorTabDerivedCacheLayoutBytes, out.viewports.layout_cache);
    publish(util::PerfCounterId::EditorTabDerivedCacheHighlightTokenBytes,
            out.viewports.highlight_tokens);
    publish(util::PerfCounterId::EditorTabDerivedCacheHighlightStateBytes,
            out.viewports.highlight_states);
    publish(util::PerfCounterId::EditorTabDerivedCacheCaretBytes, out.viewports.caret_caches);
    publish(util::PerfCounterId::EditorTabDerivedCacheUndoBytes, out.viewports.undo_history);
    publish(util::PerfCounterId::EditorTabDerivedCacheFoldBytes, out.folding_models);
    publish(util::PerfCounterId::EditorTabDerivedCacheTabs, out.editor_tabs);
    return out;
  }

  static std::vector<std::filesystem::path> GroupTabPaths(WorkspaceShell& shell, std::size_t gi) {
    std::vector<std::filesystem::path> paths;
    for (const auto& tab : shell.context_.current_project_state.editor_groups[gi].open_tabs) {
      paths.push_back(tab.path);
    }
    return paths;
  }
  static const editor::TextViewport& GroupActiveViewport(WorkspaceShell& shell, std::size_t gi) {
    auto& group = shell.context_.current_project_state.editor_groups[gi];
    return *workspace::GroupActiveViewport(group);
  }
  static void SetGroupScrollLine(WorkspaceShell& shell, std::size_t gi, std::size_t line) {
    auto& group = shell.context_.current_project_state.editor_groups[gi];
    workspace::GroupActiveViewport(group)->SetScrollLine(line);
  }
  static void RegisterVirtualDocument(WorkspaceShell& shell,
                                      const microide::workspace::VirtualDocumentSpec& spec) {
    shell.virtual_document_registry_.Register(spec);
  }
  static void UpdateVirtualDocumentContent(WorkspaceShell& shell,
                                           std::string_view uri,
                                           std::string content) {
    shell.virtual_document_registry_.UpdateContent(std::string(uri), content);
  }
  static bool OpenVirtualDocument(WorkspaceShell& shell, std::string_view uri) {
    return shell.OpenVirtualDocumentInNewTab(uri);
  }
  static bool ExecuteCommandLine(WorkspaceShell& shell, const std::string& command_line) {
    const bool handled = shell.MakeCommandLineCoordinator().ExecuteCommandLine(command_line);
    SettleFileWrites(shell);
    return handled;
  }
  static void EnsurePluginWorkerStarted(WorkspaceShell& shell) {
    shell.plugin_runtime_.Host().SetWorker(&shell.plugin_runtime_.Thread());
    shell.plugin_runtime_.Thread().EnsureStarted();
  }
  static void DrainPluginThreadActions(WorkspaceShell& shell) {
    shell.plugin_runtime_.DrainPluginThreadActions();
  }
  static const std::vector<std::string>& PluginMessages(const WorkspaceShell& shell) {
    return shell.plugin_runtime_.Host().Messages();
  }
  static const std::vector<std::string>& PluginErrors(const WorkspaceShell& shell) {
    return shell.plugin_runtime_.Host().Errors();
  }
  static std::size_t SaveParticipantCount(const WorkspaceShell& shell) {
    return shell.save_participant_registry_.Specs().size();
  }
  static bool HasFormatterForLanguage(WorkspaceShell& shell, std::string_view language_id) {
    return FindFormatter(shell.formatter_registry_, language_id) != nullptr;
  }
  static void RegisterFormatterForTesting(WorkspaceShell& shell,
                                          std::string language_id,
                                          std::vector<std::string> command) {
    shell.formatter_registry_.Register(FormatterSpec{
        .id = "test-formatter",
        .language_id = std::move(language_id),
        .label = "Test formatter",
        .command = std::move(command),
        .plugin_id = "test",
    });
  }
  static bool RunSaveParticipantsForTesting(WorkspaceShell& shell,
                                            const std::filesystem::path& path,
                                            std::string* text,
                                            std::string* error_message) {
    return shell.plugin_runtime_.Host().RunSaveParticipants(path, text, error_message);
  }
  static bool PrepareEditorViewportForSaveForTesting(WorkspaceShell& shell,
                                                     const std::filesystem::path& path,
                                                     editor::TextViewport& viewport,
                                                     std::string* error_message) {
    return shell.PrepareEditorViewportForSave(path, viewport, error_message, SaveMode::Blocking)
        .ok();
  }
  static void FlushPendingSaveFormatters(WorkspaceShell& shell) {
    shell.save_formatter_service_.FlushPendingRuns();
    SettleFileWrites(shell);
  }
  static int PendingSaveFormatterCount(const WorkspaceShell& shell) {
    return shell.save_formatter_service_.PendingCount();
  }
  static void ClearPluginMessages(WorkspaceShell& shell) {
    shell.plugin_runtime_.Host().ClearMessages();
  }
  static void SetPluginAssetPollInterval(WorkspaceShell& shell,
                                         std::chrono::milliseconds poll_interval) {
    shell.plugin_runtime_.SetPollInterval(poll_interval);
  }
  static void RegisterLifecycleWakeEvents(WorkspaceShell& shell) {
    shell.RegisterLifecycleWakeEvents();
  }
  static bool SettleInitialFileIndex(WorkspaceShell& shell) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (shell.context_.current_project_state.file_index.initial_builds().applied == 0) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    (void)shell.ReloadProjectIfFilesChanged();
    return true;
  }
  static bool ReloadProjectIfFilesChanged(WorkspaceShell& shell) {
    return shell.ReloadProjectIfFilesChanged();
  }
  static const PreparedFrameState::MarkdownViewPaint& MarkdownViewPaintOf(const WorkspaceShell& shell, std::size_t group) {
    return shell.frame_state_.markdown_views[group];
  }
  static MarkdownViewService* MarkdownViews(WorkspaceShell& shell) { return shell.glue_->markdown_view_service.get(); }
  static void SetFileIndexHasPendingChanges(WorkspaceShell& shell, bool pending) {
    shell.file_index_has_pending_changes_.store(pending, std::memory_order_release);
  }
  static bool ApplyFileIndexBatchForTesting(WorkspaceShell& shell,
                                            const platform::IndexUpdateBatch& batch) {
    const bool changed = shell.context_.current_project_state.file_index.ApplyBatch(batch);
    if (changed) {
      shell.file_index_has_pending_changes_.store(true, std::memory_order_release);
    }
    return changed;
  }
  static bool ExternalChangeIsOwnEchoForTesting(WorkspaceShell& shell,
                                                const std::filesystem::path& path,
                                                std::uint64_t digest,
                                                const util::FileSignature& read_signature) {
    return shell.MakeEditorTabService().ExternalChangeIsOwnEcho(path, digest, read_signature);
  }
  static bool QuiesceFileIndexWatcherForTesting(WorkspaceShell& shell) {
    if (shell.file_index_watcher_ == nullptr) {
      return false;
    }
    shell.file_index_watcher_->Unwatch();
    return true;
  }
  static bool DispatchFileIndexWatcherBatchForTesting(WorkspaceShell& shell,
                                                      platform::IndexUpdateBatch batch) {
    if (shell.file_index_watcher_ == nullptr) {
      return false;
    }
    shell.file_index_watcher_->DispatchBatchForTesting(std::move(batch));
    return true;
  }
  static std::uint64_t LastAppliedProjectChangeGeneration(const WorkspaceShell& shell) {
    return shell.last_applied_project_change_generation_;
  }
  static std::uint64_t ProjectFileIndexVersion(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.file_index.version();
  }
  static const editor::WelcomeRemoteStatus& ProjectRemoteStatus(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.remote_status;
  }
  static std::vector<std::string> ProjectFinderPaths(const WorkspaceShell& shell) {
    std::vector<std::string> paths;
    shell.context_.current_project_state.file_index.VisitRelativePaths(
        project::ProjectFileScanMode::IncludeHidden,
        [&](const std::filesystem::path& path) { paths.push_back(path.generic_string()); });
    return paths;
  }
  static bool ProjectFileIndexContains(const WorkspaceShell& shell,
                                       const std::filesystem::path& relative_path) {
    const project::FilePathSnapshot indexed = shell.context_.current_project_state.file_index.SnapshotPathsWithVersion(
        project::ProjectFileScanMode::IncludeHidden);
    return std::ranges::find(*indexed.files, relative_path.lexically_normal().generic_string()) !=
           indexed.files->end();
  }
  static bool PluginHostEnabled(const WorkspaceShell& shell) {
    return shell.plugin_runtime_.Host().enabled();
  }
  static std::size_t LoadedPluginCount(const WorkspaceShell& shell) {
    return shell.plugin_runtime_.Host().LoadedPluginCount();
  }
  static std::string PluginRuntimeReloadSummary(const WorkspaceShell& shell) {
    return shell.PluginRuntimeReloadSummary();
  }
  static const WorkspaceStartupOptions& StartupOptions(const WorkspaceShell& shell) {
    return shell.startup_options_;
  }
  static std::size_t ReloadPluginsInvocationCount(const WorkspaceShell& shell) {
    return shell.reload_plugins_invocation_count_;
  }
  static void ResetReloadPluginsInvocationCount(WorkspaceShell& shell) {
    shell.reload_plugins_invocation_count_ = 0;
  }
  static std::size_t ReloadCleanOpenBuffersFromDiskInvocationCount(const WorkspaceShell& shell) {
    return shell.reload_clean_open_buffers_from_disk_invocation_count_;
  }
  static void ResetReloadCleanOpenBuffersFromDiskInvocationCount(WorkspaceShell& shell) {
    shell.reload_clean_open_buffers_from_disk_invocation_count_ = 0;
  }
  static std::size_t RenderCompareSurfaceInvocationCount(const WorkspaceShell& shell) {
    return shell.render_compare_surface_invocation_count_;
  }
  static void ResetRenderCompareSurfaceInvocationCount(WorkspaceShell& shell) {
    shell.render_compare_surface_invocation_count_ = 0;
  }
  static WorkspaceShell::EventResult HandleScheduledWake(WorkspaceShell& shell) {
    return shell.HandleScheduledWake();
  }
  static bool ReloadPluginsIfPluginAssetsChanged(WorkspaceShell& shell, bool force_check) {
    return shell.ReloadPluginsIfPluginAssetsChanged(force_check);
  }
  static const std::vector<std::string>* OutputChannelEntries(const WorkspaceShell& shell,
                                                              std::string_view id) {
    return shell.OutputChannelEntries(id);
  }
  static void AppendOutputLine(WorkspaceShell& shell, std::string_view id, std::string_view label,
                               std::string line) {
    shell.output_channels_.AppendLine(id, label, std::move(line));
  }
  static void AppendDebugConsoleOutput(WorkspaceShell& shell, int session_id, std::string category,
                                       std::string output) {
    shell.AppendDebugConsoleOutput(
        session_id, "Session",
        dap_protocol::DapOutputEvent{.category = std::move(category), .output = std::move(output)});
  }
  static void SetOutputChannelTabs(WorkspaceShell& shell,
                                   std::vector<std::string> open_channel_ids,
                                   std::string active_channel_id) {
    auto& panel = shell.context_.current_project_state.panel;
    panel.content = WorkspaceShell::PanelContentKind::Output;
    panel.output.open_channel_ids = std::move(open_channel_ids);
    panel.output.channel_id = std::move(active_channel_id);
  }
  static void ShowOutputChannelWithLines(WorkspaceShell& shell,
                                         std::string_view id,
                                         std::size_t line_count) {
    for (std::size_t i = 0; i < line_count; ++i) {
      shell.output_channels_.AppendLine(id, "Test Output",
                                        "output line " + std::to_string(i));
    }
    auto& panel = shell.context_.current_project_state.panel;
    panel.content = WorkspaceShell::PanelContentKind::Output;
    panel.output.open_channel_ids = {std::string(id)};
    panel.output.channel_id = std::string(id);
    panel.output.follow_tail = false;
    panel.output.scroll_row = 0;
  }
  static void ShowOutputChannelWithEntries(WorkspaceShell& shell,
                                           std::string_view id,
                                           const std::vector<std::string>& lines) {
    for (const std::string& line : lines) {
      shell.output_channels_.AppendLine(id, "Test Output", line);
    }
    auto& panel = shell.context_.current_project_state.panel;
    panel.content = WorkspaceShell::PanelContentKind::Output;
    panel.output.open_channel_ids = {std::string(id)};
    panel.output.channel_id = std::string(id);
    panel.output.follow_tail = false;
    panel.output.scroll_row = 0;
  }
  static SDL_FPoint OutputPanelRowPoint(WorkspaceShell& shell, std::size_t row) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    const auto* entries =
        shell.OutputChannelEntries(shell.context_.current_project_state.panel.output.channel_id);
    const std::size_t line_count = entries != nullptr ? entries->size() : 0;
    const WorkspaceShell::LogSurfaceLayout panel_layout =
        shell.ComputeBottomPanelLogLayout(layout, line_count);
    return SDL_FPoint{panel_layout.content_rect.x + ui::kGapL,
                      panel_layout.text_y + panel_layout.line_height * (static_cast<float>(row) + 0.5f)};
  }
  static std::vector<SDL_FRect> OutputBodyPaintedRects(const WorkspaceShell& shell) {
    std::vector<SDL_FRect> rects;
    for (const auto& row : shell.frame_state_.output_body.rows) {
      rects.push_back(row.rect);
    }
    if (!shell.frame_state_.output_body.hint.empty()) {
      rects.push_back(shell.frame_state_.output_body.hint_rect);
    }
    return rects;
  }
  static SDL_FRect BottomPanelContent(WorkspaceShell& shell) {
    return ::microide::workspace::BottomPanelContentRect(CurrentLayout(shell));
  }
  static int OutputPanelScrollRow(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.panel.output.scroll_row;
  }
  static int BottomPanelVisibleRowsForTest(WorkspaceShell& shell) {
    const WorkspaceLayout layout = CurrentLayout(shell);
    return shell.BottomPanelVisibleRows(layout.bottom_panel.h);
  }
  static const std::vector<std::string>& OutputChannelTabOrder(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.panel.output.open_channel_ids;
  }
  static bool MoveActiveOutputTabTo(WorkspaceShell& shell, std::size_t index) {
    return shell.MoveActiveOutputTabTo(index);
  }
  static WorkspaceShell::PanelContentKind PanelContent(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.panel.content;
  }
  static WorkspaceShell::OverlayMode ActiveOverlayMode(const WorkspaceShell& shell) {
    return shell.context_.current_project_state.overlay.mode;
  }
  static const CompletionSessionState& CompletionSession(
      const WorkspaceShell& shell) {
    return shell.context_.current_project_state.overlay.workflow.completion;
  }
  static const CodeActionSessionState& CodeActionSession(
      const WorkspaceShell& shell) {
    return shell.context_.current_project_state.overlay.workflow.code_actions;
  }
  static bool SnippetSessionActive(const WorkspaceShell& shell) {
    const auto& group = shell.context_.current_project_state.focused_group();
    if (group.active_tab_index >= group.open_tabs.size()) {
      return false;
    }
    const auto& editor_tab = group.active_tab().editor_state;
    return editor_tab.has_value() && editor_tab->snippet_session.active;
  }
  static bool PerfExpandSnippetAtCaret(WorkspaceShell& shell, std::string_view snippet_body) {
    editor::TextViewport* viewport = shell.ActiveEditorViewport();
    if (viewport == nullptr) {
      return false;
    }
    auto& project = shell.context_.current_project_state;
    if (project.focused_group().active_tab_index >= project.focused_group().open_tabs.size()) {
      return false;
    }
    TabEntry& tab = project.focused_group().active_tab();
    if (tab.kind != TabEntry::Kind::Editor) {
      return false;
    }
    if (!tab.editor_state.has_value()) {
      return false;
    }
    viewport->BeginUndoGroup();
    const editor::SelectionRange trigger{
        editor::TextPosition{viewport->cursor_line(), viewport->cursor_column()},
        editor::TextPosition{viewport->cursor_line(), viewport->cursor_column()}};
    return editor::ExpandSnippetAtSelection(*viewport, tab.editor_state->snippet_session, trigger,
                                            snippet_body);
  }

  static void PerfHarnessPrimeSnippetPlaceholderSession(WorkspaceShell& shell) {
    WorkspaceShell::TabEntry::EditorTabState* editor_tab = shell.ActiveEditorTab();
    editor::TextViewport* viewport = shell.ActiveEditorViewport();
    if (editor_tab == nullptr || viewport == nullptr || viewport->is_placeholder()) {
      return;
    }
    editor_tab->snippet_session.Reset(nullptr);
    (void)PerfExpandSnippetAtCaret(shell, "${1:idle}$0");
  }
