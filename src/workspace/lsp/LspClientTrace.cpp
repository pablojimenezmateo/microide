#include "workspace/lsp/LspClientTrace.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "util/TraceFlags.h"

namespace microide::workspace {
namespace {

bool LspLifecycleTraceEnabled() { return util::trace_flags::kLspLifecycle; }

long LspTraceElapsedMs() {
  static const std::chrono::steady_clock::time_point epoch = std::chrono::steady_clock::now();
  return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - epoch)
                               .count());
}

}

void TraceLspLifecycle(std::string_view language_id, int pid, std::string_view phase,
                       std::string_view detail) {
  if (!LspLifecycleTraceEnabled()) {
    return;
  }
  if (detail.empty()) {
    std::fprintf(stderr, "[lsp] +%ldms %.*s pid=%d %.*s\n", LspTraceElapsedMs(),
                 static_cast<int>(language_id.size()), language_id.data(), pid,
                 static_cast<int>(phase.size()), phase.data());
    return;
  }
  std::fprintf(stderr, "[lsp] +%ldms %.*s pid=%d %.*s | %.*s\n", LspTraceElapsedMs(),
               static_cast<int>(language_id.size()), language_id.data(), pid,
               static_cast<int>(phase.size()), phase.data(), static_cast<int>(detail.size()),
               detail.data());
}

}
