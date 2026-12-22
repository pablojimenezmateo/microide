#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/MirrorSyncEngine.h"
#include "project/remote/RemoteProtocol.h"

namespace microide::project::notes {

inline constexpr std::size_t kNotesMassDeleteMinRows = 20;
inline constexpr double kNotesMassDeleteFraction = 0.25;

std::optional<std::string> MergeNoteTexts(const std::string& base, const std::string& local,
                                          const std::string& hub);
remote::MirrorSyncEngine::Settlement SettleReminderConflict(const remote::MirrorSyncEngine::ConflictSides& sides);
remote::MirrorSyncEngine::Settlement SettleNoteConflict(const remote::MirrorSyncEngine::ConflictSides& sides);
std::chrono::year_month_day LocalToday();
std::string ConflictCopyName(std::string_view path, std::string_view machine, std::chrono::year_month_day day,
                             int attempt);
remote::MirrorSyncEngine::Options NotesSyncOptions(std::string machine, std::filesystem::path notes_root,
                                                   std::filesystem::path trash);
std::optional<std::string> HubRefusal(const remote::NamedRoot& hub, std::string_view own_machine_id,
                                      const std::filesystem::path& own_notes);

}
