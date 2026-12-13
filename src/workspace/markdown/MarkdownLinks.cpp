#include "workspace/markdown/MarkdownLinks.h"

#include <algorithm>
#include <array>
#include <system_error>

#include "util/Hex.h"
#include "util/Parse.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/markdown/MarkdownLayout.h"

namespace microide::workspace {

namespace {

constexpr std::size_t kTextSniffBytes = 64u * 1024;
constexpr std::array<std::string_view, 3> kWebPrefixes = {"http://", "https://", "mailto:"};
constexpr std::array<std::string_view, 14> kLauncherExtensions = {
    ".desktop", ".appimage", ".exe", ".msi", ".com", ".bat", ".cmd", ".scr",
    ".jar", ".run", ".deb", ".rpm", ".flatpakref", ".snap"};

bool StartsWithFolded(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         std::equal(prefix.begin(), prefix.end(), text.begin(),
                    [](char p, char c) { return p == util::ToLowerAsciiChar(c); });
}

bool AllDigits(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<int> PositiveNumber(std::string_view text) {
  if (!AllDigits(text)) {
    return std::nullopt;
  }
  const std::optional<int> value = util::ParseInt(text);
  return value.has_value() && *value > 0 ? value : std::nullopt;
}

void TakeLineSuffix(std::string_view& path, MarkdownLinkTarget& target) {
  const std::size_t last = path.rfind(':');
  if (last == std::string_view::npos) {
    return;
  }
  const std::optional<int> tail = PositiveNumber(path.substr(last + 1));
  if (!tail.has_value()) {
    return;
  }
  const std::string_view head = path.substr(0, last);
  const std::size_t previous = head.rfind(':');
  if (previous != std::string_view::npos) {
    if (const std::optional<int> line = PositiveNumber(head.substr(previous + 1)); line.has_value()) {
      target.line = *line;
      target.column = *tail;
      path = head.substr(0, previous);
      return;
    }
  }
  target.line = *tail;
  path = head;
}

bool IsTextFile(const std::filesystem::path& path) {
  return util::SniffTextFile(path, kTextSniffBytes) == util::TextFileReadStatus::Ok;
}

bool StartsAProgram(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::perms perms = std::filesystem::status(path, error).permissions();
  constexpr std::filesystem::perms kAnyExecute =
      std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec;
  if (error || (perms & kAnyExecute) != std::filesystem::perms::none) {
    return true;
  }
  const std::string extension = path.extension().string();
  return std::any_of(kLauncherExtensions.begin(), kLauncherExtensions.end(),
                     [&](std::string_view launcher) { return StartsWithFolded(extension, launcher) && extension.size() == launcher.size(); });
}

bool Exists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(path, error) && !error;
}

std::string_view TreeName(MarkdownTreeKind tree) {
  switch (tree) {
    case MarkdownTreeKind::Notes:
      return "the notes";
    case MarkdownTreeKind::Project:
      return "the project";
    case MarkdownTreeKind::Folder:
      break;
  }
  return "the document's folder";
}

}

MarkdownLinkTarget ClassifyMarkdownLink(std::string_view destination) {
  MarkdownLinkTarget target;
  if (destination.empty()) {
    return target;
  }
  for (const std::string_view prefix : kWebPrefixes) {
    if (StartsWithFolded(destination, prefix)) {
      return MarkdownLinkTarget{.kind = MarkdownLinkKind::Web, .text = std::string(destination)};
    }
  }
  if (destination.front() == '#') {
    return MarkdownLinkTarget{.kind = MarkdownLinkKind::Heading,
                              .text = util::Utf8CaseFold(util::PercentDecode(destination.substr(1)))};
  }
  std::string_view path = destination;
  if (const std::size_t hash = path.find('#'); hash != std::string_view::npos) {
    const std::string_view fragment = path.substr(hash + 1);
    if (fragment.size() > 1 && fragment.front() == 'L') {
      target.line = PositiveNumber(fragment.substr(1)).value_or(0);
    }
    path = path.substr(0, hash);
  }
  path = path.substr(0, path.find('?'));
  if (target.line == 0) {
    TakeLineSuffix(path, target);
  }
  if (path.empty() || HasUriScheme(path)) {
    return MarkdownLinkTarget{};
  }
  target.kind = MarkdownLinkKind::File;
  target.text = util::PercentDecode(path);
  return target;
}

MarkdownFileLink ResolveMarkdownFileLink(std::string_view relative, const std::filesystem::path& document,
                                         const MarkdownScope& scope) {
  const std::filesystem::path name{std::string(relative)};
  std::optional<std::filesystem::path> path = ResolveInTree(name, document.parent_path(), scope.tree);
  if (!path.has_value()) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Outside};
  }
  std::filesystem::path tree = scope.tree;
  if (scope.local && !Exists(*path) && !scope.project_root.empty()) {
    if (std::optional<std::filesystem::path> in_project = ResolveInTree(name, scope.project_root, scope.project_root);
        in_project.has_value() && Exists(*in_project)) {
      path = std::move(in_project);
      tree = scope.project_root;
    }
  }
  if (!scope.local) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Text, .path = std::move(*path)};
  }
  if (!Exists(*path)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::NotFound, .path = std::move(*path)};
  }
  if (!StaysInTreeOnDisk(*path, tree)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Outside};
  }
  if (IsTextFile(*path)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Text, .path = std::move(*path)};
  }
  const MarkdownFileLinkKind kind = StartsAProgram(*path) ? MarkdownFileLinkKind::Program : MarkdownFileLinkKind::Other;
  return MarkdownFileLink{.kind = kind, .path = std::move(*path)};
}

std::optional<std::uint32_t> FindMarkdownHeading(const MarkdownDocument& doc, std::string_view slug) {
  std::vector<std::pair<std::string, int>> seen;
  for (std::uint32_t b = 0; b < doc.blocks.size(); ++b) {
    if (doc.blocks[b].kind != MarkdownBlockKind::Heading) {
      continue;
    }
    std::string own = MarkdownHeadingSlug(doc.BlockText(doc.blocks[b]));
    const auto earlier = std::find_if(seen.begin(), seen.end(), [&](const auto& entry) { return entry.first == own; });
    std::string unique = own;
    if (earlier != seen.end()) {
      unique += "-" + std::to_string(++earlier->second);
    } else {
      seen.emplace_back(own, 0);
    }
    if (unique == slug) {
      return b;
    }
  }
  return std::nullopt;
}

std::string MarkdownLinkRefusal(MarkdownFileLinkKind kind, MarkdownTreeKind tree, std::string_view destination) {
  if (kind == MarkdownFileLinkKind::Outside) {
    return "The link points outside " + std::string(TreeName(tree)) + ": " + std::string(destination);
  }
  if (kind == MarkdownFileLinkKind::Program) {
    return "The reading view does not start programs: " + std::string(destination);
  }
  return "File not found: " + std::string(destination);
}

}
