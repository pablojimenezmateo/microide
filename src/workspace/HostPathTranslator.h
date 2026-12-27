#pragma once

#include <memory>
#include <utility>

#include "platform/ProcessLauncher.h"
#include "util/JsonValue.h"

namespace microide::workspace {

class HostPathTranslator {
 public:
  HostPathTranslator() = default;
  explicit HostPathTranslator(std::shared_ptr<const platform::ProcessLauncher> launcher)
      : launcher_(launcher->is_local() ? nullptr : std::move(launcher)) {}

  bool active() const { return launcher_ != nullptr; }

  void ToHost(util::JsonValue& message) const;
  void FromHost(util::JsonValue& message) const;

 private:
  enum class Direction { kToHost, kFromHost };
  void Walk(util::JsonValue& value, Direction direction) const;
  void TranslateUri(std::string& uri, Direction direction) const;
  void TranslatePath(std::string& path, Direction direction) const;

  std::shared_ptr<const platform::ProcessLauncher> launcher_;
};

}
