#pragma once

#include "util/JsonValue.h"

namespace microide::workspace {

struct WorkspaceContext;

util::JsonValue BuildControlMemoryJson(const WorkspaceContext& context);

}
