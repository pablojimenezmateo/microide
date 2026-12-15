#include "workspace/state/SaveContinuationState.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

#include "util/Log.h"
#include "util/PerformanceTrace.h"

namespace microide::workspace {
namespace {

std::string_view KindName(SaveContinuation::Kind kind) {
  switch (kind) {
    case SaveContinuation::Kind::CloseTab:
      return "close-tab";
    case SaveContinuation::Kind::PathMutation:
      return "path-mutation";
    case SaveContinuation::Kind::CloseProject:
      return "close-project";
    case SaveContinuation::Kind::Quit:
      return "quit";
  }
  return "unknown";
}

std::string TabIds(const std::vector<std::uint64_t>& ids) {
  std::string joined;
  for (const std::uint64_t id : ids) {
    joined += joined.empty() ? std::to_string(id) : "," + std::to_string(id);
  }
  return joined;
}

}

bool SaveContinuationTraceEnabled() {
  static const bool enabled = util::PerformanceTrace::FlagEnabled("MICROIDE_TRACE_BUFFER_IO");
  return enabled;
}

void TraceSaveContinuation(std::string_view event, const SaveContinuation& continuation, std::string_view detail) {
  if (!SaveContinuationTraceEnabled()) {
    return;
  }
  util::Log(std::format("microide save-continuation: {} id={} kind={} waiting={}{}{}", event, continuation.id,
                        KindName(continuation.kind), TabIds(continuation.waiting_tab_ids),
                        detail.empty() ? "" : " ", detail));
}

std::uint64_t SaveContinuationQueue::Add(SaveContinuation continuation) {
  if (continuation.waiting_tab_ids.empty()) {
    return 0;
  }
  continuation.id = next_id_++;
  if (continuation.total_tab_count < continuation.waiting_tab_ids.size()) {
    continuation.total_tab_count = continuation.waiting_tab_ids.size();
  }
  const std::uint64_t id = continuation.id;
  TraceSaveContinuation("add", continuation, "");
  continuations_.push_back(std::move(continuation));
  return id;
}

SaveContinuationQueue::Settled SaveContinuationQueue::Complete(std::uint64_t tab_id, bool saved) {
  Settled settled;
  if (SaveContinuationTraceEnabled()) {
    util::Log(std::format("microide save-continuation: settle tab={} saved={} queued={}", tab_id, saved ? 1 : 0,
                          continuations_.size()));
  }
  for (auto it = continuations_.begin(); it != continuations_.end();) {
    auto& waiting = it->waiting_tab_ids;
    const auto match = std::find(waiting.begin(), waiting.end(), tab_id);
    if (match == waiting.end()) {
      ++it;
      continue;
    }
    if (!saved) {
      TraceSaveContinuation("cancel", *it, "");
      settled.cancelled.push_back(std::move(*it));
      it = continuations_.erase(it);
      continue;
    }
    waiting.erase(match);
    if (waiting.empty()) {
      TraceSaveContinuation("ready", *it, "");
      settled.ready.push_back(std::move(*it));
      it = continuations_.erase(it);
      continue;
    }
    ++it;
  }
  return settled;
}

std::optional<SaveContinuation> SaveContinuationQueue::Remove(std::uint64_t id) {
  const auto match = std::find_if(continuations_.begin(), continuations_.end(),
                                  [id](const SaveContinuation& c) { return c.id == id; });
  if (match == continuations_.end()) {
    return std::nullopt;
  }
  SaveContinuation removed = std::move(*match);
  continuations_.erase(match);
  return removed;
}

const SaveContinuation* SaveContinuationQueue::Find(std::uint64_t id) const {
  const auto match = std::find_if(continuations_.begin(), continuations_.end(),
                                  [id](const SaveContinuation& c) { return c.id == id; });
  return match == continuations_.end() ? nullptr : &*match;
}

}
