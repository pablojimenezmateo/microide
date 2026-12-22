#pragma once

#include <string>
#include <vector>

#include "workspace/actions/WorkspaceActionServices.h"

namespace microide::workspace {

class ActionCoordinator {
 public:
  explicit ActionCoordinator(WorkspaceActionContext& context);

  bool Execute(ActionId id, const std::vector<std::string>& args, ActionSource source);

 private:
  WorkspaceActionContext& context_;
};

}
