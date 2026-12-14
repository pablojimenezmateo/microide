#pragma once

#include <ctime>
#include <string>
#include <string_view>

namespace microide::server {

inline std::string TimestampedLogLine(std::string_view message, std::time_t now) {
  std::tm local{};
  localtime_r(&now, &local);
  char stamp[32];
  const std::size_t stamp_size = std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S ", &local);
  std::string line;
  line.reserve(stamp_size + message.size() + 1);
  line.append(stamp, stamp_size);
  line.append(message);
  line.push_back('\n');
  return line;
}

}
