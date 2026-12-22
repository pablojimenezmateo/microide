#pragma once

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string_view>

#include "workspace/actions/WorkspaceActionAvailability.h"

namespace microide::workspace {

struct TerminalPaneState;

std::string_view Unless(bool runs, std::string_view why);
std::string_view FirstReason(std::initializer_list<std::string_view> reasons);

class ActionAvailabilityFacts {
 public:
  ActionAvailabilityFacts(ActionId id, const WorkspaceContext& context, const DebugService& debug,
                          const ActionAvailability::Operations& operations)
      : id(id), context(context), debug(debug), operations(operations) {}

  const ActionId id;
  const WorkspaceContext& context;
  const DebugService& debug;
  const ActionAvailability::Operations& operations;

  const ProjectWorkspaceState& state() const { return context.current_project_state; }
  const EditorGroup& focused_group() const { return state().focused_group(); }
  const editor::TextViewport* viewport() const { return operations.active_navigable_viewport(); }
  const editor::TextViewport* editable_viewport() const { return operations.active_editable_viewport(); }
  const TerminalPaneState* terminal() const { return state().active_terminal_pane(); }
  const CompareTabState* compare_tab() const;
  const MergeTabState* merge_tab() const;
  const RemoteHostService* hosts() const;
  std::filesystem::path active_tab_path() const;
  TreeContextTargetKind tree_target() const;
  bool has_root() const { return !state().root.empty(); }
  bool debugger_on() const { return SettingOn("debug.enabled", false); }
  bool typing_in_an_input() const;
  bool SettingOn(std::string_view key, bool default_value) const;

  std::string_view NeedsProject() const;
  std::string_view NeedsFile() const;
  std::string_view NeedsEditor() const;
  std::string_view NeedsSavedFile() const;
  std::string_view NeedsDebugger() const;
  std::string_view NeedsSession() const;
  std::string_view NeedsPausedProgram() const;
  std::string_view NeedsSetting(std::string_view key) const;
  std::string_view NeedsLspFeature(std::string_view key) const;
  std::string_view NeedsServerAnswer(const std::function<bool()>& available, std::string_view key) const;
  std::string_view NeedsTreeTarget(std::initializer_list<TreeContextTargetKind> kinds, std::string_view why) const;
  std::string_view NeedsCompareTab() const;
  std::string_view NeedsMergeTab() const;
};

}
