#include "util/MainThreadMailbox.h"

#include <string_view>
#include <utility>

#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"

namespace microide::util {

void MainThreadMailbox::SetWakeChannel(WakeChannel channel) {
  wake_channel_.store(channel, std::memory_order_release);
}

void MainThreadMailbox::Post(Action action, std::source_location posted_at) {
  PostWithoutWake(std::move(action), posted_at);
  PushWake();
}

void MainThreadMailbox::PostWithoutWake(Action action, std::source_location posted_at) {
  AddPerformanceCounter(PerfCounterId::MainThreadMailboxPosts);
  std::lock_guard lock(mutex_);
  actions_.push_back(Posted{std::move(action), posted_at});
  queued_.store(static_cast<int>(actions_.size()), std::memory_order_release);
}

void MainThreadMailbox::PostLatest(std::string key, Action action, std::source_location posted_at) {
  AddPerformanceCounter(PerfCounterId::MainThreadMailboxPosts);
  {
    std::lock_guard lock(mutex_);
    if (const auto it = keyed_index_.find(key);
        it != keyed_index_.end() && it->second < actions_.size()) {
      AddPerformanceCounter(PerfCounterId::MainThreadMailboxPostsCoalesced);
      actions_[it->second] = Posted{std::move(action), posted_at};
    } else {
      keyed_index_[std::move(key)] = actions_.size();
      actions_.push_back(Posted{std::move(action), posted_at});
      queued_.store(static_cast<int>(actions_.size()), std::memory_order_release);
    }
  }
  PushWake();
}

bool MainThreadMailbox::PushWake() const {
  const WakeChannel wake = wake_channel_.load(std::memory_order_acquire);
  if (wake == 0) {
    return false;
  }
  if (DeliverWake(wake)) {
    wake_delivery_failed_.store(false, std::memory_order_release);
    return true;
  }
  if (PendingCount() > 0) {
    wake_delivery_failed_.store(true, std::memory_order_release);
  }
  return false;
}

bool MainThreadMailbox::RetryWakeIfPending() const {
  if (PendingCount() == 0) {
    wake_delivery_failed_.store(false, std::memory_order_release);
    return false;
  }
  if (!wake_delivery_failed_.load(std::memory_order_acquire)) {
    return false;
  }
  PushWake();
  return wake_delivery_failed_.load(std::memory_order_acquire);
}

int MainThreadMailbox::Drain() {
  PerformanceTrace::Scope perf_scope("util::MainThreadMailbox::Drain");
  AddPerformanceCounter(PerfCounterId::MainThreadMailboxDrains);
  std::vector<Posted> actions;
  {
    std::lock_guard lock(mutex_);
    actions.swap(actions_);
    keyed_index_.clear();
    queued_.store(0, std::memory_order_release);
  }
  wake_delivery_failed_.store(false, std::memory_order_release);
  if (!PerformanceTrace::Enabled()) {
    for (Posted& posted : actions) {
      if (posted.action) {
        posted.action();
      }
    }
    return static_cast<int>(actions.size());
  }
  const auto same_site = [](const Posted& a, const Posted& b) {
    return a.posted_at.line() == b.posted_at.line() &&
           std::string_view(a.posted_at.file_name()) == b.posted_at.file_name();
  };
  for (std::size_t first = 0; first < actions.size();) {
    std::size_t end = first + 1;
    while (end < actions.size() && same_site(actions[first], actions[end])) {
      ++end;
    }
    const std::string_view file = actions[first].posted_at.file_name();
    PerformanceTrace::ScopeLabel label("util::MainThreadMailbox::Run");
    label.Field("posted_at", file.substr(file.rfind('/') + 1))
        .Field("line", actions[first].posted_at.line())
        .Field("actions", static_cast<long long>(end - first));
    PerformanceTrace::Scope run_scope(label.View());
    for (; first < end; ++first) {
      if (actions[first].action) {
        actions[first].action();
      }
    }
  }
  return static_cast<int>(actions.size());
}

void MainThreadMailbox::Clear() {
  std::lock_guard lock(mutex_);
  actions_.clear();
  keyed_index_.clear();
  queued_.store(0, std::memory_order_release);
  wake_delivery_failed_.store(false, std::memory_order_release);
}

}
