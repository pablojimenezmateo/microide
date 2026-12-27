#pragma once

#include "util/TraceFlags.h"

namespace microide::project::remote {

inline bool RemoteTraceEnabled() { return util::trace_flags::kMirrorSync; }

}
