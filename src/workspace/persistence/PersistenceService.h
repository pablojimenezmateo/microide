#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "persistence/PersistedRecordWriteQueue.h"
#include "workspace/persistence/RecordLoadNews.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

namespace microide::workspace {

class PersistenceService {
 public:
  bool LoadUserConfig(const std::filesystem::path& target_path,
                      PersistedUserConfigState* state, bool* beyond_doubt = nullptr) const;
  bool SaveUserConfig(const std::filesystem::path& target_path,
                      const PersistedUserConfigState& state) const;

  bool LoadProjectConfig(const std::filesystem::path& target_path,
                         PersistedProjectConfigState* state) const;
  bool SaveProjectConfig(const std::filesystem::path& target_path,
                         const PersistedProjectConfigState& state) const;

  bool LoadProjectSession(const std::filesystem::path& target_path,
                          PersistedProjectSessionState* state,
                          const std::filesystem::path& project_root) const;
  bool SaveProjectSession(const std::filesystem::path& target_path, PersistedProjectSessionState state) const;

  bool LoadWorkspaceSession(const std::filesystem::path& target_path,
                            PersistedWorkspaceSessionState* state) const;
  bool SaveWorkspaceSession(const std::filesystem::path& target_path,
                            const PersistedWorkspaceSessionState& state) const;

  bool LoadDebugState(const std::filesystem::path& target_path,
                      PersistedDebugState* state) const;
  bool SaveDebugState(const std::filesystem::path& target_path,
                      const PersistedDebugState& state) const;

  bool LoadMruState(const std::filesystem::path& target_path,
                    PersistedMruState* state) const;
  bool SaveMruState(const std::filesystem::path& target_path,
                    const PersistedMruState& state) const;

  void DeleteState(const std::filesystem::path& target_path) const;

  bool KeepsUnreadRecord(const std::filesystem::path& path) const;

  bool HasLoadNews() const { return !untold_load_news_.empty(); }
  enum class EarlierLoadNews { StillShown, Dismissed };
  std::string TakeLoadNews(EarlierLoadNews earlier) const;

  void FlushPendingWrites() const { write_queue_.Flush(); }

  bool WritesSettled() const { return write_queue_.settled(); }
  bool WriteFailing() const { return write_queue_.CurrentFailure().has_value(); }
  bool WriteFailing(const std::filesystem::path& path) const { return write_queue_.Failing(path); }

  struct WriteFailureChange {
    std::optional<std::string> message;
  };
  std::optional<WriteFailureChange> TakeWriteFailureChange() const;
  [[nodiscard]] std::optional<std::uint64_t> FailedWriteRetryDelayMs(std::uint64_t now_ms) const {
    return write_queue_.RetryDelayMs(now_ms);
  }
  void RetryFailedWritesIfDue(std::uint64_t now_ms) const { (void)write_queue_.RetryFailedWritesIfDue(now_ms); }

 private:
  template <typename Loaded, typename PersistedState>
  bool Adopt(const std::filesystem::path& path, Loaded loaded, PersistedState* state) const;
  bool QueueWrite(const std::filesystem::path& path, std::vector<std::byte> body, std::uint32_t capability_flags) const;
  bool ToldOfEditsLeftOut(std::string_view name) const;

  mutable std::unordered_set<std::string> unread_records_;
  mutable std::vector<RecordLoadNews> untold_load_news_;
  mutable std::vector<RecordLoadNews> told_load_news_;

  mutable persistence::PersistedRecordWriteQueue write_queue_;
  mutable std::uint64_t reported_failure_revision_ = 0;
};

}
