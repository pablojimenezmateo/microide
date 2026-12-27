#include "workspace/persistence/PersistenceService.h"

#include <algorithm>
#include <iterator>
#include <memory>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"
#include "persistence/SetFileAside.h"
#include "util/Log.h"
#include "util/PerformanceTrace.h"
#include "util/TextFileIO.h"
#include "workspace/persistence/EarlierCopyEdits.h"

namespace microide::workspace {
namespace {

struct RecordText {
  std::string_view name;
  bool keeps_unsaved_edits = false;
};

constexpr RecordText kUserConfigText{.name = "your settings"};
constexpr RecordText kProjectConfigText{.name = "the project settings"};
constexpr RecordText kProjectSessionText{.name = "the project session", .keeps_unsaved_edits = true};
constexpr RecordText kWorkspaceSessionText{.name = "the list of open projects"};
constexpr RecordText kDebugStateText{.name = "the breakpoints and watches"};
constexpr RecordText kRecentsText{.name = "the recent projects and files"};

std::string GuardKey(const std::filesystem::path& path) {
  return path.lexically_normal().string();
}

std::string DescribeReadError(persistence::PersistedRecordReaderError error, const std::error_code& cause) {
  if (error == persistence::PersistedRecordReaderError::UnsupportedVersion) {
    return "written in a format this version does not know";
  }
  return cause ? util::DescribeWriteError(cause) : "it could not be read";
}

template <typename PersistedState>
struct LoadedRecord {
  std::optional<PersistedState> state;
  std::vector<RecordLoadNews> news;
  bool may_be_replaced = true;
  bool read_whole = false;
  bool from_earlier_copy = false;
};

template <typename PersistedState, typename DecodeBinary>
LoadedRecord<PersistedState> LoadStructuredRecord(const std::filesystem::path& path, const RecordText& text,
                                                  DecodeBinary decode_binary,
                                                  persistence::PersistedRecordWriteQueue& write_queue) {
  using persistence::PersistedRecordReaderError;
  {
    util::PerformanceTrace::Scope scope("persistence::LoadFlushWait");
    write_queue.FlushRecord(path);
  }
  LoadedRecord<PersistedState> loaded;
  const auto tell = [&](RecordLoadNews::Kind kind, const std::filesystem::path& file, std::string reason) {
    util::Log("persistence: " + file.string() + ": " + reason);
    loaded.news.push_back(RecordLoadNews{.kind = kind,
                                         .name = std::string(text.name),
                                         .file = file,
                                         .reason = std::move(reason),
                                         .keeps_unsaved_edits = text.keeps_unsaved_edits});
  };
  const std::filesystem::path primary = util::ResolveSymlinkTarget(path);
  for (const std::filesystem::path& copy : {primary, persistence::PersistedRecordWriter::BackupPathFor(primary)}) {
    PersistedRecordReaderError error = PersistedRecordReaderError::None;
    std::error_code cause;
    const auto record = persistence::PersistedRecordReader::ReadOneFile(copy, &error, &cause);
    if (PersistedState state; record.has_value() && decode_binary(record->body, &state)) {
      if (copy == primary) {
        write_queue.NoteOnDiskBody(path, record->body);
        loaded.read_whole = true;
      }
      loaded.from_earlier_copy = copy != primary;
      loaded.state = std::move(state);
      break;
    }
    if (error == PersistedRecordReaderError::NotFound) {
      continue;
    }
    std::string reason = DescribeReadError(error, cause);
    if (record.has_value() || error == PersistedRecordReaderError::ParseFailed) {
      if (const auto aside = persistence::SetDamagedFileAside(copy, &cause); aside.has_value()) {
        tell(RecordLoadNews::Kind::SetAside, *aside, "set aside, damaged");
        continue;
      }
      reason = "damaged, and it could not be set aside: " + util::DescribeWriteError(cause);
    }
    loaded.may_be_replaced = false;
    tell(RecordLoadNews::Kind::NotRead, copy, std::move(reason));
    if (error == PersistedRecordReaderError::UnsupportedVersion) {
      break;
    }
  }
  for (RecordLoadNews& news : loaded.news) {
    news.earlier_copy_used = loaded.state.has_value();
  }
  return loaded;
}

void RemoveLegacyArtifactIfStructuredExists(const std::filesystem::path& structured_path,
                                            std::string_view legacy_filename) {
  if (structured_path.empty() || legacy_filename.empty()) {
    return;
  }
  std::error_code error;
  if (!std::filesystem::exists(structured_path, error) || error) {
    return;
  }
  const std::filesystem::path legacy_path =
      structured_path.parent_path() / std::filesystem::path(legacy_filename);
  error.clear();
  if (!std::filesystem::exists(legacy_path, error) || error) {
    return;
  }
  error.clear();
  std::filesystem::remove(legacy_path, error);
}

void RemoveLegacyPersistenceArtifactsFor(const std::filesystem::path& target_path) {
  RemoveLegacyArtifactIfStructuredExists(target_path, "project.state.legacy");
  RemoveLegacyArtifactIfStructuredExists(target_path, "user.config.legacy");
  RemoveLegacyArtifactIfStructuredExists(target_path, "session.workspace.legacy");
  RemoveLegacyArtifactIfStructuredExists(target_path, "chat.conversations.legacy");
}

}

template <typename Loaded, typename PersistedState>
bool PersistenceService::Adopt(const std::filesystem::path& path, Loaded loaded, PersistedState* state) const {
  if (loaded.read_whole) {
    unread_records_.erase(GuardKey(path));
  }
  const bool told_before = !loaded.may_be_replaced && !unread_records_.insert(GuardKey(path)).second;
  for (RecordLoadNews& news : loaded.news) {
    if (news.kind == RecordLoadNews::Kind::OlderEditsLeftOut ? !ToldOfEditsLeftOut(news.name)
                                                             : !told_before || news.kind == RecordLoadNews::Kind::SetAside) {
      untold_load_news_.push_back(std::move(news));
    }
  }
  if (!loaded.state.has_value()) {
    return false;
  }
  *state = std::move(*loaded.state);
  return true;
}

bool PersistenceService::ToldOfEditsLeftOut(std::string_view name) const {
  const auto names_it = [name](const RecordLoadNews& news) {
    return news.kind == RecordLoadNews::Kind::OlderEditsLeftOut && news.name == name;
  };
  return std::ranges::any_of(untold_load_news_, names_it) || std::ranges::any_of(told_load_news_, names_it);
}

bool PersistenceService::QueueWrite(const std::filesystem::path& path, std::vector<std::byte> body,
                                    std::uint32_t capability_flags) const {
  if (KeepsUnreadRecord(path)) {
    return false;
  }
  util::PerformanceTrace::Scope scope("persistence::QueueRecordWrite");
  write_queue_.Queue(path, std::move(body), capability_flags);
  return true;
}

bool PersistenceService::KeepsUnreadRecord(const std::filesystem::path& path) const {
  return !unread_records_.empty() && unread_records_.contains(GuardKey(path));
}

std::string PersistenceService::TakeLoadNews(EarlierLoadNews earlier) const {
  if (earlier == EarlierLoadNews::Dismissed) {
    told_load_news_.clear();
  }
  told_load_news_.insert(told_load_news_.end(), std::make_move_iterator(untold_load_news_.begin()),
                         std::make_move_iterator(untold_load_news_.end()));
  untold_load_news_.clear();
  return DescribeRecordLoadNews(told_load_news_);
}

bool PersistenceService::LoadUserConfig(const std::filesystem::path& target_path,
                                        PersistedUserConfigState* state, bool* beyond_doubt) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  RemoveLegacyPersistenceArtifactsFor(target_path);
  auto loaded =
      LoadStructuredRecord<PersistedUserConfigState>(target_path, kUserConfigText, DecodeUserConfigRecord, write_queue_);
  if (beyond_doubt != nullptr) {
    const std::filesystem::path primary = util::ResolveSymlinkTarget(target_path);
    *beyond_doubt = loaded.read_whole && !persistence::DamagedCopyIsKept(primary) &&
                    !persistence::DamagedCopyIsKept(persistence::PersistedRecordWriter::BackupPathFor(primary));
  }
  return Adopt(target_path, std::move(loaded), state);
}

bool PersistenceService::SaveUserConfig(const std::filesystem::path& target_path,
                                        const PersistedUserConfigState& state) const {
  if (target_path.empty()) {
    return false;
  }
  std::vector<std::byte> body;
  return EncodeUserConfigRecord(state, &body) &&
         QueueWrite(target_path, std::move(body), 1u);
}

bool PersistenceService::LoadProjectConfig(const std::filesystem::path& target_path,
                                           PersistedProjectConfigState* state) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  RemoveLegacyPersistenceArtifactsFor(target_path);
  return Adopt(target_path,
               LoadStructuredRecord<PersistedProjectConfigState>(target_path, kProjectConfigText, DecodeProjectConfigRecord, write_queue_),
               state);
}

bool PersistenceService::SaveProjectConfig(const std::filesystem::path& target_path,
                                           const PersistedProjectConfigState& state) const {
  if (target_path.empty()) {
    return false;
  }
  std::vector<std::byte> body;
  return EncodeProjectConfigRecord(state, &body) &&
         QueueWrite(target_path, std::move(body), 2u);
}

bool PersistenceService::LoadProjectSession(const std::filesystem::path& target_path,
                                            PersistedProjectSessionState* state,
                                            const std::filesystem::path& project_root) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  RemoveLegacyPersistenceArtifactsFor(target_path);
  auto loaded = LoadStructuredRecord<PersistedProjectSessionState>(target_path, kProjectSessionText,
                                                                   DecodeProjectSessionRecord, write_queue_);
  if (loaded.state.has_value() && loaded.from_earlier_copy) {
    for (std::string& name : LeaveOutEditsOlderThanTheirFiles(*loaded.state, project_root)) {
      loaded.news.push_back(RecordLoadNews{.kind = RecordLoadNews::Kind::OlderEditsLeftOut,
                                           .name = std::move(name),
                                           .file = {},
                                           .reason = {},
                                           .earlier_copy_used = true});
    }
  }
  return Adopt(target_path, std::move(loaded), state);
}

bool PersistenceService::SaveProjectSession(const std::filesystem::path& target_path,
                                            PersistedProjectSessionState state) const {
  if (target_path.empty() || KeepsUnreadRecord(target_path)) {
    return false;
  }
  auto shared = std::make_shared<const PersistedProjectSessionState>(std::move(state));
  write_queue_.QueueEncoded(
      target_path,
      [shared = std::move(shared)](std::vector<std::byte>* body) { return EncodeProjectSessionRecord(*shared, body); },
      3u);
  return true;
}

bool PersistenceService::LoadWorkspaceSession(const std::filesystem::path& target_path,
                                              PersistedWorkspaceSessionState* state) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  RemoveLegacyPersistenceArtifactsFor(target_path);
  return Adopt(target_path,
               LoadStructuredRecord<PersistedWorkspaceSessionState>(target_path, kWorkspaceSessionText, DecodeWorkspaceSessionRecord, write_queue_),
               state);
}

bool PersistenceService::SaveWorkspaceSession(const std::filesystem::path& target_path,
                                              const PersistedWorkspaceSessionState& state) const {
  if (target_path.empty()) {
    return false;
  }
  std::vector<std::byte> body;
  return EncodeWorkspaceSessionRecord(state, &body) &&
         QueueWrite(target_path, std::move(body), 4u);
}

bool PersistenceService::LoadDebugState(const std::filesystem::path& target_path,
                                        PersistedDebugState* state) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  return Adopt(target_path,
               LoadStructuredRecord<PersistedDebugState>(target_path, kDebugStateText, DecodeDebugStateRecord, write_queue_),
               state);
}

bool PersistenceService::SaveDebugState(const std::filesystem::path& target_path,
                                        const PersistedDebugState& state) const {
  if (target_path.empty()) {
    return false;
  }
  std::vector<std::byte> body;
  return EncodeDebugStateRecord(state, &body) &&
         QueueWrite(target_path, std::move(body), 5u);
}

bool PersistenceService::LoadMruState(const std::filesystem::path& target_path,
                                      PersistedMruState* state) const {
  if (target_path.empty() || state == nullptr) {
    return false;
  }
  return Adopt(target_path,
               LoadStructuredRecord<PersistedMruState>(target_path, kRecentsText, DecodeMruRecord, write_queue_),
               state);
}

bool PersistenceService::SaveMruState(const std::filesystem::path& target_path,
                                      const PersistedMruState& state) const {
  if (target_path.empty()) {
    return false;
  }
  std::vector<std::byte> body;
  return EncodeMruRecord(state, &body) &&
         QueueWrite(target_path, std::move(body), 6u);
}

void PersistenceService::DeleteState(const std::filesystem::path& target_path) const {
  if (target_path.empty() || KeepsUnreadRecord(target_path)) {
    return;
  }
  write_queue_.QueueDelete(target_path);
}

std::optional<PersistenceService::WriteFailureChange> PersistenceService::TakeWriteFailureChange() const {
  const std::uint64_t revision = write_queue_.failure_revision();
  if (revision == reported_failure_revision_) {
    return std::nullopt;
  }
  reported_failure_revision_ = revision;
  const std::optional<persistence::PersistedRecordWriteQueue::WriteFailure> failure = write_queue_.CurrentFailure();
  if (!failure.has_value()) {
    return WriteFailureChange{};
  }
  const std::string file = failure->path.filename().string();
  return WriteFailureChange{.message = "Could not save the editor's " + file + " state: " + failure->reason +
                                       (file == "session" ? ". Unsaved edits are not protected against a crash "
                                                            "until it saves."
                                                          : ". It is retried with the next save.")};
}

}
