#include "project/NotesMigration.h"

#include <algorithm>
#include <cerrno>
#include <set>
#include <utility>

#include "project/NotesLibrary.h"
#include "util/CrashPoint.h"
#include "util/PathMatch.h"

namespace microide::project::notes {

namespace {

constexpr std::size_t kKeyHashDigits = 16;
constexpr std::string_view kFallbackFolderName = "Project";

bool IsLowerHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

bool IsRealDirectory(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::symlink_status(path, error).type() == std::filesystem::file_type::directory;
}

bool Exists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::symlink_status(path, error).type() != std::filesystem::file_type::not_found && !error;
}

std::vector<std::string> VisibleChildren(const std::filesystem::path& folder) {
  std::vector<std::string> names;
  std::error_code error;
  std::filesystem::directory_iterator it(folder, error);
  for (const std::filesystem::directory_iterator end; !error && it != end; it.increment(error)) {
    std::string name = it->path().filename().string();
    if (!name.starts_with('.')) {
      names.push_back(std::move(name));
    }
  }
  std::ranges::sort(names);
  return names;
}

std::set<std::string, std::less<>> TakenRootNames(const std::filesystem::path& notes_root) {
  std::set<std::string, std::less<>> taken;
  std::error_code error;
  std::filesystem::directory_iterator it(notes_root, error);
  for (const std::filesystem::directory_iterator end; !error && it != end; it.increment(error)) {
    const std::string name = it->path().filename().string();
    taken.insert(name);
    if (IsNoteFileName(name)) {
      taken.insert(it->path().stem().string());
    }
  }
  return taken;
}

std::string AsFolderName(std::string_view label) {
  std::string name;
  for (const char c : label) {
    const auto byte = static_cast<unsigned char>(c);
    name.push_back(c == '/' || byte < 0x20 || byte == 0x7f ? '-' : c);
  }
  const std::size_t visible = name.find_first_not_of('.');
  return visible == std::string::npos ? std::string() : name.substr(visible);
}

std::string FreeName(std::string base, std::set<std::string, std::less<>>& taken) {
  const auto usable = [&taken](const std::string& name) {
    return IsNotesFolderName(name) && !taken.contains(name);
  };
  std::string name = base;
  for (int n = 2; !usable(name); ++n) {
    name = base + " " + std::to_string(n);
  }
  taken.insert(name);
  return name;
}

bool IsSafeComponent(std::string_view component) {
  return !component.empty() && component != "." && component != ".." &&
         component.find_first_of(std::string_view("/\0", 2)) == std::string_view::npos;
}

}

bool IsLegacyProjectKey(std::string_view name) {
  const std::size_t dash = name.rfind('-');
  if (dash == std::string_view::npos || dash == 0 || name.size() - dash - 1 != kKeyHashDigits) {
    return false;
  }
  return std::ranges::all_of(name.substr(dash + 1), IsLowerHex);
}

std::string LegacyProjectKeyName(std::string_view project_key) {
  const std::size_t dash = project_key.rfind('-');
  return std::string(dash == std::string_view::npos || dash == 0 ? project_key : project_key.substr(0, dash));
}

bool HasLegacyLayout(const std::filesystem::path& notes_root) {
  return IsRealDirectory(notes_root / kLegacyGeneralFolder) || HasLegacyProjects(notes_root);
}

bool HasLegacyProjects(const std::filesystem::path& notes_root) {
  const std::filesystem::path projects = notes_root / kLegacyProjectsFolder;
  if (!IsRealDirectory(projects)) {
    return false;
  }
  const std::vector<std::string> children = VisibleChildren(projects);
  return !children.empty() && std::ranges::all_of(children, [&projects](const std::string& child) {
    return IsLegacyProjectKey(child) && IsRealDirectory(projects / child);
  });
}

std::vector<LegacyFolderMove> PlanLegacyMigration(const std::filesystem::path& notes_root,
                                                  const ProjectLabelOfKey& label_of_key) {
  std::vector<LegacyFolderMove> moves;
  if (!HasLegacyLayout(notes_root)) {
    return moves;
  }
  std::set<std::string, std::less<>> taken = TakenRootNames(notes_root);
  if (IsRealDirectory(notes_root / kLegacyGeneralFolder)) {
    moves.push_back(LegacyFolderMove{.from = std::string(kLegacyGeneralFolder),
                                     .to = FreeName(std::string(kMigratedGeneralFolder), taken)});
  }
  const std::filesystem::path projects = notes_root / kLegacyProjectsFolder;
  if (!IsRealDirectory(projects)) {
    return moves;
  }
  for (const std::string& key : VisibleChildren(projects)) {
    if (!IsLegacyProjectKey(key) || !IsRealDirectory(projects / key)) {
      continue;
    }
    std::string label = AsFolderName(label_of_key ? label_of_key(key) : std::string());
    if (label.empty()) {
      label = AsFolderName(LegacyProjectKeyName(key));
    }
    if (label.empty()) {
      label = std::string(kFallbackFolderName);
    }
    moves.push_back(LegacyFolderMove{.from = std::string(kLegacyProjectsFolder) + "/" + key,
                                     .to = FreeName(std::move(label), taken)});
  }
  return moves;
}

LegacyMigrationOutcome ApplyLegacyMigration(const std::filesystem::path& notes_root,
                                            const std::vector<LegacyFolderMove>& moves) {
  LegacyMigrationOutcome outcome;
  for (const LegacyFolderMove& move : moves) {
    if (!IsSafeLegacyMove(move)) {
      outcome.left_behind.push_back(move.from);
      continue;
    }
    const std::filesystem::path from = notes_root / move.from;
    const std::filesystem::path to = notes_root / move.to;
    if (!IsRealDirectory(from)) {
      continue;
    }
    if (Exists(to)) {
      outcome.left_behind.push_back(move.from);
      continue;
    }
    if (!RenameEntryExclusive(from, to, &outcome.error)) {
      return outcome;
    }
    if (const int code = util::FaultPoint("notes.migration-step", move.to); code != 0) {
      outcome.error = std::error_code(code, std::generic_category());
      return outcome;
    }
  }
  const std::filesystem::path projects = notes_root / kLegacyProjectsFolder;
  if (IsRealDirectory(projects) && outcome.left_behind.empty()) {
    std::error_code ignored;
    std::filesystem::remove(projects, ignored);
  }
  outcome.complete = outcome.left_behind.empty();
  return outcome;
}

bool IsSafeLegacyMove(const LegacyFolderMove& move) {
  if (!IsNotesFolderName(move.to) || !IsSafeComponent(move.to)) {
    return false;
  }
  if (move.from == kLegacyGeneralFolder) {
    return true;
  }
  const std::string_view from = move.from;
  const std::string prefix = std::string(kLegacyProjectsFolder) + "/";
  return from.starts_with(prefix) && IsSafeComponent(from.substr(prefix.size()));
}

std::optional<std::string> MapLegacyRelativePath(std::string_view relative,
                                                 const std::vector<LegacyFolderMove>& moves) {
  for (const LegacyFolderMove& move : moves) {
    if (relative == move.from) {
      return move.to;
    }
    if (relative.size() > move.from.size() && relative.starts_with(move.from) && relative[move.from.size()] == '/') {
      return move.to + std::string(relative.substr(move.from.size()));
    }
  }
  return std::nullopt;
}

std::optional<std::filesystem::path> MapLegacyNotePath(const std::filesystem::path& path,
                                                       const std::filesystem::path& notes_root,
                                                       const std::vector<LegacyFolderMove>& moves) {
  if (moves.empty() || notes_root.empty() || !path.is_absolute()) {
    return std::nullopt;
  }
  const std::filesystem::path relative = path.lexically_normal().lexically_relative(notes_root.lexically_normal());
  const std::string text = relative.generic_string();
  if (text.empty() || text == "." || util::RelativePathClimbsOut(relative)) {
    return std::nullopt;
  }
  const std::optional<std::string> mapped = MapLegacyRelativePath(text, moves);
  if (!mapped.has_value()) {
    return std::nullopt;
  }
  return notes_root / *mapped;
}

}
