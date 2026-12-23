#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace microide::workspace {

enum class MarkdownTreeKind { Folder, Project, Notes };

struct MarkdownScope {
  bool local = false;
  MarkdownTreeKind kind = MarkdownTreeKind::Folder;
  std::filesystem::path tree;
  std::filesystem::path project_root;
};

struct MarkdownPlace {
  std::filesystem::path document;
  MarkdownScope scope;
};

bool HasUriScheme(std::string_view destination);
bool InsideTree(const std::filesystem::path& path, const std::filesystem::path& tree);
bool StaysInTreeOnDisk(const std::filesystem::path& path, const std::filesystem::path& tree);
std::optional<std::filesystem::path> ResolveInTree(const std::filesystem::path& relative,
                                                   const std::filesystem::path& folder,
                                                   const std::filesystem::path& tree);

std::optional<std::filesystem::path> ResolveMarkdownImagePath(std::string_view destination,
                                                              const std::filesystem::path& document,
                                                              const std::filesystem::path& tree);

}
