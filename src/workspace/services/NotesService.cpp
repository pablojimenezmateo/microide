#include "workspace/services/NotesService.h"

#include "workspace/services/PromptSurfaceService.h"

#include <algorithm>
#include <ctime>
#include <set>
#include <span>
#include <utility>

#include "project/NoteHistory.h"
#include "util/InvokeIfSet.h"
#include "util/Parse.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/WorkspaceUiText.h"
#include "workspace/notes/NotesWork.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"

namespace microide::workspace {

namespace notes = project::notes;
using TreeOp = project::FileWriteGate::TreeOp;

namespace {

constexpr std::string_view kNoDataDirectory = "Notes need a data directory: set XDG_DATA_HOME or HOME";

void CarryHistory(const std::filesystem::path& root, const std::filesystem::path& from,
                  const std::filesystem::path& to) {
  (void)notes::MoveHistory(root, from.lexically_relative(root).generic_string(),
                           to.lexically_relative(root).generic_string());
}

std::string NoteNameOf(const std::filesystem::path& note) { return note.stem().string(); }

bool NewerFirst(const NotesService::NoteEntry& a, const NotesService::NoteEntry& b) {
  return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
}

}

NotesService::Io NotesService::LocalIo() {
  return Io{
      .list_folder = [](const std::filesystem::path& folder) { return notes::ListFolder(folder); },
      .create_note = [](const std::filesystem::path& note,
                        std::error_code* error) { return notes::CreateNoteExclusive(note, error); },
      .create_folder = [](const std::filesystem::path& folder,
                          std::error_code* error) { return notes::CreateFolderExclusive(folder, error); },
      .rename_entry = [](const std::filesystem::path& from, const std::filesystem::path& to,
                         std::error_code* error) { return notes::RenameEntryExclusive(from, to, error); },
      .move_note = [](const std::filesystem::path& note, const std::filesystem::path& destination,
                      std::span<const notes::OpenNoteText> open_notes) {
        return notes::MoveNote(note, destination, open_notes);
      },
      .move_to_trash = [](const std::filesystem::path& path) { return notes::TrashNote(path); },
      .store_file = [](const std::filesystem::path& folder, const std::filesystem::path& source,
                       std::string_view desired,
                       std::error_code* error) { return notes::StoreAttachment(folder, source, desired, error); },
      .store_bytes = [](const std::filesystem::path& folder, std::span<const std::byte> bytes,
                        std::string_view desired,
                        std::error_code* error) { return notes::StoreAttachment(folder, bytes, desired, error); },
      .discard_attachment = [](const std::filesystem::path& stored) { (void)notes::DiscardAttachment(stored); },
      .orphaned_attachments =
          [](const std::filesystem::path& folder, const std::filesystem::path& note,
             std::span<const notes::OpenNoteText> open_notes) {
            return notes::OrphanedAttachments(folder, note, open_notes);
          },
      .list_note_tree = [](const std::filesystem::path& root,
                           const std::function<bool()>& stop) { return notes::ListNoteTree(root, stop); },
      .list_folder_tree = [](const std::filesystem::path& root) { return notes::ListFolderTree(root); },
      .read_note = [](const std::filesystem::path& note,
                      std::string& text) { return util::ReadFileForTextSearch(note, text); },
  };
}

NotesService::NotesService(project::FileWriteService& writes, project::FileReadService& reads, Services services,
                           Operations operations, Io io)
    : writes_(writes),
      reads_(reads),
      services_(services),
      operations_(std::move(operations)),
      io_(std::move(io)),
      listings_(writes_, NotesFolderListings::Inputs{.list_folder = io_.list_folder,
                                                     .has_project = [this] { return HasProject(); },
                                                     .expanded = [this](std::string_view folder) { return Expanded(folder); },
                                                     .sync_works = [this] { return SyncWorks(); },
                                                     .sync_rescan = operations_.sync_rescan,
                                                     .changed = [this] { Changed(); },
                                                     .rescanned = [this] { search_.Restart(); }}),
      search_(reads_, writes_, listings_,
              NotesSearch::Inputs{.has_project = [this] { return HasProject(); },
                                  .expanded = [this](std::string_view folder) { return Expanded(folder); },
                                  .open_note_texts = operations_.open_note_texts,
                                  .list_note_tree = io_.list_note_tree,
                                  .read_note = io_.read_note,
                                                                    .changed = [this] { Changed(); }}) {}

const std::filesystem::path& NotesService::Root() { return notes::NotesRoot(); }

std::optional<std::string> NotesService::FolderOfPath(const std::filesystem::path& folder_path) {
  return notes::NotesFolderOf(folder_path);
}

bool NotesService::HasProject() const {
  return operations_.project_root && !operations_.project_root().empty();
}

NotesTreeState* NotesService::TreeState() const { return operations_.tree ? &operations_.tree() : nullptr; }

bool NotesService::Expanded(std::string_view folder) const {
  if (folder.empty()) {
    return true;
  }
  const NotesTreeState* tree = TreeState();
  return tree != nullptr && tree->expanded.contains(folder);
}

void NotesService::Expand(std::string_view folder) {
  NotesTreeState* tree = TreeState();
  if (tree == nullptr || folder.empty()) {
    return;
  }
  std::size_t end = 0;
  while (end != std::string_view::npos) {
    end = folder.find('/', end + 1);
    tree->expanded.emplace(folder.substr(0, end));
  }
}

bool NotesService::RevealNote(const std::filesystem::path& note) {
  const std::optional<std::string> folder = notes::NoteFolderOf(note);
  if (!folder.has_value()) {
    return false;
  }
  bool shown = true;
  for (std::string ancestor = *folder; !ancestor.empty(); ancestor = notes::ParentFolder(ancestor)) {
    shown = shown && Expanded(ancestor);
  }
  if (shown) {
    return false;
  }
  Expand(*folder);
  return true;
}

bool NotesService::SyncWorks() const {
  const std::optional<NotesSyncLine> line = operations_.sync_line ? operations_.sync_line() : std::nullopt;
  return line.has_value() && line->status == plugin::PluginHost::SidebarItem::Status::Working;
}

void NotesService::Dispatch(std::function<std::function<void()>()> job) {
  BeginGuardedNotesWork(writes_, alive_, std::move(job));
}

bool NotesService::RefuseWithoutAProject() {
  if (HasProject()) {
    return false;
  }
  Notify(NotificationService::Tone::Warning, std::string(kNotesNeedAProject));
  return true;
}

void NotesService::Changed(std::string_view select_row) {
  if (operations_.listing_changed) {
    operations_.listing_changed(select_row);
  }
}

void NotesService::Notify(NotificationService::Tone tone, std::string message) {
  if (operations_.notify) {
    operations_.notify(NotificationService::Request{.tone = tone, .message = std::move(message)});
  }
}

void NotesService::ForgetFolderListings(std::string_view folder) {
  listings_.Forget(folder);
  if (NotesTreeState* tree = TreeState()) {
    std::erase_if(tree->expanded,
                  [folder](const std::string& entry) { return notes::IsSameOrInsideFolder(folder, entry); });
  }
}

void NotesService::ReplaceFolderPrefix(std::string_view from, std::string_view to) {
  listings_.ReplaceFolderPrefix(from, to);
  if (NotesTreeState* tree = TreeState()) {
    std::set<std::string, std::less<>> expanded;
    for (const std::string& folder : tree->expanded) {
      expanded.insert(notes::IsSameOrInsideFolder(from, folder) ? notes::MovedFolder(folder, from, to) : folder);
    }
    tree->expanded = std::move(expanded);
  }
}

NotesService::NameRefusal NotesService::ValidateIn(std::string_view folder, std::string_view name, bool for_folder,
                                                   std::string_view except) const {
  FolderListing listing;
  if (const FolderListing* listed = listings_.Listing(folder)) {
    listing = *listed;
  }
  if (!except.empty()) {
    if (for_folder) {
      std::erase_if(listing.folders, [except](const notes::FolderEntry& entry) { return entry.name == except; });
    } else {
      std::erase_if(listing.notes, [except](const NoteEntry& entry) { return entry.name == except; });
    }
  }
  return for_folder ? notes::ValidateFolderName(name, listing) : notes::ValidateNoteName(name, listing);
}

NotesService::NameRefusal NotesService::CreateNote(std::string_view folder, std::string_view name) {
  if (RefuseWithoutAProject()) {
    return NameRefusal::None;
  }
  const NameRefusal refusal = ValidateIn(folder, name, false, {});
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path folder_path = notes::FolderPath(Root(), folder);
  if (folder_path.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return NameRefusal::None;
  }
  const std::filesystem::path note = notes::NotePath(folder_path, name);
  Dispatch([this, create = io_.create_note, note, folder = std::string(folder), name = std::string(name)]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note, folder, name]() {
      if (!created) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note named " + QuotedNoteName(name) + " already exists"
                                               : "Could not create the note " + QuotedNoteName(name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      SyncWrote(note);
      listings_.RecordCreatedNote(folder, name);
      Expand(folder);
      listings_.WatchAgainIfPolling();
      if (HasProject() && operations_.open_note) {
        operations_.open_note(note, KeyboardAfterOpen::MovesToTheEditor);
      }
      Changed(note.string());
    };
  });
  return NameRefusal::None;
}

NotesService::NameRefusal NotesService::CreateFolder(std::string_view parent, std::string_view name) {
  if (RefuseWithoutAProject()) {
    return NameRefusal::None;
  }
  const NameRefusal refusal = ValidateIn(parent, name, true, {});
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  const std::filesystem::path root = Root();
  if (root.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return NameRefusal::None;
  }
  std::string folder = notes::ChildFolder(parent, name);
  const std::filesystem::path folder_path = notes::FolderPath(root, folder);
  Dispatch([this, create = io_.create_folder, folder_path, parent = std::string(parent), folder = std::move(folder),
            name = std::string(name)]() {
    std::error_code error;
    const bool created = create(folder_path, &error);
    return [this, created, error, folder_path, parent, folder, name]() {
      if (!created) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note or folder named " + QuotedNoteName(name) + " already exists"
                                               : "Could not create the folder " + QuotedNoteName(name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      SyncTreeOps({TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = folder_path}});
      listings_.RecordCreatedFolder(parent, name);
      Expand(parent);
      Changed(NotesFolderRowId(folder));
    };
  });
  return NameRefusal::None;
}

std::string NotesService::CommitNamePrompt(PromptSurfaceState::Action action, const std::filesystem::path& path,
                                           std::string_view name) {
  const std::string folder = notes::NotesFolderOf(path).value_or(std::string());
  NameRefusal refusal = NameRefusal::None;
  bool names_a_folder = false;
  switch (action) {
    case PromptSurfaceState::Action::NewNote:
      refusal = CreateNote(folder, name);
      break;
    case PromptSurfaceState::Action::NewNoteFolder:
      names_a_folder = true;
      refusal = CreateFolder(folder, name);
      break;
    case PromptSurfaceState::Action::RenameNote:
      names_a_folder = !notes::IsNote(path);
      refusal = Rename(path, name);
      break;
    default:
      break;
  }
  return DescribeNoteNameRefusal(refusal, name, names_a_folder);
}

void NotesService::OpenNote(const std::filesystem::path& note, KeyboardAfterOpen keyboard) {
  if (!RefuseWithoutAProject() && operations_.open_note) {
    operations_.open_note(note, keyboard);
  }
}

void NotesService::OpenQuickNote() {
  if (RefuseWithoutAProject()) {
    return;
  }
  const std::filesystem::path root = Root();
  if (root.empty()) {
    Notify(NotificationService::Tone::Error, std::string(kNoDataDirectory));
    return;
  }
  const std::filesystem::path note = notes::NotePath(root, notes::kQuickNoteName);
  Dispatch([this, create = io_.create_note, note]() {
    std::error_code error;
    const bool created = create(note, &error);
    return [this, created, error, note]() {
      if (!created && error != std::errc::file_exists) {
        Notify(NotificationService::Tone::Error,
               "Could not create the note " + QuotedNoteName(notes::kQuickNoteName) + ": " + util::DescribeWriteError(error));
        return;
      }
      if (created) {
        SyncWrote(note);
        listings_.RecordCreatedNote({}, std::string(notes::kQuickNoteName));
        Changed();
      }
      if (!HasProject()) {
        return;
      }
      if (operations_.open_note) {
        operations_.open_note(note, KeyboardAfterOpen::MovesToTheEditor);
      }
      if (operations_.place_caret_at_end) {
        operations_.place_caret_at_end(note);
      }
    };
  });
}

void NotesService::SyncWrote(const std::filesystem::path& path) const {
  util::InvokeIfSet(operations_.sync_wrote, path);
}

void NotesService::SyncTreeOps(std::vector<TreeOp> ops) const {
  if (!ops.empty()) {
    util::InvokeIfSet(operations_.sync_tree_ops, std::move(ops));
  }
}

void NotesService::ExpectSync(std::vector<std::filesystem::path> paths) const {
  util::InvokeIfSet(operations_.sync_expect, std::move(paths));
}

NotesService::SyncSettle::SyncSettle(const NotesService& service, std::vector<std::filesystem::path> paths)
    : service_(service), paths_(std::move(paths)) {}

NotesService::SyncSettle::~SyncSettle() { util::InvokeIfSet(service_.operations_.sync_settle, std::move(paths_)); }

void NotesService::SyncMovedNote(const notes::NoteMove& moved) const {
  std::vector<TreeOp> ops{TreeOp{.kind = TreeOp::Kind::Rename, .path = moved.from, .new_path = moved.to}};
  const std::filesystem::path source = notes::AttachmentsFolder(moved.from.parent_path());
  for (const std::string& removed : moved.removed_from_source) {
    ops.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = source / removed});
  }
  SyncTreeOps(std::move(ops));
  const std::filesystem::path target = notes::AttachmentsFolder(moved.to.parent_path());
  for (const std::string& copied : moved.copied_attachments) {
    SyncWrote(target / copied);
  }
  if (moved.rewrote_note) {
    SyncWrote(moved.to);
  }
}

void NotesService::FinishRename(const std::filesystem::path& from, const std::filesystem::path& to, bool folder) {
  SyncTreeOps({TreeOp{.kind = TreeOp::Kind::Rename, .path = from, .new_path = to}});
  if (operations_.follow_rename) {
    operations_.follow_rename(from, to);
  }
  Changed(folder ? NotesFolderRowId(notes::NotesFolderOf(to, Root()).value_or(std::string())) : to.string());
}

NotesService::NameRefusal NotesService::Rename(const std::filesystem::path& path, std::string_view new_name) {
  const std::filesystem::path root = Root();
  if (const std::optional<std::string> folder = notes::NoteFolderOf(path, root)) {
    const std::string old_name = NoteNameOf(path);
    if (new_name == old_name) {
      return NameRefusal::None;
    }
    const NameRefusal refusal = ValidateIn(*folder, new_name, false, old_name);
    if (refusal != NameRefusal::None) {
      return refusal;
    }
    const std::filesystem::path target = notes::NotePath(path.parent_path(), new_name);
    ExpectSync({path, target});
    in_flight_.push_back(path);
    in_flight_.push_back(target);
    Dispatch([this, rename = io_.rename_entry, root, path, target, folder = *folder, old_name,
              name = std::string(new_name)]() {
      std::error_code error;
      const bool renamed = rename(path, target, &error);
      if (renamed) {
        CarryHistory(root, path, target);
      }
      return [this, renamed, error, path, target, folder, old_name, name]() {
        const SyncSettle settle(*this, {path, target});
        std::erase(in_flight_, path);
        std::erase(in_flight_, target);
        if (!renamed) {
          Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning
                                                 : NotificationService::Tone::Error,
                 error == std::errc::file_exists ? "A note named " + QuotedNoteName(name) + " already exists"
                                                 : "Could not rename the note " + QuotedNoteName(old_name) + ": " +
                                                       util::DescribeWriteError(error));
          return;
        }
        if (FolderListing* const listed_here = listings_.Edit(folder)) {
          for (NoteEntry& entry : listed_here->notes) {
            if (entry.name == old_name) {
              entry.name = name;
            }
          }
          notes::SortNewestFirst(listed_here->notes);
        }
        FinishRename(path, target, false);
      };
    });
    return NameRefusal::None;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(path, root);
  if (!folder.has_value() || folder->empty()) {
    return NameRefusal::None;
  }
  const std::string old_name(notes::FolderName(*folder));
  if (new_name == old_name) {
    return NameRefusal::None;
  }
  const std::string parent = notes::ParentFolder(*folder);
  const NameRefusal refusal = ValidateIn(parent, new_name, true, old_name);
  if (refusal != NameRefusal::None) {
    return refusal;
  }
  std::string renamed_folder = notes::ChildFolder(parent, new_name);
  const std::filesystem::path from = notes::FolderPath(root, *folder);
  const std::filesystem::path to = notes::FolderPath(root, renamed_folder);
  ExpectSync({from, to});
  in_flight_.push_back(from);
  in_flight_.push_back(to);
  Dispatch([this, rename = io_.rename_entry, root, from, to, parent, folder = *folder,
            renamed_folder = std::move(renamed_folder), old_name, name = std::string(new_name)]() {
    std::error_code error;
    const bool renamed = rename(from, to, &error);
    if (renamed) {
      CarryHistory(root, from, to);
    }
    return [this, renamed, error, from, to, parent, folder, renamed_folder, old_name, name]() {
      const SyncSettle settle(*this, {from, to});
      std::erase(in_flight_, from);
      std::erase(in_flight_, to);
      if (!renamed) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists ? "A note or folder named " + QuotedNoteName(name) + " already exists"
                                               : "Could not rename the folder " + QuotedNoteName(old_name) + ": " +
                                                     util::DescribeWriteError(error));
        return;
      }
      if (FolderListing* const listed_here = listings_.Edit(parent)) {
        for (notes::FolderEntry& entry : listed_here->folders) {
          if (entry.name == old_name) {
            entry.name = name;
          }
        }
        notes::SortFoldersByName(listed_here->folders);
      }
      ReplaceFolderPrefix(folder, renamed_folder);
      FinishRename(from, to, true);
    };
  });
  return NameRefusal::None;
}

std::vector<OpenNoteSnapshot> NotesService::OpenNotesUnder(const std::filesystem::path& folder_path) const {
  if (!operations_.open_note_texts) {
    return {};
  }
  return operations_.open_note_texts([folder = folder_path.lexically_normal()](const std::filesystem::path& open) {
    return open.parent_path().lexically_normal() == folder;
  });
}

std::vector<NotesService::UnsavedNoteWrite> NotesService::UnsavedWritesWithin(const std::filesystem::path& path) const {
  if (!operations_.unsaved_note_writes) {
    return {};
  }
  return operations_.unsaved_note_writes([trashed = path.lexically_normal()](const std::filesystem::path& open) {
    return util::NormalizedPathEqualsOrWithin(open.lexically_normal(), trashed);
  });
}

std::optional<std::string> NotesService::WriteUnsaved(std::vector<UnsavedNoteWrite>& writes) {
  std::optional<std::string> failure;
  for (UnsavedNoteWrite& unsaved : writes) {
    std::error_code error;
    if (!unsaved.write(&error) && !failure.has_value()) {
      failure = "the unsaved text of " + QuotedNoteName(NoteNameOf(unsaved.path)) +
                " could not be written: " + util::DescribeWriteError(error);
    }
  }
  return failure;
}

void NotesService::Land(std::vector<UnsavedNoteWrite>& writes) {
  for (UnsavedNoteWrite& unsaved : writes) {
    unsaved.land();
  }
}

void NotesService::DeleteNote(const std::filesystem::path& note) {
  const std::optional<std::string> listed_in = notes::NoteFolderOf(note);
  if (!listed_in.has_value()) {
    return;
  }
  const std::filesystem::path folder_path = note.parent_path();
  ExpectSync({note, notes::AttachmentsFolder(folder_path)});
  in_flight_.push_back(note);
  Dispatch([this, trash = io_.move_to_trash, orphans_of = io_.orphaned_attachments, note, folder_path,
            folder = *listed_in, open_notes = OpenNotesUnder(folder_path),
            unsaved = UnsavedWritesWithin(note)]() mutable {
    const std::optional<std::string> unwritten = WriteUnsaved(unsaved);
    std::vector<notes::OpenNoteText> texts;
    texts.reserve(open_notes.size());
    for (const OpenNoteSnapshot& open : open_notes) {
      texts.push_back(notes::OpenNoteText{.path = open.path, .text = open.serialize()});
    }
    const std::vector<std::string> orphans =
        orphans_of && !unwritten.has_value() ? orphans_of(folder_path, note, texts) : std::vector<std::string>{};
    platform::TrashOperationResult result =
        unwritten.has_value() ? platform::TrashOperationResult{.ok = false, .error_message = *unwritten} : trash(note);
    std::vector<std::string> kept;
    std::vector<TreeOp> trashed;
    if (result.ok) {
      trashed.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = note});
      const std::filesystem::path attachments = notes::AttachmentsFolder(folder_path);
      for (const std::string& orphan : orphans) {
        if (trash(attachments / orphan).ok) {
          trashed.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = attachments / orphan});
        } else {
          kept.push_back(orphan);
        }
      }
    }
    return [this, result = std::move(result), note, folder, kept = std::move(kept), trashed = std::move(trashed),
            unsaved = std::move(unsaved), folder_path]() mutable {
      const SyncSettle settle(*this, {note, notes::AttachmentsFolder(folder_path)});
      std::erase(in_flight_, note);
      const std::string name = NoteNameOf(note);
      if (!result.ok) {
        Land(unsaved);
        Notify(NotificationService::Tone::Error,
               "Could not move the note " + QuotedNoteName(name) + " to the trash: " + result.error_message);
        return;
      }
      SyncTreeOps(std::move(trashed));
      if (kept.empty()) {
        Notify(NotificationService::Tone::Info, "Moved " + QuotedNoteName(name) + " to the trash");
      } else {
        Notify(NotificationService::Tone::Warning,
               "Could not move the attachment " + QuotedNoteName(kept.front()) + " of the note " + QuotedNoteName(name) +
                   " to the trash");
      }
      if (FolderListing* const listed_here = listings_.Edit(folder)) {
        std::erase_if(listed_here->notes, [&name](const NoteEntry& entry) { return entry.name == name; });
      }
      if (operations_.close_deleted) {
        operations_.close_deleted(note);
      }
      Land(unsaved);
      Changed();
    };
  });
}

void NotesService::DeleteFolder(const std::filesystem::path& folder_path, bool confirmed) {
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  if (confirmed) {
    TrashFolder(folder_path);
    return;
  }
  Dispatch([this, list = io_.list_note_tree, folder_path, folder = *folder]() {
    const std::size_t count = list ? list(folder_path, {}).size() : 0;
    return [this, count, folder_path, folder]() {
      if (count == 0) {
        TrashFolder(folder_path);
        return;
      }
      const std::string noun = count == 1 ? "note" : "notes";
      services_.prompt_surfaces.OpenConfirmCommandPrompt(
          "notes-delete " + QuoteCommandArg(folder), "Move the folder " + QuotedNoteName(notes::FolderName(folder)) +
                                                         " and its " + std::to_string(count) + " " + noun +
                                                         " to the trash?");
    };
  });
}

void NotesService::TrashFolder(const std::filesystem::path& folder_path) {
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  ExpectSync({folder_path});
  in_flight_.push_back(folder_path);
  Dispatch([this, trash = io_.move_to_trash, folder_path, folder = *folder,
            unsaved = UnsavedWritesWithin(folder_path)]() mutable {
    const std::optional<std::string> unwritten = WriteUnsaved(unsaved);
    platform::TrashOperationResult result =
        unwritten.has_value() ? platform::TrashOperationResult{.ok = false, .error_message = *unwritten}
                              : trash(folder_path);
    return [this, result = std::move(result), folder_path, folder, unsaved = std::move(unsaved)]() mutable {
      const SyncSettle settle(*this, {folder_path});
      std::erase(in_flight_, folder_path);
      const std::string name(notes::FolderName(folder));
      if (!result.ok) {
        Land(unsaved);
        Notify(NotificationService::Tone::Error,
               "Could not move the folder " + QuotedNoteName(name) + " to the trash: " + result.error_message);
        return;
      }
      SyncTreeOps({TreeOp{.kind = TreeOp::Kind::Trash, .path = folder_path}});
      Notify(NotificationService::Tone::Info, "Moved the folder " + QuotedNoteName(name) + " to the trash");
      if (FolderListing* const listed_here = listings_.Edit(notes::ParentFolder(folder))) {
        std::erase_if(listed_here->folders,
                      [&name](const notes::FolderEntry& entry) { return entry.name == name; });
      }
      ForgetFolderListings(folder);
      if (operations_.close_deleted) {
        operations_.close_deleted(folder_path);
      }
      Land(unsaved);
      Changed();
    };
  });
}

void NotesService::Move(const std::filesystem::path& path, std::string_view destination_folder) {
  if (RefuseWithoutAProject()) {
    return;
  }
  if (!destination_folder.empty() && !notes::IsNotesFolderPath(destination_folder)) {
    Notify(NotificationService::Tone::Warning, "There is no notes folder " + QuotedNoteName(destination_folder) + ".");
    return;
  }
  if (notes::IsNote(path)) {
    MoveNote(path, std::string(destination_folder));
  } else {
    MoveFolder(path, std::string(destination_folder));
  }
}

void NotesService::MoveNote(const std::filesystem::path& note, std::string destination) {
  const std::filesystem::path root = Root();
  const std::string source = notes::NoteFolderOf(note, root).value_or(std::string());
  const std::string name = NoteNameOf(note);
  if (source == destination) {
    Notify(NotificationService::Tone::Warning,
           QuotedNoteName(name) + " is already in " + NotesFolderDisplay(destination) + ".");
    return;
  }
  const std::filesystem::path destination_path = notes::FolderPath(root, destination);
  std::vector<std::filesystem::path> touched{note, notes::AttachmentsFolder(note.parent_path()),
                                             destination_path / note.filename(),
                                             notes::AttachmentsFolder(destination_path)};
  ExpectSync(touched);
  in_flight_.push_back(note);
  Dispatch([this, move = io_.move_note, root, note, destination_path, touched = std::move(touched),
            open_notes = OpenNotesUnder(note.parent_path()), source, destination, name]() {
    std::vector<notes::OpenNoteText> texts;
    texts.reserve(open_notes.size());
    for (const OpenNoteSnapshot& open : open_notes) {
      texts.push_back(notes::OpenNoteText{.path = open.path, .text = open.serialize()});
    }
    notes::NoteMoveResult result =
        move ? move(note, destination_path, texts) : notes::NoteMoveResult{.error = std::make_error_code(std::errc::io_error)};
    if (result.moved.has_value()) {
      CarryHistory(root, result.moved->from, result.moved->to);
    }
    return [this, result = std::move(result), note, source, destination, name, touched]() {
      const SyncSettle settle(*this, touched);
      std::erase(in_flight_, note);
      if (!result.moved.has_value()) {
        if (result.error == std::errc::file_exists) {
          const FolderListing* listing = listings_.Listing(destination);
          const bool folder = listing != nullptr &&
                              std::ranges::any_of(listing->folders, [&name](const notes::FolderEntry& entry) {
                                return entry.name == name;
                              });
          Notify(NotificationService::Tone::Warning, NotesFolderDisplay(destination) + " already has a " +
                                                         (folder ? "folder" : "note") + " named " + QuotedNoteName(name) +
                                                         ".");
        } else {
          Notify(NotificationService::Tone::Error,
                 "Could not move the note " + QuotedNoteName(name) + ": " + util::DescribeWriteError(result.error));
        }
        return;
      }
      std::optional<NoteEntry> entry;
      if (FolderListing* const listed_here = listings_.Edit(source)) {
        std::vector<NoteEntry>& listed = listed_here->notes;
        if (const auto found = std::ranges::find(listed, name, &NoteEntry::name); found != listed.end()) {
          entry = *found;
          listed.erase(found);
        }
      }
      if (FolderListing* const listed_here = listings_.Edit(destination); listed_here != nullptr && entry.has_value()) {
        listed_here->notes.push_back(*entry);
        std::ranges::sort(listed_here->notes, NewerFirst);
      }
      if (!result.moved->left_in_source.empty()) {
        Notify(NotificationService::Tone::Warning,
               "Could not remove the attachment " + QuotedNoteName(result.moved->left_in_source.front()) +
                   " from the note's old folder");
      }
      SyncMovedNote(*result.moved);
      if (operations_.follow_rename) {
        operations_.follow_rename(result.moved->from, result.moved->to);
      }
      if (!result.moved->renamed_attachments.empty() && !result.moved->rewrote_note && operations_.rewrite_links) {
        operations_.rewrite_links(result.moved->to, result.moved->renamed_attachments);
      }
      Expand(destination);
      Changed(result.moved->to.string());
    };
  });
}

void NotesService::MoveFolder(const std::filesystem::path& folder_path, std::string destination) {
  const std::filesystem::path root = Root();
  const std::optional<std::string> folder = notes::NotesFolderOf(folder_path, root);
  if (!folder.has_value() || folder->empty()) {
    return;
  }
  if (notes::IsSameOrInsideFolder(*folder, destination)) {
    Notify(NotificationService::Tone::Warning, "A folder cannot be moved into itself.");
    return;
  }
  const std::string parent = notes::ParentFolder(*folder);
  const std::string name(notes::FolderName(*folder));
  if (parent == destination) {
    Notify(NotificationService::Tone::Warning, QuotedNoteName(name) + " is already in " + NotesFolderDisplay(destination) + ".");
    return;
  }
  std::string moved_folder = notes::ChildFolder(destination, name);
  const std::filesystem::path to = notes::FolderPath(root, moved_folder);
  ExpectSync({folder_path, to});
  in_flight_.push_back(folder_path);
  Dispatch([this, rename = io_.rename_entry, root, from = folder_path, to, folder = *folder, parent, destination,
            moved_folder = std::move(moved_folder), name]() {
    std::error_code error;
    const bool moved = rename(from, to, &error);
    if (moved) {
      CarryHistory(root, from, to);
    }
    return [this, moved, error, from, to, folder, parent, destination, moved_folder, name]() {
      const SyncSettle settle(*this, {from, to});
      std::erase(in_flight_, from);
      if (!moved) {
        Notify(error == std::errc::file_exists ? NotificationService::Tone::Warning : NotificationService::Tone::Error,
               error == std::errc::file_exists
                   ? NotesFolderDisplay(destination) + " already has a note or folder named " + QuotedNoteName(name) + "."
                   : "Could not move the folder " + QuotedNoteName(name) + ": " + util::DescribeWriteError(error));
        return;
      }
      if (FolderListing* const listed_here = listings_.Edit(parent)) {
        std::erase_if(listed_here->folders,
                      [&name](const notes::FolderEntry& entry) { return entry.name == name; });
      }
      listings_.RecordCreatedFolder(destination, name);
      ReplaceFolderPrefix(folder, moved_folder);
      Expand(destination);
      FinishRename(from, to, true);
    };
  });
}

void NotesService::ListMoveDestinations(const std::filesystem::path& moving,
                                        std::function<void(std::vector<FolderPick>)> deliver) {
  const std::filesystem::path root = Root();
  const std::optional<std::string> note_folder = notes::NoteFolderOf(moving, root);
  const std::optional<std::string> folder = note_folder.has_value() ? std::nullopt : notes::NotesFolderOf(moving, root);
  Dispatch([list = io_.list_folder_tree, root, note_folder, folder, deliver = std::move(deliver)]() mutable {
    std::vector<std::string> folders = list && !root.empty() ? list(root) : std::vector<std::string>{};
    folders.insert(folders.begin(), std::string());
    return [note_folder, folder, folders = std::move(folders), deliver = std::move(deliver)]() {
      std::vector<FolderPick> picks;
      for (const std::string& candidate : folders) {
        const bool own_place = note_folder.has_value() ? candidate == *note_folder
                               : folder.has_value()
                                   ? notes::IsSameOrInsideFolder(*folder, candidate) ||
                                         candidate == notes::ParentFolder(*folder)
                                   : false;
        if (!own_place) {
          picks.push_back(FolderPick{.folder = candidate, .label = NotesFolderDisplay(candidate)});
        }
      }
      deliver(std::move(picks));
    };
  });
}

void NotesService::ListHistory(const std::filesystem::path& note,
                               std::function<void(std::vector<VersionPick>)> deliver) {
  const std::filesystem::path root = Root();
  const std::string relative = note.lexically_normal().lexically_relative(root.lexically_normal()).generic_string();
  Dispatch([root, relative, deliver = std::move(deliver)]() mutable {
    std::vector<VersionPick> picks;
    for (const notes::NoteVersion& version : notes::ListVersions(root, relative)) {
      picks.push_back(VersionPick{.version = version.file, .label = notes::VersionLabel(version.replaced_ns)});
    }
    return [picks = std::move(picks), deliver = std::move(deliver)]() mutable { deliver(std::move(picks)); };
  });
}

std::optional<std::filesystem::path> NotesService::VersionNote(const std::filesystem::path& version) {
  const std::optional<std::string> owner = notes::VersionOwner(Root(), version);
  if (!owner.has_value()) {
    return std::nullopt;
  }
  return Root() / std::filesystem::path(*owner);
}

void NotesService::ReadVersion(const std::filesystem::path& version,
                               std::function<void(std::optional<VersionTexts>)> deliver) {
  const std::optional<std::filesystem::path> note = VersionNote(version);
  if (!note.has_value()) {
    deliver(std::nullopt);
    return;
  }
  Dispatch([version, note = *note, deliver = std::move(deliver)]() mutable {
    std::optional<VersionTexts> texts;
    std::optional<CompareInput> current = ReadFileCompareInput(note, true);
    std::optional<std::string> replaced = util::ReadTextFile(version);
    if (current.has_value() && replaced.has_value()) {
      const std::optional<std::int64_t> ns = util::ParseInt64(version.stem().string());
      texts = VersionTexts{
          .replaced = CompareInput{.content = std::move(*replaced),
                                   .label = note.filename().string() + std::string(kFactSeparator) +
                                            notes::VersionLabel(ns.value_or(0)),
                                   .path = {},
                                   .editable = false},
          .current = std::move(*current)};
    }
    return [texts = std::move(texts), deliver = std::move(deliver)]() mutable { deliver(std::move(texts)); };
  });
}

bool NotesService::Attach(const std::filesystem::path& note, std::vector<std::filesystem::path> sources) {
  if (sources.empty()) {
    return false;
  }
  return DispatchAttach(note, [store = io_.store_file, sources = std::move(sources)](
                                  const std::filesystem::path& attachments, std::vector<std::string>& failures) {
    std::vector<StoredAttachment> stored;
    for (const std::filesystem::path& source : sources) {
      const std::string desired = source.filename().string();
      std::error_code error;
      std::optional<std::string> name = store(attachments, source, desired, &error);
      if (name.has_value()) {
        stored.push_back(StoredAttachment{.name = std::move(*name), .origin = notes::AttachmentOrigin::Dropped});
      } else {
        failures.push_back("Could not attach " + QuotedNoteName(desired) + ": " + util::DescribeWriteError(error));
      }
    }
    return stored;
  });
}

bool NotesService::AttachPasted(const std::filesystem::path& note, std::string png) {
  if (png.empty()) {
    return false;
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  return DispatchAttach(note, [store = io_.store_bytes, png = std::move(png), desired = notes::PastedImageName(local)](
                                  const std::filesystem::path& attachments, std::vector<std::string>& failures) {
    std::error_code error;
    std::optional<std::string> name = store(attachments, std::as_bytes(std::span(png)), desired, &error);
    if (!name.has_value()) {
      failures.push_back("Could not attach the pasted image: " + util::DescribeWriteError(error));
      return std::vector<StoredAttachment>{};
    }
    return std::vector<StoredAttachment>{
        StoredAttachment{.name = std::move(*name), .origin = notes::AttachmentOrigin::Pasted}};
  });
}

bool NotesService::DispatchAttach(const std::filesystem::path& note, StoreJob store) {
  if (!notes::IsNote(note) || !operations_.open_note_document) {
    return false;
  }
  const std::filesystem::path folder = note.parent_path();
  const void* document = operations_.open_note_document(note);
  if (document == nullptr) {
    return false;
  }
  Dispatch([this, store = std::move(store), discard = io_.discard_attachment, folder, document]() {
    const std::filesystem::path attachments = notes::AttachmentsFolder(folder);
    std::vector<std::string> failures;
    std::vector<StoredAttachment> stored = store(attachments, failures);
    return [this, stored = std::move(stored), failures = std::move(failures), discard, folder, document]() {
      for (const std::string& failure : failures) {
        Notify(NotificationService::Tone::Error, failure);
      }
      if (stored.empty()) {
        return;
      }
      for (const StoredAttachment& attachment : stored) {
        SyncWrote(notes::AttachmentsFolder(folder) / attachment.name);
      }
      std::string links;
      for (const StoredAttachment& attachment : stored) {
        if (!links.empty()) {
          links.push_back('\n');
        }
        links.append(notes::FormatAttachmentLink(attachment.name, attachment.origin));
      }
      if (operations_.insert_into_note && operations_.insert_into_note(document, folder, links)) {
        return;
      }
      std::vector<std::filesystem::path> orphans;
      for (const StoredAttachment& attachment : stored) {
        orphans.push_back(notes::AttachmentsFolder(folder) / attachment.name);
      }
      ExpectSync(orphans);
      Dispatch([this, discard, orphans = std::move(orphans)]() {
        for (const std::filesystem::path& orphan : orphans) {
          discard(orphan);
        }
        return [this, orphans]() {
          const SyncSettle settle(*this, orphans);
          std::vector<TreeOp> deleted;
          for (const std::filesystem::path& orphan : orphans) {
            deleted.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = orphan});
          }
          SyncTreeOps(std::move(deleted));
        };
      });
    };
  });
  return true;
}

bool NotesService::MutationInFlight(const std::filesystem::path& note) const {
  return std::ranges::any_of(in_flight_, [&note](const std::filesystem::path& path) {
    return util::PathEqualsOrWithinNormalized(note, path);
  });
}

std::vector<plugin::PluginHost::SidebarItem> NotesService::Rows() {
  listings_.Ensure();
  std::vector<plugin::PluginHost::SidebarItem> rows;
  if (!HasProject()) {
    return rows;
  }
  if (std::optional<NotesSyncLine> sync = operations_.sync_line ? operations_.sync_line() : std::nullopt) {
    rows.push_back(plugin::PluginHost::SidebarItem{
        .label = std::move(sync->text), .id = std::string(kNotesSyncLineRowId), .depth = 0, .status = sync->status});
  }
  if (!search_.Filter().empty()) {
    AppendNotesFilterRows(rows, search_.TakeFilterTree(), operations_.reminder_mark);
    return rows;
  }
  AppendNotesTreeRows(
      rows, listings_, [this](std::string_view folder) { return Expanded(folder); }, operations_.reminder_mark);
  return rows;
}

bool NotesService::ActivateRow(const plugin::PluginHost::SidebarItem& row, KeyboardAfterOpen keyboard) {
  if (row.id == kNotesSyncLineRowId) {
    util::InvokeIfSet(operations_.sync_now);
    return true;
  }
  if (row.collapsible) {
    if (!ToggleRow(row)) {
      return false;
    }
    Changed();
    return true;
  }
  if (row.path.empty() || row.empty_state) {
    return false;
  }
  OpenNote(row.path, keyboard);
  return true;
}

bool NotesService::ToggleRow(const plugin::PluginHost::SidebarItem& row) {
  NotesTreeState* tree = TreeState();
  if (tree == nullptr || !row.collapsible || !search_.Filter().empty()) {
    return false;
  }
  const std::optional<std::string> folder = notes::NotesFolderOf(row.path);
  if (!folder.has_value() || folder->empty()) {
    return false;
  }
  if (!tree->expanded.erase(*folder)) {
    tree->expanded.insert(*folder);
  }
  return true;
}

}
