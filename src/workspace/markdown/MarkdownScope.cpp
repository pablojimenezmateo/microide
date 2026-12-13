#include "workspace/markdown/MarkdownScope.h"

#include "util/TextFileIO.h"

namespace microide::workspace {

bool HasUriScheme(std::string_view destination) {
  const std::size_t colon = destination.find(':');
  return colon != std::string_view::npos && destination.find('/') > colon;
}

bool InsideTree(const std::filesystem::path& path, const std::filesystem::path& tree) {
  const std::filesystem::path relative = path.lexically_relative(tree);
  return !relative.empty() && *relative.begin() != "..";
}

bool StaysInTreeOnDisk(const std::filesystem::path& path, const std::filesystem::path& tree) {
  return InsideTree(util::ResolveRealPath(path), util::ResolveRealPath(tree));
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

}
