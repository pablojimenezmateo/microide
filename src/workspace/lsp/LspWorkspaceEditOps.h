#pragma once

#include <optional>
#include <vector>

#include "workspace/lsp/WorkspaceLspClient.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

namespace lsp_workspace_edit {

std::optional<std::vector<WorkspaceResourceOp>> FlattenResourceOps(
    const std::vector<LspClient::WorkspaceEdit::ResourceOp>& ops);

CodeActionEdit ToCodeActionEdit(const std::filesystem::path& path,
                                const LspClient::Range& range,
                                const std::string& new_text);

std::optional<std::vector<CodeActionEdit>> FlattenTextEdits(const LspClient::WorkspaceEdit& edit);

bool VersionsCurrent(const LspClient& client, const LspClient::WorkspaceEdit& edit);

}

}
