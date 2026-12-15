#pragma once

#include <cstddef>
#include <string_view>

namespace microide::util {

class StaticText {
 public:
  constexpr StaticText() = default;
  template <std::size_t N>
  consteval StaticText(const char (&text)[N]) : view_(text) {}
  consteval explicit StaticText(std::string_view text) : view_(text) {}

  constexpr operator std::string_view() const { return view_; }
  constexpr std::string_view view() const { return view_; }
  constexpr bool empty() const { return view_.empty(); }

 private:
  std::string_view view_;
};

}
