#pragma once

#include "architecture/ArchitectureRuleHelpers.h"

#include <cstddef>
#include <filesystem>
#include <vector>

namespace microide::tests::architecture {

inline constexpr std::size_t kMaxChromeSizeLiterals = 60;

std::size_t CountChromeSizeLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where);
RuleResult CheckChromeSizeConstantsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap);
RuleResult CheckChromeSizeConstantsRatchetDown(const std::filesystem::path& repo_root);

inline constexpr std::size_t kMaxInlineOffGridSpacings = 103;

std::size_t CountInlineOffGridSpacings(const std::filesystem::path& repo_root, std::vector<Violation>* where);
RuleResult CheckInlineSpacingRatchetsDownAtCap(const std::filesystem::path& repo_root, std::size_t cap);
RuleResult CheckInlineSpacingRatchetsDown(const std::filesystem::path& repo_root);

inline constexpr std::size_t kMaxChromeColorLiterals = 7;

std::size_t CountChromeColorLiterals(const std::filesystem::path& repo_root, std::vector<Violation>* where);
RuleResult CheckChromeColorLiteralsRatchetDownAtCap(const std::filesystem::path& repo_root, std::size_t cap);
RuleResult CheckChromeColorLiteralsRatchetDown(const std::filesystem::path& repo_root);


RuleResult CheckNoBorderedButtons(const std::filesystem::path& repo_root);

inline constexpr std::size_t kMaxLegacyEmptyRowSites = 3;

std::size_t CountLegacyEmptyRowSites(const std::filesystem::path& repo_root, std::vector<Violation>* where);
RuleResult CheckEmptyRowsGoThroughEmptyStateRowAtCap(const std::filesystem::path& repo_root, std::size_t cap);
RuleResult CheckEmptyRowsGoThroughEmptyStateRow(const std::filesystem::path& repo_root);

RuleResult CheckMarksAreDrawnNotTyped(const std::filesystem::path& repo_root);

RuleResult CheckHeaderActionsUseToolbarLayout(const std::filesystem::path& repo_root);

RuleResult CheckBannersPaintThroughTheBannerStrip(const std::filesystem::path& repo_root);

const std::vector<NamedRule>& DesignSystemArchitectureRuleList();

void RunDesignSystemRuleFixtures();

}
