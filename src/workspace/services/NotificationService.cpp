#include "workspace/services/NotificationService.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "util/Parse.h"
#include "util/StringUtil.h"

namespace microide::workspace {
namespace {

std::uint64_t TransientExpiry(std::uint64_t now_ms, std::uint64_t duration_ms) {
  return now_ms > std::numeric_limits<std::uint64_t>::max() - duration_ms
             ? std::numeric_limits<std::uint64_t>::max()
             : now_ms + duration_ms;
}

NotificationService::Actions CapActions(std::vector<NotificationService::Action>& requested) {
  NotificationService::Actions actions;
  for (NotificationService::Action& action : requested) {
    if (actions.size() >= NotificationService::MaxActions()) {
      break;
    }
    if (action.label.empty()) {
      continue;
    }
    if (util::TruncateUtf8ToByteBudget(action.label, NotificationService::MaxActionLabelBytes())) {
      action.label += "…";
    }
    actions.push_back(std::move(action));
  }
  return actions;
}

}

NotificationService::Tone NotificationService::ToneFromLevel(std::string_view level) {
  if (level == "error" || level == "err") {
    return Tone::Error;
  }
  if (level == "warning" || level == "warn") {
    return Tone::Warning;
  }
  return Tone::Info;
}

bool NotificationService::CapMessage(std::string& message) {
  const bool truncated = util::TruncateUtf8ToByteBudget(message, MaxMessageBytes());
  if (truncated) {
    message += "…";
  }
  return truncated;
}

bool NotificationService::Show(Tone tone, std::string message, std::uint64_t now_ms) {
  return Show(Request{.tone = tone, .message = std::move(message)}, now_ms);
}

bool NotificationService::Show(Request request, std::uint64_t now_ms) {
  if (request.message.empty()) {
    return false;
  }
  const bool truncated = CapMessage(request.message);
  const bool sticky = (request.sticky || request.progress.has_value()) && !request.key.empty();
  Actions actions = CapActions(request.actions);
  const std::uint64_t expiry_ms =
      TransientExpiry(now_ms, actions.empty() ? DurationMs() : ActionDurationMs());

  if (!request.key.empty()) {
    for (Notification& existing : notifications_) {
      if (existing.key == request.key) {
        const bool painted_change = existing.tone != request.tone ||
                                    existing.message != request.message ||
                                    existing.truncated != truncated || existing.sticky != sticky ||
                                    existing.progress != request.progress ||
                                    !(existing.actions == actions);
        existing.tone = request.tone;
        existing.message = std::move(request.message);
        existing.expiry_ms = expiry_ms;
        existing.truncated = truncated;
        existing.sticky = sticky;
        existing.progress = request.progress;
        existing.actions = std::move(actions);
        existing.on_dismiss = std::move(request.on_dismiss);
        if (existing.hovered_action.has_value() &&
            *existing.hovered_action >= existing.actions.size()) {
          existing.hovered_action.reset();
        }
        if (existing.focused) {
          existing.focused_action = existing.actions.empty()
                                        ? std::nullopt
                                        : std::optional<std::size_t>(existing.actions.size() - 1);
        }
        Remember(existing);
        return SettleSticky() || painted_change;
      }
    }
  } else {
    for (Notification& existing : notifications_) {
      if (existing.key.empty() && existing.tone == request.tone &&
          existing.message == request.message) {
        existing.expiry_ms = expiry_ms;
        existing.truncated = truncated;
        Remember(existing);
        return false;
      }
    }
  }

  Notification posted{
      .tone = request.tone,
      .key = std::move(request.key),
      .message = std::move(request.message),
      .expiry_ms = expiry_ms,
      .truncated = truncated,
      .sticky = sticky,
      .progress = request.progress,
      .actions = std::move(actions),
      .on_dismiss = std::move(request.on_dismiss),
  };
  Remember(posted);
  const auto waiting = posted.key.empty() ? waiting_.end() : std::ranges::find(waiting_, posted.key, &Notification::key);
  if (sticky) {
    if (waiting != waiting_.end()) {
      *waiting = std::move(posted);
    } else {
      waiting_.push_back(std::move(posted));
    }
    return SettleSticky();
  }
  if (waiting != waiting_.end()) {
    waiting_.erase(waiting);
  }
  notifications_.push_back(std::move(posted));
  TrimTransientOverflow();
  return true;
}

std::size_t NotificationService::StickyShown() const {
  return static_cast<std::size_t>(std::ranges::count_if(notifications_, &Notification::sticky));
}

std::optional<std::size_t> NotificationService::LeastSeriousIdleSticky() const {
  std::optional<std::size_t> least;
  for (std::size_t i = notifications_.size(); i-- > 0;) {
    const Notification& row = notifications_[i];
    if (row.sticky && !row.hovered && !row.focused &&
        (!least.has_value() || row.tone < notifications_[*least].tone)) {
      least = i;
    }
  }
  return least;
}

void NotificationService::SendToWait(std::size_t index) {
  const auto row = notifications_.begin() + static_cast<std::ptrdiff_t>(index);
  waiting_.insert(waiting_.begin(), std::move(*row));
  notifications_.erase(row);
}

bool NotificationService::SettleSticky() {
  bool changed = false;
  while (StickyShown() > MaxSticky()) {
    const std::optional<std::size_t> least = LeastSeriousIdleSticky();
    if (!least.has_value()) {
      return changed;
    }
    SendToWait(*least);
    changed = true;
  }
  while (!waiting_.empty()) {
    const auto next = std::ranges::max_element(waiting_, {}, &Notification::tone);
    const bool full = StickyShown() == MaxSticky();
    const std::optional<std::size_t> least = full ? LeastSeriousIdleSticky() : std::nullopt;
    if (full && (!least.has_value() || notifications_[*least].tone >= next->tone)) {
      break;
    }
    Notification shown = std::move(*next);
    waiting_.erase(next);
    if (least.has_value()) {
      SendToWait(*least);
    }
    notifications_.push_back(std::move(shown));
    changed = true;
  }
  return changed;
}

void NotificationService::Dismiss(std::size_t index) {
  if (index < notifications_.size()) {
    notifications_.erase(notifications_.begin() + static_cast<std::ptrdiff_t>(index));
    SettleSticky();
  }
}

void NotificationService::Remember(const Notification& posted) {
  if (recent_.size() >= kRecentCapacity) {
    recent_.pop_front();
  }
  recent_.push_back(Posted{.seq = ++posted_seq_, .row = posted});
}

void NotificationService::TrimTransientOverflow() {
  std::size_t transient = 0;
  for (const Notification& existing : notifications_) {
    transient += existing.sticky ? 0 : 1;
  }
  for (auto it = notifications_.begin(); transient > MaxVisible() && it != notifications_.end();) {
    if (it->sticky) {
      ++it;
      continue;
    }
    it = notifications_.erase(it);
    --transient;
  }
}

bool NotificationService::DismissKey(std::string_view key) {
  if (key.empty()) {
    return false;
  }
  const auto match = std::find_if(notifications_.begin(), notifications_.end(),
                                  [key](const Notification& n) { return n.key == key; });
  if (match == notifications_.end()) {
    std::erase_if(waiting_, [key](const Notification& row) { return row.key == key; });
    return false;
  }
  Dismiss(static_cast<std::size_t>(match - notifications_.begin()));
  return true;
}

bool NotificationService::ExpireDue(std::uint64_t now_ms) {
  const std::size_t before = notifications_.size();
  notifications_.erase(
      std::remove_if(notifications_.begin(), notifications_.end(),
                     [now_ms](const Notification& notification) {
                       return !notification.sticky && !notification.hovered &&
                              !notification.focused && notification.expiry_ms <= now_ms;
                     }),
      notifications_.end());
  return notifications_.size() != before;
}

std::optional<std::uint64_t> NotificationService::NextExpiryDelayMs(std::uint64_t now_ms) const {
  std::optional<std::uint64_t> earliest;
  for (const Notification& notification : notifications_) {
    if (notification.sticky || notification.hovered || notification.focused) {
      continue;
    }
    earliest = earliest.has_value() ? std::min(*earliest, notification.expiry_ms)
                                    : notification.expiry_ms;
  }
  if (!earliest.has_value()) {
    return std::nullopt;
  }
  return *earliest <= now_ms ? 0 : *earliest - now_ms;
}

bool NotificationService::SetHovered(std::optional<std::size_t> index,
                                     std::optional<std::size_t> action,
                                     std::uint64_t now_ms) {
  bool changed = false;
  for (std::size_t i = 0; i < notifications_.size(); ++i) {
    Notification& notification = notifications_[i];
    const bool hovered = index.has_value() && *index == i;
    const std::optional<std::size_t> hovered_action =
        hovered && action.has_value() && *action < notification.actions.size() ? action
                                                                                : std::nullopt;
    if (notification.hovered && !hovered && !notification.sticky) {
      notification.expiry_ms =
          std::max(notification.expiry_ms, TransientExpiry(now_ms, HoverGraceMs()));
    }
    changed = changed || notification.hovered != hovered ||
              notification.hovered_action != hovered_action;
    notification.hovered = hovered;
    notification.hovered_action = hovered_action;
  }
  return changed;
}

std::optional<NotificationService::Action> NotificationService::TakeAction(std::size_t index,
                                                                           std::size_t action) {
  if (index >= notifications_.size() || action >= notifications_[index].actions.size()) {
    return std::nullopt;
  }
  Action taken = notifications_[index].actions[action];
  if (!taken.keep_open && !notifications_[index].sticky) {
    Dismiss(index);
  }
  return taken;
}

namespace {

std::optional<std::size_t> PrimaryAction(const NotificationService::Notification& row) {
  return row.actions.empty() ? std::nullopt
                             : std::optional<std::size_t>(row.actions.size() - 1);
}

}

bool NotificationService::Focus() {
  ClearFocus();
  if (notifications_.empty()) {
    return false;
  }
  Notification& newest = notifications_.back();
  newest.focused = true;
  newest.focused_action = PrimaryAction(newest);
  return true;
}

bool NotificationService::HasFocus() const {
  return std::any_of(notifications_.begin(), notifications_.end(),
                     [](const Notification& n) { return n.focused; });
}

void NotificationService::ClearFocus() {
  for (Notification& notification : notifications_) {
    notification.focused = false;
    notification.focused_action.reset();
  }
}

NotificationService::FocusKeyResult NotificationService::HandleFocusKey(FocusKey key) {
  const auto focused = std::find_if(notifications_.begin(), notifications_.end(),
                                    [](const Notification& n) { return n.focused; });
  if (focused == notifications_.end()) {
    return {};
  }
  const std::size_t index = static_cast<std::size_t>(focused - notifications_.begin());
  const auto move_to = [this](std::size_t from, std::size_t to) {
    notifications_[from].focused = false;
    notifications_[from].focused_action.reset();
    notifications_[to].focused = true;
    notifications_[to].focused_action = PrimaryAction(notifications_[to]);
  };
  Notification& row = *focused;
  const std::size_t button_count = row.actions.size();
  switch (key) {
    case FocusKey::Older:
      if (index == 0) {
        return {};
      }
      move_to(index, index - 1);
      return {.changed = true};
    case FocusKey::Newer:
      if (index + 1 >= notifications_.size()) {
        return {};
      }
      move_to(index, index + 1);
      return {.changed = true};
    case FocusKey::Previous:
    case FocusKey::Next: {
      if (button_count < 2 || !row.focused_action.has_value()) {
        return {};
      }
      const std::size_t current = *row.focused_action;
      row.focused_action = key == FocusKey::Next ? (current + 1) % button_count
                                                 : (current + button_count - 1) % button_count;
      return {.changed = true};
    }
    case FocusKey::Activate: {
      if (!row.focused_action.has_value()) {
        return {};
      }
      std::optional<Action> action = TakeAction(index, *row.focused_action);
      return {.changed = true, .action = std::move(action)};
    }
    case FocusKey::Close: {
      std::optional<Action> on_dismiss = DismissByUser(index);
      if (!notifications_.empty()) {
        Notification& next = notifications_[std::min(index, notifications_.size() - 1)];
        next.focused = true;
        next.focused_action = PrimaryAction(next);
      }
      return {.changed = true, .action = std::move(on_dismiss)};
    }
    case FocusKey::Leave:
      ClearFocus();
      return {.changed = true};
  }
  return {};
}

std::optional<std::size_t> NotificationService::FindRow(std::string_view key_or_index) const {
  if (key_or_index.empty()) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < notifications_.size(); ++i) {
    if (notifications_[i].key == key_or_index) {
      return i;
    }
  }
  const std::optional<std::size_t> index = util::ParseSize(key_or_index);
  if (index.has_value() && *index < notifications_.size()) {
    return index;
  }
  return std::nullopt;
}

std::optional<std::size_t> NotificationService::FindAction(std::size_t row,
                                                           std::string_view label_or_index) const {
  if (row >= notifications_.size() || label_or_index.empty()) {
    return std::nullopt;
  }
  const Actions& actions = notifications_[row].actions;
  for (std::size_t i = 0; i < actions.size(); ++i) {
    if (actions[i].label == label_or_index) {
      return i;
    }
  }
  for (std::size_t i = 0; i < actions.size(); ++i) {
    const std::string_view label = actions[i].label;
    if (label.size() == label_or_index.size() &&
        std::equal(label.begin(), label.end(), label_or_index.begin(), [](char a, char b) {
          return util::ToLowerAsciiChar(a) == util::ToLowerAsciiChar(b);
        })) {
      return i;
    }
  }
  const std::optional<std::size_t> index = util::ParseSize(label_or_index);
  if (index.has_value() && *index < actions.size()) {
    return index;
  }
  return std::nullopt;
}

}
