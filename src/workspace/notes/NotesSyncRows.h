#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "plugin/PluginHost.h"
#include "workspace/notes/NotesSyncProblems.h"
#include "workspace/state/WorkspaceSidebarState.h"

namespace microide::workspace {

struct NotesSyncLine {
  std::string text;
  plugin::PluginHost::SidebarItem::Status status = plugin::PluginHost::SidebarItem::Status::None;
};

void AppendNotesSyncRows(std::vector<plugin::PluginHost::SidebarItem>& rows, NotesSyncLine line,
                         const std::vector<NotesSyncProblem>& problems, bool open);

class NotesSyncRows {
 public:
  struct Operations {
    std::function<std::optional<NotesSyncLine>()> line;
    std::function<const std::vector<NotesSyncProblem>&()> problems;
    std::function<void()> opened;
    std::function<void(const NotificationAction& action)> run_action;
    std::function<void()> sync_now;
  };

  NotesSyncRows(Operations operations, std::function<NotesTreeState*()> place);

  [[nodiscard]] bool Works() const;
  void Append(std::vector<plugin::PluginHost::SidebarItem>& rows) const;
  bool Activate(const plugin::PluginHost::SidebarItem& row);
  bool Toggle(const plugin::PluginHost::SidebarItem& row);
  void SetOpen(bool open);

 private:
  [[nodiscard]] std::optional<NotesSyncLine> Line() const;
  [[nodiscard]] bool Open() const;

  Operations operations_;
  std::function<NotesTreeState*()> place_;
};

}
