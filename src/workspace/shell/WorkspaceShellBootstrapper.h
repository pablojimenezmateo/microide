#pragma once

#include "workspace/WorkspaceEventOrchestrator.h"
#include "workspace/shell/WorkspaceShell.h"

namespace microide::workspace {

class WorkspaceShell::Bootstrapper {
 public:
  explicit Bootstrapper(WorkspaceShell& shell);

  [[nodiscard]] ActionAvailability BuildActionAvailability() const;
  [[nodiscard]] WorkspaceEventDispatcher BuildEventDispatcher() const;
  [[nodiscard]] WorkspaceWakeController BuildWakeController() const;
  void WireQuickPick() const;
  void WireTabStrip() const;
  void WireLsp() const;
  void WireDebug() const;
  void WireControlChannel() const;
  void WireWorkspaceEdits() const;
  void WireAssist() const;
  void WirePluginRuntime() const;
  void WireNoteReminders() const;
  void WireNotesSync() const;

 private:
  static void ApplyPulledNotes(WorkspaceShell* shell, std::vector<std::filesystem::path> changed,
                               std::vector<std::filesystem::path> removed);
  static void RefreshNotesPlace(WorkspaceShell* shell);

  WorkspaceShell& shell_;
};

}
