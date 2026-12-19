#pragma once

#include <cstddef>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::mobile {

inline void WipeBytes(char* data, std::size_t size) {
  volatile char* target = data;
  for (std::size_t i = 0; i < size; ++i) {
    target[i] = 0;
  }
}

class SecretBytes {
 public:
  SecretBytes() = default;
  explicit SecretBytes(std::string_view text) : bytes_(text.begin(), text.end()) { bytes_.push_back('\0'); }
  SecretBytes(const SecretBytes&) = delete;
  SecretBytes& operator=(const SecretBytes&) = delete;
  SecretBytes(SecretBytes&& other) noexcept : bytes_(std::move(other.bytes_)) {}
  SecretBytes& operator=(SecretBytes&& other) noexcept {
    if (this != &other) {
      Wipe();
      bytes_ = std::move(other.bytes_);
    }
    return *this;
  }
  ~SecretBytes() { Wipe(); }

  bool empty() const { return bytes_.size() <= 1; }
  const char* c_str() const { return bytes_.empty() ? "" : bytes_.data(); }
  std::string_view view() const { return bytes_.empty() ? std::string_view() : std::string_view(bytes_.data(), bytes_.size() - 1); }

 private:
  void Wipe() {
    WipeBytes(bytes_.data(), bytes_.size());
    bytes_.clear();
  }

  std::vector<char> bytes_;
};

}
