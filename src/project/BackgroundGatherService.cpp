#include "project/BackgroundGatherService.h"

#include <string_view>
#include <utility>

#include "util/PerformanceTrace.h"

namespace microide::project {

void BackgroundGatherService::Begin(const std::filesystem::path& project_root, Gather gather, Apply apply,
                                    std::source_location begun_at) {
  const util::CancellationToken cancel = projects_.try_emplace(project_root).first->second.Token();
  executor_.Submit([this, cancel, begun_at, gather = std::move(gather), apply = std::move(apply)](
                       const util::CancellationToken&) mutable {
    if (cancel.IsCancellationRequested()) {
      return;
    }
    {
      const std::string_view file = begun_at.file_name();
      util::PerformanceTrace::ScopeLabel label("BackgroundGatherService::Gather");
      label.Field("begun_at", file.substr(file.rfind('/') + 1)).Field("line", begun_at.line());
      util::PerformanceTrace::Scope perf_scope(label.View());
      gather(cancel);
      gather = nullptr;
    }
    if (cancel.IsCancellationRequested()) {
      return;
    }
    mailbox_.Post(
        [cancel, apply = std::move(apply)]() {
          if (!cancel.IsCancellationRequested()) {
            apply();
          }
        },
        begun_at);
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
