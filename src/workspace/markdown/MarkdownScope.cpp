#include "workspace/markdown/MarkdownScope.h"

#include "util/Hex.h"

namespace microide::workspace {

bool HasUriScheme(std::string_view destination) {
  const std::size_t colon = destination.find(':');
  return colon != std::string_view::npos && destination.find('/') > colon;
}

bool InsideTree(const std::filesystem::path& path, const std::filesystem::path& tree) {
  const std::filesystem::path relative = path.lexically_relative(tree);
  return !relative.empty() && *relative.begin() != "..";
}

namespace {

std::optional<std::filesystem::path> RealPathOf(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::path real = std::filesystem::canonical(path, error);
  if (error) {
    return std::nullopt;
  }
  return real;
}

}

bool StaysInTreeOnDisk(const std::filesystem::path& path, const std::filesystem::path& tree) {
  const std::optional<std::filesystem::path> real = RealPathOf(path);
  const std::optional<std::filesystem::path> real_tree = RealPathOf(tree);
  return real.has_value() && real_tree.has_value() && InsideTree(*real, *real_tree);
}

std::optional<std::filesystem::path> ResolveInTree(const std::filesystem::path& relative,
                                                   const std::filesystem::path& folder,
                                                   const std::filesystem::path& tree) {
  const std::filesystem::path path =
      (relative.is_absolute() ? tree / relative.relative_path() : folder / relative).lexically_normal();
  if (!InsideTree(path, tree.lexically_normal())) {
    return std::nullopt;
  }
  return path;
}

std::optional<std::filesystem::path> ResolveMarkdownImagePath(std::string_view destination,
                                                              const std::filesystem::path& document,
                                                              const std::filesystem::path& tree) {
  destination = destination.substr(0, destination.find_first_of("?#"));
  if (destination.empty() || HasUriScheme(destination)) {
    return std::nullopt;
  }
  return ResolveInTree(std::filesystem::path(util::PercentDecode(destination)), document.parent_path(), tree);
}

}
