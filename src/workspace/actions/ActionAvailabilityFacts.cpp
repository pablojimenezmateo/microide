#include "workspace/actions/ActionAvailabilityFacts.h"

#include "workspace/SettingFlags.h"
#include "workspace/actions/ActionDisabledReasons.h"
#include "workspace/debug/DebugService.h"
#include "workspace/lsp/LspFeatureFlags.h"

namespace microide::workspace {

std::string_view Unless(bool runs, std::string_view why) { return runs ? reason::kRuns : why; }

std::string_view FirstReason(std::initializer_list<std::string_view> reasons) {
  const auto why = std::ranges::find_if(reasons, [](std::string_view candidate) { return !candidate.empty(); });
  return why != reasons.end() ? *why : reason::kRuns;
}

const CompareTabState* ActionAvailabilityFacts::compare_tab() const {
  return operations.active_compare_tab ? operations.active_compare_tab() : nullptr;
}

const MergeTabState* ActionAvailabilityFacts::merge_tab() const {
  return operations.active_merge_tab ? operations.active_merge_tab() : nullptr;
}

const RemoteHostService* ActionAvailabilityFacts::hosts() const {
  return operations.remote_hosts ? operations.remote_hosts() : nullptr;
}

std::filesystem::path ActionAvailabilityFacts::active_tab_path() const {
  return operations.active_tab_path ? operations.active_tab_path() : std::filesystem::path{};
}

TreeContextTargetKind ActionAvailabilityFacts::tree_target() const {
  const TreeContextMenuState& menu = context.menu_state.tree_context_menu;
  return menu.open ? menu.target : operations.selected_tree_target_kind();
}

bool ActionAvailabilityFacts::typing_in_an_input() const {
  return IsSingleLineTextInputSurface(operations.current_text_input_surface());
}

bool ActionAvailabilityFacts::SettingOn(std::string_view key, bool default_value) const {
  return operations.get_setting_value ? SettingFlagEnabled(operations.get_setting_value(key), default_value)
                                      : default_value;
}

std::string_view ActionAvailabilityFacts::NeedsProject() const { return Unless(has_root(), reason::kOpenAFolder); }

std::string_view ActionAvailabilityFacts::NeedsFile() const {
  return Unless(viewport() != nullptr, reason::kOpenAFile);
}

std::string_view ActionAvailabilityFacts::NeedsEditor() const {
  if (editable_viewport() != nullptr) {
    return reason::kRuns;
  }
  return viewport() != nullptr ? reason::kReadOnlyView : reason::kOpenAFile;
}

std::string_view ActionAvailabilityFacts::NeedsSavedFile() const {
  const std::string_view why = NeedsEditor();
  return !why.empty() ? why : Unless(!editable_viewport()->path().empty(), reason::kSaveTheFileFirst);
}

std::string_view ActionAvailabilityFacts::NeedsDebugger() const {
  return Unless(debugger_on(), reason::kDebuggerOff);
}

std::string_view ActionAvailabilityFacts::NeedsSession() const {
  return FirstReason({NeedsDebugger(), Unless(debug.IsSessionActive(), reason::kNoSession)});
}

std::string_view ActionAvailabilityFacts::NeedsPausedProgram() const {
  const std::string_view why = NeedsSession();
  return !why.empty() ? why
                      : Unless(debug.SessionState() == DebugSession::State::Stopped, reason::kProgramRunning);
}

std::string_view ActionAvailabilityFacts::NeedsSetting(std::string_view key) const {
  return Unless(SettingOn(key, true), reason::kTurnedOff);
}

std::string_view ActionAvailabilityFacts::NeedsLspFeature(std::string_view key) const {
  return Unless(!operations.get_setting_value || LspFeatureEnabled(operations.get_setting_value, key),
                reason::kTurnedOff);
}

std::string_view ActionAvailabilityFacts::NeedsServerAnswer(const std::function<bool()>& available,
                                                            std::string_view key) const {
  if (viewport() == nullptr) {
    return reason::kOpenAFile;
  }
  return FirstReason({Unless(available(), reason::kNoLanguageServer), NeedsLspFeature(key)});
}

std::string_view ActionAvailabilityFacts::NeedsTreeTarget(std::initializer_list<TreeContextTargetKind> kinds,
                                                          std::string_view why) const {
  if (!has_root()) {
    return reason::kOpenAFolder;
  }
  return Unless(std::ranges::find(kinds, tree_target()) != kinds.end(), why);
}

std::string_view ActionAvailabilityFacts::NeedsCompareTab() const {
  return Unless(compare_tab() != nullptr, reason::kOpenADiff);
}

std::string_view ActionAvailabilityFacts::NeedsMergeTab() const {
  return Unless(merge_tab() != nullptr, reason::kOpenAMerge);
}

}
