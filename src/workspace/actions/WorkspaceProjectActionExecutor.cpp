#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "util/Parse.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

std::string WhyNotAFolder(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::file_status status = std::filesystem::status(path, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return ": no such folder";
  }
  if (error) {
    return ": " + error.message();
  }
  if (!std::filesystem::is_directory(status)) {
    return ": it is a file, not a folder";
  }
  return {};
}

Outcome PickProject(const ActionCall& call) {
  if (call.context.OpenNativeProjectPicker() == ProjectOpenPickerResult::Unavailable &&
      call.source == ActionSource::Menu) {
    call.context.OpenCommandPalette("project-open ");
  }
  return Outcome::Handled();
}

Outcome Open(const ActionCall& call) {
  const ProjectOpenRequest request = BuildProjectOpenRequest(call.args);
  if (request.use_native_picker) {
    return PickProject(call);
  }
  return call.context.OpenProject(request.path, true, true)
             ? Outcome::Handled()
             : Outcome::Rejected("Failed to open project " + request.path.string() + WhyNotAFolder(request.path));
}

template <ActionHandler handler>
Outcome InTheActiveTab(const ActionCall& call) {
  return call.context.HasActiveProject() ? handler(call) : Outcome::Rejected("No active project");
}

Outcome Close(const ActionCall& call) {
  call.context.RequestCloseProject(call.context.ActiveProjectIndex());
  return Outcome::Handled();
}

Outcome CopyRoot(const ActionCall& call) {
  call.context.WriteClipboardText(call.context.ProjectRoot().lexically_normal().string());
  return Outcome::Handled();
}

template <int direction>
Outcome Cycle(const ActionCall& call) {
  const int count = static_cast<int>(call.context.ProjectCount());
  if (count == 1) {
    return Outcome::Rejected("Only one project tab is open");
  }
  const int next =
      (static_cast<int>(call.context.ActiveProjectIndex()) + BuildProjectCycleRequest(direction).delta + count) % count;
  call.context.SwitchProject(static_cast<std::size_t>(next), true);
  return Outcome::Handled();
}

Outcome Switch(const ActionCall& call) {
  const std::size_t count = call.context.ProjectCount();
  const std::optional<int> number =
      util::ParseInt(call.args.empty() ? std::string_view{} : std::string_view(call.args[0]));
  if (!number.has_value() || *number < 1 || static_cast<std::size_t>(*number) > count) {
    return Outcome::Rejected("usage: project-switch <n>, 1 to " + std::to_string(count));
  }
  call.context.SwitchProject(static_cast<std::size_t>(*number - 1), true);
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(Open, {Id::ProjectOpen});
  table.Assign(InTheActiveTab<Close>, {Id::ProjectClose});
  table.Assign(InProject<CopyRoot>, {Id::ProjectCopyAbsolutePath});
  table.Assign(InTheActiveTab<Cycle<1>>, {Id::ProjectNext});
  table.Assign(InTheActiveTab<Cycle<-1>>, {Id::ProjectPrev});
  table.Assign(Switch, {Id::ProjectSwitch});
  return table;
}();

}

ActionHandler ProjectActionHandler(ActionId id) { return kHandlers[id]; }

}
