#include "workspace/lsp/LspRequestsInFlight.h"

#include <utility>

namespace microide::workspace {

LspRequestInFlight::LspRequestInFlight(std::shared_ptr<Count> count) : count_(std::move(count)) { ++*count_; }

LspRequestInFlight::~LspRequestInFlight() { --*count_; }

LspRequestTicket LspRequestsInFlight::Begin(Uint64 give_up_at_ticks) {
  if (count_ == nullptr) {
    count_ = std::make_shared<LspRequestInFlight::Count>(0);
  }
  give_up_at_ticks_ = give_up_at_ticks;
  return std::make_shared<const LspRequestInFlight>(count_);
}

int LspRequestsInFlight::Count() const { return count_ == nullptr ? 0 : count_->load(); }

void LspRequestsInFlight::GiveUpIfDue(Uint64 now_ticks) {
  if (now_ticks >= give_up_at_ticks_) {
    count_.reset();
  }
}

}
