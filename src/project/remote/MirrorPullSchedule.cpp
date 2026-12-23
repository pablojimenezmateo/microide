#include "project/remote/MirrorPullSchedule.h"

#include <algorithm>

namespace microide::project::remote {

MirrorPullSchedule::RunPtr MirrorPullSchedule::Open(std::vector<Item>& items, std::function<void()> on_drained) {
  auto run = std::make_shared<Run>();
  run->on_drained_ = std::move(on_drained);
  ++open_runs_;
  std::erase_if(items, [&](const Item& item) {
    const auto underway = underway_.find(item.path);
    if (underway == underway_.end() || underway->second.want != item.want) {
      return false;
    }
    underway->second.deferring.push_back(Deferred{.run = run, .item = item});
    ++run->deferred_;
    return true;
  });
  return run;
}

void MirrorPullSchedule::Start(Run& run, std::vector<Item> items) {
  for (const Item& item : items) {
    underway_[item.path].want = item.want;
  }
  QueueBatches(run, std::move(items));
}

void MirrorPullSchedule::QueueBatches(Run& run, std::vector<Item> items) const {
  std::vector<Item> batch;
  std::uint64_t batch_bytes = 0;
  std::vector<Item> large;
  for (Item& item : items) {
    if (IsLarge(item)) {
      large.push_back(std::move(item));
      continue;
    }
    if (!batch.empty() &&
        (batch.size() >= limits_.batch_files || batch_bytes + item.size > limits_.batch_bytes)) {
      run.batches_.push_back(std::move(batch));
      batch.clear();
      batch_bytes = 0;
    }
    batch_bytes += item.size;
    batch.push_back(std::move(item));
  }
  if (!batch.empty()) {
    run.batches_.push_back(std::move(batch));
  }
  for (Item& item : large) {
    run.batches_.push_back({std::move(item)});
  }
}

const MirrorPullSchedule::Item* MirrorPullSchedule::NextLarge(const Run& run) const {
  if (run.batches_.empty() || run.batches_.front().size() != 1 || !IsLarge(run.batches_.front().front())) {
    return nullptr;
  }
  return &run.batches_.front().front();
}

bool MirrorPullSchedule::CanTake(const Run& run) const {
  if (run.batches_.empty() || run.large_in_flight_ || run.in_flight_ >= kMaxInFlight) {
    return false;
  }
  return run.in_flight_ == 0 || NextLarge(run) == nullptr;
}

MirrorPullSchedule::Batch MirrorPullSchedule::Take(Run& run) {
  Batch batch{.large = NextLarge(run) != nullptr};
  for (Item& item : run.batches_.front()) {
    batch.claims.emplace_back(item.path, item.want);
    batch.paths.push_back(std::move(item.path));
    batch.bases.push_back(item.base);
  }
  run.batches_.pop_front();
  return batch;
}

void MirrorPullSchedule::Launched(Run& run, bool large) {
  ++run.in_flight_;
  run.large_in_flight_ = large;
}

void MirrorPullSchedule::Arrived(Run& run) {
  --run.in_flight_;
  run.large_in_flight_ = false;
}

std::vector<MirrorPullSchedule::RunPtr> MirrorPullSchedule::Release(const Claims& claims, End end) {
  std::vector<std::pair<RunPtr, std::vector<Item>>> resumed;
  const auto resume = [&](const RunPtr& run) -> std::vector<Item>& {
    --run->deferred_;
    const auto known =
        std::find_if(resumed.begin(), resumed.end(), [&](const auto& entry) { return entry.first == run; });
    return known != resumed.end() ? known->second : resumed.emplace_back(run, std::vector<Item>{}).second;
  };
  for (const auto& [path, want] : claims) {
    const auto underway = underway_.find(path);
    if (underway == underway_.end() || underway->second.want != want) {
      continue;
    }
    std::vector<Deferred>& deferring = underway->second.deferring;
    if (end == End::Failed && !deferring.empty()) {
      Deferred next = std::move(deferring.front());
      deferring.erase(deferring.begin());
      resume(next.run).push_back(std::move(next.item));
      continue;
    }
    for (const Deferred& waiting : deferring) {
      (void)resume(waiting.run);
    }
    underway_.erase(underway);
  }
  std::vector<RunPtr> runs;
  runs.reserve(resumed.size());
  for (auto& [run, retaken] : resumed) {
    QueueBatches(*run, std::move(retaken));
    runs.push_back(std::move(run));
  }
  return runs;
}

std::optional<std::function<void()>> MirrorPullSchedule::Finish(Run& run) {
  if (run.drained_ || !run.batches_.empty() || run.in_flight_ > 0 || run.deferred_ > 0) {
    return std::nullopt;
  }
  run.drained_ = true;
  --open_runs_;
  return std::exchange(run.on_drained_, {});
}

}
