#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "project/NotesLibrary.h"
#include "project/NotesMigration.h"
#include "project/ProjectId.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

namespace microide::workspace {

class NotesLayoutMigration {
 public:
  struct Io {
    std::function<bool(PersistedNotesLayoutState* state)> load_layout;
    std::function<bool(const PersistedNotesLayoutState& state)> save_layout;
    std::function<bool(PersistedNoteRemindersState* state)> load_reminders;
    std::function<bool(const PersistedNoteRemindersState& state)> save_reminders;
    project::notes::ProjectLabelOfKey label_of_key;
  };

  struct Result {
    std::vector<project::notes::LegacyFolderMove> moves;
    std::vector<std::string> left_behind;
    std::error_code error;
  };

  [[nodiscard]] static Result Run(const std::filesystem::path& notes_root, const Io& io);
  [[nodiscard]] static Result RunAgain(const std::filesystem::path& notes_root, const Io& io);
  [[nodiscard]] static std::vector<project::notes::LegacyFolderMove> Merged(
      std::vector<project::notes::LegacyFolderMove> recorded,
      const std::vector<project::notes::LegacyFolderMove>& added);
  [[nodiscard]] static bool ListsOldFolders(const project::notes::FolderListing& root_listing);
  [[nodiscard]] static std::filesystem::path RecordPath();
  [[nodiscard]] static std::vector<std::pair<std::string, std::string>> ProjectLabels(
      const std::vector<project::ProjectId>& recent_projects);
  [[nodiscard]] static Io RecordIo(const PersistenceService& persistence,
                                   std::vector<std::pair<std::string, std::string>> project_labels);
};

}
