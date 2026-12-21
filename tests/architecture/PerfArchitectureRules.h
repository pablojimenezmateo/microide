#pragma once

#include "architecture/ArchitectureRuleHelpers.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {

struct PerfScenarioSite {
  std::string name;
  bool baseline_gated = true;
  std::size_t line = 0;
};

struct PerfScenarioScan {
  std::vector<PerfScenarioSite> scenarios;
  std::vector<std::size_t> unnamed_lines;
};

PerfScenarioScan ScanPerfScenarios(const std::string& text);

RuleResult CheckEveryGatedPerfScenarioHasABaseline(const std::filesystem::path& repo_root);

}
