#pragma once

#include "util/TraceFlags.h"

namespace microide::workspace {

inline bool TraceProjectEventsEnabled() { return util::trace_flags::kProjectEvents; }

}
