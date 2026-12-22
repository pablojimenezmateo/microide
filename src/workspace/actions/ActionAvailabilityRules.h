#pragma once

#include <string_view>

#include "workspace/actions/WorkspaceActionTypes.h"

namespace microide::workspace {

class ActionAvailabilityFacts;

using ActionAvailabilityRule = std::string_view (*)(const ActionAvailabilityFacts&);

ActionAvailabilityRule ActionAvailabilityRuleFor(ActionId id);

}
