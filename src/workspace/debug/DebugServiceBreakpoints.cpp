#include "workspace/debug/DebugService.h"

#include "editor/TextViewport.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "editor/EditTypes.h"
#include "util/DebugTrace.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/state/WorkspaceProjectState.h"
#include "util/InvokeIfSet.h"

namespace microide::workspace {

void DebugService::ToggleExceptionFilter(const std::string& filter_id) {
  DebugBreakpointsModel& panel = CurrentProjectState().debug_breakpoints_panel;
  if (!panel.ToggleFilter(filter_id)) {
    return;
  }
  ResendExceptionFiltersAndSync();
}

std::string DebugService::SetExceptionFilterCondition(const std::string& filter_id,
                                                      std::optional<std::string> condition) {
  DebugBreakpointsModel& panel = CurrentProjectState().debug_breakpoints_panel;
  const auto& advertised = panel.AdvertisedFilters();
  const auto filter = std::find_if(advertised.begin(), advertised.end(),
                                   [&](const dap_protocol::DapExceptionFilter& f) { return f.filter == filter_id; });
  if (filter == advertised.end()) {
    std::string known;
    for (const dap_protocol::DapExceptionFilter& f : advertised) {
      known += known.empty() ? f.filter : ", " + f.filter;
    }
    return "no exception filter \"" + filter_id + "\"" +
           (known.empty() ? std::string(" (no session has advertised any yet)") : " (known: " + known + ")");
  }
  if (condition.has_value() && !condition->empty() && !filter->supports_condition) {
    return "the exception filter \"" + filter_id + "\" takes no condition";
  }
  if (panel.SetFilterCondition(filter_id, std::move(condition))) {
    ResendExceptionFiltersAndSync();
  }
  return {};
}

void DebugService::AddFunctionBreakpoint(std::string name) {
  if (!CurrentProjectState().function_breakpoint_store.Add(std::move(name))) {
    return;
  }
  ResendFunctionBreakpointsAndSync();
}

void DebugService::RemoveFunctionBreakpoint(std::size_t index) {
  CurrentProjectState().function_breakpoint_store.Remove(index);
  ResendFunctionBreakpointsAndSync();
}

void DebugService::ToggleFunctionBreakpointEnabled(std::size_t index) {
  if (!CurrentProjectState().function_breakpoint_store.ToggleEnabled(index)) {
    return;
  }
  ResendFunctionBreakpointsAndSync();
}

void DebugService::SetFunctionBreakpointCondition(std::size_t index,
                                                  std::optional<std::string> condition) {
  CurrentProjectState().function_breakpoint_store.SetCondition(index, std::move(condition));
  ResendFunctionBreakpointsAndSync();
}

namespace {

std::optional<std::size_t> FindFunctionBreakpointIndex(
    const editor::FunctionBreakpointStore& store, const std::string& name) {
  const std::vector<editor::FunctionBreakpoint>& all = store.All();
  for (std::size_t i = 0; i < all.size(); ++i) {
    if (all[i].name == name) {
      return i;
    }
  }
  return std::nullopt;
}

}

void DebugService::RemoveFunctionBreakpointByName(const std::string& name) {
  if (const auto index =
          FindFunctionBreakpointIndex(CurrentProjectState().function_breakpoint_store, name);
      index.has_value()) {
    RemoveFunctionBreakpoint(*index);
  }
}

void DebugService::ToggleFunctionBreakpointByName(const std::string& name) {
  if (const auto index =
          FindFunctionBreakpointIndex(CurrentProjectState().function_breakpoint_store, name);
      index.has_value()) {
    ToggleFunctionBreakpointEnabled(*index);
  }
}

void DebugService::SetFunctionBreakpointConditionByName(const std::string& name,
                                                        std::optional<std::string> condition) {
  if (const auto index =
          FindFunctionBreakpointIndex(CurrentProjectState().function_breakpoint_store, name);
      index.has_value()) {
    SetFunctionBreakpointCondition(*index, std::move(condition));
  }
}

void DebugService::ResendFunctionBreakpointsAndSync() {
  SyncBreakpointsPanel();
  TellEverySession([](DebugSession& session) { session.ResendFunctionBreakpoints(); });
  util::InvokeIfSet(operations_.request_frame);
}

void DebugService::ResendExceptionFiltersAndSync() {
  SyncBreakpointsPanel();
  TellEverySession([](DebugSession& session) { session.ResendExceptionFilters(); });
  util::InvokeIfSet(operations_.request_frame);
}

bool DebugService::ShiftBreakpointsForAppliedEdit(const std::filesystem::path& path,
                                                  const editor::AppliedEdit& edit) {
  if (path.empty()) {
    return false;
  }
  if (!CurrentProjectState().breakpoint_store.ShiftForAppliedEdit(path, edit)) {
    return false;
  }
  NoteBreakpointsMoved(path);
  return true;
}

void DebugService::NoteBreakpointsMoved(const std::filesystem::path& path) {
  SyncBreakpointsPanel();
  ResendBreakpointsForFile(path);
}

bool DebugService::FollowBreakpointsThroughReload(const std::filesystem::path& path,
                                                  const editor::ReloadLineMap& lines) {
  if (path.empty() || !CurrentProjectState().breakpoint_store.FollowReload(path, lines)) {
    return false;
  }
  NoteBreakpointsMoved(path);
  return true;
}

void DebugService::FollowBreakpointsThroughRename(const std::filesystem::path& old_path,
                                                  const std::filesystem::path& new_path) {
  const std::vector<std::filesystem::path> changed =
      CurrentProjectState().breakpoint_store.RetargetPathPrefix(old_path, new_path);
  if (changed.empty()) {
    return;
  }
  SyncBreakpointsPanel();
  for (const std::filesystem::path& path : changed) {
    ResendBreakpointsForFile(path);
  }
}

bool DebugService::ShiftBreakpointsForViewportEdit(const editor::TextViewport& viewport) {
  const std::filesystem::path& path = viewport.path();
  if (path.empty()) {
    return false;
  }
  const std::uint64_t revision = viewport.content_revision();
  const auto [it, first] = breakpoints_followed_revision_.try_emplace(path.native(), revision);
  if (!first && it->second == revision) {
    return false;
  }
  const std::uint64_t followed = it->second;
  it->second = revision;
  const std::span<const editor::AppliedLineMove> moves = viewport.LatestAppliedLineMoves();
  if (moves.empty()) {
    const editor::AppliedEdit* edit = first ? nullptr : viewport.AppliedEditFromRevision(followed);
    if (edit == nullptr) {
      edit = viewport.LatestAppliedEdit();
    }
    return edit != nullptr && ShiftBreakpointsForAppliedEdit(path, *edit);
  }
  bool moved = false;
  for (const editor::AppliedLineMove& move : moves) {
    moved = CurrentProjectState().breakpoint_store.ShiftForLineMove(path, move) || moved;
  }
  if (moved) {
    NoteBreakpointsMoved(path);
  }
  return moved;
}

void DebugService::SyncBreakpointsPanel() {
  ProjectWorkspaceState& state = CurrentProjectState();
  int& selected_row = state.debug_pane.breakpoints_selected_row;
  selected_row = state.debug_breakpoints_panel.RebuildFollowingRow(selected_row, state.breakpoint_store,
                                                                   state.function_breakpoint_store);
}

}
