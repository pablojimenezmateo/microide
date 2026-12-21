#include "workspace/services/NoteReminderSyncService.h"

#include <algorithm>
#include <utility>

#include "project/NoteReminderFiles.h"
#include "util/Log.h"

namespace microide::workspace {

namespace notes = project::notes;

NoteReminderSyncService::NoteReminderSyncService(std::filesystem::path notes_root, NoteReminderService& reminders,
                                                 Operations operations)
    : notes_root_(std::move(notes_root)), reminders_(reminders), operations_(std::move(operations)) {}

void NoteReminderSyncService::RestoreAtLaunch() {
  operations_.begin_write([this]() -> project::FileWriteService::Continuation {
    return [this, folder = notes::ReadReminderFolder(notes_root_)]() mutable {
      reminders_.Restore(std::move(folder.reminders), operations_.first_outcome_pending()
                                                          ? NoteReminderService::LaunchRings::AfterFirstSync
                                                          : NoteReminderService::LaunchRings::Now);
      if (operations_.sync_wanted()) {
        SettleOrphans(std::move(folder.orphans));
      } else {
        RemoveFiles(std::move(folder.orphans));
      }
    };
  });
}

void NoteReminderSyncService::TakePulled(std::vector<std::filesystem::path>* changed,
                                         std::vector<std::filesystem::path>* removed) {
  std::vector<std::filesystem::path> reminder_files;
  for (std::vector<std::filesystem::path>* paths : {changed, removed}) {
    std::erase_if(*paths, [&](std::filesystem::path& path) {
      if (!notes::ReminderNoteOf(path.lexically_relative(notes_root_).generic_string()).has_value()) {
        return false;
      }
      reminder_files.push_back(std::move(path));
      return true;
    });
  }
  if (!reminder_files.empty()) {
    ReadPulled(std::move(reminder_files));
  }
}

void NoteReminderSyncService::SyncChanged() {
  if (reminders_.HoldsLaunchRings() && !operations_.first_outcome_pending() && reminders_.TakeLaunchRelease()) {
    RingHeldLaunch();
  }
  if (orphan_sweep_held_ && operations_.synced()) {
    orphan_sweep_held_ = false;
    SweepOrphans();
  }
}

void NoteReminderSyncService::SweepOrphans() {
  operations_.begin_write([this]() -> project::FileWriteService::Continuation {
    return [this, orphans = notes::ReadReminderFolder(notes_root_).orphans]() mutable {
      SettleOrphans(std::move(orphans));
    };
  });
}

void NoteReminderSyncService::SettleOrphans(std::vector<std::string> orphans) {
  std::vector<std::string> unlisted;
  for (std::string& note : orphans) {
    const std::optional<bool> listed = operations_.hub_lists(note);
    if (!listed.has_value()) {
      orphan_sweep_held_ = true;
      return;
    }
    if (!*listed) {
      unlisted.push_back(std::move(note));
    }
  }
  RemoveFiles(std::move(unlisted));
}

void NoteReminderSyncService::RemoveFiles(std::vector<std::string> notes) {
  if (notes.empty()) {
    return;
  }
  operations_.begin_write([gate = &operations_.write_gate(), root = notes_root_,
                           notes = std::move(notes)]() -> project::FileWriteService::Continuation {
    for (const std::string& note : notes) {
      if (!notes::StoreReminderFile(*gate, root, note, std::nullopt)) {
        util::Log("note reminders: the reminder file of a deleted note could not be removed: " + note);
      }
    }
    return {};
  });
}

void NoteReminderSyncService::ReadPulled(std::vector<std::filesystem::path> files) {
  operations_.begin_write([this, files = std::move(files)]() -> project::FileWriteService::Continuation {
    std::vector<std::pair<std::string, std::optional<notes::ReminderRecord>>> pulled;
    for (const std::filesystem::path& file : files) {
      if (std::optional<std::string> note = notes::ReminderNoteOf(file.lexically_relative(notes_root_).generic_string())) {
        pulled.emplace_back(std::move(*note), notes::ReadReminderFile(file));
      }
    }
    return [this, pulled = std::move(pulled)]() mutable {
      for (auto& [note, record] : pulled) {
        reminders_.Pulled(note, std::move(record));
      }
    };
  });
}

void NoteReminderSyncService::RingHeldLaunch() {
  operations_.begin_write([this]() -> project::FileWriteService::Continuation {
    return [this, on_disk = notes::ReadReminderFolder(notes_root_).reminders]() { reminders_.RingHeldLaunch(on_disk); };
  });
}

}
