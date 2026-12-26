#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <source_location>

#include "util/MainThreadMailbox.h"
#include "util/TaskExecutor.h"
#include "util/Waker.h"

namespace microide::project {

class BackgroundGatherService {
 public:
  using Gather = std::function<void(const util::CancellationToken&)>;
  using Apply = std::function<void()>;

  BackgroundGatherService() = default;
  BackgroundGatherService(const BackgroundGatherService&) = delete;
  BackgroundGatherService& operator=(const BackgroundGatherService&) = delete;

  void SetWakeChannel(util::WakeChannel channel) { mailbox_.SetWakeChannel(channel); }

  void Begin(const std::filesystem::path& project_root, Gather gather, Apply apply,
             std::source_location begun_at = std::source_location::current());

  void Cancel(const std::filesystem::path& project_root);

  void CancelAll();

  int DrainCompletions() { return mailbox_.Drain(); }

  [[nodiscard]] bool HasCompletions() const { return mailbox_.PendingCount() > 0; }

  [[nodiscard]] bool HasWorkInFlight() const { return !executor_.IsIdle() || HasCompletions(); }

  void WaitForGathersForTesting() { executor_.WaitForIdle(); }

  void SettleForTesting() {
    WaitForGathersForTesting();
    mailbox_.Drain();
  }

 private:
  util::MainThreadMailbox mailbox_;
  std::map<std::filesystem::path, util::CancellationSource> projects_;
  util::TaskExecutor executor_{1};
};

}
