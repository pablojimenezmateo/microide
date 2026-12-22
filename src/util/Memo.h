#pragma once

#include <optional>
#include <utility>

namespace microide::util {

template <typename Key, typename Value>
class Memo {
 public:
  template <typename KeyView, typename Fill>
  const Value& Get(const KeyView& key, Fill&& fill) {
    if (!key_.has_value() || *key_ != key) {
      key_.reset();
      std::forward<Fill>(fill)(value_);
      key_.emplace(key);
    }
    return value_;
  }

  void Reset() { key_.reset(); }

 private:
  std::optional<Key> key_;
  Value value_{};
};

}
