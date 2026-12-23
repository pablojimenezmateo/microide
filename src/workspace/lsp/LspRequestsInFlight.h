#pragma once

#include <SDL3/SDL_stdinc.h>

#include <atomic>
#include <memory>

namespace microide::workspace {

class LspRequestInFlight {
 public:
  using Count = std::atomic<int>;

  explicit LspRequestInFlight(std::shared_ptr<Count> count);
  ~LspRequestInFlight();
  LspRequestInFlight(const LspRequestInFlight&) = delete;
  LspRequestInFlight& operator=(const LspRequestInFlight&) = delete;

 private:
  std::shared_ptr<Count> count_;
};

using LspRequestTicket = std::shared_ptr<const LspRequestInFlight>;

class LspRequestsInFlight {
 public:
  [[nodiscard]] LspRequestTicket Begin(Uint64 give_up_at_ticks);
  int Count() const;
  void GiveUpIfDue(Uint64 now_ticks);

 private:
  std::shared_ptr<LspRequestInFlight::Count> count_;
  Uint64 give_up_at_ticks_ = 0;
};

}
