#pragma once

#include "util/PerformanceTrace.h"

namespace microide::util::trace_flags {

inline const bool kBufferIo = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_BUFFER_IO");
inline const bool kCaretBounds = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_CARET_BOUNDS");
inline const bool kDapLifecycle = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_DAP_LIFECYCLE");
inline const bool kDamage = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_DAMAGE");
inline const bool kInput = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_INPUT");
inline const bool kLspLifecycle = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_LSP_LIFECYCLE");
inline const bool kMenuHover = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_MENU_HOVER");
inline const bool kMirrorSync = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_MIRROR_SYNC");
inline const bool kProjectEvents = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_PROJECT_EVENTS");
inline const bool kRedraw = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_REDRAW");
inline const bool kRedrawVerbose = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_REDRAW_VERBOSE");
inline const bool kTerminalLife = PerformanceTrace::FlagEnabled("MICROIDE_TRACE_TERMINAL_LIFE");
inline const bool kQaActionDryRun = PerformanceTrace::FlagEnabled("MICROIDE_QA_ACTION_DRY_RUN");
inline const bool kQaMenuDryRun = PerformanceTrace::FlagEnabled("MICROIDE_QA_MENU_DRY_RUN");
inline const bool kQaVerifyRedraw = PerformanceTrace::FlagEnabled("MICROIDE_QA_VERIFY_REDRAW");

}
