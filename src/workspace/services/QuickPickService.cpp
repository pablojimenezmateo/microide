#include "workspace/services/QuickPickService.h"

#include <algorithm>
#include <utility>

#include "editor/RuntimeSyntaxRegistry.h"
#include "util/PathMatch.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/state/QuickOpenMode.h"
#include "workspace/debug/LaunchConfig.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

void QuickPickService::Configure(QuickPickState& state, Operations operations) {
  state_ = &state;
  operations_ = std::move(operations);
}

void QuickPickService::Open(QuickPickState picker) {
  if (state_ == nullptr) {
    return;
  }
  ++open_count_;
  Cancel();
  const std::size_t selected = picker.selected_index;
  *state_ = std::move(picker);
  Refilter();
  state_->selected_index = std::min(selected, state_->matches.empty() ? 0 : state_->matches.size() - 1);
  util::InvokeIfSet(operations_.show_overlay);
}

namespace {

std::optional<QuickPickItem> LineItem(const QuickPickState& picker) {
  if (picker.line_count == 0 || !picker.revert_view.has_value()) {
    return std::nullopt;
  }
  const std::string spec(QuickPickFilterText(picker));
  std::size_t line = picker.revert_view->line;
  std::size_t column = picker.revert_view->column;
  bool column_given = false;
  if (!spec.empty()) {
    const std::optional<LineNavigationRequest> request = BuildLineNavigationRequest({spec}, false);
    if (!request.has_value() || request->requested_line <= 0) {
      return std::nullopt;
    }
    line = std::min(static_cast<std::size_t>(request->requested_line), picker.line_count) - 1;
    column_given = request->column > 0;
    column = column_given ? request->column - 1 : 0;
  }
  std::string label = "Line " + std::to_string(line + 1) + " of " + std::to_string(picker.line_count);
  if (column_given) {
    label += ", column " + std::to_string(column + 1);
  }
  return QuickPickItem{
      .index = 0,
      .value = spec,
      .line = line,
      .column = column,
      .primary_label = std::move(label),
      .secondary_label = spec.empty() ? "current" : "",
      .search_text = {},
  };
}

}

void QuickPickService::Refilter() {
  if (state_ == nullptr) {
    return;
  }
  QuickPickState& picker = *state_;
  picker.matches.clear();
  picker.selected_index = 0;
  if (picker.server_filtered) {
    picker.loading = true;
    if (operations_.requery) {
      operations_.requery(picker.kind, std::string(QuickPickFilterText(picker)));
    }
    ShowItemsAsTheyAre();
    return;
  }
  if (picker.kind == QuickPickKind::GoToLine) {
    if (std::optional<QuickPickItem> item = LineItem(picker); item.has_value()) {
      picker.matches.push_back(std::move(*item));
    }
    picker.summary_line.clear();
    util::InvokeIfSet(operations_.list_changed);
    if (!QuickPickFilterText(picker).empty()) {
      Preview();
    }
    return;
  }
  const std::string query = util::ToLowerAscii(QuickPickFilterText(picker));
  const auto rank_of = [&](const std::string& text) {
    const std::size_t at = text.find(query);
    if (at == std::string::npos) {
      return 3;
    }
    if (query.empty() || (at == 0 && (text.size() == query.size() || text[query.size()] == ' '))) {
      return 0;
    }
    return at == 0 ? 1 : 2;
  };
  for (int rank = 0; rank < 3; ++rank) {
    for (const QuickPickItem& item : picker.items) {
      if (rank_of(item.search_text) == rank) {
        picker.matches.push_back(item);
      }
    }
  }
  picker.summary_line = picker.loading ? "Loading " + picker.noun + "…"
                                       : BuildFilteredCountSummary(picker.matches.size(), picker.items.size(),
                                                                   picker.noun);
  util::InvokeIfSet(operations_.list_changed);
  if (!query.empty()) {
    Preview();
  }
}

void QuickPickService::SelectionChanged() { Preview(); }

void QuickPickService::Preview() {
  if (state_ == nullptr || state_->selected_index >= state_->matches.size()) {
    return;
  }
  const QuickPickItem& item = state_->matches[state_->selected_index];
  switch (state_->kind) {
    case QuickPickKind::ColorTheme:
      util::InvokeIfSet(operations_.preview_theme, item.value);
      break;
    case QuickPickKind::DocumentSymbol:
    case QuickPickKind::GoToLine:
      if (operations_.reveal && state_->revert_view.has_value()) {
        operations_.reveal(state_->revert_view->path, item.line, item.column);
      }
      break;
    case QuickPickKind::LaunchConfig:
    case QuickPickKind::WorkspaceSymbol:
    case QuickPickKind::LanguageMode:
    case QuickPickKind::RecentEditor:
    case QuickPickKind::RunCommand:
    case QuickPickKind::Note:
      break;
  }
}

void QuickPickService::Accept() {
  if (state_ == nullptr || state_->selected_index >= state_->matches.size()) {
    return;
  }
  const QuickPickItem item = state_->matches[state_->selected_index];
  const std::optional<QuickPickState::View> view = std::exchange(state_->revert_view, std::nullopt);
  switch (state_->kind) {
    case QuickPickKind::LaunchConfig:
      util::InvokeIfSet(operations_.start_launch_config, item.index);
      break;
    case QuickPickKind::ColorTheme:
      util::InvokeIfSet(operations_.choose_theme, item.value);
      break;
    case QuickPickKind::DocumentSymbol:
      if (operations_.reveal && view.has_value()) {
        operations_.reveal(view->path, item.line, item.column);
      }
      break;
    case QuickPickKind::WorkspaceSymbol:
      util::InvokeIfSet(operations_.open_workspace_symbol, item.value, item.line, item.column);
      break;
    case QuickPickKind::LanguageMode:
      util::InvokeIfSet(operations_.set_language, item.value);
      break;
    case QuickPickKind::RecentEditor:
      util::InvokeIfSet(operations_.activate_tab, item.index);
      break;
    case QuickPickKind::RunCommand:
      util::InvokeIfSet(operations_.run_command_line, item.value);
      break;
    case QuickPickKind::Note:
      util::InvokeIfSet(operations_.open_note, std::filesystem::path(item.value));
      break;
    case QuickPickKind::GoToLine:
      if (view.has_value()) {
        util::InvokeIfSet(operations_.restore_view, *view);
      }
      if (!item.value.empty()) {
        util::InvokeIfSet(operations_.run_command_line, "goto " + item.value);
      }
      break;
  }
}

void QuickPickService::Cancel() {
  if (state_ == nullptr) {
    return;
  }
  if (std::optional<QuickPickState::View> view = std::exchange(state_->revert_view, std::nullopt);
      view.has_value() && operations_.restore_view) {
    operations_.restore_view(*view);
  }
  if (state_->kind == QuickPickKind::ColorTheme) {
    util::InvokeIfSet(operations_.end_theme_preview);
  }
}

bool QuickPickService::DeliverItems(QuickPickKind kind, std::vector<QuickPickItem> items) {
  if (state_ == nullptr || state_->kind != kind || !state_->loading ||
      (operations_.showing && !operations_.showing())) {
    return false;
  }
  state_->loading = false;
  state_->items = std::move(items);
  if (state_->server_filtered) {
    ShowItemsAsTheyAre();
  } else {
    Refilter();
  }
  return true;
}

void QuickPickService::Fail(QuickPickKind kind, std::string reason) {
  if (state_ == nullptr || state_->kind != kind) {
    return;
  }
  state_->loading = false;
  state_->items.clear();
  state_->matches.clear();
  state_->summary_line = std::move(reason);
  util::InvokeIfSet(operations_.list_changed);
}

void QuickPickService::ShowItemsAsTheyAre() {
  QuickPickState& picker = *state_;
  picker.matches = picker.items;
  picker.selected_index = 0;
  picker.summary_line = picker.loading ? "Loading " + picker.noun + "…"
                                       : BuildFilteredCountSummary(picker.matches.size(), picker.items.size(),
                                                                   picker.noun);
  util::InvokeIfSet(operations_.list_changed);
}

QuickPickState QuickPickService::LaunchConfigs(std::span<const LaunchConfig> configs) {
  QuickPickState picker;
  picker.kind = QuickPickKind::LaunchConfig;
  picker.title = "Select Launch Configuration";
  picker.noun = "configurations";
  picker.items.reserve(configs.size());
  for (std::size_t i = 0; i < configs.size(); ++i) {
    const LaunchConfig& config = configs[i];
    std::string secondary = config.type;
    if (!config.request.empty()) {
      secondary += " · " + config.request;
    }
    std::string primary = config.name.empty() ? config.type : config.name;
    std::string search_text = util::ToLowerAscii(primary + " " + secondary);
    picker.items.push_back(QuickPickItem{
        .index = i,
        .value = {},
        .primary_label = std::move(primary),
        .secondary_label = std::move(secondary),
        .search_text = std::move(search_text),
    });
  }
  return picker;
}

QuickPickState QuickPickService::ColorThemes(std::span<const std::string> ids,
                                             std::span<const std::string> display_names, std::string_view active) {
  QuickPickState picker;
  picker.kind = QuickPickKind::ColorTheme;
  picker.title = "Select Theme";
  picker.noun = "themes";
  picker.items.reserve(ids.size());
  for (std::size_t i = 0; i < ids.size(); ++i) {
    const std::string& id = ids[i];
    const std::string& name = i < display_names.size() ? display_names[i] : id;
    if (id == active) {
      picker.selected_index = i;
    }
    picker.items.push_back(QuickPickItem{
        .index = i,
        .value = id,
        .primary_label = name,
        .secondary_label = id == active ? "current" : "",
        .search_text = util::ToLowerAscii(name + " " + id),
    });
  }
  return picker;
}

QuickPickState QuickPickService::DocumentSymbolsLoading(QuickPickState::View view, std::string_view query) {
  QuickPickState picker;
  picker.kind = QuickPickKind::DocumentSymbol;
  picker.title = "Go to Symbol in Editor";
  picker.noun = "symbols";
  picker.loading = true;
  picker.revert_view = std::move(view);
  picker.query.SetText(WithQuickOpenPrefix(QuickOpenMode::DocumentSymbol, query));
  return picker;
}

QuickPickState QuickPickService::WorkspaceSymbols(std::string_view query) {
  QuickPickState picker;
  picker.kind = QuickPickKind::WorkspaceSymbol;
  picker.title = "Search Workspace Symbols";
  picker.noun = "symbols";
  picker.server_filtered = true;
  picker.query.SetText(WithQuickOpenPrefix(QuickOpenMode::WorkspaceSymbol, query));
  return picker;
}

QuickPickState QuickPickService::Notes(std::string_view query) {
  QuickPickState picker;
  picker.kind = QuickPickKind::Note;
  picker.title = "Go to Note";
  picker.noun = "notes";
  picker.server_filtered = true;
  picker.query.SetText(WithQuickOpenPrefix(QuickOpenMode::Note, query));
  return picker;
}

QuickPickState QuickPickService::GoToLine(QuickPickState::View view, std::size_t line_count,
                                          std::string_view spec) {
  QuickPickState picker;
  picker.kind = QuickPickKind::GoToLine;
  picker.title = "Go to line";
  picker.noun = "lines";
  picker.revert_view = std::move(view);
  picker.line_count = line_count;
  picker.query.SetText(WithQuickOpenPrefix(QuickOpenMode::Line, spec));
  return picker;
}

QuickPickState QuickPickService::CommandChoices(std::string title, std::string noun,
                                                std::vector<QuickPickItem> items) {
  QuickPickState picker;
  picker.kind = QuickPickKind::RunCommand;
  picker.title = std::move(title);
  picker.noun = std::move(noun);
  for (QuickPickItem& item : items) {
    if (item.search_text.empty()) {
      item.search_text = util::ToLowerAscii(item.primary_label + " " + item.secondary_label);
    }
  }
  picker.items = std::move(items);
  return picker;
}

QuickPickState QuickPickService::RecentEditors(const EditorGroup& group, const std::filesystem::path& root,
                                              bool back) {
  QuickPickState picker;
  picker.kind = QuickPickKind::RecentEditor;
  picker.title = "Open Editors";
  picker.noun = "editors";
  const auto add = [&](const TabEntry& tab) {
    std::string where;
    if (!tab.path.empty()) {
      const std::filesystem::path relative = tab.path.lexically_relative(root);
      where = relative.empty() || util::RelativePathClimbsOut(relative) ? tab.path.parent_path().generic_string()
                                                                     : relative.parent_path().generic_string();
    }
    picker.items.push_back(QuickPickItem{
        .index = tab.stable_id,
        .value = {},
        .line = 0,
        .column = 0,
        .primary_label = tab.title,
        .secondary_label = std::move(where),
        .search_text = util::ToLowerAscii(tab.title),
    });
  };
  for (const std::uint64_t id : group.recent_tab_ids) {
    for (const TabEntry& tab : group.open_tabs) {
      if (tab.stable_id == id) {
        add(tab);
        break;
      }
    }
  }
  for (const TabEntry& tab : group.open_tabs) {
    if (std::find(group.recent_tab_ids.begin(), group.recent_tab_ids.end(), tab.stable_id) ==
        group.recent_tab_ids.end()) {
      add(tab);
    }
  }
  if (picker.items.size() > 1) {
    picker.selected_index = back ? picker.items.size() - 1 : 1;
  }
  return picker;
}

QuickPickState QuickPickService::LanguageModes(std::span<const std::string> languages, std::string_view chosen,
                                              std::string_view detected) {
  QuickPickState picker;
  picker.kind = QuickPickKind::LanguageMode;
  picker.title = "Select Language Mode";
  picker.noun = "languages";
  const auto add = [&](std::string value, std::string label, std::string detail) {
    if (value == chosen) {
      picker.selected_index = picker.items.size();
    }
    std::string search_text = util::ToLowerAscii(label);
    picker.items.push_back(QuickPickItem{
        .index = picker.items.size(),
        .value = std::move(value),
        .line = 0,
        .column = 0,
        .primary_label = std::move(label),
        .secondary_label = std::move(detail),
        .search_text = std::move(search_text),
    });
  };
  add("", "Auto Detect", detected.empty() || detected == "unknown" ? "Plain Text" : std::string(detected));
  add(std::string(editor::runtime_syntax::kPlainTextFiletype), "Plain Text", "");
  for (const std::string& language : languages) {
    if (language != "unknown") {
      add(language, language, "");
    }
  }
  return picker;
}

namespace {

void AppendSymbolItems(std::span<const plugin::PluginHost::DocumentSymbolNode> symbols, std::size_t depth,
                       std::vector<QuickPickItem>& out) {
  constexpr std::size_t kMaxDepth = 64;
  if (depth > kMaxDepth) {
    return;
  }
  for (const plugin::PluginHost::DocumentSymbolNode& symbol : symbols) {
    if (symbol.line == 0) {
      AppendSymbolItems(symbol.children, depth + 1, out);
      continue;
    }
    out.push_back(QuickPickItem{
        .index = out.size(),
        .value = {},
        .line = symbol.line - 1,
        .column = symbol.column > 0 ? symbol.column - 1 : 0,
        .primary_label = std::string(2 * depth, ' ') + symbol.name,
        .secondary_label = symbol.detail.empty() ? symbol.kind : symbol.detail,
        .search_text = util::ToLowerAscii(symbol.name + " " + symbol.kind),
    });
    AppendSymbolItems(symbol.children, depth + 1, out);
  }
}

}

std::vector<QuickPickItem> QuickPickService::DocumentSymbolItems(
    std::span<const plugin::PluginHost::DocumentSymbolNode> symbols) {
  std::vector<QuickPickItem> items;
  AppendSymbolItems(symbols, 0, items);
  return items;
}

}
