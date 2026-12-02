#include "util/TraceChannel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <unordered_map>

#include "util/StringUtil.h"
#include "util/TransparentStringHash.h"

namespace microide::util {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxChannels = 8;
constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

std::mutex& SlotMutex() {
  static std::mutex mutex;
  return mutex;
}

std::array<bool, kMaxChannels>& SlotsInUse() {
  static std::array<bool, kMaxChannels> in_use{};
  return in_use;
}

std::size_t AcquireSlot() {
  std::lock_guard<std::mutex> lock(SlotMutex());
  std::array<bool, kMaxChannels>& in_use = SlotsInUse();
  for (std::size_t i = 0; i < kMaxChannels; ++i) {
    if (!in_use[i]) {
      in_use[i] = true;
      return i;
    }
  }
  return kNoSlot;
}

void ReleaseSlot(std::size_t slot) {
  if (slot >= kMaxChannels) {
    return;
  }
  std::lock_guard<std::mutex> lock(SlotMutex());
  SlotsInUse()[slot] = false;
}

thread_local std::array<TraceScope*, kMaxChannels> g_active_scope{};

thread_local bool g_is_main_thread = false;
std::atomic<bool> g_main_thread_marked{false};

bool ParseEnabledValue(const char* value) {
  if (value == nullptr || value[0] == '\0') {
    return false;
  }
  return !IsFalseyToken(value);
}

bool EnvFlagEnabled(const char* env_name) {
  if (env_name == nullptr || env_name[0] == '\0') {
    return false;
  }
  return ParseEnabledValue(std::getenv(env_name));
}

double ParseMinimumDurationMs(const char* env_name) {
  if (env_name == nullptr || env_name[0] == '\0') {
    return 0.0;
  }
  const char* value = std::getenv(env_name);
  if (value == nullptr || value[0] == '\0') {
    return 0.0;
  }

  char* end = nullptr;
  const double parsed = std::strtod(value, &end);
  if (end == value || !std::isfinite(parsed)) {
    return 0.0;
  }
  return std::max(0.0, parsed);
}

double DurationMs(Clock::duration duration) {
  return std::chrono::duration<double, std::milli>(duration).count();
}

constexpr std::string_view kOverflowLabel = "<aggregate-overflow>";

}

void MarkTracingMainThread() {
  g_is_main_thread = true;
  g_main_thread_marked.store(true, std::memory_order_relaxed);
}

bool TracingMainThreadIsKnown() { return g_main_thread_marked.load(std::memory_order_relaxed); }

struct TraceChannel::Impl {
  mutable std::mutex mutex;
  Clock::time_point origin = Clock::now();
  std::unordered_map<std::string, AggregateEntry, TransparentStringHash, std::equal_to<>>
      aggregate;
};

TraceChannel::TraceChannel(const char* prefix,
                           const char* stream_env,
                           const char* aggregate_env,
                           const char* min_duration_env)
    : prefix_(prefix == nullptr ? "" : prefix),
      stream_enabled_(EnvFlagEnabled(stream_env)),
      aggregate_enabled_(EnvFlagEnabled(aggregate_env)),
      minimum_duration_ms_(ParseMinimumDurationMs(min_duration_env)) {
  if (!Enabled()) {
    slot_ = kNoSlot;
    return;
  }
  slot_ = AcquireSlot();
  if (slot_ == kNoSlot) {
    stream_enabled_.store(false, std::memory_order_relaxed);
    aggregate_enabled_.store(false, std::memory_order_relaxed);
    std::fprintf(stderr, "[%s] trace channel disabled: more than %zu channels are live\n", prefix_,
                 kMaxChannels);
    return;
  }
  impl_ = std::make_unique<Impl>();
}

TraceChannel::~TraceChannel() {
  stream_enabled_.store(false, std::memory_order_relaxed);
  aggregate_enabled_.store(false, std::memory_order_relaxed);
  if (slot_ != kNoSlot) {
    g_active_scope[slot_] = nullptr;
    ReleaseSlot(slot_);
    slot_ = kNoSlot;
  }
  impl_.reset();
}

void TraceChannel::Reset() {
  if (impl_ == nullptr) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->origin = Clock::now();
  }
  g_active_scope[slot_] = nullptr;
}

void TraceChannel::ResetAggregate() {
  if (impl_ == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->aggregate.clear();
}

TraceChannel::Clock::time_point TraceChannel::Origin() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->origin;
}

void TraceChannel::RecordAggregate(std::string_view label, double total_ms, double self_ms,
                                   bool on_main_thread) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  auto it = impl_->aggregate.find(label);
  if (it == impl_->aggregate.end()) {
    if (impl_->aggregate.size() >= kMaxAggregateLabels) {
      label = kOverflowLabel;
      it = impl_->aggregate.find(label);
    }
    if (it == impl_->aggregate.end()) {
      it = impl_->aggregate.emplace(std::string(label), AggregateEntry{std::string(label)}).first;
    }
  }
  AggregateEntry& entry = it->second;
  ++entry.count;
  entry.total_ms += total_ms;
  entry.self_ms += self_ms;
  if (on_main_thread) {
    entry.main_thread_self_ms += self_ms;
  }
  entry.max_ms = std::max(entry.max_ms, total_ms);
}

void TraceChannel::RecordSample(std::string_view label, double duration_ms) {
  if (!AggregateEnabled() || impl_ == nullptr) {
    return;
  }
  RecordAggregate(label, duration_ms, duration_ms, g_is_main_thread);
}

std::vector<TraceChannel::AggregateEntry> TraceChannel::AggregateSnapshot() const {
  std::vector<AggregateEntry> entries;
  if (impl_ == nullptr) {
    return entries;
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    entries.reserve(impl_->aggregate.size());
    for (const auto& [label, entry] : impl_->aggregate) {
      entries.push_back(entry);
    }
  }
  std::sort(entries.begin(), entries.end(), [](const AggregateEntry& a, const AggregateEntry& b) {
    if (a.self_ms != b.self_ms) {
      return a.self_ms > b.self_ms;
    }
    return a.label < b.label;
  });
  return entries;
}

void TraceChannel::WriteAggregate(std::FILE* out) const {
  if (out == nullptr) {
    return;
  }
  const std::vector<AggregateEntry> entries = AggregateSnapshot();
  if (entries.empty()) {
    std::fprintf(out, "[%s] summary: no scopes recorded\n", prefix_);
    std::fflush(out);
    return;
  }

  double self_total = 0.0;
  double main_total = 0.0;
  std::uint64_t call_total = 0;
  for (const AggregateEntry& entry : entries) {
    self_total += entry.self_ms;
    main_total += entry.main_thread_self_ms;
    call_total += entry.count;
  }

  const bool main_known = TracingMainThreadIsKnown();
  std::fprintf(out,
               "[%s] summary: %zu labels, %llu calls, %.2f ms self total, %.2f ms on the main "
               "thread (ranked by self ms)\n",
               prefix_, entries.size(), static_cast<unsigned long long>(call_total), self_total,
               main_total);
  if (!main_known) {
    std::fprintf(out,
                 "[%s] note: no thread called MarkTracingMainThread, so the main-thread column is "
                 "0 everywhere and says nothing\n",
                 prefix_);
  }
  std::fprintf(out, "[%s] %12s %12s %12s %12s %12s %10s  %s\n", prefix_, "self ms", "main ms",
               "total ms", "max ms", "avg ms", "calls", "label");
  for (const AggregateEntry& entry : entries) {
    const double avg_ms = entry.count == 0 ? 0.0 : entry.total_ms / static_cast<double>(entry.count);
    std::fprintf(out, "[%s] %12.3f %12.3f %12.3f %12.3f %12.4f %10llu  %s\n", prefix_,
                 entry.self_ms, entry.main_thread_self_ms, entry.total_ms, entry.max_ms, avg_ms,
                 static_cast<unsigned long long>(entry.count), entry.label.c_str());
  }

  if (main_known && main_total > 0.0) {
    std::vector<const AggregateEntry*> by_main;
    by_main.reserve(entries.size());
    for (const AggregateEntry& entry : entries) {
      if (entry.main_thread_self_ms > 0.0) {
        by_main.push_back(&entry);
      }
    }
    std::sort(by_main.begin(), by_main.end(),
              [](const AggregateEntry* a, const AggregateEntry* b) {
                if (a->main_thread_self_ms != b->main_thread_self_ms) {
                  return a->main_thread_self_ms > b->main_thread_self_ms;
                }
                return a->label < b->label;
              });
    constexpr std::size_t kTopMainThreadRows = 15;
    const std::size_t shown = std::min(kTopMainThreadRows, by_main.size());
    std::fprintf(out, "[%s] top %zu of %zu main-thread scopes (what the user waits on):\n", prefix_,
                 shown, by_main.size());
    for (std::size_t i = 0; i < shown; ++i) {
      const AggregateEntry& entry = *by_main[i];
      std::fprintf(out, "[%s] %12.3f main ms %10llu calls  %s\n", prefix_,
                   entry.main_thread_self_ms, static_cast<unsigned long long>(entry.count),
                   entry.label.c_str());
    }
  }
  std::fflush(out);
}

void TraceChannel::DumpAggregateOnce() {
  if (!AggregateEnabled() || dumped_) {
    return;
  }
  dumped_ = true;
  WriteAggregate(stderr);
}

void TraceScope::Begin(TraceChannel& channel, std::string_view label) {
  label_.assign(label);
  channel_ = &channel;
  slot_ = channel.slot_;
  parent_ = g_active_scope[slot_];
  g_active_scope[slot_] = this;
  depth_ = parent_ == nullptr ? 0 : parent_->depth_ + 1;
  if (channel.StreamEnabled()) {
    cpu_start_ms_ = ThreadCpuMs();
  }
  start_ = Clock::now();
}

void TraceScope::End() {
  const Clock::time_point end = Clock::now();
  const double duration_ms = DurationMs(end - start_);
  g_active_scope[slot_] = parent_;
  if (parent_ != nullptr) {
    parent_->child_ms_ += duration_ms;
  }

  if (channel_->AggregateEnabled()) {
    channel_->RecordAggregate(label_, duration_ms, std::max(0.0, duration_ms - child_ms_),
                              g_is_main_thread);
  }

  if (!channel_->StreamEnabled() || duration_ms < channel_->MinimumDurationMs()) {
    return;
  }

  const std::string line = FormatTraceStreamLine({.prefix = channel_->prefix_,
                                                  .elapsed_ms = DurationMs(end - channel_->Origin()),
                                                  .duration_ms = duration_ms,
                                                  .cpu_ms = ThreadCpuMs() - cpu_start_ms_,
                                                  .depth = depth_,
                                                  .label = label_});
  std::fprintf(stderr, "%s\n", line.c_str());
  std::fflush(stderr);
}

std::string FormatTraceStreamLine(const TraceStreamLine& line) {
  std::array<char, 96> head{};
  const int written = std::snprintf(head.data(), head.size(), "[%.*s] %8.2f ms total | %8.2f ms | %8.2f ms cpu | ",
                                    static_cast<int>(line.prefix.size()), line.prefix.data(), line.elapsed_ms,
                                    line.duration_ms, line.cpu_ms);
  std::string text(head.data(), static_cast<std::size_t>(std::clamp(written, 0, static_cast<int>(head.size()) - 1)));
  text.append(static_cast<std::size_t>(std::max(0, line.depth)) * 2, ' ');
  text.append(line.label);
  return text;
}

double ThreadCpuMs() {
  timespec now{};
  if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0) {
    return 0.0;
  }
  return static_cast<double>(now.tv_sec) * 1000.0 + static_cast<double>(now.tv_nsec) / 1'000'000.0;
}

}
