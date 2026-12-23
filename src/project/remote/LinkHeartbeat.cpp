#include "project/remote/LinkHeartbeat.h"

namespace microide::project::remote {

std::optional<std::int64_t> LinkHeartbeat::Tick(std::int64_t now_ms) {
  if (dead_) {
    return std::nullopt;
  }
  if (last_sent_ms_.has_value() && now_ms - *last_sent_ms_ < config_.interval_ms) {
    return std::nullopt;
  }
  if (outstanding_ >= config_.max_missed) {
    dead_ = true;
    return std::nullopt;
  }
  if (!last_sent_ms_.has_value()) {
    first_sent_ms_ = now_ms;
  }
  last_sent_ms_ = now_ms;
  ++outstanding_;
  return now_ms;
}

std::int64_t LinkHeartbeat::NextTickDelayMs(std::int64_t now_ms) const {
  if (dead_) {
    return config_.interval_ms;
  }
  if (!last_sent_ms_.has_value()) {
    return 0;
  }
  const std::int64_t due = *last_sent_ms_ + config_.interval_ms;
  return due > now_ms ? due - now_ms : 0;
}

void LinkHeartbeat::OnHeard(std::int64_t heard_ms) {
  if (last_sent_ms_.has_value() && heard_ms >= *last_sent_ms_) {
    outstanding_ = 0;
  }
}

void LinkHeartbeat::OnPong(std::int64_t sent_ms, std::int64_t now_ms) {
  if (dead_ || !last_sent_ms_.has_value() || sent_ms < first_sent_ms_ ||
      sent_ms > *last_sent_ms_ || now_ms < sent_ms) {
    return;
  }
  outstanding_ = 0;
  const std::int64_t sample = now_ms - sent_ms;
  rtt_ms_ = rtt_ms_.has_value() ? *rtt_ms_ + (sample - *rtt_ms_) / 8 : sample;
}

}
