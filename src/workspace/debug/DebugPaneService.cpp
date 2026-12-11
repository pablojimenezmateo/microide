#include "workspace/debug/DebugPaneService.h"

#include <utility>
#include "util/InvokeIfSet.h"
#include "workspace/debug/DebugPaneSections.h"

namespace microide::workspace {

DebugPaneService::DebugPaneService(ProjectWorkspaceState& state, Operations operations)
    : state_(state), operations_(std::move(operations)) {}

void DebugPaneService::Activate(DebugPaneMode mode) {
  DebugPaneState& pane = state_.debug_pane;
  const bool was_visible = pane.visible;
  pane.visible = true;
  pane.mode = mode;
  state_.surface.focus = FocusTarget::DebugPane;
  if (!was_visible && operations_.note_layout_inputs_changed) {
    operations_.note_layout_inputs_changed();
  }
  util::InvokeIfSet(operations_.request_frame);
}

void DebugPaneService::ShowMode(DebugPaneMode mode) {
  state_.debug_pane.collapsed[DebugPaneSectionIndex(mode)] = false;
  Activate(mode);
}

void DebugPaneService::ToggleSection(DebugPaneMode section) {
  DebugPaneState& pane = state_.debug_pane;
  if (pane.Collapsed(section)) {
    ShowMode(section);
    return;
  }
  pane.collapsed[DebugPaneSectionIndex(section)] = true;
  pane.mode = DebugPaneFocusableSection(pane, pane.mode);
  state_.surface.focus = FocusTarget::DebugPane;
  util::InvokeIfSet(operations_.request_frame);
}

void DebugPaneService::Close() {
  DebugPaneState& pane = state_.debug_pane;
  if (!pane.visible) {
    return;
  }
  pane.visible = false;
  if (state_.surface.focus == FocusTarget::DebugPane) {
    state_.surface.focus = FocusAfterSidePaneCloses(state_);
  }
  util::InvokeIfSet(operations_.note_layout_inputs_changed);
  util::InvokeIfSet(operations_.request_frame);
}

void DebugPaneService::Toggle() {
  if (state_.debug_pane.visible) {
    Close();
  } else {
    Activate(DebugPaneFocusableSection(state_.debug_pane, state_.debug_pane.mode));
  }
}

void DebugPaneService::OpenOnStop() {
  if (state_.debug_pane.visible) {
    return;
  }
  Activate(DebugPaneFocusableSection(state_.debug_pane, DebugPaneMode::Variables));
}

}
