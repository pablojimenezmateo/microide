#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "util/LargeBlockPool.h"

namespace microide::util {

class OwnedText {
 public:
  OwnedText() = default;
  explicit OwnedText(std::string text) : string_(std::move(text)) {}
  explicit OwnedText(LargeVector<char> bytes) : bytes_(std::move(bytes)), pooled_(true) {}
  OwnedText(const OwnedText&) = delete;
  OwnedText& operator=(const OwnedText&) = delete;
  OwnedText(OwnedText&&) noexcept = default;
  OwnedText& operator=(OwnedText&&) noexcept = default;

  std::string_view view() const {
    return pooled_ ? std::string_view(bytes_.data(), bytes_.size()) : std::string_view(string_);
  }
  operator std::string_view() const { return view(); }  // NOLINT(google-explicit-constructor): a text reads as its bytes
  std::size_t size() const { return view().size(); }
  std::size_t capacity() const { return pooled_ ? bytes_.capacity() : string_.capacity(); }
  bool empty() const { return view().empty(); }
  bool starts_with(std::string_view prefix) const { return view().starts_with(prefix); }
  friend bool operator==(const OwnedText& text, std::string_view other) { return text.view() == other; }

 private:
  std::string string_;
  LargeVector<char> bytes_;
  bool pooled_ = false;
};

}
