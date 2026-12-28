#include "workspace/notes/NoteDeleteUndo.h"

#include <utility>

#include "project/NotesLibrary.h"
#include "util/InvokeIfSet.h"
#include "workspace/notes/NotesWork.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

std::string Named(const NoteDeleteUndo::Deleted& deleted) {
  return (deleted.folder ? "the folder " : "") + notes::QuotedNoteName(deleted.name);
}

std::vector<std::filesystem::path> PlacesOf(const NoteDeleteUndo::Deleted& deleted) {
  std::vector<std::filesystem::path> places;
  for (const platform::TrashedPath& moved : deleted.moved) {
    places.push_back(moved.deleted_from);
  }
  return places;
}

}

NoteDeleteUndo::NoteDeleteUndo(project::FileWriteService& writes, NotesFolderListings& listings, Inputs inputs)
    : writes_(writes), listings_(listings), inputs_(std::move(inputs)) {}

void NoteDeleteUndo::Notify(NotificationService::Tone tone, std::string message,
                            std::vector<NotificationAction> actions) {
  util::InvokeIfSet(inputs_.notify, NotificationService::Request{.tone = tone,
                                                                 .key = std::string(kNoteDeletedNotificationKey),
                                                                 .message = std::move(message),
                                                                 .actions = std::move(actions)});
}

void NoteDeleteUndo::Offer(Deleted deleted) {
  const bool kept = !deleted.kept_attachments.empty();
  std::string message = kept ? "Could not move the attachment " + notes::QuotedNoteName(deleted.kept_attachments.front()) +
                                   " of the note " + notes::QuotedNoteName(deleted.name) + " to the trash"
                             : "Moved " + Named(deleted) + " to the trash";
  pending_ = Pending{.id = ++offers_, .deleted = std::move(deleted)};
  Notify(kept ? NotificationService::Tone::Warning : NotificationService::Tone::Info, std::move(message),
         {NotificationAction{.label = "Undo", .id = ActionId::UndoNoteDelete, .args = {std::to_string(pending_->id)}}});
}

void NoteDeleteUndo::Undo(std::string_view offer) {
  if (!pending_.has_value() || std::to_string(pending_->id) != offer) {
    Notify(NotificationService::Tone::Warning, "That delete can no longer be undone here. Look in the trash.");
    return;
  }
  Deleted deleted = std::move(std::exchange(pending_, std::nullopt)->deleted);
  util::InvokeIfSet(inputs_.sync_expect, PlacesOf(deleted));
  BeginGuardedNotesWork(writes_, alive_, [this, deleted = std::move(deleted)]() mutable {
    notes::RestoredFromTrash restored = notes::RestoreTrashed(deleted.moved);
    return [this, deleted = std::move(deleted), restored = std::move(restored)]() mutable {
      Restored(deleted, std::move(restored));
    };
  });
}

void NoteDeleteUndo::Restored(const Deleted& deleted, notes::RestoredFromTrash restored) {
  if (!restored.ok()) {
    util::InvokeIfSet(inputs_.mutation_ended, PlacesOf(deleted));
    Notify(NotificationService::Tone::Warning, "Could not put back " + Named(deleted) + ": " + restored.refusal);
    return;
  }
  const std::filesystem::path& place = deleted.moved.front().deleted_from;
  util::InvokeIfSet(inputs_.sync_changes, std::move(restored.changes));
  util::InvokeIfSet(inputs_.mutation_ended, PlacesOf(deleted));
  if (deleted.folder) {
    const std::string folder = notes::NotesFolderOf(place).value_or(std::string());
    listings_.RecordCreatedFolder(notes::ParentFolder(folder), deleted.name);
  } else {
    listings_.RecordCreatedNote(notes::NoteFolderOf(place).value_or(std::string()), deleted.name);
  }
  listings_.WatchAgainIfPolling();
  if (!deleted.reminders.empty()) {
    util::InvokeIfSet(inputs_.restore_reminders, deleted.reminders);
  }
  Notify(NotificationService::Tone::Info, "Put back " + Named(deleted));
  util::InvokeIfSet(inputs_.changed, place.string());
}

}
