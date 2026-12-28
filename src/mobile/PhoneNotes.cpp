#include "mobile/PhoneNotes.h"

#include <algorithm>
#include <climits>
#include <iterator>
#include <stop_token>
#include <system_error>
#include <utility>

#include "mobile/NoteView.h"
#include "mobile/ShownText.h"
#include "platform/Trash.h"
#include "project/NoteHistory.h"
#include "project/NotesSyncPolicy.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

namespace microide::mobile {

namespace notes = project::notes;
using TreeOp = project::FileWriteGate::TreeOp;

namespace {

std::string PlaceName(std::string_view folder) {
  return folder.empty() ? std::string("Notes") : notes::QuotedNoteName(notes::FolderName(folder));
}

std::string Noun(bool folder) { return folder ? "folder" : "note"; }

std::string CouldNot(std::string_view what, bool folder, std::string_view name, const std::error_code& error) {
  return "Could not " + std::string(what) + " the " + Noun(folder) + " " + notes::QuotedNoteName(name) + ": " +
         util::DescribeWriteError(error);
}

constexpr int kMaxCopyNames = 100;
std::optional<std::filesystem::path> FreePlace(const std::filesystem::path& wanted, bool is_folder,
                                               std::error_code& error) {
  const std::string extension = is_folder ? std::string() : wanted.extension().string();
  const std::string stem = is_folder ? wanted.filename().string() : wanted.stem().string();
  std::filesystem::path place = wanted;
  for (int number = 2;; ++number) {
    const std::filesystem::file_type type = std::filesystem::symlink_status(place, error).type();
    if (type == std::filesystem::file_type::not_found) {
      error.clear();
      return place;
    }
    if (type == std::filesystem::file_type::none) {
      return std::nullopt;
    }
    const std::string ending = " " + std::to_string(number) + extension;
    place = wanted.parent_path() / util::FileNameWithin(stem, ending, NAME_MAX);
  }
}

constexpr std::string_view kGone = "It is not there any more.";

bool Shows(const std::string& on_disk, std::string_view shown) {
  return on_disk == shown || ShownText(on_disk) == shown;
}

std::string WithParagraph(std::string note, std::string_view text) {
  while (!note.empty() && !note.ends_with("\n\n")) {
    note.push_back('\n');
  }
  note.append(text);
  if (!note.ends_with('\n')) {
    note.push_back('\n');
  }
  return note;
}

PhoneNotes::Problem ProblemOf(const std::filesystem::path& note, const NoteRewrite& rewrite) {
  switch (rewrite.outcome) {
    case NoteRewrite::Outcome::Saved:
      return std::nullopt;
    case NoteRewrite::Outcome::Declined:
      return "The note changed. Try again.";
    case NoteRewrite::Outcome::Unreadable:
      return "The note on this phone could not be read.";
    case NoteRewrite::Outcome::Failed:
      break;
  }
  return CouldNot("save", false, note.stem().string(), rewrite.error);
}

}

class PhoneNotes::Change {
 public:
  Change(const PhoneNotes& phone, std::vector<std::filesystem::path> touched)
      : link_(phone.link()), touched_(std::move(touched)) {
    if (link_ != nullptr) {
      link_->ExpectChanges(touched_);
    }
  }
  ~Change() {
    if (link_ != nullptr) {
      link_->SettleChanges(std::move(touched_));
    }
  }
  Change(const Change&) = delete;
  Change& operator=(const Change&) = delete;

  void Report(const notes::SyncedChanges& done) const {
    if (link_ == nullptr) {
      return;
    }
    link_->Applied(done.ops);
    for (const std::filesystem::path& written : done.written) {
      link_->Wrote(written);
    }
  }

 private:
  std::shared_ptr<Link> link_;
  std::vector<std::filesystem::path> touched_;
};

PhoneNotes::PhoneNotes(const std::filesystem::path& files, std::string machine_name, std::function<void()> changed)
    : root_(files / "notes"),
      trash_(files / "recently-deleted"),
      machine_name_(std::move(machine_name)),
      changed_(std::move(changed)) {}

PhoneNotes::~PhoneNotes() { StopSync(); }

PhoneNotes::Problem PhoneNotes::Prepare() const {
  std::error_code error;
  std::filesystem::create_directories(root_, error);
  return error ? Problem("The notes folder could not be made: " + error.message()) : std::nullopt;
}

void PhoneNotes::SyncUnder(SyncConditions conditions) {
  const bool waits = conditions.in_background && !conditions.on_wifi;
  if (large_transfers_wait_.exchange(waits) && !waits) {
    if (const std::shared_ptr<Link> link = this->link()) {
      link->SyncNow();
    }
  }
}

void PhoneNotes::SyncWith(Hub hub) {
  StopSync();
  auto link = std::make_shared<Link>(
      Link::Config{.host = std::move(hub.name),
                   .connect_hub = std::move(hub.connect),
                   .notes = root_,
                   .trash = trash_,
                   .machine_name = machine_name_,
                   .machine_id = {},
                   .transfer_waits =
                       [this](std::uint64_t bytes) {
                         return large_transfers_wait_.load() && bytes > kBackgroundBytesOffWifi;
                       }},
      Link::Callbacks{.changed = changed_,
                      .materialized =
                          [this](const std::vector<std::string>& paths) {
                            {
                              std::lock_guard lock(mutex_);
                              ++revision_;
                              for (const std::string& path : paths) {
                                if (std::optional<std::string> note = notes::ReminderNoteOf(path)) {
                                  pulled_reminders_.insert(std::move(*note));
                                }
                              }
                            }
                            changed_();
                          },
                      .kept_twice =
                          [this](const std::string& path, const std::string& copy) {
                            {
                              std::lock_guard lock(mutex_);
                              kept_twice_.push_back(KeptTwice{.path = path, .copy = copy});
                            }
                            changed_();
                          }});
  {
    std::lock_guard lock(mutex_);
    link_ = link;
  }
  link->Start();
}

void PhoneNotes::StopSync() {
  std::shared_ptr<Link::Departure> gone;
  {
    std::shared_ptr<Link> ended;
    std::lock_guard lock(mutex_);
    if (link_ != nullptr) {
      last_link_gone_ = link_->Gone();
      ended = std::exchange(link_, nullptr);
    }
    gone = last_link_gone_;
  }
  if (gone != nullptr) {
    (void)gone->AwaitUnless(std::stop_token());
  }
}

std::shared_ptr<PhoneNotes::Link> PhoneNotes::link() const {
  std::lock_guard lock(mutex_);
  return link_;
}

PhoneNotes::News PhoneNotes::TakeNews() {
  News news;
  if (const std::shared_ptr<Link> link = this->link()) {
    news.sync = link->status();
    news.hub = link->host();
  }
  std::lock_guard lock(mutex_);
  news.kept_twice = std::exchange(kept_twice_, {});
  news.revision = revision_;
  return news;
}

notes::FolderListing PhoneNotes::List(std::string_view folder) const {
  if (!folder.empty() && !notes::IsNotesFolderPath(folder)) {
    return {};
  }
  return notes::ListFolder(notes::FolderPath(root_, folder));
}

std::vector<std::string> PhoneNotes::Folders() const { return notes::ListFolderTree(root_); }

std::vector<notes::TreeMatch> PhoneNotes::Find(std::string_view query) const {
  std::vector<notes::TreeMatch> found = notes::MatchNotes(
      notes::ListNoteTree(root_), root_, query,
      [](const std::filesystem::path& note, std::string& text) { return util::ReadFileForTextSearch(note, text); });
  std::ranges::sort(found, [](const notes::TreeMatch& a, const notes::TreeMatch& b) {
    return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
  });
  return found;
}

std::optional<PhoneNotes::Entry> PhoneNotes::EntryAt(std::string_view relative) const {
  const std::filesystem::path path = root_ / relative;
  std::error_code error;
  const std::filesystem::file_type type = std::filesystem::symlink_status(path, error).type();
  if (type == std::filesystem::file_type::directory) {
    const std::optional<std::string> folder = notes::NotesFolderOf(path, root_);
    if (folder.has_value() && !folder->empty()) {
      return Entry{.path = path,
                   .parent = notes::ParentFolder(*folder),
                   .name = std::string(notes::FolderName(*folder)),
                   .folder = true};
    }
  } else if (type == std::filesystem::file_type::regular) {
    if (std::optional<std::string> folder = notes::NoteFolderOf(path, root_)) {
      return Entry{.path = path, .parent = std::move(*folder), .name = path.stem().string(), .folder = false};
    }
  }
  return std::nullopt;
}

PhoneNotes::Problem PhoneNotes::Refusal(std::string_view folder, std::string_view name, bool for_folder) const {
  const notes::FolderListing listing = List(folder);
  const notes::NameRefusal refusal =
      for_folder ? notes::ValidateFolderName(name, listing) : notes::ValidateNoteName(name, listing);
  return refusal == notes::NameRefusal::None ? std::nullopt
                                             : Problem(notes::DescribeNoteNameRefusal(refusal, name, for_folder));
}

PhoneNotes::Problem PhoneNotes::CreateNote(std::string_view folder, std::string_view name) {
  if (Problem refused = Refusal(folder, name, false)) {
    return refused;
  }
  const std::filesystem::path note = notes::NotePath(root_, folder, name);
  const Change change(*this, {note});
  std::error_code error;
  if (!notes::CreateNoteExclusive(note, &error)) {
    return CouldNot("create", false, name, error);
  }
  change.Report({.ops = {}, .written = {note}});
  return std::nullopt;
}

PhoneNotes::Problem PhoneNotes::CreateFolder(std::string_view parent, std::string_view name) {
  if (Problem refused = Refusal(parent, name, true)) {
    return refused;
  }
  const std::filesystem::path folder = notes::FolderPath(root_, notes::ChildFolder(parent, name));
  const Change change(*this, {folder});
  std::error_code error;
  if (!notes::CreateFolderExclusive(folder, &error)) {
    return CouldNot("create", true, name, error);
  }
  change.Report({.ops = {TreeOp{.kind = TreeOp::Kind::CreateDirectory, .path = folder}}, .written = {}});
  return std::nullopt;
}

PhoneNotes::Problem PhoneNotes::Rename(std::string_view path, std::string_view new_name) {
  const std::optional<Entry> entry = EntryAt(path);
  if (!entry.has_value()) {
    return std::string(kGone);
  }
  if (new_name == entry->name) {
    return std::nullopt;
  }
  if (Problem refused = Refusal(entry->parent, new_name, entry->folder)) {
    return refused;
  }
  return RenameEntry(*entry, entry->folder ? entry->path.parent_path() / new_name
                                           : notes::NotePath(entry->path.parent_path(), new_name));
}

PhoneNotes::Problem PhoneNotes::RenameEntry(const Entry& entry, const std::filesystem::path& to) {
  const Change change(*this, {entry.path, to, notes::ReminderPlace(root_, entry.path), notes::ReminderPlace(root_, to)});
  std::error_code error;
  if (!notes::RenameEntryExclusive(entry.path, to, &error)) {
    return CouldNot("rename", entry.folder, entry.name, error);
  }
  notes::CarryHistory(root_, entry.path, to);
  notes::SyncedChanges done{.ops = notes::CarryReminders(root_, entry.path, to), .written = {}};
  done.ops.push_back(TreeOp{.kind = TreeOp::Kind::Rename, .path = entry.path, .new_path = to});
  change.Report(done);
  return std::nullopt;
}

PhoneNotes::Problem PhoneNotes::Move(std::string_view path, std::string_view destination) {
  const std::optional<Entry> entry = EntryAt(path);
  if (!entry.has_value()) {
    return std::string(kGone);
  }
  if (!destination.empty() && !notes::IsNotesFolderPath(destination)) {
    return "There is no notes folder " + notes::QuotedNoteName(destination) + ".";
  }
  if (entry->parent == destination) {
    return notes::QuotedNoteName(entry->name) + " is already in " + PlaceName(destination) + ".";
  }
  if (entry->folder && notes::IsSameOrInsideFolder(notes::ChildFolder(entry->parent, entry->name), destination)) {
    return "A folder cannot be moved into itself.";
  }
  if (Problem refused = Refusal(destination, entry->name, entry->folder)) {
    return refused;
  }
  const std::filesystem::path target = notes::FolderPath(root_, destination);
  return entry->folder ? RenameEntry(*entry, target / entry->name) : MoveNote(*entry, target);
}

PhoneNotes::Problem PhoneNotes::MoveNote(const Entry& note, const std::filesystem::path& destination) {
  const std::filesystem::path to = destination / note.path.filename();
  const Change change(*this, {note.path, notes::AttachmentsFolder(note.path.parent_path()), to,
                              notes::AttachmentsFolder(destination), notes::ReminderPlace(root_, note.path),
                              notes::ReminderPlace(root_, to)});
  const notes::NoteMoveResult result = notes::MoveNote(note.path, destination, {});
  if (!result.moved.has_value()) {
    return CouldNot("move", false, note.name, result.error);
  }
  notes::CarryHistory(root_, result.moved->from, result.moved->to);
  notes::SyncedChanges done = notes::ChangesOf(*result.moved);
  std::ranges::move(notes::CarryReminders(root_, result.moved->from, result.moved->to), std::back_inserter(done.ops));
  change.Report(done);
  if (!result.moved->left_in_source.empty()) {
    return "Could not remove the attachment " + notes::QuotedNoteName(result.moved->left_in_source.front()) +
           " from the note's old folder";
  }
  return std::nullopt;
}

PhoneNotes::Problem PhoneNotes::Delete(std::string_view path) {
  const std::optional<Entry> entry = EntryAt(path);
  if (!entry.has_value()) {
    return std::string(kGone);
  }
  const std::filesystem::path folder = entry->path.parent_path();
  const std::vector<std::string> attachments =
      entry->folder ? std::vector<std::string>{} : notes::OrphanedAttachments(folder, entry->path, {});
  const std::filesystem::path reminders = notes::ReminderPlace(root_, entry->path);
  const Change change(*this, {entry->path, notes::AttachmentsFolder(folder), reminders});
  const notes::TrashMover trash = [this](const std::filesystem::path& deleted) {
    return platform::MovePathToTrashFolder(trash_, deleted, deleted);
  };
  notes::TrashedNote trashed = notes::TrashNoteWithAttachments(entry->path, attachments, trash);
  if (!trashed.result.ok) {
    return "Could not delete the " + Noun(entry->folder) + " " + notes::QuotedNoteName(entry->name) + ": " +
           trashed.result.error_message;
  }
  std::error_code error;
  const bool had_reminders = std::filesystem::exists(reminders, error);
  const bool kept_reminders = had_reminders && !trash(reminders).ok;
  if (had_reminders && !kept_reminders) {
    trashed.ops.push_back(TreeOp{.kind = TreeOp::Kind::Trash, .path = reminders});
  }
  change.Report({.ops = std::move(trashed.ops), .written = {}});
  if (kept_reminders) {
    return "Could not delete the reminder of the " + Noun(entry->folder) + " " + notes::QuotedNoteName(entry->name);
  }
  if (!trashed.kept_attachments.empty()) {
    return "Could not delete the attachment " + notes::QuotedNoteName(trashed.kept_attachments.front()) +
           " of the note " + notes::QuotedNoteName(entry->name);
  }
  return std::nullopt;
}

std::vector<PhoneNotes::Deleted> PhoneNotes::RecentlyDeleted() const {
  std::vector<Deleted> deleted;
  for (const platform::TrashedPath& item : platform::ListTrashFolder(trash_)) {
    std::error_code error;
    const bool is_folder = std::filesystem::is_directory(item.trashed, error);
    const std::filesystem::path& from = item.deleted_from;
    std::optional<std::string> folder = is_folder ? notes::NotesFolderOf(from, root_) : notes::NoteFolderOf(from, root_);
    if (!folder.has_value()) {
      continue;
    }
    deleted.push_back(Deleted{.id = item.trashed.filename().string(),
                              .name = is_folder ? from.filename().string() : from.stem().string(),
                              .folder = is_folder ? notes::ParentFolder(*folder) : std::move(*folder),
                              .is_folder = is_folder,
                              .at = item.deleted_at});
  }
  std::ranges::sort(deleted, [](const Deleted& a, const Deleted& b) { return a.at != b.at ? a.at > b.at : a.id < b.id; });
  return deleted;
}

PhoneNotes::Problem PhoneNotes::Restore(std::string_view id) {
  const std::vector<platform::TrashedPath> items = platform::ListTrashFolder(trash_);
  const auto item = std::ranges::find_if(
      items, [id](const platform::TrashedPath& trashed) { return trashed.trashed.filename().string() == id; });
  if (item == items.end() || !notes::NotesFolderOf(item->deleted_from.parent_path(), root_).has_value()) {
    return std::string(kGone);
  }
  std::error_code error;
  const bool is_folder = std::filesystem::is_directory(item->trashed, error);
  const std::string name = (is_folder ? item->deleted_from.filename() : item->deleted_from.stem()).string();
  const std::optional<std::filesystem::path> free = FreePlace(item->deleted_from, is_folder, error);
  if (!free.has_value()) {
    return CouldNot("restore", is_folder, name, error);
  }
  const std::filesystem::path& place = *free;
  const Change change(*this, {place, notes::AttachmentsFolder(place.parent_path()), notes::ReminderPlace(root_, place)});
  const platform::TrashOperationResult restored = platform::RestoreFromTrash(*item, place);
  if (!restored.ok) {
    return "Could not restore the " + Noun(is_folder) + " " + notes::QuotedNoteName(name) + ": " + restored.error_message;
  }
  notes::SyncedChanges done = is_folder ? notes::EverythingIn(place) : notes::SyncedChanges{.ops = {}, .written = {place}};
  if (!is_folder) {
    RestoreAttachments(place, done);
  }
  RestoreReminders(*item, place, done);
  change.Report(done);
  return std::nullopt;
}

void PhoneNotes::RestoreAttachments(const std::filesystem::path& note, notes::SyncedChanges& done) const {
  const std::vector<std::string> linked = notes::CollectAttachmentLinks(util::ReadTextFile(note).value_or(std::string()));
  const std::filesystem::path folder = notes::AttachmentsFolder(note.parent_path());
  std::vector<platform::TrashedPath> items = platform::ListTrashFolder(trash_);
  std::ranges::sort(items, std::ranges::greater{}, &platform::TrashedPath::deleted_at);
  for (const platform::TrashedPath& item : items) {
    const bool is_linked = item.deleted_from.parent_path() == folder &&
                           std::ranges::find(linked, item.deleted_from.filename().string()) != linked.end();
    std::error_code error;
    if (is_linked && !std::filesystem::exists(item.deleted_from, error) &&
        platform::RestoreFromTrash(item, item.deleted_from).ok) {
      done.written.push_back(item.deleted_from);
    }
  }
}

void PhoneNotes::RestoreReminders(const platform::TrashedPath& deleted, const std::filesystem::path& place,
                                  notes::SyncedChanges& done) const {
  const std::filesystem::path reminders = notes::ReminderPlace(root_, deleted.deleted_from);
  std::vector<platform::TrashedPath> items = platform::ListTrashFolder(trash_);
  std::ranges::sort(items, {}, &platform::TrashedPath::deleted_at);
  const auto next_note = std::ranges::find_if(items, [&](const platform::TrashedPath& item) {
    return item.deleted_from == deleted.deleted_from && item.deleted_at > deleted.deleted_at;
  });
  const auto with_it = std::ranges::find_if(items, [&](const platform::TrashedPath& item) {
    return item.deleted_from == reminders && item.deleted_at >= deleted.deleted_at &&
           (next_note == items.end() || item.deleted_at < next_note->deleted_at);
  });
  const std::filesystem::path restored = notes::ReminderPlace(root_, place);
  if (with_it == items.end() || !platform::RestoreFromTrash(*with_it, restored).ok) {
    return;
  }
  std::error_code error;
  if (!std::filesystem::is_directory(restored, error)) {
    done.written.push_back(restored);
    return;
  }
  notes::SyncedChanges inside = notes::EverythingIn(restored);
  std::ranges::move(inside.ops, std::back_inserter(done.ops));
  std::ranges::move(inside.written, std::back_inserter(done.written));
}

void PhoneNotes::RemoveDeletedBefore(std::chrono::system_clock::time_point cutoff) const {
  platform::RemoveTrashedBefore(trash_, cutoff);
}

std::optional<PhoneNotes::Reading> PhoneNotes::Read(std::string_view path) const {
  const std::optional<Entry> note = EntryAt(path);
  if (!note.has_value() || note->folder) {
    return std::nullopt;
  }
  std::optional<std::string> text = util::ReadTextFile(note->path);
  if (!text.has_value()) {
    return std::nullopt;
  }
  util::JsonArray blocks = RenderNote(*text, note->path, root_);
  return Reading{.text = std::move(*text), .blocks = std::move(blocks)};
}

PhoneNotes::Attached PhoneNotes::Attach(std::string_view note, const std::filesystem::path& source,
                                        std::string_view name) {
  const std::filesystem::path path = root_ / note;
  if (!notes::NoteFolderOf(path, root_).has_value()) {
    return {.problem = std::string(kGone), .link = {}};
  }
  const std::filesystem::path folder = notes::AttachmentsFolder(path.parent_path());
  const Change change(*this, {folder});
  std::error_code error;
  const std::optional<std::string> stored = notes::StoreAttachment(folder, source, name, &error);
  if (!stored.has_value()) {
    return {.problem = "Could not attach " + notes::QuotedNoteName(name) + ": " + util::DescribeWriteError(error),
            .link = {}};
  }
  change.Report({.ops = {}, .written = {folder / *stored}});
  return {.problem = {}, .link = notes::FormatAttachmentLink(*stored, notes::AttachmentOrigin::Dropped)};
}

PhoneNotes::Problem PhoneNotes::Append(std::string_view path, std::string_view text) {
  const std::filesystem::path note = root_ / path;
  if (!notes::NoteFolderOf(note, root_).has_value()) {
    return std::string(kGone);
  }
  return ProblemOf(note, Rewrite(note, [text](const std::optional<std::string>& current) {
                     return std::optional(WithParagraph(current.value_or(std::string()), text));
                   }));
}

PhoneNotes::Saved PhoneNotes::Save(std::string_view path, const std::string& base, const std::string& text) {
  const std::filesystem::path note = root_ / path;
  if (!notes::NoteFolderOf(note, root_).has_value()) {
    return {.problem = std::string(kGone), .text = {}, .copy = {}};
  }
  std::string clashing;
  NoteRewrite saved = Rewrite(note, [&](const std::optional<std::string>& current) -> std::optional<std::string> {
    if (!current.has_value() || *current == base || *current == text) {
      return text;
    }
    if (ShownText(*current) == base) {
      return WithShownEdit(*current, base, text);
    }
    std::optional<std::string> merged = notes::MergeNoteTexts(base, text, *current);
    if (!merged.has_value()) {
      clashing = *current;
    }
    return merged;
  });
  if (saved.outcome == NoteRewrite::Outcome::Declined) {
    return KeepAsCopy(note, text, std::move(clashing));
  }
  if (Problem problem = ProblemOf(note, saved)) {
    return {.problem = std::move(problem), .text = {}, .copy = {}};
  }
  return {.problem = {}, .text = std::move(saved.text), .copy = {}};
}

bool PhoneNotes::WasSaved(std::string_view path, std::string_view base, std::string_view text) const {
  const std::filesystem::path note = root_ / path;
  if (!notes::NoteFolderOf(note, root_).has_value()) {
    return false;
  }
  const std::optional<std::string> current = util::ReadTextFile(note);
  if (!current.has_value() || Shows(*current, base)) {
    return false;
  }
  if (Shows(*current, text)) {
    return true;
  }
  for (const notes::NoteVersion& version : notes::ListVersions(root_, path)) {
    const std::string held = util::ReadTextFile(version.file).value_or(std::string());
    if (Shows(held, base)) {
      return false;
    }
    if (Shows(held, text)) {
      return true;
    }
  }
  return false;
}

PhoneNotes::Saved PhoneNotes::KeepAsCopy(const std::filesystem::path& note, const std::string& text,
                                         std::string current) {
  const std::string path = note.lexically_relative(root_).generic_string();
  std::error_code error;
  for (int attempt = 1; attempt <= kMaxCopyNames; ++attempt) {
    std::string name = notes::ConflictCopyName(path, machine_name_, notes::LocalToday(), attempt);
    const project::FileWriteGate::Result written =
        WithGate([&](project::FileWriteGate& gate) {
          return gate.WriteText(root_ / name, text, project::WriteExpectation::NoFile());
        });
    if (written.ok) {
      return {.problem = {}, .text = std::move(current), .copy = std::move(name)};
    }
    error = written.error;
    if (error != std::errc::file_exists) {
      break;
    }
  }
  return {.problem = CouldNot("save", false, note.stem().string(), error), .text = {}, .copy = {}};
}

PhoneNotes::Problem PhoneNotes::ToggleTask(std::string_view path, std::uint32_t line, std::string_view shown) {
  const std::optional<Entry> note = EntryAt(path);
  if (!note.has_value() || note->folder) {
    return std::string(kGone);
  }
  return ProblemOf(note->path, Rewrite(note->path, [&](const std::optional<std::string>& current) {
                     return current.has_value() ? WithTaskToggled(*current, line, shown) : std::nullopt;
                   }));
}

std::vector<notes::ReminderFile> PhoneNotes::Reminders() const { return notes::ReadReminderFolder(root_).reminders; }

PhoneNotes::Problem PhoneNotes::ChangeReminder(std::string_view path, const notes::ReminderChange& change) const {
  if (!notes::NamesANote(path)) {
    return std::string(kGone);
  }
  const bool stored = WithGate(
      [&](project::FileWriteGate& gate) { return notes::ChangeReminderFile(gate, root_, path, change); });
  return stored ? std::nullopt
                : Problem("Could not save the reminder of the note " +
                          notes::QuotedNoteName(std::filesystem::path(path).stem().string()) + ".");
}

PhoneNotes::Problem PhoneNotes::Remind(std::string_view path, std::string_view when, std::int64_t now) {
  const std::optional<Entry> note = EntryAt(path);
  if (!note.has_value() || note->folder) {
    return std::string(kGone);
  }
  const notes::ParsedWhen parsed = notes::ParseReminderWhen(when, now);
  if (parsed.refusal != notes::WhenRefusal::None) {
    return notes::DescribeWhenRefusal(parsed.refusal);
  }
  const std::vector<notes::ReminderFile> set = Reminders();
  if (set.size() >= notes::kMaxReminderFiles && std::ranges::find(set, path, &notes::ReminderFile::note) == set.end()) {
    return std::string(notes::kTooManyReminders);
  }
  return ChangeReminder(path, [&](const std::optional<notes::ReminderRecord>&) {
    return std::optional(notes::NewReminder(parsed.schedule, now));
  });
}

PhoneNotes::Problem PhoneNotes::RemoveReminder(std::string_view path, std::int64_t now) {
  return ChangeReminder(path, [now](const std::optional<notes::ReminderRecord>& held) {
    return held.has_value() && held->due != 0 ? notes::RemovedReminder(*held, now) : held;
  });
}

PhoneNotes::Problem PhoneNotes::SnoozeReminder(std::string_view path, std::int64_t now) {
  return ChangeReminder(path, [now](const std::optional<notes::ReminderRecord>& held) {
    return held.has_value() && held->unseen ? std::optional(notes::SnoozedReminder(*held, now)) : held;
  });
}

PhoneNotes::Problem PhoneNotes::SeeReminder(std::string_view path, std::int64_t now) {
  return ChangeReminder(path, [now](const std::optional<notes::ReminderRecord>& held) {
    return held.has_value() && held->unseen ? notes::SeenReminder(*held, now) : held;
  });
}

PhoneNotes::ReminderRound PhoneNotes::RingDue(std::int64_t now) {
  std::set<std::string, std::less<>> ringing;
  {
    std::lock_guard lock(mutex_);
    ringing = std::exchange(pulled_reminders_, {});
  }
  std::vector<notes::ReminderFile> reminders = Reminders();
  std::vector<notes::ReminderRingClaim> claims;
  for (const notes::ReminderFile& reminder : reminders) {
    if (reminder.record.due != 0 && reminder.record.due <= now) {
      claims.push_back(notes::ReminderRingClaim{.note = reminder.note,
                                                .expected = reminder.record,
                                                .rung = notes::RungReminder(reminder.record, now)});
    }
  }
  for (notes::ReminderRingOutcome& outcome :
       WithGate([&](project::FileWriteGate& gate) { return notes::ClaimReminderRings(gate, root_, claims); })) {
    const auto claimed = std::ranges::find(reminders, outcome.note, &notes::ReminderFile::note);
    if (!outcome.on_disk.has_value()) {
      reminders.erase(claimed);
      continue;
    }
    claimed->record = *outcome.on_disk;
    if (outcome.won) {
      ringing.insert(std::move(outcome.note));
    }
  }
  ReminderRound round;
  for (const auto& [note, record] : reminders) {
    if (record.due > now && (!round.next_due.has_value() || record.due < *round.next_due)) {
      round.next_due = record.due;
    }
    if (!record.unseen) {
      continue;
    }
    const std::filesystem::path path = root_ / note;
    const std::string text = util::ReadTextFile(path).value_or(std::string());
    round.unseen.push_back(UnseenReminder{
        .note = note,
        .title = notes::RingSummary(path.stem().string(), record.changed, now, notes::RingsLate(record.changed, now)),
        .line = std::string(notes::FirstNoteLine(text)),
        .rings = ringing.contains(note)});
  }
  return round;
}

NoteRewrite PhoneNotes::Rewrite(const std::filesystem::path& note, const NoteEdit& edit) const {
  return WithGate([&](project::FileWriteGate& gate) { return RewriteNote(gate, note, edit); });
}

}
