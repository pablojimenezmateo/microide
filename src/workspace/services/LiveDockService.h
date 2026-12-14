#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

namespace microide::workspace {

struct WorkspaceContext;

class LiveDockService {
 public:
  explicit LiveDockService(WorkspaceContext& context) : context_(context) {}

  static std::string FoldedText(std::uint32_t needs_you, std::uint32_t working, std::string_view host,
                                bool host_connected);

  static bool Present(const WorkspaceContext& context);
  static bool Expanded(const WorkspaceContext& context);
  static float RequestedHeight(const WorkspaceContext& context);
  static std::string_view WantedHost(const WorkspaceContext& context);

  bool Refresh();
  void Invalidate();
  bool SetExpanded(bool expanded);
  bool Focus(std::string row);
  void Select(std::string row);
  bool Toggle() { return SetExpanded(!Expanded(context_)); }
  void FitScroll(ScrollableListLayout list);

 private:
  std::uint64_t Fingerprint() const;
  bool RebuildRows();

  WorkspaceContext& context_;
};

}
