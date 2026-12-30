#pragma once

#include <functional>
#include <string>
#include <utility>

#include "platform/RunCancellation.h"
#include "plugin/PluginThreadTypes.h"
#include "util/MainThreadMailbox.h"
#include "util/SerialWorkQueue.h"

namespace microide::plugin {

class PluginThread {
 public:
  PluginThread() = default;
  ~PluginThread() = default;

  PluginThread(const PluginThread&) = delete;
  PluginThread& operator=(const PluginThread&) = delete;

  void SetWakeChannel(util::WakeChannel channel) { mailbox_.SetWakeChannel(channel); }

  void EnsureStarted() { inbound_.EnsureStarted(); }
  bool started() const { return inbound_.started(); }

  void Post(std::function<void()> task) { inbound_.Post(std::move(task)); }
  void PostLatest(std::string key, std::function<void()> task) {
    inbound_.PostLatest(std::move(key), std::move(task));
  }
  void PostFront(std::function<void()> task) { inbound_.PostFront(std::move(task)); }

  void PostToMain(PluginMainThreadAction action) { mailbox_.Post(std::move(action)); }

  int DrainMainThreadActions() { return mailbox_.Drain(); }

  void ClearMainThreadActions() { mailbox_.Clear(); }

  int PendingMainThreadActionCount() const { return mailbox_.PendingCount(); }

  platform::RunCancellation& cancellation() { return cancellation_; }

  void Shutdown() {
    cancellation_.Cancel();
    inbound_.Shutdown();
  }

  void Drain() {
    cancellation_.Cancel();
    inbound_.Drain();
    cancellation_.Rearm();
  }

 private:
  platform::RunCancellation cancellation_;
  util::MainThreadMailbox mailbox_;
  util::SerialWorkQueue inbound_{util::SerialWorkQueue::StartMode::kLazy, {}, {}, "plugin"};
};

}
