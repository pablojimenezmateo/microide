#include "workspace/debug/DebugVariablesModel.h"

#include "util/DebugTrace.h"

namespace microide::workspace {

std::vector<DebugValueTree::ChildFetch> DebugVariablesModel::ApplyScopes(
    const std::vector<dap_protocol::DapScope>& scopes) {
  util::DebugTrace::Note("locals", "apply-scopes count",
                         static_cast<long long>(scopes.size()));
  tree_.ClearRoots();
  for (const dap_protocol::DapScope& scope : scopes) {
    util::DebugTrace::Note("locals", "scope", scope.name,
                           static_cast<long long>(scope.variables_reference));
    const dap_protocol::DapChildCount children = dap_protocol::ChildCountOf(scope);
    tree_.AddRoot(scope.name, {}, {}, scope.variables_reference, true, children.total, children.reported);
  }
  std::vector<DebugValueTree::ChildFetch> fetches = tree_.RestoreExpandedRoots();
  tree_.Rebuild();
  return fetches;
}

}
