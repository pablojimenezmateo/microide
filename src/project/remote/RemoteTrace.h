#pragma once

#include "util/PerformanceTrace.h"

namespace microide::project::remote {

inline bool RemoteTraceEnabled() {
  static const bool enabled = util::PerformanceTrace::FlagEnabled("MICROIDE_TRACE_MIRROR_SYNC");
  return enabled;
}

}
