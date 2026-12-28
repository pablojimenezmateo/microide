#include "workspace/assist/CodeActionAssist.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "util/JsonValue.h"
#include "workspace/FileUri.h"
#include "workspace/lsp/LspViewportPositions.h"
#include "workspace/lsp/LspWorkspaceEditOps.h"
#include "workspace/services/WorkspaceEditService.h"
#include "util/ErrorOut.h"

namespace microide::workspace {

namespace {

std::string JsonValueToArgumentString(const util::JsonValue& value) {
  return value.IsString() ? value.AsString() : util::SerializeJson(value);
}

}

bool CodeActionAssist::ShowOverlay(std::string* error_message,
                                   const editor::SelectionRange* explicit_range) {
  util::ClearError(error_message);
  const AssistHost::Operations& ops = host_.ops();
  editor::TextViewport* viewport = ops.active_editable_viewport();
  if (viewport == nullptr || viewport->path().empty()) {
    return false;
  }

  const std::string language_id = viewport->language_id();
  const std::filesystem::path request_path = viewport->path();
  const editor::TextPosition caret{viewport->cursor_line(), viewport->cursor_column()};
  const editor::SelectionRange range =
      explicit_range != nullptr
          ? *explicit_range
          : viewport->selection_range().value_or(editor::SelectionRange{.start = caret, .end = caret});

  auto& session = host_.context().current_project_state.overlay.workflow.code_actions;
  session.items.clear();
  session.selected_index = 0;
  session.source = "lsp";
  session.error.clear();
  session.request_path = request_path;
  session.request_revision = viewport->content_revision();

  auto merge = std::make_shared<Merge>();
  merge->language_id = language_id;
  merge->generation = ++request_generation_;

  LspClient* client = ops.lsp_client_for_viewport(*viewport, nullptr);
  merge->sources.lsp_authoritative = client != nullptr;
  if (client != nullptr) {
    ops.ensure_lsp_document_open(*viewport, *client, language_id);
    const lsp_encoding::PositionEncoding encoding = LspEncodingForClient(*client);
    std::vector<LspClient::Diagnostic> context_diagnostics;
    if (port_.collect_lsp_context_diagnostics) {
      context_diagnostics = port_.collect_lsp_context_diagnostics(*viewport, range, encoding);
    }
    client->RequestCodeActionAsync(
        FileUriForPath(request_path),
        LspClient::Range{
            .start =
                ByteColumnToLspPosition(*viewport, range.start.line, range.start.column, encoding),
            .end = ByteColumnToLspPosition(*viewport, range.end.line, range.end.column, encoding),
        },
        std::move(context_diagnostics),
        [this, request_path, merge, ticket = host_.ops().begin_tracked_lsp_request()](
            LspResult<std::vector<LspClient::CodeAction>> actions) {
          merge->sources.lsp_pending = false;
          merge->sources.lsp_failed = !actions.answered();
          if (host_.IsStale(request_path) || merge->generation != request_generation_) {
            return;
          }
          merge->lsp_items = TransformLspCodeActions(actions);
          PublishMerge(merge, request_path);
        });
  } else {
    merge->sources.lsp_pending = false;
  }

  host_.plugins().Host().QueryCodeActionsAsync(
      language_id, request_path, range.start.line + 1, range.start.column + 1, range.end.line + 1,
      range.end.column + 1,
      [this, request_path, merge](std::vector<plugin::PluginHost::CodeActionCandidate> items,
                                  std::string ) {
        merge->sources.plugin_pending = false;
        if (host_.IsStale(request_path) || merge->generation != request_generation_) {
          return;
        }
        merge->plugin_items = TransformPluginCodeActions(items);
        PublishMerge(merge, request_path);
      });
  return true;
}

std::vector<CodeActionSessionItem> CodeActionAssist::TransformPluginCodeActions(
    const std::vector<plugin::PluginHost::CodeActionCandidate>& items) {
  std::vector<CodeActionSessionItem> result;
  result.reserve(items.size());
  for (const auto& item : items) {
    result.push_back(CodeActionSessionItem{
        .title = item.title,
        .command = item.command,
        .arguments = item.arguments,
    });
  }
  return result;
}

std::vector<CodeActionSessionItem> CodeActionAssist::TransformLspCodeActions(
    const LspResult<std::vector<LspClient::CodeAction>>& actions) {
  std::vector<CodeActionSessionItem> result;
  if (!actions.has_value()) {
    return result;
  }
  constexpr std::size_t kMaxAggregateEdits = 50000;
  constexpr std::size_t kMaxAggregateEditBytes = 16u * 1024 * 1024;
  std::size_t total_edits = 0;
  std::size_t total_edit_bytes = 0;
  result.reserve(actions->size());
  for (const auto& action : *actions) {
    std::optional<std::vector<WorkspaceResourceOp>> resource_ops =
        lsp_workspace_edit::FlattenResourceOps(action.edit.resource_ops);
    std::optional<std::vector<CodeActionEdit>> edits = lsp_workspace_edit::FlattenTextEdits(action.edit);
    bool edits_truncated = !resource_ops.has_value() || !edits.has_value();
    if (!edits_truncated) {
      std::size_t edit_bytes = total_edit_bytes;
      for (const CodeActionEdit& edit : *edits) {
        edit_bytes += edit.new_text.size();
      }
      edits_truncated = total_edits + edits->size() > kMaxAggregateEdits || edit_bytes > kMaxAggregateEditBytes;
      if (!edits_truncated) {
        total_edits += edits->size();
        total_edit_bytes = edit_bytes;
      }
    }
    if (edits_truncated) {
      edits.reset();
      resource_ops.reset();
    }
    result.push_back(CodeActionSessionItem{
        .title = action.title,
        .edits = std::move(edits).value_or(std::vector<CodeActionEdit>{}),
        .resource_ops = std::move(resource_ops).value_or(std::vector<WorkspaceResourceOp>{}),
        .edits_truncated = edits_truncated,
        .server_command = action.command,
        .server_arguments = action.arguments,
    });
  }
  return result;
}

void CodeActionAssist::PublishMerge(const std::shared_ptr<Merge>& merge,
                                    const std::filesystem::path& request_path) {
  if (host_.IsStale(request_path)) {
    return;
  }
  const OverlayState& overlay = host_.context().current_project_state.overlay;
  const bool list_up = overlay.visible && overlay.mode == OverlayMode::CodeActions;
  if (!list_up && (overlay.visible || merge->listed)) {
    return;
  }
  auto& session = host_.context().current_project_state.overlay.workflow.code_actions;
  const auto& primary = merge->sources.lsp_authoritative ? merge->lsp_items : merge->plugin_items;
  const auto& secondary =
      merge->sources.lsp_authoritative ? merge->plugin_items : merge->lsp_items;
  session.items = assist_merge::RankedUnion(
      primary, secondary,
      [](const CodeActionSessionItem& item) {
        return item.title + "\x1f" + item.command + "\x1f" + item.server_command;
      });
  if (session.selected_index >= session.items.size()) {
    session.selected_index = 0;
  }
  session.source = merge->lsp_items.empty() ? "plugin" : "lsp";
  if (session.items.empty()) {
    if (!merge->sources.AnyPending()) {
      if (list_up) {
        host_.ops().dismiss_overlay(true);
      }
      host_.ReportEmptyAnswer(merge->sources, merge->language_id, "code actions", "No code actions");
    }
    return;
  }
  if (!list_up) {
    host_.ops().show_overlay(OverlayMode::CodeActions);
  }
  merge->listed = true;
  host_.ops().request_frame();
}

bool CodeActionAssist::Finish(bool applied, std::string error) {
  if (applied) {
    host_.ops().dismiss_overlay(true);
  } else {
    host_.context().current_project_state.overlay.workflow.code_actions.error = std::move(error);
    host_.ops().request_frame();
  }
  return applied;
}

bool CodeActionAssist::RunServerAction(CodeActionSessionItem action) {
  const auto& session = host_.context().current_project_state.overlay.workflow.code_actions;
  const editor::TextViewport* viewport = host_.ops().active_editable_viewport();
  if (viewport == nullptr || viewport->path() != session.request_path ||
      viewport->content_revision() != session.request_revision) {
    return Finish(false, "The document changed since these fixes were computed; ask again");
  }
  const bool has_edit = !action.edits.empty() || !action.resource_ops.empty();
  if (action.edits_truncated ||
      (has_edit && !host_.edits().ApplyFull(action.edits, action.resource_ops))) {
    return Finish(false, "Could not apply fix");
  }
  std::string error_message;
  const bool ran = action.server_command.empty() || RunServerCommand(action, &error_message);
  return Finish(ran, std::move(error_message));
}

bool CodeActionAssist::RunServerCommand(CodeActionSessionItem& action, std::string* error_message) {
  if (host_.plugins().Host().HasCommand(action.server_command)) {
    std::vector<std::string> arguments;
    arguments.reserve(action.server_arguments.size());
    for (const util::JsonValue& argument : action.server_arguments) {
      arguments.push_back(JsonValueToArgumentString(argument));
    }
    return port_.execute_command_name(action.server_command, arguments, error_message);
  }
  editor::TextViewport* viewport = host_.ops().active_editable_viewport();
  const std::optional<AssistHost::ActiveLspRequest> request =
      viewport != nullptr ? host_.PrepareLspRequest(*viewport, error_message) : std::nullopt;
  if (!request.has_value()) {
    return false;
  }
  request->client->ExecuteServerCommandAsync(std::move(action.server_command), std::move(action.server_arguments),
                                             [this, title = action.title, ticket = request->ticket](
                                                 const LspResult<util::JsonValue>& result) {
                                               if (!result.answered()) {
                                                 host_.Report("lsp.log", "LSP Log", ServerCommandFailure(title));
                                               }
                                             });
  return true;
}

bool CodeActionAssist::ExecuteSelected() {
  auto& session = host_.context().current_project_state.overlay.workflow.code_actions;
  if (session.items.empty()) {
    return false;
  }
  const CodeActionSessionItem& action =
      session.items[std::min(session.selected_index, session.items.size() - 1)];

  if (action.ComesFromServer()) {
    return RunServerAction(action);
  }
  if (action.command.empty()) {
    return false;
  }
  std::string error_message;
  const bool executed = port_.execute_command_name(action.command, action.arguments, &error_message);
  return Finish(executed, std::move(error_message));
}

}
