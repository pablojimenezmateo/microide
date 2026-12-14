#include "TestSupport.h"

#include "plugin/PluginHost.h"
#include "workspace/services/SettingsViewService.h"
#include "workspace/registries/WorkspaceSettingsRegistry.h"
#include "perf/AllocationCounter.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::DefaultSettingValue;
using microide::workspace::FindBuiltinSettingSpec;
using microide::workspace::ParseSettingValue;
using microide::workspace::SerializeSettingValue;
using microide::workspace::SettingsViewService;
using microide::workspace::SettingSpec;
using microide::workspace::SettingType;

constexpr std::array<std::string_view, 13> kNewSettingIds = {
    "editor.font_family",
    "editor.font_size",
    "editor.line_endings",
    "editor.format_on_save",
    "editor.autosave",
    "editor.autosave.delay_ms",
    "ui.layout_mode",
    "ui.layout_compact_breakpoint_px",
    "ui.show_status_bar",
    "terminal.shell",
    "terminal.font_size",
    "terminal.font_family",
    "diagnostics.min_severity",
};

std::vector<std::string_view> ValidSamplesFor(const SettingSpec& spec) {
  switch (spec.type) {
    case SettingType::Bool:
      return {"true", "false", "1", "0"};
    case SettingType::Int:
      if (spec.id == "ui.layout_compact_breakpoint_px") {
        return {"600", "720", "2000"};
      }
      return {"8", "13", "32"};
    case SettingType::Float:
      return {"0.75", "1.0", "2.0"};
    case SettingType::String:
      return {"", "JetBrains Mono", "/bin/bash"};
    case SettingType::Enum: {
      std::vector<std::string_view> samples;
      samples.reserve(spec.enum_values.size());
      for (const auto& value : spec.enum_values) {
        samples.push_back(value.value);
      }
      return samples;
    }
  }
  return {};
}

void TestSettingsCatalogIncludesPolishKeys() {
  for (std::string_view id : kNewSettingIds) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "settings catalog should include every responsive-polish key");
    Expect(!spec->label.empty(), "new setting specs should have user-facing labels");
    Expect(!spec->description.empty(), "new setting specs should have descriptions");
  }
}

void TestTheFontSettingSaysItSetsTheEditorAndTheInterface() {
  const SettingSpec* editor_font = FindBuiltinSettingSpec("editor.font_family");
  const SettingSpec* terminal_font = FindBuiltinSettingSpec("terminal.font_family");
  Expect(editor_font != nullptr && terminal_font != nullptr, "both font settings exist");
  if (editor_font == nullptr || terminal_font == nullptr) {
    return;
  }
  Expect(editor_font->description.find("editor") != std::string_view::npos &&
             editor_font->description.find("interface") != std::string_view::npos,
         "the font setting names the editor and the interface: " + std::string(editor_font->description));
  Expect(terminal_font->description.find("terminal") != std::string_view::npos &&
             terminal_font->description.find("alone") != std::string_view::npos,
         "the terminal's font says it sets the terminal alone: " + std::string(terminal_font->description));
  Expect(editor_font->group == "Editor \u2192 Font", "it keeps its group");
  Expect(editor_font->suggests_fonts && terminal_font->suggests_fonts, "both pick from the same family list");
}

void TestSettingsCatalogProjectTabHideToggle() {
  const SettingSpec* spec = FindBuiltinSettingSpec("chrome.project_tabs.hide_when_single");
  Expect(spec != nullptr, "project-tab hide toggle should be registered");
  Expect(spec->type == SettingType::Bool, "project-tab hide toggle is a boolean setting");
  Expect(spec->scope == microide::workspace::SettingScope::User,
         "project-tab hide toggle is a user-scoped preference");
  const microide::workspace::SettingValue value = DefaultSettingValue(*spec);
  const auto* on = std::get_if<bool>(&value);
  Expect(on != nullptr && *on, "project-tab hide toggle defaults to on");
}

void TestSettingsCatalogLspToggles() {
  constexpr std::array<std::string_view, 14> kLspToggleIds = {
      "lsp.enabled",
      "lsp.completion.enabled",
      "lsp.hover.enabled",
      "lsp.diagnostics.enabled",
      "lsp.code_actions.enabled",
      "lsp.formatting.enabled",
      "lsp.rename.enabled",
      "lsp.goto_definition.enabled",
      "lsp.find_references.enabled",
      "lsp.navigation.enabled",
      "lsp.workspace_symbol.enabled",
      "lsp.signature_help.enabled",
      "lsp.semantic_tokens.enabled",
      "lsp.document_symbols.enabled",
  };
  for (std::string_view id : kLspToggleIds) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "every LSP toggle should be registered");
    Expect(spec->type == SettingType::Bool, "LSP toggles are boolean settings");
    Expect(spec->scope == microide::workspace::SettingScope::User,
           "LSP toggles are user-scoped preferences");
    Expect(!spec->label.empty() && !spec->description.empty(),
           "LSP toggles should have labels and descriptions");
    const microide::workspace::SettingValue value = DefaultSettingValue(*spec);
    const auto* on = std::get_if<bool>(&value);
    Expect(on != nullptr && *on, "LSP toggles default to on");
  }
  Expect(FindBuiltinSettingSpec("lsp.enabled")->group == "LSP",
         "the LSP master switch sits at the LSP category root");
  Expect(FindBuiltinSettingSpec("lsp.hover.enabled")->group.rfind("LSP", 0) == 0,
         "per-feature LSP toggles group under the LSP category");
}

void TestSettingsOverlayDerivesLspCategory() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  const auto& categories = service.Categories();
  Expect(std::find(categories.begin(), categories.end(), "LSP") != categories.end(),
         "the LSP settings group should derive an LSP category");
}

void TestSettingsCatalogSaveDefaultsAndDedup() {
  Expect(FindBuiltinSettingSpec("editor.trim_trailing_whitespace") == nullptr,
         "stale editor.trim_trailing_whitespace spec should be gone");
  Expect(FindBuiltinSettingSpec("editor.insert_final_newline") == nullptr,
         "stale editor.insert_final_newline spec should be gone");
  for (const auto& [id, expected] : {std::pair<std::string_view, bool>{"editor.save.trim_trailing_whitespace", false},
                                     std::pair<std::string_view, bool>{"editor.save.ensure_final_newline", true}}) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "canonical save setting should exist");
    const microide::workspace::SettingValue value = DefaultSettingValue(*spec);
    const auto* on = std::get_if<bool>(&value);
    Expect(on != nullptr && *on == expected, std::string(id) + " should default to " + (expected ? "true" : "false"));
  }
}

void TestSettingsCatalogDefaultsRoundTrip() {
  for (std::string_view id : kNewSettingIds) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "default round-trip should find the setting spec");
    const std::string serialized = SerializeSettingValue(DefaultSettingValue(*spec));
    const auto parsed = ParseSettingValue(*spec, serialized);
    Expect(parsed.has_value(), "serialized default setting value should parse again");
    Expect(SerializeSettingValue(*parsed) == serialized,
           "parsed default setting value should serialize stably");
  }
}

void TestSettingsCatalogEdgeValuesRoundTrip() {
  for (std::string_view id : kNewSettingIds) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "edge-value round-trip should find the setting spec");
    for (std::string_view sample : ValidSamplesFor(*spec)) {
      const auto parsed = ParseSettingValue(*spec, sample);
      Expect(parsed.has_value(), "documented setting sample should parse");
      const auto reparsed = ParseSettingValue(*spec, SerializeSettingValue(*parsed));
      Expect(reparsed.has_value(), "serialized documented setting sample should parse again");
    }
  }
}

void TestSettingsBoolValuesParseInAnyCase() {
  const SettingSpec* spec = FindBuiltinSettingSpec("editor.snippets.enabled");
  Expect(spec != nullptr && spec->type == microide::workspace::SettingType::Bool,
         "a bool setting to parse into");
  for (std::string_view on : {"true", "TRUE", "On", "yes", "1"}) {
    const auto parsed = ParseSettingValue(*spec, on);
    Expect(parsed.has_value() && SerializeSettingValue(*parsed) == "true",
           std::string(on) + " stores as true");
  }
  for (std::string_view off : {"false", "No", "OFF", "0"}) {
    const auto parsed = ParseSettingValue(*spec, off);
    Expect(parsed.has_value() && SerializeSettingValue(*parsed) == "false",
           std::string(off) + " stores as false");
  }
  Expect(!ParseSettingValue(*spec, "maybe").has_value(), "a non-boolean is refused");
}

void TestSettingsIntValuesClampAtStoreTime() {
  const SettingSpec* spec = FindBuiltinSettingSpec("editor.font_size");
  Expect(spec != nullptr, "font_size spec should exist");
  const auto high = ParseSettingValue(*spec, "999");
  Expect(high.has_value() && std::get<int>(*high) == 32,
         "an out-of-range-high int must be clamped to max at store time, not stored verbatim");
  const auto low = ParseSettingValue(*spec, "1");
  Expect(low.has_value() && std::get<int>(*low) == 8,
         "an out-of-range-low int must be clamped to min at store time");
  const auto ok = ParseSettingValue(*spec, "16");
  Expect(ok.has_value() && std::get<int>(*ok) == 16, "an in-range int should pass through");

  const SettingSpec* unranged = FindBuiltinSettingSpec("editor.soft_tabs");
  if (unranged != nullptr && unranged->type == SettingType::Int) {
    const auto big = ParseSettingValue(*unranged, "1000000");
    Expect(big.has_value() && std::get<int>(*big) == 1000000,
           "an int setting with no declared range must not be clamped");
  }
}

void TestSettingsCatalogRejectsInvalidEnums() {
  for (std::string_view id : kNewSettingIds) {
    const SettingSpec* spec = FindBuiltinSettingSpec(id);
    Expect(spec != nullptr, "invalid-enum fixture should find the setting spec");
    if (spec->type != SettingType::Enum) {
      continue;
    }
    Expect(!ParseSettingValue(*spec, "not-a-declared-value").has_value(),
           "enum settings should reject values outside enum_values");
  }
}

void TestSettingsFilterMatchesDescriptionsAndMarksModified() {
  SettingsViewService service;
  service.SetQuery("layout");
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {{"ui.layout_mode", "compact"}},
                              {{"editor.wrap", "word"}});

  Expect(!service.SettingsRows().empty(), "settings overlay should expose filtered settings rows");
  const auto it = std::find_if(service.SettingsRows().begin(), service.SettingsRows().end(),
                               [](const auto& row) { return row.id == "ui.layout_mode"; });
  Expect(it != service.SettingsRows().end(),
         "settings overlay filter should match setting ids and labels");
  Expect(it->value == "compact" && it->modified, "a stored value other than the default reads as modified");

  service.SetQuery("ending style");
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}), {}, {});
  Expect(service.SettingsRows().size() == 1 && service.SettingsRows()[0].id == "editor.line_endings",
         "the filter matches a word that only the description holds");
  Expect(!service.SettingsRows()[0].modified, "a setting at its default is not modified");
}

void TestSettingsModifiedOnlyCountsWhatItShows() {
  SettingsViewService service;
  service.OpenSettings();
  service.SetWriteScope(microide::workspace::SettingScope::Project);
  const auto infos = microide::workspace::AllSettingInfos(microide::plugin::PluginHost{});
  const std::vector<std::pair<std::string, std::string>> user = {{"ui.layout_mode", "compact"},
                                                                 {"editor.line_endings", "auto"}};
  const std::vector<std::pair<std::string, std::string>> project = {{"editor.line_endings", "crlf"}};
  service.RebuildSettingsRows(infos, user, project);
  const std::size_t everything = service.SettingsRows().size();
  service.SetModifiedOnly(true);
  service.RebuildSettingsRows(infos, user, project);
  std::vector<std::string> ids;
  for (const auto& row : service.SettingsRows()) {
    ids.push_back(row.id);
  }
  std::sort(ids.begin(), ids.end());
  Expect(ids == std::vector<std::string>{"editor.line_endings", "ui.layout_mode"},
         "Modified only keeps the two rows away from their default, kept " + std::to_string(ids.size()) + " of " +
             std::to_string(everything));
  std::size_t counted = 0;
  for (std::size_t category = 0; category < service.Categories().size(); ++category) {
    counted += service.RowCountInCategory(static_cast<int>(category));
  }
  Expect(counted == ids.size(), "the category counts add up to the rows shown");

  service.SetWriteScope(microide::workspace::SettingScope::User);
  service.RebuildSettingsRows(infos, user, project);
  Expect(service.SettingsRows().size() == 1 && service.SettingsRows()[0].id == "ui.layout_mode",
         "in the User view the line endings read the user layer, which holds the default");
}

void TestSettingsOverlayRebuildReusesRowStorage() {
  std::vector<microide::workspace::SettingInfo> settings;
  for (int i = 0; i < 200; ++i) {
    microide::workspace::SettingInfo info;
    info.id = "perf.plugin.setting_" + std::to_string(i);
    info.label = (i % 2 == 0 ? "Alpha number " : "Beta number ") + std::to_string(i);
    info.description = "Controls behavior variant " + std::to_string(i);
    info.type = SettingType::String;
    info.scope = microide::workspace::SettingScope::Project;
    info.default_value = std::string("default");
    info.plugin_id = "perf.plugin";
    info.group = "Plugins";
    settings.push_back(std::move(info));
  }
  std::vector<std::pair<std::string, std::string>> user;
  for (int i = 0; i < 200; i += 2) {
    user.emplace_back("perf.plugin.setting_" + std::to_string(i), "user-override");
  }

  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(settings, user, {});
  Expect(service.SettingsRows().size() == 200, "the unfiltered rebuild shows every row");

#if MICROIDE_PERF_HARNESS_BUILD
  namespace perf = microide::tests::perf;
  const auto before = perf::Allocations::Snapshot();
  service.RebuildSettingsRows(settings, user, {});
  const auto delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations < 100,
         "a repeated rebuild of the same surface must reuse its row storage (took " +
             std::to_string(delta.allocations) + " allocations)");
#endif

  service.SetQuery("Alpha");
  service.RebuildSettingsRows(settings, user, {});
  Expect(service.SettingsRows().size() == 100,
         "a narrowing query drops the rows it filters out, reused storage or not");
  for (const auto& row : service.SettingsRows()) {
    Expect(row.label.find("Alpha") != std::string::npos,
           "no stale row survives into a narrowed rebuild");
  }

  service.SetQuery("");
  service.RebuildSettingsRows(settings, user, {});
  Expect(service.SettingsRows().size() == 200, "clearing the query restores every row");
  Expect(service.SettingsRows()[0].id == "perf.plugin.setting_0" &&
             service.SettingsRows()[0].value == "user-override" &&
             service.SettingsRows()[0].modified,
         "an overridden row reads its override after storage reuse");
  Expect(service.SettingsRows()[1].id == "perf.plugin.setting_1" &&
             service.SettingsRows()[1].value == "default" && !service.SettingsRows()[1].modified,
         "a row with no override does not inherit the previous occupant's value");
}

void TestSettingsRowsShowTheViewScopesValue() {
  const auto row_for = [](microide::workspace::SettingScope scope, std::string_view id,
                          const std::vector<std::pair<std::string, std::string>>& user,
                          const std::vector<std::pair<std::string, std::string>>& project) {
    SettingsViewService service;
    service.OpenSettings();
    service.SetWriteScope(scope);
    service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                                user, project);
    const auto it = std::find_if(service.SettingsRows().begin(), service.SettingsRows().end(),
                                 [id](const auto& row) { return row.id == id; });
    Expect(it != service.SettingsRows().end(), std::string(id) + " row should be present");
    return *it;
  };
  using microide::workspace::SettingScope;
  const std::vector<std::pair<std::string, std::string>> user = {{"editor.line_endings", "crlf"}};
  const std::vector<std::pair<std::string, std::string>> project = {{"editor.line_endings", "lf"}};

  Expect(row_for(SettingScope::Project, "editor.line_endings", user, project).value == "lf",
         "the Project view shows the project's value");
  Expect(row_for(SettingScope::User, "editor.line_endings", user, project).value == "crlf",
         "the User view shows the user default under a project override");
  Expect(row_for(SettingScope::Project, "editor.line_endings", user, {}).value == "crlf",
         "the Project view falls back to the user default");
  Expect(row_for(SettingScope::Project, "ui.layout_mode", {{"ui.layout_mode", "compact"}},
                 {{"ui.layout_mode", "regular"}})
                 .value == "compact",
         "a user-scoped setting reads the user layer in either view");
}

void TestSettingsOverlayStringRowsAreTextEditable() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  const auto it = std::find_if(service.SettingsRows().begin(), service.SettingsRows().end(),
                               [](const auto& row) { return row.id == "editor.font_family"; });
  Expect(it != service.SettingsRows().end(), "font_family row should be present");
  Expect(it->control_kind == microide::workspace::SettingsControlKind::TextEdit,
         "String settings should use the inline text-edit control");

  Expect(!service.EditingValue(), "no edit active initially");
  service.BeginValueEdit("editor.font_family", "JetBrains Mono");
  Expect(service.EditingValue() && service.EditingRowId() == "editor.font_family",
         "BeginValueEdit activates editing for the row");
  Expect(service.ValueEditText() == "JetBrains Mono", "editor seeds the initial text");
  service.ValueEditor().SetText("Fira Code");
  Expect(service.ValueEditText() == "Fira Code", "typing updates the edit text");
  service.CancelValueEdit();
  Expect(!service.EditingValue(), "CancelValueEdit ends the session");

  service.BeginValueEdit("editor.font_family", "x");
  service.OpenSettings();
  Expect(!service.EditingValue(), "reopening the settings view cancels any active edit");
}

void TestSettingsOverlayFontPickerFiltersAndSelects() {
  SettingsViewService service;
  service.OpenSettings();
  const std::vector<std::string> families = {"DejaVu Sans Mono", "Fira Code", "JetBrains Mono",
                                             "Noto Sans Mono"};
  service.BeginFontValueEdit("editor.font_family", families);
  Expect(service.EditingValue() && service.EditingFonts(),
         "BeginFontValueEdit activates a font picker edit");
  Expect(service.ValueEditText().empty(), "the font picker opens with an empty search box");

  Expect(service.FilteredFontFamilies().size() == families.size(),
         "an empty query lists all families");
  Expect(service.PickerRowCount() == static_cast<int>(families.size()) + 1,
         "row count includes the Choose file… entry");
  Expect(service.PickerChooseFileIndex() == static_cast<int>(families.size()),
         "Choose file… is the last dropdown row");
  Expect(service.PickerHighlight() == -1,
         "highlight starts unset so a stray Enter never commits a font");

  service.ValueEditor().SetText("mono");
  Expect(service.FilteredFontFamilies().size() == 3,
         "'mono' matches the three *Mono families");
  service.ValueEditor().SetText("");
  Expect(service.FilteredFontFamilies().size() == families.size(),
         "reverting to an empty query re-lists every family");
  service.BeginFontValueEdit("editor.font_family", {"Only One Mono"});
  Expect(service.FilteredFontFamilies().size() == 1,
         "a new family set replaces the cached filtered list");

  service.SetPickerHighlight(0);
  Expect(service.PickerHighlight() == 0, "highlight can land on the first family");
  service.MovePickerHighlight(100);
  Expect(service.PickerHighlight() == service.PickerChooseFileIndex(),
         "highlight clamps up to the Choose file… entry");
  service.MovePickerHighlight(-100);
  Expect(service.PickerHighlight() == -1, "highlight clamps down to the search-only state");

  service.CancelValueEdit();
  Expect(!service.EditingFonts() && !service.EditingValue(),
         "cancel clears the font picker session");
}

void TestSettingsOverlayFontPickerScrollWindow() {
  SettingsViewService service;
  service.OpenSettings();
  const int total = SettingsViewService::kPickerVisibleFamilies + 6;
  std::vector<std::string> families;
  for (int i = 0; i < total; ++i) {
    families.push_back("Family " + std::string(1, static_cast<char>('A' + i)));
  }
  service.BeginFontValueEdit("editor.font_family", families);
  Expect(service.PickerScroll() == 0, "picker opens scrolled to the top");

  const int max_top = total - SettingsViewService::kPickerVisibleFamilies;
  service.SetPickerScroll(1000);
  Expect(service.PickerScroll() == max_top, "scroll clamps to the last full window");
  service.SetPickerScroll(-5);
  Expect(service.PickerScroll() == 0, "scroll clamps at the top");

  service.SetPickerHighlight(0);
  Expect(service.PickerScroll() == 0, "highlighting the first family keeps scroll at top");
  service.SetPickerHighlight(total - 1);
  Expect(service.PickerHighlight() == total - 1, "highlight lands on the last family");
  Expect(service.PickerScroll() == max_top,
         "highlighting the last family scrolls it into view");
  Expect(service.PickerHighlight() >= service.PickerScroll() &&
             service.PickerHighlight() <
                 service.PickerScroll() + SettingsViewService::kPickerVisibleFamilies,
         "the highlighted family sits within the visible window");

  service.ValueEditor().SetText("Family");
  service.ResetPickerHighlight();
  Expect(service.PickerScroll() == 0, "re-filtering resets the scroll to the top");
}

void TestSettingsOverlayGroupsEditorEssentialsToggles() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});

  const auto find_row = [&](std::string_view id) {
    return std::find_if(service.SettingsRows().begin(), service.SettingsRows().end(),
                        [&](const auto& row) { return row.id == id; });
  };

  const auto fold_it = find_row("editor.fold.enabled");
  Expect(fold_it != service.SettingsRows().end(),
         "settings overlay should include the code-folding toggle");
  Expect(fold_it->group == "Editor → Essentials → Block Structure",
         "fold toggle should land in the Block Structure subsection");

  const auto match_it = find_row("editor.brackets.match_highlight.enabled");
  Expect(match_it != service.SettingsRows().end(),
         "settings overlay should include the bracket-match toggle");
  Expect(match_it->group == "Editor → Essentials → Pair And Indent",
         "bracket-match toggle should land in the Pair And Indent subsection");

  const auto trim_it = find_row("editor.save.trim_trailing_whitespace");
  Expect(trim_it != service.SettingsRows().end(),
         "settings overlay should include the trim-trailing-whitespace toggle");
  Expect(trim_it->group == "Editor → Essentials → Shaping And Save",
         "trim toggle should land in the Shaping And Save subsection");

  const auto case_it = find_row("editor.search.case_sensitive");
  Expect(case_it != service.SettingsRows().end(),
         "settings overlay should include the case-sensitive search-seed toggle");
  Expect(case_it->group == "Editor → Essentials → Shaping And Save",
         "case-sensitive search-seed toggle should land in the Shaping And Save subsection");

  const auto layout_it = find_row("ui.layout_mode");
  Expect(layout_it != service.SettingsRows().end(),
         "settings overlay should still surface non-essentials toggles");
  Expect(layout_it->group == "Appearance → Layout",
         "the layout-mode toggle now lives in the Appearance section (no ungrouped catch-all)");
}

void TestSettingsCategoryLabelHelper() {
  using microide::workspace::SettingsCategoryLabel;
  Expect(SettingsCategoryLabel("") == "General",
         "an empty group should map to the General category");
  Expect(SettingsCategoryLabel("Editor → Essentials → Block Structure") == "Editor",
         "a grouped setting should map to its top-level segment");
  Expect(SettingsCategoryLabel("UI") == "UI",
         "a single-segment group should map to itself");
}

void TestSettingsOverlayDerivesCategories() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  const auto& categories = service.Categories();
  Expect(!categories.empty(), "settings overlay should derive at least one category");
  Expect(std::find(categories.begin(), categories.end(), "General") == categories.end(),
         "the General catch-all should be gone once every setting is grouped");
  Expect(categories.front() == "Editor",
         "the first grouped setting should make Editor the leading category");
  Expect(std::find(categories.begin(), categories.end(), "Editor") != categories.end(),
         "grouped Editor settings should produce an Editor category");
  Expect(std::find(categories.begin(), categories.end(), "Appearance") != categories.end(),
         "regrouped UI/appearance settings should produce an Appearance category");
  for (std::size_t i = 0; i < categories.size(); ++i) {
    for (std::size_t j = i + 1; j < categories.size(); ++j) {
      Expect(categories[i] != categories[j], "category list should not contain duplicates");
    }
  }
}

void TestSettingsOverlayCategorySelectionResolvesRows() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  const auto& categories = service.Categories();
  const auto editor_it = std::find(categories.begin(), categories.end(), "Editor");
  Expect(editor_it != categories.end(), "Editor category should exist for this fixture");
  const int editor_index = static_cast<int>(std::distance(categories.begin(), editor_it));
  service.SetSelectedCategory(editor_index);

  const std::size_t count = service.RowCountInSelectedCategory();
  Expect(count > 0, "Editor category should resolve at least one row");
  for (int i = 0; i < static_cast<int>(count); ++i) {
    const auto* row = service.RowAtVisibleIndex(editor_index, i);
    Expect(row != nullptr, "every in-range visible index should resolve a row");
    Expect(microide::workspace::SettingsCategoryLabel(row->group) == "Editor",
           "rows resolved for the Editor category should all belong to it");
  }
  Expect(service.RowAtVisibleIndex(editor_index, static_cast<int>(count)) == nullptr,
         "an out-of-range visible index should resolve to nullptr");
}

void TestSettingsOverlayFilterReclampsSelection() {
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  service.SetSelectedCategory(static_cast<int>(service.Categories().size()) - 1);

  service.QueryEditor().SetText("zzz-no-such-setting-zzz");
  service.SyncQueryFromEditor();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  Expect(service.Categories().empty(), "a non-matching filter should leave no categories");
  Expect(service.SelectedCategory() == 0 && service.SelectedRow() == 0,
         "selection should reset when the filter empties the catalog");
  Expect(service.SelectedSettingRow() == nullptr,
         "no setting should be selected when the catalog is empty");

  service.QueryEditor().SetText("");
  service.SyncQueryFromEditor();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  Expect(!service.Categories().empty(), "clearing the filter should restore categories");
  Expect(service.SelectedCategory() >= 0 &&
             service.SelectedCategory() < static_cast<int>(service.Categories().size()),
         "selected category should stay in range after clearing the filter");
}

void TestSettingsOverlayRowControlMetadata() {
  using microide::workspace::SettingsControlKind;
  SettingsViewService service;
  service.OpenSettings();
  service.RebuildSettingsRows(microide::workspace::AllSettingInfos(microide::plugin::PluginHost{}),
                              {}, {});
  const auto find_row = [&](std::string_view id) {
    return std::find_if(service.SettingsRows().begin(), service.SettingsRows().end(),
                        [&](const auto& row) { return row.id == id; });
  };

  const auto scale_it = find_row("ui.scale");
  Expect(scale_it != service.SettingsRows().end(), "ui.scale should be present");
  Expect(scale_it->type == SettingType::Float, "ui.scale should be a float setting");
  Expect(scale_it->control_kind == SettingsControlKind::Stepper,
         "float settings should use a stepper control");
  Expect(scale_it->value_display.find('.') == std::string::npos ||
             scale_it->value_display.back() != '0',
         "float value_display should be compacted (no trailing zeros)");

  const auto soft_tabs_it = find_row("editor.soft_tabs");
  Expect(soft_tabs_it != service.SettingsRows().end(), "editor.soft_tabs should be present");
  Expect(soft_tabs_it->control_kind == SettingsControlKind::Checkbox,
         "bool settings should use a checkbox control");
}

void TestSettingsOverlayPaneCyclingWrapsAllPanes() {
  using microide::workspace::SettingsPane;
  SettingsViewService service;

  service.SetFocusedPane(SettingsPane::Filter);
  service.CycleFocusedPane(1);
  Expect(service.FocusedPane() == SettingsPane::Categories, "forward: Filter -> Categories");
  service.CycleFocusedPane(1);
  Expect(service.FocusedPane() == SettingsPane::Values, "forward: Categories -> Values");
  service.CycleFocusedPane(1);
  Expect(service.FocusedPane() == SettingsPane::Filter, "forward wraps: Values -> Filter");

  service.CycleFocusedPane(-1);
  Expect(service.FocusedPane() == SettingsPane::Values, "backward wraps: Filter -> Values");

  const int pane_count = static_cast<int>(SettingsPane::Count);
  service.SetFocusedPane(SettingsPane::Categories);
  service.CycleFocusedPane(pane_count);
  Expect(service.FocusedPane() == SettingsPane::Categories,
         "cycling by exactly the pane count is a no-op");
}

}

void RegisterWorkspaceSettingsRegistryTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceSettingsOverlay/PaneCyclingWrapsAllPanes",
          TestSettingsOverlayPaneCyclingWrapsAllPanes);
  AddTest(tests, "WorkspaceSettingsRegistry/IncludesPolishKeys",
          TestSettingsCatalogIncludesPolishKeys);
  AddTest(tests, "SettingsCatalog/TheFontSettingSaysItSetsTheEditorAndTheInterface",
          TestTheFontSettingSaysItSetsTheEditorAndTheInterface);
  AddTest(tests, "WorkspaceSettingsRegistry/SaveDefaultsAndDedup",
          TestSettingsCatalogSaveDefaultsAndDedup);
  AddTest(tests, "WorkspaceSettingsRegistry/ProjectTabHideToggle",
          TestSettingsCatalogProjectTabHideToggle);
  AddTest(tests, "WorkspaceSettingsRegistry/LspToggles", TestSettingsCatalogLspToggles);
  AddTest(tests, "WorkspaceSettingsOverlay/DerivesLspCategory",
          TestSettingsOverlayDerivesLspCategory);
  AddTest(tests, "WorkspaceSettingsRegistry/DefaultsRoundTrip",
          TestSettingsCatalogDefaultsRoundTrip);
  AddTest(tests, "WorkspaceSettingsRegistry/EdgeValuesRoundTrip",
          TestSettingsCatalogEdgeValuesRoundTrip);
  AddTest(tests, "WorkspaceSettingsRegistry/BoolValuesParseInAnyCase",
          TestSettingsBoolValuesParseInAnyCase);
  AddTest(tests, "WorkspaceSettingsRegistry/IntValuesClampAtStoreTime",
          TestSettingsIntValuesClampAtStoreTime);
  AddTest(tests, "WorkspaceSettingsRegistry/RejectsInvalidEnums",
          TestSettingsCatalogRejectsInvalidEnums);
  AddTest(tests, "WorkspaceSettingsOverlay/FilterMatchesDescriptionsAndMarksModified",
          TestSettingsFilterMatchesDescriptionsAndMarksModified);
  AddTest(tests, "WorkspaceSettingsOverlay/ModifiedOnlyCountsWhatItShows", TestSettingsModifiedOnlyCountsWhatItShows);
  AddTest(tests, "WorkspaceSettingsOverlay/RebuildReusesRowStorage",
          TestSettingsOverlayRebuildReusesRowStorage);
  AddTest(tests, "WorkspaceSettingsOverlay/RowsShowTheViewScopesValue", TestSettingsRowsShowTheViewScopesValue);
  AddTest(tests, "WorkspaceSettingsOverlay/StringRowsAreTextEditable",
          TestSettingsOverlayStringRowsAreTextEditable);
  AddTest(tests, "WorkspaceSettingsOverlay/FontPickerFiltersAndSelects",
          TestSettingsOverlayFontPickerFiltersAndSelects);
  AddTest(tests, "WorkspaceSettingsOverlay/FontPickerScrollWindow",
          TestSettingsOverlayFontPickerScrollWindow);
  AddTest(tests, "WorkspaceSettingsOverlay/GroupsEditorEssentialsToggles",
          TestSettingsOverlayGroupsEditorEssentialsToggles);
  AddTest(tests, "WorkspaceSettingsOverlay/CategoryLabelHelper",
          TestSettingsCategoryLabelHelper);
  AddTest(tests, "WorkspaceSettingsOverlay/DerivesCategories",
          TestSettingsOverlayDerivesCategories);
  AddTest(tests, "WorkspaceSettingsOverlay/CategorySelectionResolvesRows",
          TestSettingsOverlayCategorySelectionResolvesRows);
  AddTest(tests, "WorkspaceSettingsOverlay/FilterReclampsSelection",
          TestSettingsOverlayFilterReclampsSelection);
  AddTest(tests, "WorkspaceSettingsOverlay/RowControlMetadata",
          TestSettingsOverlayRowControlMetadata);
}

}
