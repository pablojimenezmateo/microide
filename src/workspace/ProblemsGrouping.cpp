#include "workspace/ProblemsGrouping.h"

#include <algorithm>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "workspace/WorkspacePathUtils.h"
#include "workspace/WorkspaceTextSearch.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

std::string PositionLabel(const editor::PublishedDiagnostic& diagnostic) {
  return std::to_string(diagnostic.range.start.line + 1) + ":" + std::to_string(diagnostic.range.start.column + 1);
}

std::string DirectoryLabel(const std::filesystem::path& project_root, const std::filesystem::path& path) {
  const std::filesystem::path parent = path.parent_path();
  if (parent.empty() || parent.lexically_normal() == project_root.lexically_normal()) {
    return {};
  }
  return RelativePathLabel(project_root, parent);
}

}

std::vector<ProblemsSidebarEntry> GroupProblemsByFile(std::vector<editor::PublishedDiagnostic> diagnostics,
                                                      const std::filesystem::path& project_root) {
  std::unordered_map<std::string, std::size_t> file_rank;
  std::vector<std::size_t> rank_of(diagnostics.size());
  for (std::size_t i = 0; i < diagnostics.size(); ++i) {
    rank_of[i] = file_rank.try_emplace(diagnostics[i].path.native(), file_rank.size()).first->second;
  }
  std::vector<std::size_t> order(diagnostics.size());
  for (std::size_t i = 0; i < order.size(); ++i) {
    order[i] = i;
  }
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    const editor::PublishedDiagnostic& left = diagnostics[a];
    const editor::PublishedDiagnostic& right = diagnostics[b];
    return std::tuple(rank_of[a], left.severity, left.range.start.line, left.range.start.column) <
           std::tuple(rank_of[b], right.severity, right.range.start.line, right.range.start.column);
  });

  std::vector<ProblemsSidebarEntry> entries;
  entries.reserve(diagnostics.size() + file_rank.size());
  std::size_t file_row = 0;
  for (const std::size_t index : order) {
    editor::PublishedDiagnostic& diagnostic = diagnostics[index];
    if (entries.empty() || entries[file_row].diagnostic.path != diagnostic.path) {
      file_row = entries.size();
      ProblemsSidebarEntry& file = entries.emplace_back();
      file.kind = ProblemsSidebarEntry::Kind::File;
      file.diagnostic = diagnostic;
      file.primary_label = diagnostic.path.filename().string();
      file.detail_label = DirectoryLabel(project_root, diagnostic.path);
    }
    ++entries[file_row].count;
    ProblemsSidebarEntry& row = entries.emplace_back();
    row.kind = ProblemsSidebarEntry::Kind::Diagnostic;
    const std::string message = CollapseWhitespace(diagnostic.message);
    row.primary_label = message.empty() ? std::string("Diagnostic") : message;
    row.detail_label = PositionLabel(diagnostic);
    row.diagnostic = std::move(diagnostic);
  }
  for (ProblemsSidebarEntry& entry : entries) {
    if (entry.kind == ProblemsSidebarEntry::Kind::File) {
      AppendHintSegment(entry.detail_label, std::to_string(entry.count));
    }
  }
  return entries;
}

}
