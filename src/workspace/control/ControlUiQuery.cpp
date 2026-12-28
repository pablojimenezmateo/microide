#include "workspace/control/ControlUiQuery.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>

#include "workspace/WorkspaceContext.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/services/AgentStatusService.h"
#include "util/InvokeIfSet.h"
#include "util/StringUtil.h"

namespace microide::workspace {

namespace {

util::JsonValue RectJson(const SDL_FRect& rect) {
  util::JsonArray array;
  array.reserve(4);
  for (const float value : {rect.x, rect.y, rect.w, rect.h}) {
    array.push_back(util::JsonValue(static_cast<std::int64_t>(value < 0.0f ? value - 0.5f
                                                                           : value + 0.5f)));
  }
  return util::JsonValue(std::move(array));
}

bool HasArea(const SDL_FRect& rect) { return rect.w > 0.0f && rect.h > 0.0f; }

util::JsonValue AgentsJson(const WorkspaceContext& context) {
  util::JsonArray panes;
  for (const AgentRosterPane& pane : AgentStatusService::Roster(AgentStatusService::ProjectsOf(context))) {
    util::JsonObject entry;
    entry["serial"] = util::JsonValue(static_cast<std::int64_t>(pane.serial));
    entry["project"] = util::JsonValue(static_cast<std::int64_t>(pane.location.project));
    entry["terminal"] = util::JsonValue(static_cast<std::int64_t>(pane.location.tab));
    entry["pane"] = util::JsonValue(static_cast<std::int64_t>(pane.location.pane));
    entry["remote"] = util::JsonValue(pane.remote);
    entry["needsYou"] = util::JsonValue(pane.needs_you);
    util::JsonArray records;
    for (const AgentRosterRecord& record : pane.records) {
      util::JsonObject item;
      item["id"] = util::JsonValue(record.id);
      item["state"] = util::JsonValue(std::string(terminal::ProgramStateName(record.state)));
      item["seen"] = util::JsonValue(record.seen);
      item["needsYou"] = util::JsonValue(record.needs_you);
      records.push_back(util::JsonValue(std::move(item)));
    }
    entry["records"] = util::JsonValue(std::move(records));
    panes.push_back(util::JsonValue(std::move(entry)));
  }
  return util::JsonValue(std::move(panes));
}

bool FloatsOverTheWorkbench(const ControlUiElement& element) {
  return element.kind == control_ui_kind::kNotification || element.name.starts_with("notification/");
}

bool PaintedUnderTheFloatingSidebar(const ControlUiQuery::Operations& operations,
                                    const ControlUiQuery::ElementSource* source) {
  return source == &operations.tabs || source == &operations.panel || source == &operations.buttons ||
         source == &operations.debug;
}

util::JsonValue OptionalStringJson(const std::string& text) {
  return text.empty() ? util::JsonValue(nullptr) : util::JsonValue(text);
}

}

void CapControlUiText(std::string& text) {
  constexpr std::string_view kCut = "\xE2\x80\xA6";
  if (text.size() <= kMaxControlUiTextBytes) {
    return;
  }
  (void)util::TruncateUtf8ToByteBudget(text, kMaxControlUiTextBytes - kCut.size());
  text.append(kCut);
}

void AddControlUiElement(ControlUiElements& out,
                         std::string_view kind,
                         std::string_view locator,
                         const SDL_FRect& rect,
                         std::string label) {
  ControlUiElement element;
  element.name.reserve(kind.size() + 1 + locator.size());
  element.name.append(kind).append(":").append(locator);
  element.kind = kind;
  element.rect = rect;
  element.label = std::move(label);
  CapControlUiText(element.label);
  out.push_back(std::move(element));
}

void AddToolbarControlUiElements(ControlUiElements& out,
                                 std::string_view prefix,
                                 const ToolbarLayout& toolbar,
                                 std::span<const ToolbarItem> items) {
  for (const PlacedToolbarItem& placed : toolbar.placed) {
    const ToolbarItem& item = items[placed.item];
    const ActionSpec* spec = FindWorkspaceActionSpec(item.action);
    AddControlUiElement(out, control_ui_kind::kButton,
                        std::string(prefix).append(spec != nullptr && !spec->command_name.empty() ? spec->command_name
                                                                                                  : item.label),
                        placed.rect,
                        std::string(item.label));
    out.back().enabled = item.enabled;
  }
  if (toolbar.overflow_button.w > 0.0f) {
    AddControlUiElement(out, control_ui_kind::kButton, std::string(prefix).append("more"), toolbar.overflow_button,
                        std::string(toolbar.menu_button.tooltip));
  }
}

void AddControlUiScrollbar(ControlUiElements& out,
                           std::string_view locator,
                           const ScrollbarGeometry& geometry) {
  AddControlUiElement(out, control_ui_kind::kScrollbar, locator, geometry.track,
                      geometry.vertical ? "vertical" : "horizontal");
  out.back().thumb = geometry.thumb;
}

void MakeControlUiNamesUnique(ControlUiElements& elements) {
  std::unordered_map<std::string, int> seen;
  seen.reserve(elements.size());
  for (ControlUiElement& element : elements) {
    const int count = ++seen[element.name];
    if (count > 1) {
      element.name += "#" + std::to_string(count);
    }
  }
}

std::string_view ControlUiFocusName(FocusTarget focus) {
  switch (focus) {
    case FocusTarget::Sidebar: return "sidebar";
    case FocusTarget::Editor: return "editor";
    case FocusTarget::Panel: return "panel";
    case FocusTarget::Overlay: return "overlay";
    case FocusTarget::DebugPane: return "debug-pane";
  }
  return "editor";
}

std::string_view ControlUiTextInputName(TextInputSurface surface) {
  switch (surface) {
    case TextInputSurface::None: return "none";
    case TextInputSurface::Editor: return "editor";
    case TextInputSurface::PromptInput: return "prompt-input";
    case TextInputSurface::FileFinder: return "file-finder";
    case TextInputSurface::BufferSearch: return "buffer-search";
    case TextInputSurface::BufferReplaceSearch: return "buffer-replace-search";
    case TextInputSurface::BufferReplaceReplace: return "buffer-replace-replace";
    case TextInputSurface::CommitPicker: return "commit-picker";
    case TextInputSurface::QuickPick: return "quick-pick";
    case TextInputSurface::CommandPalette: return "command-palette";
    case TextInputSurface::SidebarSearchQuery: return "sidebar-search-query";
    case TextInputSurface::SidebarSearchReplace: return "sidebar-search-replace";
    case TextInputSurface::SidebarSearchInclude: return "sidebar-search-include";
    case TextInputSurface::SidebarSearchExclude: return "sidebar-search-exclude";
    case TextInputSurface::CommitSubject: return "commit-subject";
    case TextInputSurface::CommitBody: return "commit-body";
    case TextInputSurface::Terminal: return "terminal";
    case TextInputSurface::TerminalFind: return "terminal-find";
    case TextInputSurface::SettingsQuery: return "settings-query";
    case TextInputSurface::ShortcutsQuery: return "shortcuts-query";
    case TextInputSurface::SettingsValueEdit: return "settings-value-edit";
    case TextInputSurface::DebugVariableEdit: return "debug-variable-edit";
    case TextInputSurface::NotesFilter: return "notes-filter";
  }
  return "none";
}

std::string_view ControlUiOverlayModeName(OverlayMode mode) {
  switch (mode) {
    case OverlayMode::FileFinder: return "file-finder";
    case OverlayMode::BufferSearch: return "buffer-search";
    case OverlayMode::BufferReplace: return "buffer-replace";
    case OverlayMode::CommitPicker: return "commit-picker";
    case OverlayMode::QuickPick: return "quick-pick";
    case OverlayMode::CommandPalette: return "command-palette";
    case OverlayMode::Completion: return "completion";
    case OverlayMode::CodeActions: return "code-actions";
  }
  return "file-finder";
}

std::string_view ControlUiPanelContentName(PanelContentKind content) {
  switch (content) {
    case PanelContentKind::None: return "none";
    case PanelContentKind::Terminal: return "terminal";
    case PanelContentKind::Output: return "output";
    case PanelContentKind::PluginSurface: return "plugin-surface";
  }
  return "none";
}

namespace {

util::JsonObject MenusJson(const MenuSurfaceState& menus, const ControlUiQuery::Operations& operations) {
  const auto menu_label = [&](MenuId id) {
    return id == MenuId::None || !operations.menu_label ? std::string{} : operations.menu_label(id);
  };
  util::JsonObject menu;
  menu["open"] = util::JsonValue(menus.menu_bar_open);
  menu["menu"] = OptionalStringJson(menus.menu_bar_open ? menu_label(menus.active_menu_id) : "");
  menu["activeItem"] = util::JsonValue(static_cast<std::int64_t>(menus.active_menu_item_index));
  menu["contextMenu"] = util::JsonValue(menus.tree_context_menu.open);
  menu["overflow"] = util::JsonValue(menus.overflow_popup_open);
  menu["rowsRun"] = util::JsonValue(static_cast<std::int64_t>(menus.rows_run));
  menu["lastRun"] = OptionalStringJson(
      menus.rows_run == 0 || !operations.menu_row_locator
          ? std::string{}
          : operations.menu_row_locator(menus.last_run_menu_id, menus.last_run_item_index));
  return menu;
}

}

util::JsonValue ControlUiQuery::Build(const WorkspaceContext& context, const Operations& operations) {
  util::JsonObject object;
  const std::optional<WorkspaceLayout> layout =
      operations.layout ? operations.layout() : std::nullopt;
  if (!layout.has_value()) {
    object["elements"] = util::JsonValue(util::JsonArray{});
    return util::JsonValue(std::move(object));
  }

  const ProjectWorkspaceState& state = context.current_project_state;
  util::JsonObject window;
  window["width"] = util::JsonValue(static_cast<std::int64_t>(layout->full.w));
  window["height"] = util::JsonValue(static_cast<std::int64_t>(layout->full.h));
  const SDL_FPoint per_unit = operations.window_per_unit ? operations.window_per_unit() : SDL_FPoint{1.0f, 1.0f};
  util::JsonArray scale;
  scale.emplace_back(static_cast<double>(per_unit.x));
  scale.emplace_back(static_cast<double>(per_unit.y));
  window["scale"] = util::JsonValue(std::move(scale));
  window["focused"] = util::JsonValue(context.interaction_state.window_has_input_focus);
  object["window"] = util::JsonValue(std::move(window));
  object["focus"] = util::JsonValue(std::string(ControlUiFocusName(state.surface.focus)));
  object["textInput"] = util::JsonValue(std::string(ControlUiTextInputName(
      operations.text_input ? operations.text_input() : context.text_input.active_surface)));
  object["composing"] = util::JsonValue(!context.text_input.composition.text.empty());

  util::JsonObject sidebar;
  sidebar["visible"] = util::JsonValue(HasArea(layout->sidebar));
  sidebar["view"] = util::JsonValue(state.sidebar.view_id);
  sidebar["temporary"] = util::JsonValue(state.sidebar.temporary);
  if (const std::string& sentence = state.sidebar.plugin.placeholder;
      state.sidebar.plugin.items_view_id == state.sidebar.view_id && !sentence.empty()) {
    sidebar["emptyText"] = util::JsonValue(sentence);
  }
  const std::optional<SDL_FRect> floating_panel = FloatingSidebarPanelRect(*layout);
  sidebar["floating"] = util::JsonValue(floating_panel.has_value());
  if (floating_panel.has_value()) {
    sidebar["floatingRect"] = RectJson(*floating_panel);
  }
  object["sidebar"] = util::JsonValue(std::move(sidebar));
  object["agents"] = AgentsJson(context);

  {
    const std::string modal = operations.modal ? operations.modal() : std::string{};
    object["modal"] = OptionalStringJson(modal);
  }
  util::JsonObject overlay;
  overlay["visible"] = util::JsonValue(state.overlay.visible);
  overlay["mode"] = state.overlay.visible
                        ? util::JsonValue(std::string(ControlUiOverlayModeName(state.overlay.mode)))
                        : util::JsonValue(nullptr);
  object["overlay"] = util::JsonValue(std::move(overlay));

  object["menu"] = util::JsonValue(MenusJson(context.menu_state, operations));

  util::JsonObject panel;
  panel["visible"] = util::JsonValue(HasArea(layout->bottom_panel));
  panel["content"] = util::JsonValue(std::string(ControlUiPanelContentName(state.panel.content)));
  panel["maximized"] = util::JsonValue(state.panel.maximized);
  object["panel"] = util::JsonValue(std::move(panel));

  util::JsonObject surfaces;
  for (const auto& [key, rect] :
       {std::pair<const char*, SDL_FRect>{"menuBar", layout->menu_bar},
        {"projectTabStrip", layout->project_tab_strip},
        {"tabStrip", layout->tab_strip},
        {"breadcrumb", layout->breadcrumb},
        {"editorSurface", layout->editor_surface},
        {"sidebarRail", layout->sidebar_rail},
        {"sidebar", layout->sidebar},
        {"rightPane", layout->right_pane},
        {"bottomPanel", layout->bottom_panel},
        {"statusBar", layout->status_bar}}) {
    surfaces[key] = HasArea(rect) ? RectJson(rect) : util::JsonValue(nullptr);
  }
  object["surfaces"] = util::JsonValue(std::move(surfaces));

  ControlUiElements elements;
  const std::optional<SDL_FRect> floating_sidebar = FloatingSidebarPanelRect(*layout);
  for (const ElementSource* source : {&operations.menus, &operations.tabs, &operations.sidebar,
                                      &operations.fields, &operations.panel,
                                      &operations.status_bar, &operations.buttons,
                                      &operations.debug, &operations.overlay,
                                      &operations.dialogs}) {
    if (!*source) {
      continue;
    }
    const auto first = static_cast<std::ptrdiff_t>(elements.size());
    (*source)(*layout, elements);
    if (floating_sidebar.has_value() && PaintedUnderTheFloatingSidebar(operations, source)) {
      elements.erase(std::remove_if(elements.begin() + first, elements.end(),
                                    [&](const ControlUiElement& element) {
                                      return !FloatsOverTheWorkbench(element) &&
                                             SDL_HasRectIntersectionFloat(&element.rect, &*floating_sidebar);
                                    }),
                     elements.end());
    }
  }
  if (HasArea(layout->sidebar)) {
    AddControlUiElement(elements, control_ui_kind::kDivider, "sidebar",
                        SidebarResizeHitRect(*layout));
  }
  if (const SDL_FRect dock_divider = SidebarDockResizeHitRect(*layout); HasArea(dock_divider)) {
    AddControlUiElement(elements, control_ui_kind::kDivider, "dock", dock_divider);
  }
  if (HasArea(layout->bottom_panel)) {
    AddControlUiElement(elements, control_ui_kind::kDivider, "panel",
                        BottomPanelResizeHitRect(*layout));
  }
  if (HasArea(layout->right_pane)) {
    AddControlUiElement(elements, control_ui_kind::kDivider, "right-pane",
                        RightPaneResizeHitRect(*layout));
  }
  MakeControlUiNamesUnique(elements);

  util::JsonArray array;
  array.reserve(elements.size());
  for (const ControlUiElement& element : elements) {
    util::JsonObject entry;
    entry["name"] = util::JsonValue(element.name);
    entry["kind"] = util::JsonValue(std::string(element.kind));
    entry["rect"] = RectJson(element.rect);
    if (!element.label.empty()) {
      entry["label"] = util::JsonValue(element.label);
    }
    if (element.enabled.has_value()) {
      entry["enabled"] = util::JsonValue(*element.enabled);
    }
    if (element.active.has_value()) {
      entry["active"] = util::JsonValue(*element.active);
    }
    if (element.dirty) {
      entry["dirty"] = util::JsonValue(true);
    }
    if (element.selected.has_value()) {
      entry["selected"] = util::JsonValue(*element.selected);
    }
    if (!element.command.empty()) {
      entry["command"] = util::JsonValue(element.command);
    }
    if (!element.menu.empty()) {
      entry["menu"] = util::JsonValue(element.menu);
    }
    if (!element.detail.empty()) {
      entry["detail"] = util::JsonValue(element.detail);
    }
    if (element.thumb.has_value()) {
      entry["thumb"] = RectJson(*element.thumb);
    }
    if (operations.cursor_at && HasArea(element.rect)) {
      entry["cursor"] = util::JsonValue(std::string(operations.cursor_at(
          element.rect.x + element.rect.w * 0.5f, element.rect.y + element.rect.h * 0.5f)));
    }
    array.push_back(util::JsonValue(std::move(entry)));
  }
  object["elements"] = util::JsonValue(std::move(array));
  if (operations.pointer_cursor) {
    if (const std::string_view cursor = operations.pointer_cursor(); !cursor.empty()) {
      object["cursor"] = util::JsonValue(std::string(cursor));
    }
  }
  util::InvokeIfSet(operations.details, *layout, object);
  return util::JsonValue(std::move(object));
}

}
