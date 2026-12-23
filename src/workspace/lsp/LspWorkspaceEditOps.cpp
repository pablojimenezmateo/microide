#include "workspace/lsp/LspWorkspaceEditOps.h"

#include <algorithm>
#include <filesystem>
#include <utility>

#include "workspace/FileUri.h"

namespace microide::workspace::lsp_workspace_edit {

namespace {

using ProtocolOp = LspClient::WorkspaceEdit::ResourceOp;

WorkspaceResourceOp::Kind ToHostKind(ProtocolOp::Kind kind) {
  switch (kind) {
    case ProtocolOp::Kind::Create:
      return WorkspaceResourceOp::Kind::Create;
    case ProtocolOp::Kind::Rename:
      return WorkspaceResourceOp::Kind::Rename;
    case ProtocolOp::Kind::Delete:
      return WorkspaceResourceOp::Kind::Delete;
  }
  return WorkspaceResourceOp::Kind::Create;
}

}

std::optional<std::vector<WorkspaceResourceOp>> FlattenResourceOps(
    const std::vector<ProtocolOp>& ops) {
  std::vector<WorkspaceResourceOp> resolved;
  resolved.reserve(ops.size());
  for (const ProtocolOp& op : ops) {
    std::optional<std::filesystem::path> path = PathFromFileUri(op.uri);
    if (!path.has_value()) {
      return std::nullopt;
    }
    std::optional<std::filesystem::path> new_path;
    if (op.kind == ProtocolOp::Kind::Rename) {
      new_path = PathFromFileUri(op.new_uri);
      if (!new_path.has_value()) {
        return std::nullopt;
      }
    }
    resolved.push_back(WorkspaceResourceOp{
        .kind = ToHostKind(op.kind),
        .path = std::move(*path),
        .new_path = std::move(new_path).value_or(std::filesystem::path{}),
        .overwrite = op.overwrite,
        .ignore_if_exists = op.ignore_if_exists,
        .ignore_if_not_exists = op.ignore_if_not_exists,
        .recursive = op.recursive,
    });
  }
  return resolved;
}

CodeActionEdit ToCodeActionEdit(const std::filesystem::path& path,
                                const LspClient::Range& range,
                                const std::string& new_text) {
  const auto clamp = [](int value) { return static_cast<std::size_t>(std::max(0, value)); };
  return CodeActionEdit{
      .path = path,
      .range = editor::SelectionRange{
          .start = editor::TextPosition{clamp(range.start.line), clamp(range.start.character)},
          .end = editor::TextPosition{clamp(range.end.line), clamp(range.end.character)},
      },
      .new_text = new_text,
  };
}

std::optional<std::vector<CodeActionEdit>> FlattenTextEdits(const LspClient::WorkspaceEdit& edit) {
  std::vector<CodeActionEdit> flat;
  for (const auto& [uri, text_edits] : edit.changes) {
    const std::optional<std::filesystem::path> path = PathFromFileUri(uri);
    if (!path.has_value()) {
      return std::nullopt;
    }
    for (const auto& [range, new_text] : text_edits) {
      flat.push_back(ToCodeActionEdit(*path, range, new_text));
    }
  }
  return flat;
}

bool VersionsCurrent(const LspClient& client, const LspClient::WorkspaceEdit& edit) {
  for (const auto& [uri, expected] : edit.expected_versions) {
    const std::optional<int> tracked = client.TrackedDocumentVersion(uri);
    if (tracked.has_value() && *tracked != expected) {
      return false;
    }
  }
  return true;
}

}
