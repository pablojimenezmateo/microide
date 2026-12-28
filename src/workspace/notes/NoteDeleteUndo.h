#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "platform/Trash.h"
#include "project/FileWriteService.h"
#include "project/NoteChanges.h"
#include "project/NoteReminderFiles.h"
#include "workspace/notes/NotesFolderListings.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

inline constexpr std::string_view kNoteDeletedNotificationKey = "notes.deleted";

class NoteDeleteUndo {
 public:
  struct Deleted {
    std::string name;
    bool folder = false;
    std::vector<platform::TrashedPath> moved;
    std::vector<project::notes::ReminderFile> reminders;
    std::vector<std::string> kept_attachments;
  };
  struct Inputs {
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::vector<std::filesystem::path> paths)> sync_expect;
    std::function<void(std::vector<std::filesystem::path> paths)> mutation_ended;
    std::function<void(project::notes::SyncedChanges changes)> sync_changes;
    std::function<void(std::vector<project::notes::ReminderFile> reminders)> restore_reminders;
    std::function<void(std::string_view select_row)> changed;
  };

  NoteDeleteUndo(project::FileWriteService& writes, NotesFolderListings& listings, Inputs inputs);

  void Offer(Deleted deleted);
  void Undo(std::string_view offer);

 private:
  struct Pending {
    std::uint64_t id = 0;
    Deleted deleted;
  };
  void Notify(NotificationService::Tone tone, std::string message, std::vector<NotificationAction> actions = {});
  void Restored(const Deleted& deleted, project::notes::RestoredFromTrash restored);

  project::FileWriteService& writes_;
  NotesFolderListings& listings_;
  Inputs inputs_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::uint64_t offers_ = 0;
  std::optional<Pending> pending_;
};

}
