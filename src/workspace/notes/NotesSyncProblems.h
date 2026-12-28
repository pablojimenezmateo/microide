#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/NotesSyncLink.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

inline constexpr std::string_view kNotesSyncLineRowId = "notes:sync";
inline constexpr std::string_view kNotesSyncNoticeKey = "notes-sync:problems";

struct NotesSyncProblem {
  enum class Kind : std::uint8_t {
    HeldDeletes,
    BlockedSave,
    ConflictCopy,
    UnreadableOnHub,
    RefusedHubPaths,
    TrashFailed,
    VersionNotKept,
    StateSetAside,
    OtherHub,
    ChangesRefused,
  };
  Kind kind = Kind::HeldDeletes;
  std::filesystem::path target;
  std::string message;
  std::size_t notes = 1;

  bool operator==(const NotesSyncProblem&) const = default;
};

using UnseenNoteCopies = std::map<std::filesystem::path, std::filesystem::path>;

[[nodiscard]] std::vector<NotesSyncProblem> NotesSyncProblemsOf(const project::remote::NotesSyncLink::Status& status,
                                                                std::string_view host,
                                                                const std::filesystem::path& notes,
                                                                const UnseenNoteCopies& unseen_copies);

[[nodiscard]] bool IsCovered(const NotesSyncProblem& problem, const std::vector<NotesSyncProblem>& known);

class DismissedNews {
 public:
  void Dismiss(const NotesSyncProblem& news);
  void TakeFrom(std::vector<NotesSyncProblem>& problems);
  void Clear() { dismissed_.clear(); }

 private:
  std::vector<NotesSyncProblem> dismissed_;
};

[[nodiscard]] bool IsNews(NotesSyncProblem::Kind kind);
[[nodiscard]] NotificationService::Tone ToneOf(NotesSyncProblem::Kind kind);
[[nodiscard]] TreeContextTargetKind MenuTargetOf(NotesSyncProblem::Kind kind);
[[nodiscard]] std::vector<NotificationAction> ActionsOf(const NotesSyncProblem& problem);
[[nodiscard]] std::optional<NotificationAction> HarmlessActionOf(const NotesSyncProblem& problem);

[[nodiscard]] std::string NotesSyncProblemRowId(const NotesSyncProblem& problem);
[[nodiscard]] std::optional<NotesSyncProblem> NotesSyncProblemOfRow(std::string_view row_id);

class NotesSyncNotice {
 public:
  struct Operations {
    std::function<void(NotificationService::Request request)> notify;
    std::function<void(std::string_view key)> dismiss;
    std::function<bool(std::string_view key)> shown;
  };

  void Publish(const std::vector<NotesSyncProblem>& problems, bool rows_shown, const Operations& operations);

 private:
  std::vector<NotesSyncProblem> told_;
};

}
