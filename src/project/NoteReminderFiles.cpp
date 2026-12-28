#include "project/NoteReminderFiles.h"

#include <array>
#include <cstddef>
#include <fstream>
#include <span>
#include <system_error>
#include <utility>

#include <cerrno>

#include <fcntl.h>
#include <sys/file.h>

#include "persistence/PersistedRecord.h"
#include "project/NotesLibrary.h"
#include "util/Log.h"
#include "util/PathMatch.h"
#include "util/PosixFd.h"

namespace microide::project::notes {

namespace {

enum class ReminderFileTag : std::uint16_t {
  Schema = 1,
  Due = 2,
  Repeat = 3,
  Unseen = 4,
  Changed = 5,
};

constexpr std::uint32_t kReminderFileSchema = 1;

template <typename Write>
bool Append(ReminderFileTag tag, std::vector<std::byte>* body, Write write) {
  return persistence::AppendTaggedRecordWith(static_cast<std::uint16_t>(tag), body, [&]() {
    persistence::PrimitiveWriter writer(body);
    return write(writer);
  });
}

struct SeenFields {
  bool schema = false;
  bool due = false;
  bool changed = false;
};

bool ReadField(ReminderFileTag tag, std::span<const std::byte> payload, ReminderRecord* record, SeenFields* seen) {
  persistence::PrimitiveReader reader(payload);
  switch (tag) {
    case ReminderFileTag::Schema: {
      std::uint32_t schema = 0;
      seen->schema = reader.ReadU32(&schema) && schema == kReminderFileSchema;
      return seen->schema && reader.remaining() == 0;
    }
    case ReminderFileTag::Due:
      seen->due = true;
      return reader.ReadI64(&record->due) && reader.remaining() == 0;
    case ReminderFileTag::Repeat: {
      ReminderRepeat repeat;
      if (!reader.ReadU8(&repeat.weekdays) || !reader.ReadU16(&repeat.minute_of_day) || reader.remaining() != 0) {
        return false;
      }
      record->repeat = repeat;
      return true;
    }
    case ReminderFileTag::Unseen:
      return reader.ReadBool(&record->unseen) && reader.remaining() == 0;
    case ReminderFileTag::Changed:
      seen->changed = true;
      return reader.ReadI64(&record->changed) && reader.remaining() == 0;
  }
  return true;
}

bool IsPlainFile(const std::filesystem::path& file) {
  std::error_code error;
  return std::filesystem::is_regular_file(std::filesystem::symlink_status(file, error));
}

}

bool NamesANote(std::string_view note) {
  if (!util::IsPortableRelativePath(note, kMaxReminderFileBytes)) {
    return false;
  }
  const std::size_t slash = note.rfind('/');
  const std::string_view file = slash == std::string_view::npos ? note : note.substr(slash + 1);
  const std::string_view folder = slash == std::string_view::npos ? std::string_view{} : note.substr(0, slash);
  return IsNoteFileName(file) && (folder.empty() || IsNotesFolderPath(folder));
}

bool UsableReminderRecord(const ReminderRecord& record) {
  return record.due >= 0 && record.changed >= 0 &&
         (!record.repeat.has_value() || (ValidReminderRepeat(*record.repeat) && record.due > 0)) &&
         (record.due > 0 || record.unseen);
}

std::string EncodeReminderFile(const ReminderRecord& record) {
  std::vector<std::byte> body;
  const bool encoded =
      Append(ReminderFileTag::Schema, &body, [](auto& w) { return w.WriteU32(kReminderFileSchema); }) &&
      Append(ReminderFileTag::Due, &body, [&](auto& w) { return w.WriteI64(record.due); }) &&
      (!record.repeat.has_value() || Append(ReminderFileTag::Repeat, &body,
                                            [&](auto& w) {
                                              return w.WriteU8(record.repeat->weekdays) &&
                                                     w.WriteU16(record.repeat->minute_of_day);
                                            })) &&
      (!record.unseen || Append(ReminderFileTag::Unseen, &body, [](auto& w) { return w.WriteBool(true); })) &&
      Append(ReminderFileTag::Changed, &body, [&](auto& w) { return w.WriteI64(record.changed); });
  std::vector<std::byte> file;
  if (!encoded || !persistence::BuildPersistedRecordFile(body, 0, &file)) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(file.data()), file.size());
}

std::optional<ReminderRecord> DecodeReminderFile(std::string_view bytes) {
  if (bytes.size() > kMaxReminderFileBytes) {
    return std::nullopt;
  }
  const std::span<const std::byte> file(reinterpret_cast<const std::byte*>(bytes.data()), bytes.size());
  persistence::PersistedRecordHeader header;
  std::span<const std::byte> body;
  if (!persistence::ParsePersistedRecordFile(file, &header, &body)) {
    return std::nullopt;
  }
  ReminderRecord record;
  SeenFields seen;
  std::size_t offset = 0;
  while (offset < body.size()) {
    persistence::TaggedRecordView field;
    if (!persistence::ReadTaggedRecord(body, &offset, &field) ||
        !ReadField(static_cast<ReminderFileTag>(field.tag), field.payload, &record, &seen)) {
      return std::nullopt;
    }
  }
  if (!seen.schema || !seen.due || !seen.changed || !UsableReminderRecord(record)) {
    return std::nullopt;
  }
  return record;
}

std::string ReminderFilePath(std::string_view note) {
  std::string path(kRemindersFolder);
  path.push_back('/');
  path.append(note);
  return path;
}

std::optional<std::string> ReminderNoteOf(std::string_view relative) {
  if (relative.size() <= kRemindersFolder.size() + 1 || !relative.starts_with(kRemindersFolder) ||
      relative[kRemindersFolder.size()] != '/') {
    return std::nullopt;
  }
  const std::string_view note = relative.substr(kRemindersFolder.size() + 1);
  if (!NamesANote(note)) {
    return std::nullopt;
  }
  return std::string(note);
}

std::optional<ReminderRecord> ReadReminderFile(const std::filesystem::path& file) {
  if (!IsPlainFile(file)) {
    return std::nullopt;
  }
  std::ifstream in(file, std::ios::binary);
  std::array<char, kMaxReminderFileBytes + 1> buffer{};
  in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
  return DecodeReminderFile(std::string_view(buffer.data(), static_cast<std::size_t>(in.gcount())));
}

ReminderFolder ReadReminderFolder(const std::filesystem::path& notes_root) {
  ReminderFolder folder;
  if (notes_root.empty()) {
    return folder;
  }
  const std::filesystem::path reminders = notes_root / kRemindersFolder;
  std::error_code error;
  std::filesystem::recursive_directory_iterator it(reminders, error);
  std::size_t read = 0;
  for (const std::filesystem::recursive_directory_iterator end; !error && it != end && read < kMaxReminderFiles;
       it.increment(error)) {
    if (!it->is_regular_file(error) || it->is_symlink(error)) {
      continue;
    }
    const std::optional<std::string> note =
        ReminderNoteOf(it->path().lexically_relative(notes_root).generic_string());
    if (!note.has_value()) {
      continue;
    }
    ++read;
    std::optional<ReminderRecord> record = ReadReminderFile(it->path());
    if (!record.has_value()) {
      continue;
    }
    if (!IsPlainFile(notes_root / std::filesystem::path(*note))) {
      folder.orphans.push_back(*note);
      continue;
    }
    folder.reminders.push_back(ReminderFile{.note = *note, .record = std::move(*record)});
  }
  return folder;
}

namespace {

bool PlaceReminderFile(FileWriteGate& gate, const std::filesystem::path& file, const ReminderRecord& record) {
  const std::string bytes = EncodeReminderFile(record);
  if (bytes.empty()) {
    return false;
  }
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  if (error) {
    return false;
  }
  return gate.WriteText(file, bytes, WriteExpectation::Anything()).ok;
}

}

bool StoreReminderFile(FileWriteGate& gate, const std::filesystem::path& notes_root, std::string_view note,
                       const std::optional<ReminderRecord>& record) {
  if (notes_root.empty() || !NamesANote(note)) {
    return false;
  }
  const std::filesystem::path file = notes_root / std::filesystem::path(ReminderFilePath(note));
  if (!record.has_value()) {
    std::error_code error;
    if (!std::filesystem::exists(std::filesystem::symlink_status(file, error))) {
      return true;
    }
    return gate.ApplyTreeOp(FileWriteGate::TreeOp{.kind = FileWriteGate::TreeOp::Kind::Delete, .path = file}).ok;
  }
  return PlaceReminderFile(gate, file, *record);
}

ReminderRecord NewReminder(const ReminderSchedule& schedule, std::int64_t now) {
  return ReminderRecord{.due = schedule.due, .repeat = schedule.repeat, .unseen = false, .changed = now};
}

std::optional<ReminderRecord> RemovedReminder(ReminderRecord held, std::int64_t now) {
  if (!held.unseen) {
    return std::nullopt;
  }
  held.due = 0;
  held.repeat.reset();
  held.changed = now;
  return held;
}

ReminderRecord SnoozedReminder(ReminderRecord held, std::int64_t now) {
  held.due = now + kReminderSnoozeSeconds;
  held.unseen = false;
  held.changed = now;
  return held;
}

std::optional<ReminderRecord> SeenReminder(ReminderRecord held, std::int64_t now) {
  if (held.due == 0) {
    return std::nullopt;
  }
  held.unseen = false;
  held.changed = now;
  return held;
}

ReminderRecord RungReminder(const ReminderRecord& due, std::int64_t now) {
  ReminderRecord rung = due;
  rung.unseen = true;
  rung.changed = due.due;
  rung.due = due.repeat.has_value() ? NextReminderOccurrence(*due.repeat, now) : 0;
  if (rung.due == 0) {
    rung.repeat.reset();
  }
  return rung;
}

namespace {

class RingLock {
 public:
  explicit RingLock(const std::filesystem::path& notes_root) {
    const std::filesystem::path meta = notes_root / std::string(kSyncFolderName);
    std::error_code error;
    std::filesystem::create_directories(meta, error);
    if (error) {
      return;
    }
    fd_.Reset(::open((meta / "reminders.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
    if (!fd_.IsValid()) {
      return;
    }
    int locked = 0;
    while ((locked = ::flock(fd_.Get(), LOCK_EX)) != 0 && errno == EINTR) {
    }
    held_ = locked == 0;
  }
  ~RingLock() {
    if (held_) {
      ::flock(fd_.Get(), LOCK_UN);
    }
  }
  RingLock(const RingLock&) = delete;
  RingLock& operator=(const RingLock&) = delete;

  [[nodiscard]] bool held() const { return held_; }

 private:
  util::UniqueFd fd_;
  bool held_ = false;
};

}

bool ChangeReminderFile(FileWriteGate& gate, const std::filesystem::path& notes_root, std::string_view note,
                        const ReminderChange& change) {
  if (notes_root.empty() || !NamesANote(note)) {
    return false;
  }
  const RingLock lock(notes_root);
  const std::optional<ReminderRecord> held =
      ReadReminderFile(notes_root / std::filesystem::path(ReminderFilePath(note)));
  const std::optional<ReminderRecord> next = change(held);
  return next == held || StoreReminderFile(gate, notes_root, note, next);
}

std::filesystem::path ReminderPlace(const std::filesystem::path& notes_root,
                                    const std::filesystem::path& note_or_folder) {
  return notes_root / kRemindersFolder / note_or_folder.lexically_relative(notes_root);
}

std::vector<FileWriteGate::TreeOp> CarryReminders(const std::filesystem::path& notes_root,
                                                  const std::filesystem::path& from,
                                                  const std::filesystem::path& to) {
  using TreeOp = FileWriteGate::TreeOp;
  std::vector<TreeOp> done;
  const std::filesystem::path source = ReminderPlace(notes_root, from);
  const std::filesystem::path target = ReminderPlace(notes_root, to);
  std::error_code error;
  if (!std::filesystem::exists(notes_root / kRemindersFolder, error)) {
    return done;
  }
  const RingLock lock(notes_root);
  if (std::filesystem::remove_all(target, error) > 0 && !error) {
    done.push_back(TreeOp{.kind = TreeOp::Kind::Delete, .path = target});
  }
  if (!std::filesystem::exists(source, error)) {
    return done;
  }
  std::filesystem::create_directories(target.parent_path(), error);
  if (RenameEntryExclusive(source, target, &error)) {
    done.push_back(TreeOp{.kind = TreeOp::Kind::Rename, .path = source, .new_path = target});
  } else {
    util::Log("note reminders: a reminder could not follow its note to " + target.string() + ": " + error.message());
  }
  return done;
}

std::vector<ReminderRingOutcome> ClaimReminderRings(FileWriteGate& gate, const std::filesystem::path& notes_root,
                                                    std::span<const ReminderRingClaim> claims) {
  std::vector<ReminderRingOutcome> outcomes;
  if (claims.empty()) {
    return outcomes;
  }
  outcomes.reserve(claims.size());
  const RingLock lock(notes_root);
  for (const ReminderRingClaim& claim : claims) {
    std::optional<ReminderRecord> on_disk =
        ReadReminderFile(notes_root / std::filesystem::path(ReminderFilePath(claim.note)));
    const bool won = !lock.held() || on_disk == claim.expected;
    if (won && !StoreReminderFile(gate, notes_root, claim.note, claim.rung)) {
      util::Log("note reminders: the rung reminder of " + claim.note + " could not be stored");
    }
    outcomes.push_back(
        ReminderRingOutcome{.note = claim.note, .won = won, .on_disk = won ? claim.rung : std::move(on_disk)});
  }
  return outcomes;
}

}
