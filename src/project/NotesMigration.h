#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace microide::project::notes {

inline constexpr std::string_view kLegacyGeneralFolder = "general";
inline constexpr std::string_view kLegacyProjectsFolder = "projects";
inline constexpr std::string_view kMigratedGeneralFolder = "General";

struct LegacyFolderMove {
  std::string from;
  std::string to;

  bool operator==(const LegacyFolderMove&) const = default;
};

[[nodiscard]] bool IsLegacyProjectKey(std::string_view name);
[[nodiscard]] std::string LegacyProjectKeyName(std::string_view project_key);
[[nodiscard]] bool HasLegacyLayout(const std::filesystem::path& notes_root);
bool HasLegacyProjects(const std::filesystem::path& notes_root);

using ProjectLabelOfKey = std::function<std::string(std::string_view project_key)>;
[[nodiscard]] std::vector<LegacyFolderMove> PlanLegacyMigration(const std::filesystem::path& notes_root,
                                                                const ProjectLabelOfKey& label_of_key);

struct LegacyMigrationOutcome {
  bool complete = false;
  std::vector<std::string> left_behind;
  std::error_code error;
};
[[nodiscard]] LegacyMigrationOutcome ApplyLegacyMigration(const std::filesystem::path& notes_root,
                                                          const std::vector<LegacyFolderMove>& moves);

[[nodiscard]] bool IsSafeLegacyMove(const LegacyFolderMove& move);
[[nodiscard]] std::optional<std::string> MapLegacyRelativePath(std::string_view relative,
                                                               const std::vector<LegacyFolderMove>& moves);
[[nodiscard]] std::optional<std::filesystem::path> MapLegacyNotePath(const std::filesystem::path& path,
                                                                     const std::filesystem::path& notes_root,
                                                                     const std::vector<LegacyFolderMove>& moves);

}
