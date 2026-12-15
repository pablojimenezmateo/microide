#include "render/ThemeCatalog.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "platform/AppDirectories.h"
#include "render/BuiltinThemeText.h"
#include "render/ThemeGate.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

namespace microide::render {

namespace {

constexpr std::string_view kThemeExtension = ".theme";
constexpr std::uintmax_t kMaxThemeFileBytes = 64 * 1024;

constexpr std::string_view kLegacyLightThemes[] = {"bubblegum", "dukelight-tc", "sunny-day"};
constexpr std::string_view kLegacyDarkThemes[] = {
    "default",       "atom-dark",  "cmc-16",      "cmc-tc",     "darcula",  "dracula-tc",
    "dukedark-tc",   "dukeubuntu-tc", "geany",    "gotham",     "gruvbox",  "gruvbox-tc",
    "material-tc",   "microide-classic-dark",     "monokai-dark", "monokai", "one-dark",
    "railscast",     "simple",     "solarized",   "solarized-tc", "twilight", "zenburn",
};

struct UserThemeFile {
  std::string id;
  std::filesystem::path path;
};

std::vector<UserThemeFile> ListUserThemeFiles(const std::filesystem::path& directory) {
  std::vector<UserThemeFile> files;
  if (directory.empty()) {
    return files;
  }
  std::error_code error;
  for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
    const std::filesystem::path& path = it->path();
    std::error_code status_error;
    if (path.extension() != kThemeExtension || !it->is_regular_file(status_error) || status_error) {
      continue;
    }
    files.push_back(UserThemeFile{.id = path.stem().string(), .path = path});
  }
  std::sort(files.begin(), files.end(), [](const UserThemeFile& a, const UserThemeFile& b) { return a.id < b.id; });
  return files;
}

std::optional<std::string> ReadUserThemeText(const std::filesystem::path& path, std::string* reason) {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(path, error);
  if (error) {
    *reason = "cannot be read";
    return std::nullopt;
  }
  if (size > kMaxThemeFileBytes) {
    *reason = "is larger than 64 KiB";
    return std::nullopt;
  }
  std::optional<std::string> text = util::ReadTextFile(path);
  if (!text.has_value()) {
    *reason = "cannot be read";
  }
  return text;
}

ThemePolarity PolarityOrDark(std::string_view text) {
  return ReadThemeFilePolarity(text).value_or(ThemePolarity::Dark);
}

}

ThemeCatalog ThemeCatalog::Build(const std::filesystem::path& user_directory) {
  ThemeCatalog catalog;
  for (const BuiltinThemeText& builtin : BuiltinThemeTexts()) {
    std::string reason;
    if (std::optional<ThemeDefinition> definition = ParseThemeFile(builtin.text, &reason)) {
      catalog.entries_.push_back(ThemeEntry{.id = std::string(builtin.id), .definition = std::move(*definition), .file = {}});
    } else {
      catalog.refusals_.push_back(ThemeRefusal{
          .id = std::string(builtin.id), .file = {}, .reason = std::move(reason), .polarity = PolarityOrDark(builtin.text)});
    }
  }
  const std::size_t builtin_count = catalog.entries_.size();
  std::vector<ThemeEntry> user_entries;
  for (UserThemeFile& file : ListUserThemeFiles(user_directory)) {
    std::string reason;
    std::optional<std::string> text = ReadUserThemeText(file.path, &reason);
    std::optional<ThemeDefinition> definition;
    if (text.has_value()) {
      definition = ParseThemeFile(*text, &reason);
    }
    if (!definition.has_value()) {
      catalog.refusals_.push_back(ThemeRefusal{.id = std::move(file.id),
                                               .file = std::move(file.path),
                                               .reason = std::move(reason),
                                               .polarity = text.has_value() ? PolarityOrDark(*text) : ThemePolarity::Dark});
      continue;
    }
    std::vector<ThemeGateFailure> warnings = CheckThemeGate(*definition);
    ThemeEntry entry{.id = std::move(file.id),
                     .definition = std::move(*definition),
                     .file = std::move(file.path),
                     .contrast_warnings = std::move(warnings)};
    const auto builtin_end = catalog.entries_.begin() + static_cast<std::ptrdiff_t>(builtin_count);
    if (const auto same = std::find_if(catalog.entries_.begin(), builtin_end,
                                       [&](const ThemeEntry& builtin) { return builtin.id == entry.id; });
        same != builtin_end) {
      *same = std::move(entry);
    } else {
      user_entries.push_back(std::move(entry));
    }
  }
  std::sort(user_entries.begin(), user_entries.end(), ComesBeforeInThemeList);
  std::move(user_entries.begin(), user_entries.end(), std::back_inserter(catalog.entries_));
  return catalog;
}

const ThemeEntry* ThemeCatalog::Find(std::string_view id) const {
  const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const ThemeEntry& entry) { return entry.id == id; });
  return it == entries_.end() ? nullptr : &*it;
}

const ThemeRefusal* ThemeCatalog::FindRefusal(std::string_view id) const {
  const auto it =
      std::find_if(refusals_.begin(), refusals_.end(), [&](const ThemeRefusal& refusal) { return refusal.id == id; });
  return it == refusals_.end() ? nullptr : &*it;
}

const ThemeEntry& ThemeCatalog::FallbackFor(ThemePolarity polarity) const {
  for (const BuiltinThemeText& builtin : BuiltinThemeTexts()) {
    if (const ThemeEntry* entry = Find(builtin.id); entry != nullptr && entry->definition.polarity == polarity) {
      return *entry;
    }
  }
  if (const ThemeEntry* entry = Find(IsLightPolarity(polarity) ? "light" : "dark")) {
    return *entry;
  }
  return entries_.front();
}

bool ComesBeforeInThemeList(const ThemeEntry& a, const ThemeEntry& b) {
  const std::string left = util::ToLowerAscii(a.definition.display_name);
  const std::string right = util::ToLowerAscii(b.definition.display_name);
  return left != right ? left < right : a.id < b.id;
}

const ThemeEntry& ThemeCatalog::Resolve(std::string_view requested) const {
  if (const ThemeEntry* entry = Find(requested)) {
    return *entry;
  }
  if (const ThemeRefusal* refusal = FindRefusal(requested)) {
    return FallbackFor(refusal->polarity);
  }
  if (const std::string_view legacy = LegacyThemeId(requested); !legacy.empty()) {
    if (const ThemeEntry* entry = Find(legacy)) {
      return *entry;
    }
  }
  return FallbackFor(ThemePolarity::Dark);
}

std::filesystem::path UserThemeDirectory() {
  const std::filesystem::path config = platform::ResolveAppDirectory(platform::UserDirectoryKind::Config, "microide");
  return config.empty() ? config : config / "themes";
}

std::string_view LegacyThemeId(std::string_view name) {
  const auto in = [&](std::span<const std::string_view> names) {
    return std::find(names.begin(), names.end(), name) != names.end();
  };
  if (in(kLegacyLightThemes)) {
    return "light";
  }
  if (in(kLegacyDarkThemes)) {
    return kDefaultThemeId;
  }
  return {};
}

std::string DescribeContrastWarnings(const ThemeEntry& entry) {
  const std::size_t count = entry.contrast_warnings.size();
  if (count == 0) {
    return {};
  }
  return entry.file.filename().string() + ": " + std::to_string(count) +
         (count == 1 ? " contrast warning: " : " contrast warnings, first: ") +
         DescribeThemeGateFailure(entry.contrast_warnings.front());
}

std::vector<std::string> ContrastWarningLines(const ThemeEntry& entry) {
  std::vector<std::string> lines;
  lines.reserve(entry.contrast_warnings.size());
  const std::string file = entry.file.filename().string();
  for (const ThemeGateFailure& failure : entry.contrast_warnings) {
    lines.push_back(file + ": " + DescribeThemeGateFailure(failure));
  }
  return lines;
}

std::string DescribeThemeRefusal(const ThemeRefusal& refusal) {
  const std::string where = refusal.file.empty() ? "built-in theme " + refusal.id : refusal.file.filename().string();
  return "Theme not loaded: " + where + ": " + refusal.reason;
}

}
