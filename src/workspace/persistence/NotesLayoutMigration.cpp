#include "workspace/persistence/NotesLayoutMigration.h"

#include <algorithm>
#include <string_view>

#include "platform/AppDirectories.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include <optional>
#include <utility>

namespace microide::workspace {

namespace notes = project::notes;

namespace {

bool MoveReminders(const NotesLayoutMigration::Io& io, const std::vector<notes::LegacyFolderMove>& moves) {
  PersistedNoteRemindersState reminders;
  if (moves.empty() || !io.load_reminders || !io.load_reminders(&reminders)) {
    return true;
  }
  bool moved = false;
  for (PersistedNoteReminder& reminder : reminders.reminders) {
    if (std::optional<std::string> mapped = notes::MapLegacyRelativePath(reminder.note, moves)) {
      reminder.note = std::move(*mapped);
      moved = true;
    }
  }
  return !moved || (io.save_reminders && io.save_reminders(reminders));
}

std::vector<notes::LegacyFolderMove> WithoutLeftBehind(std::vector<notes::LegacyFolderMove> moves,
                                                       const std::vector<std::string>& left_behind) {
  std::erase_if(moves, [&left_behind](const notes::LegacyFolderMove& move) {
    return std::ranges::find(left_behind, move.from) != left_behind.end();
  });
  return moves;
}

}

std::vector<notes::LegacyFolderMove> NotesLayoutMigration::Merged(std::vector<notes::LegacyFolderMove> recorded,
                                                                 const std::vector<notes::LegacyFolderMove>& added) {
  for (const notes::LegacyFolderMove& move : added) {
    if (std::ranges::none_of(recorded, [&move](const notes::LegacyFolderMove& earlier) {
          return earlier.from == move.from;
        })) {
      recorded.push_back(move);
    }
  }
  return recorded;
}

bool NotesLayoutMigration::ListsOldFolders(const notes::FolderListing& root_listing) {
  return std::ranges::any_of(root_listing.folders, [](const notes::FolderEntry& folder) {
    return folder.name == notes::kLegacyProjectsFolder;
  });
}

std::vector<std::pair<std::string, std::string>> NotesLayoutMigration::ProjectLabels(
    const std::vector<project::ProjectId>& recent_projects) {
  std::vector<std::pair<std::string, std::string>> labels;
  labels.reserve(recent_projects.size());
  for (const project::ProjectId& id : recent_projects) {
    labels.emplace_back(ProjectStateDirectoryName(id.IoRoot()), id.Label());
  }
  return labels;
}

std::filesystem::path NotesLayoutMigration::RecordPath() {
  const std::filesystem::path state_root =
      platform::ResolveAppDirectory(platform::UserDirectoryKind::State, "microide");
  return state_root.empty() ? std::filesystem::path{} : state_root / "notes-layout";
}

NotesLayoutMigration::Io NotesLayoutMigration::RecordIo(const PersistenceService& persistence,
                                                        std::vector<std::pair<std::string, std::string>> project_labels) {
  const std::filesystem::path layout = RecordPath();
  const std::filesystem::path reminders = layout.empty() ? layout : layout.parent_path() / "reminders";
  const PersistenceService* store = &persistence;
  return Io{
      .load_layout = [store, layout](PersistedNotesLayoutState* state) {
        return store->LoadNotesLayout(layout, state);
      },
      .save_layout =
          [store, layout](const PersistedNotesLayoutState& state) {
            const bool queued = store->SaveNotesLayout(layout, state);
            store->FlushPendingWrites();
            return queued && !store->WriteFailing();
          },
      .load_reminders = [store, reminders](PersistedNoteRemindersState* state) {
        return store->LoadNoteReminders(reminders, state);
      },
      .save_reminders =
          [store, reminders](const PersistedNoteRemindersState& state) {
            const bool queued = store->SaveNoteReminders(reminders, state);
            store->FlushPendingWrites();
            return queued && !store->WriteFailing();
          },
      .label_of_key =
          [labels = std::move(project_labels)](std::string_view key) {
            const auto found = std::ranges::find(labels, key, &std::pair<std::string, std::string>::first);
            return found != labels.end() ? found->second : std::string();
          },
  };
}

NotesLayoutMigration::Result NotesLayoutMigration::RunAgain(const std::filesystem::path& notes_root, const Io& io) {
  Result result;
  if (notes_root.empty() || !io.save_layout || !notes::HasLegacyProjects(notes_root)) {
    return result;
  }
  std::vector<notes::LegacyFolderMove> plan = notes::PlanLegacyMigration(notes_root, io.label_of_key);
  if (plan.empty()) {
    return result;
  }
  PersistedNotesLayoutState record;
  if (!io.load_layout || !io.load_layout(&record)) {
    record = {};
  }
  if (!io.save_layout(PersistedNotesLayoutState{.moves = Merged(std::move(record.moves), plan), .complete = false})) {
    result.error = std::make_error_code(std::errc::io_error);
    return result;
  }
  const notes::LegacyMigrationOutcome outcome = notes::ApplyLegacyMigration(notes_root, plan);
  result.error = outcome.error;
  result.moves = WithoutLeftBehind(std::move(plan), outcome.left_behind);
  result.left_behind = outcome.left_behind;
  return result;
}

NotesLayoutMigration::Result NotesLayoutMigration::Run(const std::filesystem::path& notes_root, const Io& io) {
  Result result;
  if (notes_root.empty() || !io.load_layout || !io.save_layout) {
    return result;
  }
  PersistedNotesLayoutState record;
  const bool recorded = io.load_layout(&record);
  if (recorded && record.complete) {
    result.moves = std::move(record.moves);
    return result;
  }
  if (!recorded) {
    record.moves = notes::PlanLegacyMigration(notes_root, io.label_of_key);
    record.complete = record.moves.empty();
    if (!io.save_layout(record)) {
      result.error = std::make_error_code(std::errc::io_error);
      return result;
    }
    if (record.complete) {
      return result;
    }
  }
  const notes::LegacyMigrationOutcome outcome = notes::ApplyLegacyMigration(notes_root, record.moves);
  if (outcome.error) {
    result.error = outcome.error;
    return result;
  }
  std::vector<notes::LegacyFolderMove> moves = WithoutLeftBehind(std::move(record.moves), outcome.left_behind);
  if (!MoveReminders(io, moves)) {
    result.error = std::make_error_code(std::errc::io_error);
    return result;
  }
  if (!io.save_layout(PersistedNotesLayoutState{.moves = moves, .complete = true})) {
    result.error = std::make_error_code(std::errc::io_error);
    return result;
  }
  result.moves = std::move(moves);
  result.left_behind = outcome.left_behind;
  return result;
}

}
