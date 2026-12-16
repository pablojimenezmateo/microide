#include "project/BackgroundGatherService.h"

#include <utility>

#include "util/PerformanceTrace.h"

namespace microide::project {

void BackgroundGatherService::Begin(const std::filesystem::path& project_root, Gather gather, Apply apply) {
  const util::CancellationToken cancel = projects_.try_emplace(project_root).first->second.Token();
  executor_.Submit([this, cancel, gather = std::move(gather), apply = std::move(apply)](
                       const util::CancellationToken&) mutable {
    if (cancel.IsCancellationRequested()) {
      return;
    }
    util::PerformanceTrace::Scope perf_scope("BackgroundGatherService::Gather");
    gather(cancel);
    gather = nullptr;
    if (cancel.IsCancellationRequested()) {
      return;
    }
    mailbox_.Post([cancel, apply = std::move(apply)]() {
      if (!cancel.IsCancellationRequested()) {
        apply();
      }
    });
  });
}

void BackgroundGatherService::Cancel(const std::filesystem::path& project_root) {
  const auto it = projects_.find(project_root);
  if (it == projects_.end()) {
    return;
  }
  it->second.Cancel();
  projects_.erase(it);
}

void BackgroundGatherService::CancelAll() {
  for (const auto& [root, source] : projects_) {
    source.Cancel();
  }
  projects_.clear();
  executor_.CancelAll();
}

}
