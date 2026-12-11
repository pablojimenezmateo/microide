#pragma once

#include "architecture/ArchitectureRuleHelpers.h"

#include <cstddef>
#include <filesystem>
#include <vector>

namespace microide::tests::architecture {

inline constexpr std::size_t kMaxChromeSizeLiterals = 151;

std::size_t CountChromeSizeLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where);
RuleResult CheckChromeSizeConstantsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap);
RuleResult CheckChromeSizeConstantsRatchetDown(const std::filesystem::path& repo_root);

void RunDesignSystemRuleFixtures();

}
