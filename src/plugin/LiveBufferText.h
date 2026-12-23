#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace microide::plugin {

struct OpenBufferRevision {
  std::filesystem::path path;
  std::uint64_t content_revision = 0;
};

class LiveBufferText {
 public:
  explicit LiveBufferText(std::function<std::string()> serialize)
      : serialize_(std::move(serialize)) {}

  static std::shared_ptr<const LiveBufferText> Ready(std::string text) {
    auto ready = std::make_shared<LiveBufferText>(nullptr);
    ready->text_ = std::make_shared<const std::string>(std::move(text));
    std::call_once(ready->once_, [] {});
    return ready;
  }

  const std::shared_ptr<const std::string>& Text() const {
    std::call_once(once_, [this] {
      text_ = std::make_shared<const std::string>(serialize_());
      serialize_ = nullptr;
    });
    return text_;
  }

 private:
  mutable std::once_flag once_;
  mutable std::function<std::string()> serialize_;
  mutable std::shared_ptr<const std::string> text_;
};

}
