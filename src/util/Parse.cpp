#include "util/Parse.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>

namespace microide::util {

namespace {

template <typename T>
std::optional<T> ParseExact(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  T value{};
  const char* begin = text.data();
  const char* end = text.data() + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

bool MagnitudeBelowOne(std::string_view text) {
  if (!text.empty() && text.front() == '-') {
    text.remove_prefix(1);
  }
  const std::size_t exponent_at = text.find_first_of("eE");
  const std::string_view mantissa = text.substr(0, exponent_at);
  const std::size_t point = std::min(mantissa.find('.'), mantissa.size());
  const std::size_t first_digit = mantissa.find_first_of("123456789");
  if (first_digit == std::string_view::npos) {
    return true;
  }
  std::int64_t magnitude = first_digit < point ? static_cast<std::int64_t>(point - first_digit) - 1
                                               : -static_cast<std::int64_t>(first_digit - point);
  if (exponent_at == std::string_view::npos) {
    return magnitude < 0;
  }
  std::string_view exponent_text = text.substr(exponent_at + 1);
  const bool negative = !exponent_text.empty() && exponent_text.front() == '-';
  if (!exponent_text.empty() && (exponent_text.front() == '-' || exponent_text.front() == '+')) {
    exponent_text.remove_prefix(1);
  }
  constexpr std::int64_t kBeyondAnyMantissa = std::int64_t{1} << 40;
  std::int64_t exponent = 0;
  const auto [ptr, ec] =
      std::from_chars(exponent_text.data(), exponent_text.data() + exponent_text.size(), exponent);
  if (ec == std::errc::result_out_of_range || exponent > kBeyondAnyMantissa) {
    return negative;
  }
  magnitude += negative ? -exponent : exponent;
  return magnitude < 0;
}

template <typename T>
std::optional<T> ParseRealExact(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  const char* const begin = text.data();
  const char* const end = begin + text.size();

  T value{};
  const auto [ptr, ec] = std::from_chars(begin, end, value, std::chars_format::general);
  if (ptr != end) {
    return std::nullopt;
  }
  if (ec == std::errc::result_out_of_range) {
    if (!MagnitudeBelowOne(text)) {
      return std::nullopt;
    }
    value = text.front() == '-' ? -T{} : T{};
  } else if (ec != std::errc{}) {
    return std::nullopt;
  }
  if (!std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

}

std::optional<int> ParseInt(std::string_view text) {
  return ParseExact<int>(text);
}

std::optional<std::int64_t> ParseInt64(std::string_view text) {
  return ParseExact<std::int64_t>(text);
}

std::optional<std::size_t> ParseSize(std::string_view text) {
  return ParseExact<std::size_t>(text);
}

std::optional<float> ParseFloat(std::string_view text) {
  return ParseRealExact<float>(text);
}

std::optional<double> ParseDouble(std::string_view text) {
  return ParseRealExact<double>(text);
}

int ParseIntOr(const std::optional<std::string>& text, int fallback) {
  return text.has_value() ? ParseInt(*text).value_or(fallback) : fallback;
}

}
