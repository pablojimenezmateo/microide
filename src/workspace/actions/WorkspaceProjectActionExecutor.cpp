#include "workspace/actions/WorkspaceActionCoordinator.h"

#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "util/Parse.h"
#include "workspace/actions/WorkspaceActionRequests.h"

namespace microide::workspace {

namespace {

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

}

ActionCoordinator::DispatchResult ActionCoordinator::ExecuteProject(
    ActionId id,
    const std::vector<std::string>& args,
    ActionSource source,
    std::string* rejection_feedback) {
  const auto reject = RejectInto(rejection_feedback);

  switch (id) {
    case ActionId::ProjectOpen: {
      const ProjectOpenRequest request = BuildProjectOpenRequest(args);
      if (request.use_native_picker) {
        switch (context_.OpenNativeProjectPicker()) {
          case ProjectOpenPickerResult::Launched:
          case ProjectOpenPickerResult::AlreadyOpen:
            return DispatchResult::Handled;
          case ProjectOpenPickerResult::Unavailable:
            if (source == ActionSource::Menu) {
              context_.OpenCommandPalette("project-open ");
            }
            return DispatchResult::Handled;
        }
        return DispatchResult::Handled;
      }
      if (!context_.OpenProject(request.path, true, true)) {
        return reject("Failed to open project " + request.path.string() + WhyNotAFolder(request.path));
      }
      return DispatchResult::Handled;
    }
    case ActionId::ProjectClose:
      if (!context_.HasActiveProject()) {
        return reject("No active project");
      }
      context_.RequestCloseProject(context_.ActiveProjectIndex());
      return DispatchResult::Handled;
    case ActionId::ProjectCopyAbsolutePath:
      if (!context_.HasProjectRoot()) {
        return reject("No active project");
      }
      context_.WriteClipboardText(context_.ProjectRoot().lexically_normal().string());
      return DispatchResult::Handled;
    case ActionId::ProjectNext:
    case ActionId::ProjectPrev: {
      if (!context_.HasActiveProject()) {
        return reject("No active project");
      }
      if (context_.ProjectCount() == 1) {
        return reject("Only one project tab is open");
      }
      const ProjectCycleRequest request =
          BuildProjectCycleRequest(id == ActionId::ProjectNext ? 1 : -1);
      const int project_count = static_cast<int>(context_.ProjectCount());
      const int next_index =
          (static_cast<int>(context_.ActiveProjectIndex()) + request.delta + project_count) %
          project_count;
      context_.SwitchProject(static_cast<std::size_t>(next_index), true);
      return DispatchResult::Handled;
    }
    case ActionId::ProjectSwitch: {
      const std::optional<int> number = util::ParseInt(args.empty() ? std::string_view{} : std::string_view(args[0]));
      if (!number.has_value() || *number < 1 || static_cast<std::size_t>(*number) > context_.ProjectCount()) {
        return reject("usage: project-switch <n>, 1 to " + std::to_string(context_.ProjectCount()));
      }
      context_.SwitchProject(static_cast<std::size_t>(*number - 1), true);
      return DispatchResult::Handled;
    }
    default:
      return DispatchResult::Unhandled;
  }
}

}
