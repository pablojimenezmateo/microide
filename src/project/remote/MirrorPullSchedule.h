#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/ContentHash.h"

namespace microide::project::remote {

class MirrorPullSchedule {
 public:
  struct Limits {
    std::size_t batch_files = 64;
    std::uint64_t batch_bytes = 1024 * 1024;
    std::uint64_t large_file_bytes = 8 * 1024 * 1024;
  };
  static constexpr std::size_t kMaxInFlight = 4;

  struct Item {
    std::string path;
    std::uint64_t size = 0;
    std::optional<util::ContentHash> base;
    std::optional<util::ContentHash> want;
  };
  using Claims = std::vector<std::pair<std::string, std::optional<util::ContentHash>>>;
  struct Batch {
    std::vector<std::string> paths;
    std::vector<std::optional<util::ContentHash>> bases;
    Claims claims;
    bool large = false;
  };
  enum class End { Answered, Failed };

  class Run;
  using RunPtr = std::shared_ptr<Run>;

  explicit MirrorPullSchedule(Limits limits) : limits_(limits) {}

  [[nodiscard]] RunPtr Open(std::vector<Item>& items, std::function<void()> on_drained);
  void Start(Run& run, std::vector<Item> items);
  [[nodiscard]] const Item* NextLarge(const Run& run) const;
  [[nodiscard]] bool CanTake(const Run& run) const;
  [[nodiscard]] Batch Take(Run& run);
  void Launched(Run& run, bool large);
  void Arrived(Run& run);
  [[nodiscard]] std::vector<RunPtr> Release(const Claims& claims, End end);
  [[nodiscard]] std::optional<std::function<void()>> Finish(Run& run);

  [[nodiscard]] bool idle() const { return open_runs_ == 0; }
  [[nodiscard]] bool nothing_underway() const { return underway_.empty(); }

 private:
  struct Deferred {
    RunPtr run;
    Item item;
  };
  struct Underway {
    std::optional<util::ContentHash> want;
    std::vector<Deferred> deferring;
  };

  [[nodiscard]] bool IsLarge(const Item& item) const { return item.size > limits_.large_file_bytes; }
  void QueueBatches(Run& run, std::vector<Item> items) const;

  Limits limits_;
  std::size_t open_runs_ = 0;
  std::map<std::string, Underway, std::less<>> underway_;
};

class MirrorPullSchedule::Run {
  friend class MirrorPullSchedule;

  std::deque<std::vector<Item>> batches_;
  std::size_t in_flight_ = 0;
  std::size_t deferred_ = 0;
  bool large_in_flight_ = false;
  bool drained_ = false;
  std::function<void()> on_drained_;
};

}
