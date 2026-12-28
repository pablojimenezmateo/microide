#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/NoteRewrite.h"
#include "project/FileWriteGate.h"
#include "project/NoteChanges.h"
#include "project/NoteReminderFiles.h"
#include "project/NotesLibrary.h"
#include "project/remote/NotesSyncLink.h"
#include "util/JsonValue.h"

namespace microide::mobile {

class PhoneNotes {
 public:
  using Link = project::remote::NotesSyncLink;
  using Problem = std::optional<std::string>;

  struct Hub {
    std::string name;
    project::remote::NotesHubConnector connect;
  };
  struct KeptTwice {
    std::string path;
    std::string copy;
  };
  struct News {
    std::optional<Link::Status> sync;
    std::string hub;
    std::vector<KeptTwice> kept_twice;
    std::uint64_t revision = 0;
  };

  PhoneNotes(const std::filesystem::path& files, std::string machine_name, std::function<void()> changed);
  ~PhoneNotes();
  PhoneNotes(const PhoneNotes&) = delete;
  PhoneNotes& operator=(const PhoneNotes&) = delete;

  struct SyncConditions {
    bool in_background = false;
    bool on_wifi = false;
  };
  static constexpr std::uint64_t kBackgroundBytesOffWifi = std::uint64_t{5} * 1024 * 1024;

  [[nodiscard]] Problem Prepare() const;
  void SyncUnder(SyncConditions conditions);
  void SyncWith(Hub hub);
  void StopSync();
  [[nodiscard]] std::shared_ptr<Link> link() const;
  [[nodiscard]] News TakeNews();

  [[nodiscard]] project::notes::FolderListing List(std::string_view folder) const;
  [[nodiscard]] std::vector<std::string> Folders() const;
  [[nodiscard]] std::vector<project::notes::TreeMatch> Find(std::string_view query) const;

  [[nodiscard]] Problem CreateNote(std::string_view folder, std::string_view name);
  [[nodiscard]] Problem CreateFolder(std::string_view parent, std::string_view name);
  [[nodiscard]] Problem Rename(std::string_view path, std::string_view new_name);
  [[nodiscard]] Problem Move(std::string_view path, std::string_view destination);
  [[nodiscard]] Problem Delete(std::string_view path);

  struct Deleted {
    std::string id;
    std::string name;
    std::string folder;
    bool is_folder = false;
    std::chrono::system_clock::time_point at;
  };
  [[nodiscard]] std::vector<Deleted> RecentlyDeleted() const;
  [[nodiscard]] Problem Restore(std::string_view id);
  void RemoveDeletedBefore(std::chrono::system_clock::time_point cutoff) const;

  struct Reading {
    std::string text;
    util::JsonArray blocks;
  };
  [[nodiscard]] std::optional<Reading> Read(std::string_view path) const;
  struct Attached {
    Problem problem;
    std::string link;
  };
  [[nodiscard]] Attached Attach(std::string_view note, const std::filesystem::path& source, std::string_view name);
  [[nodiscard]] Problem Append(std::string_view path, std::string_view text);

  struct Saved {
    Problem problem;
    std::string text;
    std::string copy;
  };
  [[nodiscard]] Saved Save(std::string_view path, const std::string& base, const std::string& text);
  [[nodiscard]] bool WasSaved(std::string_view path, std::string_view base, std::string_view text) const;
  [[nodiscard]] Problem ToggleTask(std::string_view path, std::uint32_t line, std::string_view shown);

  struct UnseenReminder {
    std::string note;
    std::string title;
    std::string line;
    bool rings = false;
  };
  struct ReminderRound {
    std::vector<UnseenReminder> unseen;
    std::optional<std::int64_t> next_due;
  };
  [[nodiscard]] std::vector<project::notes::ReminderFile> Reminders() const;
  [[nodiscard]] Problem Remind(std::string_view path, std::string_view when, std::int64_t now);
  [[nodiscard]] Problem RemoveReminder(std::string_view path, std::int64_t now);
  [[nodiscard]] Problem SnoozeReminder(std::string_view path, std::int64_t now);
  [[nodiscard]] Problem SeeReminder(std::string_view path, std::int64_t now);
  [[nodiscard]] ReminderRound RingDue(std::int64_t now);

 private:
  struct Entry {
    std::filesystem::path path;
    std::string parent;
    std::string name;
    bool folder = false;
  };
  class Change;

  [[nodiscard]] std::optional<Entry> EntryAt(std::string_view relative) const;
  [[nodiscard]] Problem Refusal(std::string_view folder, std::string_view name, bool for_folder) const;
  template <typename Write>
  [[nodiscard]] auto WithGate(const Write& write) const {
    const std::shared_ptr<Link> link = this->link();
    return write(link != nullptr ? link->gate() : project::LocalFileWriteGate());
  }
  [[nodiscard]] NoteRewrite Rewrite(const std::filesystem::path& note, const NoteEdit& edit) const;
  [[nodiscard]] Saved KeepAsCopy(const std::filesystem::path& note, const std::string& text, std::string current);
  void RestoreAttachments(const std::filesystem::path& note, project::notes::SyncedChanges& done) const;
  void RestoreReminders(const platform::TrashedPath& deleted, const std::filesystem::path& place,
                        project::notes::SyncedChanges& done) const;
  [[nodiscard]] Problem ChangeReminder(std::string_view path, const project::notes::ReminderChange& change) const;
  [[nodiscard]] Problem RenameEntry(const Entry& entry, const std::filesystem::path& to);
  [[nodiscard]] Problem MoveNote(const Entry& note, const std::filesystem::path& destination);

  const std::filesystem::path root_;
  const std::filesystem::path trash_;
  const std::string machine_name_;
  const std::function<void()> changed_;
  std::atomic<bool> large_transfers_wait_{false};
  mutable std::mutex mutex_;
  std::vector<KeptTwice> kept_twice_;
  std::set<std::string, std::less<>> pulled_reminders_;
  std::uint64_t revision_ = 0;
  std::shared_ptr<Link> link_;
  std::shared_ptr<Link::Departure> last_link_gone_;
};

}
