#include "workspace/assist/RefactorAssist.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "util/StringUtil.h"
#include "workspace/FileUri.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "workspace/lsp/LspWorkspaceEditOps.h"
#include "workspace/services/WorkspaceEditService.h"
#include "util/ErrorOut.h"

namespace microide::workspace {

namespace {

void LogLsp(const AssistHost& host, const char* message) {
  host.output().AppendLine("lsp.log", "LSP Log", message);
}

void TellLsp(AssistHost& host, std::string_view message) {
  host.Report("lsp.log", "LSP Log", std::string(message));
}

std::string CountOf(std::size_t count, std::string_view one, std::string_view many) {
  std::string text = std::to_string(count);
  text += ' ';
  text += count == 1 ? one : many;
  return text;
}

}

std::string RenameReachText(RenameReach reach) {
  std::string text = CountOf(reach.references, "reference", "references");
  AppendHintSegment(text, CountOf(reach.files, "file", "files"));
  return text;
}

CaretSymbol RefactorAssist::SymbolAtCursor() const {
  editor::TextViewport* viewport = host_.ops().active_editable_viewport();
  if (viewport == nullptr) {
    return {};
  }
  const std::size_t line_index = viewport->cursor_line();
  const std::string_view line = LspLineView(*viewport, line_index);
  const std::size_t caret = std::min(viewport->cursor_column(), line.size());
  const std::size_t begin = util::Utf8IdentifierRunStart(line, caret);
  const std::size_t end = util::Utf8IdentifierRunEnd(line, caret);
  return CaretSymbol{.name = std::string(line.substr(begin, end - begin)),
                     .range = {.start = {.line = line_index, .column = begin}, .end = {.line = line_index, .column = end}}};
}

bool RefactorAssist::RenameSymbol(const std::string& new_name, std::string* error_message) {
  util::ClearError(error_message);
  if (new_name.empty()) {
    return false;
  }
  const auto request = host_.PrepareActiveLspRequest(error_message);
  if (!request.has_value()) {
    return false;
  }
  const auto [viewport, client, ticket] = *request;
  const std::filesystem::path request_path = viewport->path();
  const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
  const LspClient::Position position =
      ByteColumnToLspPosition(*viewport, viewport->cursor_line(), viewport->cursor_column(), encoding);
  const std::uint64_t revision = viewport->content_revision();
  client->RequestRenameAsync(
      FileUriForPath(request_path), position, new_name,
      [this, request_path, new_name, client = client, revision, ticket = ticket](
          LspResult<LspClient::WorkspaceEdit> edit) {
        ApplyRenameResult(request_path, new_name, *client, revision, std::move(edit));
      });
  return true;
}

void RefactorAssist::ApplyRenameResult(const std::filesystem::path& request_path,
                                       const std::string& new_name, const LspClient& client,
                                       std::uint64_t revision,
                                       LspResult<LspClient::WorkspaceEdit> edit) {
  const AssistHost::Operations& ops = host_.ops();
  if (host_.IsStale(request_path)) {
    return;
  }
  if (!edit.answered()) {
    TellLsp(host_, "The language server did not rename it: it reported an error or took too long");
    return;
  }
  if (!edit.has_value() || (edit->changes.empty() && edit->resource_ops.empty())) {
    TellLsp(host_, "The language server found nothing to rename here");
    return;
  }
  if (const editor::TextViewport* viewport = ops.active_editable_viewport();
      viewport == nullptr || viewport->content_revision() != revision ||
      !lsp_workspace_edit::VersionsCurrent(client, *edit)) {
    TellLsp(host_, "Nothing was renamed: the document changed while the server computed the rename");
    return;
  }
  std::optional<std::vector<WorkspaceResourceOp>> flattened_ops =
      lsp_workspace_edit::FlattenResourceOps(edit->resource_ops);
  if (!flattened_ops.has_value()) {
    TellLsp(host_, "Nothing was renamed: the server named a file that cannot be changed");
    return;
  }
  const std::vector<WorkspaceResourceOp> resource_ops = *std::move(flattened_ops);
  const std::optional<std::vector<CodeActionEdit>> workspace_edits = lsp_workspace_edit::FlattenTextEdits(*edit);
  if (!workspace_edits.has_value()) {
    TellLsp(host_, "Nothing was renamed: the server named a file that cannot be changed");
    return;
  }
  host_.edits().ApplyRename(new_name, *workspace_edits, resource_ops);
}

void RefactorAssist::PrepareRenameForCursor(std::function<void(bool, std::string)> prepared,
                                            std::function<void(RenameReach)> reached) {
  if (!prepared) {
    return;
  }
  const std::uint64_t prompt = ++rename_prompts_;
  const AssistHost::Operations& ops = host_.ops();
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return;
  }
  LspClient* client = ops.lsp_client_for_viewport(*viewport, nullptr);
  if (client == nullptr || !client->SupportsPrepareRename()) {
    return;
  }
  const std::filesystem::path request_path = viewport->path();
  const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
  const LspClient::Position position = ByteColumnToLspPosition(
      *viewport, viewport->cursor_line(), viewport->cursor_column(), encoding);
  ops.ensure_lsp_document_open(*viewport, *client, viewport->language_id());
  client->RequestPrepareRenameAsync(
      FileUriForPath(request_path), position,
      [this, client, request_path, position, prompt, prepared = std::move(prepared), reached = std::move(reached)](
          LspResult<LspClient::PrepareRename> result) mutable {
        if (host_.IsStale(request_path) || prompt != rename_prompts_ || !result.has_value()) {
          return;
        }
        prepared(result->can_rename, result->placeholder);
        if (result->can_rename && reached) {
          RequestRenameReach(*client, request_path, position, prompt, std::move(reached));
        }
      });
}

void RefactorAssist::RequestRenameReach(LspClient& client, const std::filesystem::path& request_path,
                                        LspClient::Position position, std::uint64_t prompt,
                                        std::function<void(RenameReach)> reached) {
  client.RequestFindReferencesAsync(
      FileUriForPath(request_path), position, true,
      [this, request_path, prompt,
       reached = std::move(reached)](LspResult<std::vector<LspClient::Location>> locations) {
        if (host_.IsStale(request_path) || prompt != rename_prompts_ || !locations.has_value() || locations->empty()) {
          return;
        }
        std::vector<std::string_view> uris;
        uris.reserve(locations->size());
        for (const LspClient::Location& location : *locations) {
          uris.push_back(location.uri);
        }
        std::ranges::sort(uris);
        const auto [unique_end, end] = std::ranges::unique(uris);
        reached(RenameReach{.references = locations->size(),
                            .files = static_cast<std::size_t>(unique_end - uris.begin())});
      });
}

bool RefactorAssist::FormatActiveDocument(std::string* error_message) {
  const auto request = host_.PrepareActiveLspRequest(error_message);
  if (!request.has_value()) {
    return false;
  }
  const auto [viewport, client, ticket] = *request;
  const std::filesystem::path request_path = viewport->path();
  const int tab_size = static_cast<int>(viewport->indent_width() > 0 ? viewport->indent_width() : 4);
  const bool insert_spaces = viewport->soft_tabs();
  const std::uint64_t revision = viewport->content_revision();
  const auto on_result = [this, request_path, revision, ticket = ticket](
                             LspResult<std::vector<LspClient::TextEdit>> edits) {
    ApplyFormattingResult(request_path, revision, std::move(edits));
  };
  if (viewport->has_selection()) {
    if (const std::optional<editor::SelectionRange> selection = viewport->selection_range()) {
      const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
      const editor::SelectionRange normalized = editor::TextViewport::NormalizeRange(*selection);
      const LspClient::Range range{
          .start = ByteColumnToLspPosition(*viewport, normalized.start.line,
                                           normalized.start.column, encoding),
          .end = ByteColumnToLspPosition(*viewport, normalized.end.line, normalized.end.column,
                                         encoding),
      };
      client->RequestRangeFormattingAsync(FileUriForPath(request_path), range, tab_size,
                                          insert_spaces, on_result);
      return true;
    }
  }
  client->RequestFormattingAsync(FileUriForPath(request_path), tab_size, insert_spaces, on_result);
  return true;
}

void RefactorAssist::ApplyFormattingResult(const std::filesystem::path& request_path,
                                           std::uint64_t revision,
                                           LspResult<std::vector<LspClient::TextEdit>> edits) {
  const AssistHost::Operations& ops = host_.ops();
  if (host_.IsStale(request_path)) {
    return;
  }
  if (const editor::TextViewport* viewport = ops.active_editable_viewport();
      viewport == nullptr || viewport->content_revision() != revision) {
    LogLsp(host_, "Formatting dropped: the document changed while the server formatted it");
    return;
  }
  if (!edits.answered()) {
    LogLsp(host_, "Formatting request did not complete (server timed out or errored)");
    return;
  }
  if (!edits.has_value() || edits->empty()) {
    LogLsp(host_, "No formatting changes");
    return;
  }
  std::vector<CodeActionEdit> workspace_edits;
  workspace_edits.reserve(edits->size());
  for (const auto& [range, new_text] : *edits) {
    workspace_edits.push_back(lsp_workspace_edit::ToCodeActionEdit(request_path, range, new_text));
  }
  if (!host_.edits().ApplyLspEdit(workspace_edits)) {
    LogLsp(host_, "Could not apply formatting");
  }
}

}
