#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/services/NoteReminderService.h"
#include "workspace/services/NotesService.h"
#include "workspace/services/NotesSyncService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

namespace notes = project::notes;

constexpr std::string_view kSyncIsOff = "Notes sync is off: set notes.sync_host to the hub";
constexpr std::string_view kNoNoteOrFolder = "Select a note or folder first";

template <ActionHandler handler>
Outcome WithNotes(const ActionCall& call) {
  return call.context.HasProjectRoot() ? handler(call) : Outcome::Rejected(std::string(kNotesNeedAProject));
}

template <Outcome (*act)(const ActionCall&, const std::filesystem::path& note)>
Outcome OnTheNote(const ActionCall& call) {
  const std::optional<std::filesystem::path> note = call.context.NoteTarget();
  return note.has_value() ? act(call, *note) : Outcome::Rejected("Select a note first");
}

template <Outcome (*act)(const ActionCall&, const std::filesystem::path& note)>
Outcome OnTheNamedNote(const ActionCall& call) {
  return call.args.size() == 1 ? act(call, std::filesystem::path(call.args.front()))
                               : Outcome::Rejected("A note reminder action needs the note's path");
}

Outcome QuickNote(const ActionCall& call) {
  call.context.notes().OpenQuickNote();
  return Outcome::Handled();
}

std::optional<std::string> FolderToCreateIn(const ActionCall& call) {
  if (call.args.empty()) {
    return NotesFolderForNew(call.context.NotesTarget());
  }
  std::string named = JoinCommandArguments(call.args, 0);
  if (named == NotesService::kRootFolderArgument) {
    return std::string();
  }
  return notes::IsNotesFolderPath(named) ? std::optional(std::move(named)) : std::nullopt;
}

template <PromptSurfaceState::Action prompt>
Outcome CreateIn(const ActionCall& call) {
  const std::optional<std::string> folder = FolderToCreateIn(call);
  if (!folder.has_value()) {
    return Outcome::Rejected(JoinCommandArguments(call.args, 0) + " is not a valid folder name");
  }
  call.context.OpenNoteNamePrompt(prompt, notes::FolderPath(NotesService::Root(), *folder), {});
  return Outcome::Handled();
}

Outcome GoToNote(const ActionCall& call) {
  return Outcome::HandledIf(call.context.OpenNotePicker(JoinCommandArguments(call.args, 0)), kNotesNeedAProject);
}

Outcome Rename(const ActionCall& call) {
  const std::optional<std::filesystem::path> target = call.context.NoteOrFolderTarget();
  if (!target.has_value()) {
    return Outcome::Rejected(std::string(kNoNoteOrFolder));
  }
  const std::filesystem::path name = notes::IsNote(*target) ? target->stem() : target->filename();
  call.context.OpenNoteNamePrompt(PromptSurfaceState::Action::RenameNote, *target, name.string());
  return Outcome::Handled();
}

Outcome DeleteNamedFolder(const ActionCall& call) {
  const std::string folder = JoinCommandArguments(call.args, 0);
  if (!notes::IsNotesFolderPath(folder)) {
    return Outcome::Rejected("There is no notes folder " + folder);
  }
  call.context.notes().DeleteFolder(notes::FolderPath(NotesService::Root(), folder), true);
  return Outcome::Handled();
}

Outcome Delete(const ActionCall& call) {
  if (!call.args.empty()) {
    return DeleteNamedFolder(call);
  }
  const std::optional<std::filesystem::path> target = call.context.NoteOrFolderTarget();
  if (!target.has_value()) {
    return Outcome::Rejected(std::string(kNoNoteOrFolder));
  }
  if (notes::IsNote(*target)) {
    call.context.notes().DeleteNote(*target);
  } else {
    call.context.notes().DeleteFolder(*target, false);
  }
  return Outcome::Handled();
}

bool IsNoteOrFolder(const std::filesystem::path& path) {
  return notes::IsNote(path) || !notes::NotesFolderOf(path).value_or(std::string()).empty();
}

Outcome Move(const ActionCall& call) {
  const bool named = call.args.size() >= 2;
  const std::optional<std::filesystem::path> moving =
      named ? NotesService::Root() / call.args[1] : call.context.NoteOrFolderTarget();
  if (!moving.has_value()) {
    return Outcome::Rejected(std::string(kNoNoteOrFolder));
  }
  if (named && !IsNoteOrFolder(*moving)) {
    return Outcome::Rejected("There is no note or notes folder " + call.args[1]);
  }
  if (call.args.empty()) {
    call.context.OpenNoteFolderPicker(*moving);
  } else {
    call.context.notes().Move(
        *moving, call.args[0] == NotesService::kRootFolderArgument ? std::string() : call.args[0]);
  }
  return Outcome::Handled();
}

Outcome Remind(const ActionCall& call, const std::filesystem::path& note) {
  if (call.args.empty()) {
    call.context.OpenNoteNamePrompt(PromptSurfaceState::Action::NoteReminder, note, {});
    return Outcome::Handled();
  }
  return Outcome::HandledUnless(call.context.note_reminders().Remind(note, JoinCommandArguments(call.args, 0)));
}

Outcome RemoveReminder(const ActionCall& call, const std::filesystem::path& note) {
  return Outcome::HandledIf(call.context.note_reminders().Remove(note), "This note has no reminder");
}

Outcome PickVersion(const ActionCall& call, const std::filesystem::path& note) {
  call.context.OpenNoteHistoryPicker(note);
  return Outcome::Handled();
}

Outcome History(const ActionCall& call) {
  return call.args.empty() ? OnTheNote<PickVersion>(call)
                           : Outcome::HandledUnless(call.context.OpenNoteVersion(call.args.front()));
}

template <NoteVersions::Restore how>
Outcome RestoreVersion(const ActionCall& call) {
  const std::optional<std::filesystem::path> version =
      call.args.empty() ? call.context.ActiveNoteVersion() : std::optional<std::filesystem::path>(call.args.front());
  if (!version.has_value() || !NoteVersions::NoteOf(*version).has_value()) {
    return Outcome::Rejected("Open a version from Note History first");
  }
  call.context.notes().Versions().RestoreFrom(*version, how);
  return Outcome::Handled();
}

Outcome Open(const ActionCall& call, const std::filesystem::path& note) {
  call.context.notes().OpenNote(note, KeyboardAfterOpen::MovesToTheEditor);
  return Outcome::Handled();
}

Outcome OpenNamedNoteOrCopy(const ActionCall& call) {
  const NotesRowTarget row = call.context.NotesTarget();
  if (call.args.empty() && row.kind == TreeContextTargetKind::NotesSyncCopy) {
    return Open(call, row.path);
  }
  return OnTheNamedNote<Open>(call);
}

Outcome Snooze(const ActionCall& call, const std::filesystem::path& note) {
  (void)call.context.note_reminders().Snooze(note);
  return Outcome::Handled();
}

Outcome Acknowledge(const ActionCall& call, const std::filesystem::path& note) {
  (void)call.context.note_reminders().MarkSeen(note);
  return Outcome::Handled();
}

Outcome UndoDelete(const ActionCall& call) {
  call.context.notes().DeleteUndo().Undo(call.args.empty() ? std::string_view() : std::string_view(call.args.front()));
  return Outcome::Handled();
}

Outcome Sync(const ActionCall& call) {
  if (!call.context.notes_sync().On()) {
    return Outcome::Rejected(std::string(kSyncIsOff));
  }
  call.context.notes_sync().SyncNow();
  return Outcome::Handled();
}

Outcome ShowWaiting(const ActionCall& call) {
  if (!call.context.notes_sync().Linked()) {
    return Outcome::Rejected(std::string(kSyncIsOff));
  }
  call.context.OpenWaitingNotesPicker();
  return Outcome::Handled();
}

template <void (NotesSyncService::*settle)()>
Outcome SettleHeldDeletes(const ActionCall& call) {
  (call.context.notes_sync().*settle)();
  return Outcome::Handled();
}

Outcome ShowProblems(const ActionCall& call) {
  if (!call.context.notes_sync().On()) {
    return Outcome::Rejected(std::string(kSyncIsOff));
  }
  call.context.notes().SyncRows().SetOpen(true);
  const SidebarViewSpec* view = FindBuiltinSidebarView(SidebarMode::Notes);
  return Outcome::HandledIf(
      view != nullptr && call.context.ShowSidebarView(
                             SidebarViewInfo{.id = view->id, .label = view->label, .mode = view->mode}, {},
                             std::string(kNotesSyncLineRowId)),
      "Cannot show the Notes place");
}

Outcome SettleSave(const ActionCall& call) {
  const NotesRowTarget row = call.context.NotesTarget();
  if (row.kind != TreeContextTargetKind::NotesSyncSave || call.args.empty()) {
    return Outcome::Rejected("Select a refused save in the Notes place first");
  }
  NotesSyncService& sync = call.context.notes_sync();
  return Outcome::HandledIf(sync.SettleBlockedSaves(call.args.size() == 2 ? sync.notes() : row.path, call.args[0] == "replace"),
                            "That save is no longer refused");
}

Outcome DismissNews(const ActionCall& call) {
  const NotesRowTarget row = call.context.NotesTarget();
  return Outcome::HandledIf(row.kind == TreeContextTargetKind::NotesSyncNews && call.context.notes_sync().DismissNews(row.path),
                            "Select news of the notes sync in the Notes place first");
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Prompt = PromptSurfaceState::Action;
  ActionTable<ActionHandler> table;
  table.Assign(WithNotes<QuickNote>, {Id::QuickNote});
  table.Assign(WithNotes<CreateIn<Prompt::NewNote>>, {Id::NewNote});
  table.Assign(WithNotes<CreateIn<Prompt::NewNoteFolder>>, {Id::NewNoteFolder});
  table.Assign(GoToNote, {Id::GoToNote});
  table.Assign(Rename, {Id::RenameNote});
  table.Assign(Delete, {Id::DeleteNote});
  table.Assign(UndoDelete, {Id::UndoNoteDelete});
  table.Assign(WithNotes<Move>, {Id::MoveNote});
  table.Assign(OnTheNote<Remind>, {Id::RemindAboutNote});
  table.Assign(OnTheNote<RemoveReminder>, {Id::RemoveNoteReminder});
  table.Assign(History, {Id::NoteHistory});
  table.Assign(RestoreVersion<NoteVersions::Restore::AsCopy>, {Id::RestoreNoteVersion});
  table.Assign(RestoreVersion<NoteVersions::Restore::Replace>, {Id::ReplaceNoteWithVersion});
  table.Assign(OpenNamedNoteOrCopy, {Id::OpenNote});
  table.Assign(OnTheNamedNote<Snooze>, {Id::SnoozeNoteReminder});
  table.Assign(OnTheNamedNote<Acknowledge>, {Id::AcknowledgeNoteReminder});
  table.Assign(Sync, {Id::SyncNotes});
  table.Assign(ShowWaiting, {Id::ShowWaitingNotes});
  table.Assign(SettleHeldDeletes<&NotesSyncService::ApproveHeldDeletes>, {Id::ApproveHeldNotes});
  table.Assign(SettleHeldDeletes<&NotesSyncService::KeepHeldDeletes>, {Id::KeepHeldNotes});
  table.Assign(ShowProblems, {Id::ShowNotesSyncProblems});
  table.Assign(SettleSave, {Id::SettleNoteSave});
  table.Assign(DismissNews, {Id::DismissNotesSyncNews});
  return table;
}();

}

ActionHandler NotesActionHandler(ActionId id) { return kHandlers[id]; }

}
