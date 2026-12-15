#pragma once

#include <string>
#include <vector>

#include "render/ThemeFile.h"

namespace microide::render {

struct ThemeGateFailure {
  std::string pair;
  float ratio = 0.0f;
  float minimum = 0.0f;
};

std::vector<ThemeGateFailure> CheckThemeGate(const ThemeDefinition& definition);

std::string DescribeThemeGateFailure(const ThemeGateFailure& failure);

}
