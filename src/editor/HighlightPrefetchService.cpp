#include "editor/HighlightPrefetchService.h"

#include <cstdint>
#include <string>
#include <utility>

#include "editor/RuntimeSyntaxRegistry.h"
#include "editor/TextViewport.h"

namespace microide::editor {

void HighlightPrefetchService::SetWakeCallback(std::function<void()> wake) {
  wake_ = std::move(wake);
}

template <typename RequestT, typename ResultT, typename Compute>
void HighlightPrefetchService::PostLatestAndCollect(const char* key_prefix, RequestT request,
                                                    Compute compute, std::mutex& mutex,
                                                    std::vector<ResultT>& results) {
  if (request.lines.empty()) {
    return;
  }
  std::string key =
      key_prefix + std::to_string(reinterpret_cast<std::uintptr_t>(request.viewport));
  executor_.PostLatest(std::move(key), [this, compute, &mutex, &results,
                                        req = std::move(request)]() mutable {
    ResultT result = compute(req);
    {
      std::lock_guard<std::mutex> lock(mutex);
      results.push_back(std::move(result));
    }
    if (wake_) {
      wake_();
    }
  });
}

HighlightPrefetchService::WindowKey HighlightPrefetchService::WindowOf(const TextViewport& viewport,
                                                                      std::size_t start_line, std::size_t count) {
  return WindowKey{.viewport = &viewport,
                   .content_revision = viewport.content_revision(),
                   .syntax_revision = viewport.syntax_revision(),
                   .highlight_generation = viewport.highlight_generation(),
                   .start_line = start_line,
                   .count = count};
}

void HighlightPrefetchService::Request(HighlightPrefetchRequest request) {
  PostLatestAndCollect("highlight-prefetch:", std::move(request),
                       [](const HighlightPrefetchRequest& req) { return ComputeHighlightPrefetch(req); },
                       results_mutex_, results_);
}

void HighlightPrefetchService::RequestCheckpoints(HighlightCheckpointRequest request) {
  if (request.lines.empty()) {
    return;
  }
  checkpoints_in_flight_ =
      CheckpointKey{request.viewport, request.content_revision, request.syntax_revision};
  PostLatestAndCollect("highlight-checkpoints:", std::move(request),
                       [](const HighlightCheckpointRequest& req) { return ComputeHighlightCheckpoints(req); },
                       checkpoint_results_mutex_, checkpoint_results_);
}

void HighlightPrefetchService::PrewarmDefinition(std::uint32_t definition_id) {
  if (definition_id == 0) {
    return;
  }
  executor_.PostLatest("syntax-prewarm",
                       [definition_id]() { runtime_syntax::CompileDefinition(definition_id); });
}

void HighlightPrefetchService::PrewarmForViewport(
    const void* viewport_token, const std::function<std::uint32_t()>& resolve_definition_id) {
  if (viewport_token == nullptr || viewport_token == last_prewarm_viewport_) {
    return;
  }
  last_prewarm_viewport_ = viewport_token;
  PrewarmDefinition(resolve_definition_id());
}

std::vector<HighlightPrefetchResult> HighlightPrefetchService::DrainResults() {
  std::vector<HighlightPrefetchResult> drained;
  std::lock_guard<std::mutex> lock(results_mutex_);
  drained.swap(results_);
  return drained;
}

std::vector<HighlightCheckpointResult> HighlightPrefetchService::DrainCheckpointResults() {
  std::vector<HighlightCheckpointResult> drained;
  {
    std::lock_guard<std::mutex> lock(checkpoint_results_mutex_);
    drained.swap(checkpoint_results_);
  }
  for (const HighlightCheckpointResult& result : drained) {
    if (CheckpointsInFlight(result.viewport, result.content_revision, result.syntax_revision)) {
      checkpoints_in_flight_.reset();
    }
  }
  return drained;
}

void HighlightPrefetchService::Shutdown() { executor_.Shutdown(); }

}
