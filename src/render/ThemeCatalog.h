#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "render/ThemeFile.h"
#include "render/ThemeGate.h"

namespace microide::render {

struct ThemeEntry {
  std::string id;
  ThemeDefinition definition;
  std::filesystem::path file;
  std::vector<ThemeGateFailure> contrast_warnings;
};

struct ThemeRefusal {
  std::string id;
  std::filesystem::path file;
  std::string reason;
  ThemePolarity polarity = ThemePolarity::Dark;
};

bool ComesBeforeInThemeList(const ThemeEntry& a, const ThemeEntry& b);

class ThemeCatalog {
 public:
  static ThemeCatalog Build(const std::filesystem::path& user_directory);

  std::span<const ThemeEntry> Entries() const { return entries_; }
  std::span<const ThemeRefusal> Refusals() const { return refusals_; }
  const ThemeEntry* Find(std::string_view id) const;
  const ThemeRefusal* FindRefusal(std::string_view id) const;
  const ThemeEntry& Resolve(std::string_view requested) const;
  const ThemeEntry& FallbackFor(ThemePolarity polarity) const;

 private:
  std::vector<ThemeEntry> entries_;
  std::vector<ThemeRefusal> refusals_;
};

std::filesystem::path UserThemeDirectory();
std::string_view LegacyThemeId(std::string_view name);
std::string DescribeThemeRefusal(const ThemeRefusal& refusal);
std::string DescribeContrastWarnings(const ThemeEntry& entry);
std::vector<std::string> ContrastWarningLines(const ThemeEntry& entry);

}
