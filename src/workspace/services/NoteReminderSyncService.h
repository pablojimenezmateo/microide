#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/FileWriteGate.h"
#include "project/FileWriteService.h"
#include "workspace/services/NoteReminderService.h"

namespace microide::workspace {

class NoteReminderSyncService {
 public:
  struct Operations {
    std::function<void(project::FileWriteService::Write write)> begin_write;
    std::function<project::FileWriteGate&()> write_gate;
    std::function<std::optional<bool>(std::string_view note)> hub_lists;
    std::function<bool()> sync_wanted;
    std::function<bool()> first_outcome_pending;
    std::function<bool()> synced;
  };

  NoteReminderSyncService(std::filesystem::path notes_root, NoteReminderService& reminders, Operations operations);

  void RestoreAtLaunch();
  void TakePulled(std::vector<std::filesystem::path>* changed, std::vector<std::filesystem::path>* removed);
  void SyncChanged();
  void SweepOrphans();
  [[nodiscard]] bool HoldsOrphanSweep() const { return orphan_sweep_held_; }

 private:
  void SettleOrphans(std::vector<std::string> orphans);
  void RemoveFiles(std::vector<std::string> notes);
  void ReadPulled(std::vector<std::filesystem::path> files);
  void RingHeldLaunch();

  std::filesystem::path notes_root_;
  NoteReminderService& reminders_;
  Operations operations_;
  bool orphan_sweep_held_ = false;
};

}
