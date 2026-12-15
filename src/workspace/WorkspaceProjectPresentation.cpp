#include "workspace/WorkspaceProjectPresentation.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <sstream>

#include "platform/AppDirectories.h"
#include "util/Fnv1a.h"
#include "util/PathMatch.h"
#include "util/Hex.h"
#include "util/StringUtil.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

std::uint64_t StablePathHash(std::string_view text) { return util::Fnv1aHash(text); }

std::string HashToHex(std::uint64_t value) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string hex(16, '0');
  for (int i = 15; i >= 0; --i) {
    hex[static_cast<std::size_t>(i)] = kDigits[value & 0xfu];
    value >>= 4;
  }
  return hex;
}

}

std::string ProjectStateDirectoryName(const std::filesystem::path& project_root) {
  struct Memo {
    std::filesystem::path root;
    std::string name;
  };
  static constexpr std::size_t kMemoSlots = 4;
  thread_local std::array<Memo, kMemoSlots> memo;
  thread_local std::size_t memo_next = 0;
  for (const Memo& entry : memo) {
    if (!entry.name.empty() && entry.root == project_root) {
      return entry.name;
    }
  }

  const std::string label =
      project_root.filename().empty() ? "project" : project_root.filename().string();
  std::string sanitized;
  sanitized.reserve(label.size());
  for (const unsigned char c : label) {
    if (util::IsAsciiAlnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_') {
      sanitized.push_back(static_cast<char>(c));
    } else {
      sanitized.push_back('-');
    }
  }
  if (sanitized.empty()) {
    sanitized = "project";
  }
  std::string name =
      sanitized + "-" + HashToHex(StablePathHash(project_root.lexically_normal().string()));
  memo[memo_next] = Memo{project_root, name};
  memo_next = (memo_next + 1) % kMemoSlots;
  return name;
}

std::filesystem::path ProjectStateDirectory(const std::filesystem::path& project_root) {
  if (project_root.empty()) {
    return {};
  }
  const std::string directory_name = ProjectStateDirectoryName(project_root);
  const std::filesystem::path state_root =
      platform::ResolveAppDirectory(platform::UserDirectoryKind::State, "microide");
  return state_root.empty() ? std::filesystem::path{} : state_root / "projects" / directory_name;
}

std::filesystem::path ProjectConfigStatePath(const std::filesystem::path& project_root) {
  const std::filesystem::path state_dir = ProjectStateDirectory(project_root);
  return state_dir.empty() ? std::filesystem::path{} : state_dir / "config";
}

std::string RemoteStatusSummary(const editor::WelcomeRemoteStatus& status) {
  if (status.stages.empty()) {
    return "not connected yet";
  }
  std::string summary;
  for (const editor::WelcomeRemoteStage& stage : status.stages) {
    AppendHintSegment(summary, stage.text);
  }
  if (!status.detail.empty()) {
    summary.append("\n").append(status.detail);
  }
  return summary;
}

std::string BuildWorkspaceTabDisplayTitle(const std::filesystem::path& path, std::string_view fallback_title) {
  std::string title = path.filename().string();
  if (title.empty()) {
    title = fallback_title.empty() ? "Untitled" : std::string(fallback_title);
  }
  return title;
}

std::string BuildWorkspaceTabTooltipLabel(const std::filesystem::path& project_root,
                                          const std::filesystem::path& path,
                                          std::string_view fallback_title) {
  if (path.empty()) {
    return fallback_title.empty() ? "Untitled" : std::string(fallback_title);
  }
  return RelativePathLabel(project_root, path);
}

WorkspaceTabTextModel BuildWorkspaceTabTextModel(const std::filesystem::path& project_root,
                                                 const std::filesystem::path& path,
                                                 std::string_view fallback_title) {
  return WorkspaceTabTextModel{
      .display_title = BuildWorkspaceTabDisplayTitle(path, fallback_title),
      .tooltip_label = BuildWorkspaceTabTooltipLabel(project_root, path, fallback_title),
  };
}

std::string BuildEditorBreadcrumbLabel(const std::filesystem::path& project_root,
                                       const std::filesystem::path& path,
                                       bool placeholder) {
  if (path.empty()) {
    return placeholder ? "Welcome" : "Untitled";
  }

  return RelativePathLabel(project_root, path);
}

namespace {

void AppendPathLevels(std::string& out, std::string_view path, std::string_view level_separator) {
  for (std::size_t level_start = 0;;) {
    const std::size_t slash = path.find('/', level_start);
    out.append(path.substr(level_start, slash == std::string_view::npos ? slash : slash - level_start));
    if (slash == std::string_view::npos) {
      return;
    }
    out.append(level_separator);
    level_start = slash + 1;
  }
}

BreadcrumbText BuildTwoSideBreadcrumb(const std::filesystem::path& project_root,
                                      const std::filesystem::path& path, std::string_view from,
                                      std::string_view to, std::string_view fallback) {
  BreadcrumbText breadcrumb;
  breadcrumb.level_separator = kHierarchySeparator;
  breadcrumb.path = RelativePathLabel(project_root, path);
  if (!from.empty() || !to.empty()) {
    breadcrumb.sides.append(from).append(kDirectionArrow).append(to);
  }
  AppendPathLevels(breadcrumb.label, breadcrumb.path, breadcrumb.level_separator);
  AppendHintSegment(breadcrumb.label, breadcrumb.sides);
  if (breadcrumb.label.empty()) {
    breadcrumb.label = fallback;
  }
  return breadcrumb;
}

}

BreadcrumbText BuildCompareBreadcrumb(const std::filesystem::path& project_root,
                                     const std::filesystem::path& path,
                                     std::string_view left_label,
                                     std::string_view right_label) {
  return BuildTwoSideBreadcrumb(project_root, path, left_label, right_label, "compare");
}

BreadcrumbText BuildMergeBreadcrumb(const std::filesystem::path& project_root,
                                   const std::filesystem::path& output_path,
                                   std::string_view incoming_label,
                                   std::string_view current_label) {
  return BuildTwoSideBreadcrumb(project_root, output_path, incoming_label, current_label, "merge");
}

std::size_t ProjectColorIndex(const std::filesystem::path& project_root) {
  const std::uint64_t hash = util::PathTextNeedsNormalizing(project_root.native())
                                 ? StablePathHash(project_root.lexically_normal().string())
                                 : StablePathHash(project_root.native());
  return static_cast<std::size_t>(hash % render::kProjectColorCount);
}

void ApplyProjectAccent(render::Theme& theme, SDL_Color accent) {
  const auto blend = [&](SDL_Color base, SDL_Color tint, float amount) {
    const float clamped_amount = std::clamp(amount, 0.0f, 1.0f);
    const auto mix_component = [&](Uint8 base_component, Uint8 tint_component) {
      return static_cast<Uint8>(
          std::lround(static_cast<float>(base_component) * (1.0f - clamped_amount) +
                      static_cast<float>(tint_component) * clamped_amount));
    };
    return SDL_Color{
        mix_component(base.r, tint.r),
        mix_component(base.g, tint.g),
        mix_component(base.b, tint.b),
        0xff,
    };
  };

  theme.accent = blend(theme.accent, accent, 0.45f);
  theme.chrome_active = blend(theme.chrome_background, accent, 0.14f);
  theme.row_highlight = blend(theme.editor_background, accent, 0.10f);
  const SDL_Color selection = blend(theme.editor_background, accent, 0.30f);
  theme.selection_fill = SDL_Color{selection.r, selection.g, selection.b, 0xa8};
  theme.selection_strong = render::CompositeOver(theme.selection_fill, theme.surface_background);
  const SDL_Color search_match = blend(theme.editor_background, accent, 0.30f);
  theme.search_match = SDL_Color{search_match.r, search_match.g, search_match.b, 0x8f};
  const SDL_Color search_match_active = blend(theme.editor_background, accent, 0.42f);
  theme.search_match_active =
      SDL_Color{search_match_active.r, search_match_active.g, search_match_active.b, 0xa0};
  theme.terminal_selection = theme.selection_fill;
}

}
