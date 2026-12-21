#pragma once

#include <string>
#include <vector>

namespace microide::tests {

inline std::string JoinArgv(const std::vector<std::string>& argv) {
  std::string line;
  for (const std::string& word : argv) {
    if (!line.empty()) {
      line += ' ';
    }
    line += word;
  }
  return line;
}

}
