#include "workspace/shell/WorkspaceShell.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/shell/ShellGlueCache.h"

#include "platform/WallClockAlarm.h"

#include <array>
#include <string_view>

#include "editor/GutterIconRegistry.h"

#include "util/PathMatch.h"
#include "workspace/SettingFlags.h"
#include "workspace/UiMetrics.h"
#include "workspace/lsp/LspFeatureFlags.h"
#include "workspace/actions/WorkspaceActionCoordinator.h"
#include "workspace/coordinators/WorkspaceKeyInputCoordinator.h"
#include "workspace/coordinators/WorkspaceChromeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceEditorMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceMenuCoordinator.h"
#include "workspace/coordinators/WorkspacePanelMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceSidebarMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTabMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceTextInputCoordinator.h"
#include "workspace/services/EditorTabService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/SidebarService.h"
#include "workspace/services/CompareMergeService.h"
#include "workspace/services/PromptSurfaceService.h"
#include "workspace/services/TerminalPanelService.h"
#include "workspace/services/ProjectCatalogService.h"
#include "workspace/debug/DebugPaneService.h"
#include "workspace/persistence/WorkspacePersistenceCoordinator.h"
#include "workspace/coordinators/WorkspaceMergeMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCompareMouseCoordinator.h"
#include "workspace/debug/DebugPaneMouseCoordinator.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/coordinators/WorkspaceLifecycleCoordinator.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/shell/WorkspaceShellBootstrapper.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"
#include "util/ErrorOut.h"

namespace microide::workspace {

void WorkspaceShell::InvalidateEditorBlamePath(const std::filesystem::path& path) {
  if (context_.current_project_state.root.empty() || path.empty()) {
    return;
  }
  const std::filesystem::path normalized = path.lexically_normal();
  git_blame_service_.InvalidatePath(context_.current_project_state.root, normalized);
  if (const editor::TextViewport* viewport = ActiveEditableViewport();
      viewport != nullptr && util::SameAsNormalizedPath(viewport->path(), normalized)) {
    RequestPreparedFrame();
  }
}

void WorkspaceShell::ClearEditorBlame() {
  editor_blame_overlay_service_.ClearVisibleOverlay();
  active_editor_hover_target_.reset();
  git_blame_service_.Clear();
  RequestPreparedFrame();
}

void WorkspaceShell::SetStartupOptions(WorkspaceStartupOptions options) {
  startup_options_ = std::move(options);
  if (startup_options_.plugins_disabled()) {
    plugin_runtime_.Host().SetStartupPluginsEnabled(false);
  }
}

WorkspaceShell::~WorkspaceShell() {
  glue_->note_reminder_alarm.reset();
  glue_->notes_service.reset();
  glue_->notes_sync.reset();
  project_background_executor_.Shutdown();
  interactive_background_executor_.Shutdown();
  media_background_executor_.Shutdown();
  plugin_runtime_.Shutdown();
  persistence_service_.FlushPendingWrites();
}

WorkspaceShell::SidebarMode WorkspaceShell::ActiveSidebarMode() const {
  return SidebarModeForViewId(context_.current_project_state.sidebar.view_id,
                              plugin_runtime_.Host());
}

const ActionSpec* WorkspaceShell::FindActionByCommand(std::string_view command_name) {
  return FindWorkspaceActionByCommand(command_name);
}

std::vector<std::string> WorkspaceShell::DocumentedCommandUsages() {
  return WorkspaceDocumentedCommandUsages();
}

const std::vector<ResolvedKeybinding>& WorkspaceShell::ResolvedKeybindings() const {
  ResolvedKeybindingCache& cache = resolved_keybindings_;
  if (cache.reload_generation != reload_plugins_invocation_count_ ||
      cache.settings_revision != settings_store_.Revision() || cache.disabled_ids != context_.disabled_keybinding_ids) {
    cache.bindings = ResolveKeybindings(plugin_runtime_.Host(), context_.disabled_keybinding_ids,
                                        ParseSkipShellList(GetSettingValue("terminal.commands_to_skip_shell")));
    cache.disabled_ids = context_.disabled_keybinding_ids;
    cache.reload_generation = reload_plugins_invocation_count_;
    cache.settings_revision = settings_store_.Revision();
    ++cache.generation;
  }
  return cache.bindings;
}

const ActionAvailability& WorkspaceShell::MakeActionAvailability() const {
  if (!glue_->action_availability.has_value()) {
    glue_->action_availability.emplace(
        Bootstrapper(*const_cast<WorkspaceShell*>(this)).BuildActionAvailability());
  }
  return *glue_->action_availability;
}

std::span<const MenuSpec> WorkspaceShell::MenuSpecs() {
  return WorkspaceMenuSpecs();
}

const MenuSpec* WorkspaceShell::FindMenuSpec(MenuId id) {
  return FindWorkspaceMenuSpec(id);
}

std::span<const MenuItemSpec> WorkspaceShell::MenuItems(MenuId id) const {
  if (id == MenuId::SettingChoice) {
    return settings_view_service_.ChoiceMenuItems();
  }
  if (id == MenuId::SidebarMode) {
    const std::optional<WorkspaceLayout> layout = CurrentWorkspaceLayout();
    const SidebarRailLayout rail = layout.has_value() ? SidebarRail(*layout) : SidebarRailLayout{};
    sidebar_mode_menu_items_.clear();
    sidebar_mode_menu_entries_.clear();
    sidebar_mode_menu_items_.reserve(rail.overflow.size());
    sidebar_mode_menu_entries_.reserve(rail.overflow.size());
    for (const RailItem& item : rail.overflow) {
      sidebar_mode_menu_entries_.push_back(
          SidebarModeMenuEntry{.label = std::string(item.label), .id = std::string(item.view_id)});
      const auto& entry = sidebar_mode_menu_entries_.back();
      const bool settings = item.kind == RailItemKind::Settings;
      sidebar_mode_menu_items_.push_back(MenuItemSpec{
          .action = settings ? ActionId::OpenSettings : ActionId::SidebarShow,
          .label = entry.label,
          .accelerator = {},
          .args = std::array<std::string_view, 2>{entry.id, {}},
          .arg_count = settings ? std::size_t{0} : std::size_t{1},
          .separator = false,
          .checkable = !settings,
          .submenu = MenuId::None,
          .command_name = {},
      });
    }
    return sidebar_mode_menu_items_;
  }

  if (IsHiddenTabsMenu(id)) {
    const std::optional<WorkspaceLayout> layout = CurrentWorkspaceLayout();
    if (!layout.has_value()) {
      return {};
    }
    if (id == MenuId::ProjectTabOverflow) {
      return tab_strip_chrome_.HiddenProjectTabMenuItems(
          tab_strip_chrome_.ComputeVisibleProjectTabs(layout->project_tab_strip));
    }
    if (id == MenuId::EditorTabOverflow) {
      const std::size_t group = context_.current_project_state.focused_group_index;
      const EditorGroupRectsLayout groups = ComputeEditorGroupRectsForState(*layout);
      return group < groups.groups.size()
                 ? tab_strip_chrome_.HiddenEditorTabMenuItems(
                       group, tab_strip_chrome_.ComputeVisibleTabsForGroup(group, groups.groups[group].tab_strip))
                 : std::span<const MenuItemSpec>{};
    }
    return tab_strip_chrome_.HiddenBottomPanelTabMenuItems(
        tab_strip_chrome_.ComputeVisibleBottomPanelTabs(BottomPanelHeaderRect(*layout)));
  }

  if (id == MenuId::PanelHeaderOverflow || id == MenuId::TabHeaderOverflow) {
    const std::optional<WorkspaceLayout> layout = CurrentWorkspaceLayout();
    const bool tab_header = id == MenuId::TabHeaderOverflow && layout.has_value();
    const MergeTabState* merge = tab_header && ActiveTabIsMerge() ? ActiveMergeTab() : nullptr;
    const CompareTabState* compare = tab_header && ActiveTabIsCompare() ? ActiveCompareTab() : nullptr;
    const auto fill = [&](const ToolbarLayout& toolbar, std::span<const ToolbarItem> items) {
      toolbar_overflow_menu_items_.clear();
      for (const std::uint8_t index : toolbar.overflow) {
        toolbar_overflow_menu_items_.push_back(
            MenuItemSpec{.action = items[index].action, .label = items[index].label});
      }
    };
    if (merge != nullptr && layout.has_value()) {
      const MergeHeader header = ComputeMergeHeader(ActiveTabSurface(*layout), *merge);
      fill(header.toolbar, header.Items());
    } else if (compare != nullptr && layout.has_value()) {
      const CompareHeader header = ComputeCompareHeader(ActiveTabSurface(*layout), *compare);
      fill(header.toolbar, header.Items());
    } else {
      const PanelHeader header =
          id == MenuId::PanelHeaderOverflow && layout.has_value() ? SidebarPanelHeader(*layout) : PanelHeader{};
      fill(header.toolbar, header.items);
    }
    return {toolbar_overflow_menu_items_.data(), toolbar_overflow_menu_items_.size()};
  }

  if (id == MenuId::GitOutgoingBase) {
    static const auto kItems = std::to_array<MenuItemSpec>({
        MenuItemSpec{
            .action = ActionId::Colorscheme,
            .label = "Auto (base branch)",
            .accelerator = {},
            .args = {},
            .arg_count = 0,
            .separator = false,
            .checkable = false,
            .submenu = MenuId::None,
            .command_name = {},
        },
        MenuItemSpec{
            .action = ActionId::Colorscheme,
            .label = "Previous commit (HEAD~1)",
            .accelerator = {},
            .args = {},
            .arg_count = 0,
            .separator = false,
            .checkable = false,
            .submenu = MenuId::None,
            .command_name = {},
        },
        MenuItemSpec{
            .action = ActionId::Colorscheme,
            .label = "Branch or commit\xE2\x80\xA6",
            .accelerator = {},
            .args = {},
            .arg_count = 0,
            .separator = false,
            .checkable = false,
            .submenu = MenuId::None,
            .command_name = {},
        },
    });
    return kItems;
  }

  const MenuSpec* menu = FindWorkspaceMenuSpec(id);
  if (menu == nullptr) {
    return {};
  }
  ResolvedMenu& resolved = resolved_menus_[static_cast<std::size_t>(id)];
  const bool open = MenuIsOpen(context_.menu_state, id);
  if (open && resolved.opening == context_.menu_state.opening) {
    return resolved.shown;
  }
  resolved.opening = open ? context_.menu_state.opening : 0;

  const auto contributed = ContributedMenuItems(id, plugin_runtime_.Host());

  const auto is_lsp_hidden = [this](const MenuItemSpec& item) {
    if (item.separator) {
      return false;
    }
    const ActionSpec* command_action =
        item.command_name.empty() ? nullptr : FindActionByCommand(item.command_name);
    const ActionId action = command_action != nullptr ? command_action->id : item.action;
    const std::string_view feature_id = LspMenuActionFeatureId(action);
    if (feature_id.empty()) {
      return false;
    }
    const auto get_setting = [this](std::string_view id) { return GetSettingValue(id); };
    if (!LspFeatureEnabled(get_setting, feature_id)) {
      return true;
    }
    switch (action) {
      case ActionId::GoToDefinition:
      case ActionId::GoToTypeDefinition:
      case ActionId::GoToImplementation:
      case ActionId::GoToDeclaration:
        return !lsp_service_.HasActiveDefinitionProvider();
      case ActionId::FindReferences:
        return !lsp_service_.HasActiveReferencesProvider();
      case ActionId::CodeActions:
        return !lsp_service_.HasActiveCodeActionProvider();
      case ActionId::Completion:
        return !lsp_service_.HasActiveCompletionProvider();
      case ActionId::RenameSymbol:
      case ActionId::FormatDocument:
        return !lsp_service_.HasActiveLanguageServer();
      default:
        return false;
    }
  };

  auto& entries = resolved.contributed;
  auto& items = resolved.items;
  entries.clear();
  items.clear();
  entries.reserve(contributed.size());
  items.reserve(menu->items.size() + contributed.size() * 2);

  const auto push_item = [&items](const MenuItemSpec& item) {
    if (item.separator && (items.empty() || items.back().separator)) {
      return;
    }
    items.push_back(item);
  };

  bool any_hidden = false;
  for (const MenuItemSpec& item : menu->items) {
    if (is_lsp_hidden(item) || !MenuItemInContext(item, context_.menu_state.menu_context)) {
      any_hidden = true;
      continue;
    }
    push_item(item);
  }
  if (contributed.empty() && !any_hidden) {
    return resolved.shown = menu->items;
  }
  for (const auto& contributed_item : contributed) {
    if (contributed_item.separator_before) {
      push_item(MenuItemSpec{
          .action = ActionId::Colorscheme,
          .label = {},
          .accelerator = {},
          .args = {},
          .arg_count = 0,
          .separator = true,
          .checkable = false,
          .submenu = MenuId::None,
          .command_name = {},
      });
    }

    entries.push_back(ResolvedMenu::ContributedText{
        .label = contributed_item.label,
        .accelerator = contributed_item.accelerator,
        .command_name = contributed_item.action,
    });
    const auto& entry = entries.back();
    const ActionSpec* contributed_action = FindActionByCommand(entry.command_name);
    push_item(MenuItemSpec{
        .action = contributed_action != nullptr ? contributed_action->id : ActionId::Colorscheme,
        .label = entry.label,
        .accelerator = entry.accelerator,
        .args = {},
        .arg_count = 0,
        .separator = false,
        .checkable = false,
        .submenu = MenuId::None,
        .command_name = entry.command_name,
    });
  }

  if (!items.empty() && items.back().separator) {
    items.pop_back();
  }

  return resolved.shown = items;
}

bool WorkspaceShell::ExecuteCustomMenuItem(MenuId id, std::size_t item_index) {
  if (id == MenuId::SettingChoice) {
    const std::string* value = settings_view_service_.ChoiceMenuValue(item_index);
    if (value == nullptr) {
      return false;
    }
    WriteSettingInViewScope(settings_view_service_.ChoiceMenuSetting(), *value);
    RefreshSettingsOverlayCatalog();
    RequestPreparedFrame();
    return true;
  }
  if (id != MenuId::GitOutgoingBase) {
    return false;
  }

  switch (item_index) {
    case 0:
      SetGitOutgoingBaseChoice(OutgoingBaseChoice{
          .kind = OutgoingBaseChoice::Kind::Auto,
          .custom_ref = {},
      });
      return true;
    case 1:
      SetGitOutgoingBaseChoice(OutgoingBaseChoice{
          .kind = OutgoingBaseChoice::Kind::PreviousCommit,
          .custom_ref = {},
      });
      return true;
    case 2:
      MakeCompareMergeService().interactions().OpenOutgoingBasePicker();
      return true;
    default:
      return false;
  }
}

bool WorkspaceShell::ExecuteCommandName(std::string_view command_name,
                                        const std::vector<std::string>& args,
                                        ActionSource source,
                                        std::string* error_message) {
  if (const ActionSpec* action = FindActionByCommand(command_name); action != nullptr) {
    util::ClearError(error_message);
    return ActionCoordinator(MakeActionContext()).Execute(action->id, args, source);
  }
  util::ClearError(error_message);
  std::string command(command_name);
  if (!plugin_runtime_.Host().HasCommand(command)) {
    return false;
  }
  MakeActionContext().NotePluginCommandDispatched(command, source);
  plugin_runtime_.Host().ExecuteCommandAsync(
      command, args, [this, command](bool ran, std::string error, std::string feedback) {
        NotifyPluginCommandOutcome(command, ran, error, feedback);
      });
  return true;
}

void WorkspaceShell::NotifyPluginCommandOutcome(const std::string& command,
                                                bool ran,
                                                const std::string& error,
                                                const std::string& feedback) {
  if (!ran) {
    Notify(NotificationService::Tone::Error,
           error.empty() ? ("command '" + command + "' failed") : error);
  } else if (!feedback.empty()) {
    Notify(NotificationService::Tone::Info, feedback);
  }
}

std::optional<std::string> WorkspaceShell::GetSettingValue(std::string_view id) const {
  if (id == "ui.scale") {
    return SerializeSettingValue(ui_scale_);
  }
  if (id == "editor.tab_size") {
    return SerializeSettingValue(static_cast<int>(context_.current_project_state.editor_preferences.tab_size));
  }
  if (id == "editor.indent_width") {
    return SerializeSettingValue(
        static_cast<int>(context_.current_project_state.editor_preferences.indent_width));
  }
  if (id == "editor.soft_tabs") {
    return SerializeSettingValue(context_.current_project_state.editor_preferences.soft_tabs);
  }
  if (id == "editor.font_size") {
    return SerializeSettingValue(context_.current_project_state.editor_preferences.font_size);
  }
  if (id == "editor.wrap") {
    return SerializeSettingValue(
        context_.current_project_state.editor_preferences.soft_wrap ? std::string("word")
                                                                    : std::string("off"));
  }
  if (id == "editor.colorscheme") {
    return SerializeSettingValue(std::string(theme_service_.ActiveId()));
  }

  if (const std::string* resolved = settings_store_.Resolve(id); resolved != nullptr) {
    return *resolved;
  }

  if (const SettingSpec* spec = FindBuiltinSettingSpec(id); spec != nullptr) {
    return SerializeSettingValue(DefaultSettingValue(*spec));
  }
  if (const auto info = FindSettingInfo(id, plugin_runtime_.Host()); info.has_value()) {
    return SerializeSettingValue(info->default_value);
  }
  return std::nullopt;
}

std::vector<std::string> WorkspaceShell::OrderedSidebarViewIds() const {
  std::vector<std::string> ids;
  const auto views = OrderedSidebarViews(plugin_runtime_.Host());
  ids.reserve(views.size());
  for (const SidebarViewInfo& view : views) {
    ids.emplace_back(view.id);
  }
  return ids;
}

void WorkspaceShell::NormalizeSidebarViewSelection() {
  auto& sidebar = context_.current_project_state.sidebar;
  const auto visible_views = OrderedSidebarViews(plugin_runtime_.Host());
  const auto contains_visible_view = [&](std::string_view id) {
    const SidebarViewSpec* builtin = FindBuiltinSidebarView(id);
    return (builtin != nullptr && builtin->contextual) ||
           std::any_of(visible_views.begin(), visible_views.end(),
                       [id](const SidebarViewInfo& view) { return view.id == id; });
  };
  const std::string fallback_view =
      visible_views.empty() ? std::string{} : std::string(visible_views.front().id);

  if (!sidebar.view_id.empty() && !contains_visible_view(sidebar.view_id)) {
    sidebar.view_id = fallback_view;
    sidebar.scroll_row = 0;
  }
  if (!sidebar.prev_view_id.empty() && !contains_visible_view(sidebar.prev_view_id)) {
    sidebar.prev_view_id.clear();
  }
  if (!sidebar.visible) {
    return;
  }
  if (!sidebar.view_id.empty()) {
    return;
  }

  sidebar.visible = false;
  sidebar.temporary = false;
  sidebar.prev_view_id.clear();
  if (context_.current_project_state.surface.focus == FocusTarget::Sidebar) {
    context_.current_project_state.surface.focus = FocusTarget::Editor;
  }
}

std::vector<WorkspaceShell::VisibleStatusItem> WorkspaceShell::ComputeVisibleStatusItems(
    const SDL_FRect& breadcrumb) const {
  static constexpr float kItemPadding = ui::kGapM;
  static constexpr float kItemGap = ui::kGapM;
  static constexpr float kInset = ui::kGapL;
  static constexpr float kIconSlot = 16.0f;
  static constexpr float kProgressSlot = 34.0f;
  static const StatusItemView kLspActivity{.id = "lsp-activity",
                                           .text = "LSP: Working…",
                                           .tooltip = "Language server request in progress",
                                           .tone = StatusTone::Info};
  std::vector<VisibleStatusItem> visible;
  const std::vector<StatusItemView>& items =
      ResolveStatusItems(plugin_runtime_.Host(), status_item_cache_);
  const bool lsp_busy = context_.current_project_state.lsp.request_in_flight_count > 0;
  if ((items.empty() && !lsp_busy) || breadcrumb.w <= 0.0f || breadcrumb.h <= 0.0f) {
    return visible;
  }
  visible.reserve(items.size() + 1);

  const auto item_width = [&](const StatusItemView& item) {
    float width = text_renderer_.MeasureWidth(item.text) + kItemPadding * 2.0f;
    if (!item.icon.empty() && editor::GutterIconRegistry::ResolveShape(item.icon)) {
      width += kIconSlot;
    }
    if (item.progress >= 0.0f) {
      width += kProgressSlot;
    }
    return width;
  };

  float right_x = breadcrumb.x + breadcrumb.w - kInset;
  const auto place_right = [&](const StatusItemView& item) {
    const float width = item_width(item);
    const float next_x = right_x - width;
    if (next_x < breadcrumb.x + kInset) {
      return false;
    }
    const SDL_FRect rect = MakeRect(next_x, breadcrumb.y + 3.0f, width, std::max(18.0f, breadcrumb.h - 6.0f));
    visible.push_back(VisibleStatusItem{.item = item, .rect = rect, .hovered = PointerOver(rect)});
    right_x = next_x - kItemGap;
    return true;
  };
  bool room = !lsp_busy || place_right(kLspActivity);
  for (const StatusItemView& item : items) {
    if (room && item.alignment == StatusAlignment::Right && !item.text.empty()) {
      room = place_right(item);
    }
  }

  float left_x = breadcrumb.x + kInset;
  const float left_limit = right_x;
  for (const StatusItemView& item : items) {
    if (item.alignment != StatusAlignment::Left || item.text.empty()) {
      continue;
    }
    const float width = item_width(item);
    if (left_x + width > left_limit) {
      break;
    }
    visible.push_back(VisibleStatusItem{
        .item = item,
        .rect = MakeRect(left_x, breadcrumb.y + 3.0f, width,
                         std::max(18.0f, breadcrumb.h - 6.0f)),
        .hovered = PointerOver(MakeRect(left_x, breadcrumb.y + 3.0f, width,
                                        std::max(18.0f, breadcrumb.h - 6.0f))),
    });
    left_x += width + kItemGap;
  }

  return visible;
}

const project::TreeEntry* WorkspaceShell::SelectedTreeEntry() const {
  if (ActiveSidebarMode() != SidebarMode::Tree) {
    return nullptr;
  }
  const auto& entries = context_.current_project_state.directory_tree.entries();
  if (context_.current_project_state.directory_tree.selected_index() >= entries.size()) {
    return nullptr;
  }
  return &entries[context_.current_project_state.directory_tree.selected_index()];
}

TreeContextTargetKind WorkspaceShell::SelectedTreeTargetKind() const {
  const project::TreeEntry* entry = SelectedTreeEntry();
  if (entry == nullptr) {
    return TreeContextTargetKind::None;
  }
  if (!entry->is_directory) {
    return TreeContextTargetKind::File;
  }
  return entry->path == context_.current_project_state.root ? TreeContextTargetKind::Root
                                      : TreeContextTargetKind::Directory;
}

}
