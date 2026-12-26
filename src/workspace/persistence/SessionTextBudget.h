#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "editor/TextViewport.h"
#include "workspace/state/WorkspaceProjectState.h"

namespace microide::workspace {

class SessionTextBudget {
 public:
  struct Limits {
    std::size_t buffer_bytes = 0;
    std::size_t total_bytes = 0;
  };
  static void SetLimitsForTesting(std::optional<Limits> limits);

  explicit SessionTextBudget(const ProjectWorkspaceState& state);

  [[nodiscard]] bool Keeps(const editor::TextViewport& view) const;
  [[nodiscard]] std::string LeftOutNotice() const;

 private:
  struct LeftOut {
    const editor::TextViewport* view = nullptr;
    std::string title;
  };
  std::vector<LeftOut> left_out_;
};

}
