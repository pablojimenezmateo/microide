#include "workspace/actions/ActionHandler.h"

#include <system_error>

#include "workspace/actions/WorkspaceActionCoordinator.h"

namespace microide::workspace {

namespace {

constexpr ActionHandlerLookup kFamilies[] = {
    CompareActionHandler,
    DebugActionHandler,
    EditActionHandler,
    GitActionHandler,
    GlobalActionHandler,
    InputActionHandler,
    LanguageActionHandler,
    MergeActionHandler,
    NotesActionHandler,
    ProjectActionHandler,
    RemoteActionHandler,
    SearchActionHandler,
    SidebarActionHandler,
    TabActionHandler,
    TerminalActionHandler,
};

}

ActionOutcome ActionCall::Run(ActionId other, const std::vector<std::string>& other_args) const {
  return ActionOutcome::HandledIf(coordinator.Execute(other, other_args, source), "");
}

ActionOutcome ActionCall::RevealAt(const std::filesystem::path& path, std::size_t line, std::size_t column) const {
  return Try([&](std::string* error) { return context.RevealPath(path, {.line = line, .column = column}, error); });
}

bool PathExists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(path, error);
}

std::span<const ActionHandlerLookup> ActionHandlerFamilies() { return kFamilies; }

ActionHandler FindActionHandler(ActionId id) {
  for (const ActionHandlerLookup find : kFamilies) {
    if (const ActionHandler handler = find(id); handler != nullptr) {
      return handler;
    }
  }
  return nullptr;
}

}
