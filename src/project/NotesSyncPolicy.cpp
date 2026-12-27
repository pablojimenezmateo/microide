#include "project/NotesSyncPolicy.h"
#include "project/NotesLibrary.h"
#include "project/NoteHistory.h"
#include "project/NoteReminderFiles.h"

#include <array>
#include <ctime>
#include <format>
#include <utility>

#include "compare/MergeModel.h"
#include "util/StringUtil.h"

namespace microide::project::notes {

namespace {

using Settlement = remote::MirrorSyncEngine::Settlement;

constexpr std::array<std::string_view, 12> kMonths = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool BothOnlyInserted(const compare::MergeHunk& hunk) {
  return hunk.base_lines.empty() && !hunk.incoming_lines.empty() && !hunk.current_lines.empty();
}

std::string SafeMachineName(std::string_view machine) {
  std::string name;
  name.reserve(machine.size());
  for (const char c : machine) {
    name.push_back(c == '/' || c == '\\' || static_cast<unsigned char>(c) < 0x20 ? '-' : c);
  }
  return name.empty() ? std::string("this machine") : name;
}

}

std::chrono::year_month_day LocalToday() {
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
  localtime_r(&now, &local);
  return std::chrono::year_month_day{std::chrono::year{local.tm_year + 1900},
                                     std::chrono::month{static_cast<unsigned>(local.tm_mon + 1)},
                                     std::chrono::day{static_cast<unsigned>(local.tm_mday)}};
}

std::optional<std::string> MergeNoteTexts(const std::string& base, const std::string& local,
                                          const std::string& hub) {
  if (!util::IsValidUtf8(base) || !util::IsValidUtf8(local) || !util::IsValidUtf8(hub)) {
    return std::nullopt;
  }
  compare::MergeModel model = compare::BuildMergeModel(base, hub, local);
  for (compare::MergeHunk& hunk : model.hunks) {
    if (!hunk.conflict) {
      continue;
    }
    if (!BothOnlyInserted(hunk)) {
      return std::nullopt;
    }
    hunk.choice = compare::MergeChoice::BothIncomingFirst;
  }
  return compare::MergeResultText(model, util::LineEndingSeparator(util::DetectLineEnding(local)));
}

Settlement SettleReminderConflict(const remote::MirrorSyncEngine::ConflictSides& sides) {
  const auto keep = [](bool local) {
    return Settlement{.kind = local ? Settlement::Kind::KeepLocal : Settlement::Kind::TakeHost, .merged = {}};
  };
  const std::optional<ReminderRecord> local = sides.local.has_value() ? DecodeReminderFile(*sides.local) : std::nullopt;
  const std::optional<ReminderRecord> host = sides.host.has_value() ? DecodeReminderFile(*sides.host) : std::nullopt;
  if (sides.local.has_value() && !local.has_value()) {
    return keep(false);
  }
  if (sides.host.has_value() && !host.has_value()) {
    return keep(true);
  }
  if (local.has_value() && host.has_value()) {
    if (local->unseen != host->unseen) {
      return keep(!local->unseen);
    }
    return keep(local->changed > host->changed);
  }
  const bool kept_over_a_removal = !(local.has_value() ? *local : *host).unseen;
  return keep(local.has_value() == kept_over_a_removal);
}

Settlement SettleNoteConflict(const remote::MirrorSyncEngine::ConflictSides& sides) {
  if (ReminderNoteOf(sides.path).has_value()) {
    return SettleReminderConflict(sides);
  }
  if (!sides.local.has_value()) {
    return Settlement{.kind = Settlement::Kind::TakeHost, .merged = {}};
  }
  if (!sides.host.has_value()) {
    return Settlement{.kind = Settlement::Kind::KeepLocal, .merged = {}};
  }
  if (*sides.local == *sides.host) {
    return Settlement{.kind = Settlement::Kind::KeepLocal, .merged = {}};
  }
  if (!sides.base.has_value()) {
    return Settlement{.kind = Settlement::Kind::KeepBoth, .merged = {}};
  }
  std::optional<std::string> merged = MergeNoteTexts(*sides.base, *sides.local, *sides.host);
  if (!merged.has_value()) {
    return Settlement{.kind = Settlement::Kind::KeepBoth, .merged = {}};
  }
  return Settlement{.kind = Settlement::Kind::Merged, .merged = std::move(*merged)};
}

std::string ConflictCopyName(std::string_view path, std::string_view machine, std::chrono::year_month_day day,
                             int attempt) {
  const std::size_t slash = path.rfind('/');
  const std::string_view folder = slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash + 1);
  const std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
  const std::size_t dot = name.rfind('.');
  const bool has_extension = dot != std::string_view::npos && dot > 0;
  const std::string_view stem = has_extension ? name.substr(0, dot) : name;
  const std::string_view extension = has_extension ? name.substr(dot) : std::string_view{};
  const unsigned month = static_cast<unsigned>(day.month());
  const std::string_view month_name = month >= 1 && month <= 12 ? kMonths[month - 1] : std::string_view("?");
  std::string copy = std::format("{}{} (conflict, {}, {} {})", folder, stem, SafeMachineName(machine),
                                 static_cast<unsigned>(day.day()), month_name);
  if (attempt > 1) {
    copy += std::format("-{}", attempt);
  }
  copy.append(extension);
  return copy;
}

std::optional<std::string> HubRefusal(const remote::NamedRoot& hub, std::string_view own_machine_id,
                                      const std::filesystem::path& own_notes) {
  std::error_code ec;
  const std::filesystem::path own = std::filesystem::weakly_canonical(own_notes, ec);
  if (!hub.machine_id.empty() && hub.machine_id == own_machine_id && !ec && own.string() == hub.path) {
    return std::string("This machine is the hub: its notes are the hub's notes.");
  }
  return std::nullopt;
}

namespace {

std::string KeepReplacedVersion(const std::filesystem::path& notes_root, std::string_view relative,
                                const std::filesystem::path& file) {
  std::error_code error;
  if (!std::filesystem::exists(file, error) && !error) {
    return {};
  }
  switch (KeepVersionOfFile(notes_root, relative, file, std::chrono::system_clock::now())) {
    case KeptVersion::Kept:
      return {};
    case KeptVersion::NoteUnreadable:
      return "cannot read it";
    case KeptVersion::HistoryUnwritable:
      break;
  }
  return "cannot write in " + HistoryRoot(notes_root).string();
}

}

remote::MirrorSyncEngine::Options NotesSyncOptions(std::string machine, std::filesystem::path notes_root,
                                                   std::filesystem::path trash) {
  remote::MirrorSyncEngine::Options options;
  options.mass_delete_min_rows = kNotesMassDeleteMinRows;
  options.mass_delete_fraction = kNotesMassDeleteFraction;
  options.policy.settle_conflict = SettleNoteConflict;
  options.policy.name_conflict_copy = [machine = std::move(machine)](std::string_view path, int attempt) {
    return ConflictCopyName(path, machine, LocalToday(), attempt);
  };
  options.policy.trash_pulled_delete = [](std::string_view path) { return !IsInDotFolder(path); };
  options.policy.trash = std::move(trash);
  options.policy.follow_host_renames = true;
  options.policy.unreadable_state_relinks = true;
  options.policy.before_replace = [root = std::move(notes_root)](std::string_view path,
                                                                  const std::filesystem::path& file) {
    return IsNoteFileName(file.filename().string()) && !IsInDotFolder(path) ? KeepReplacedVersion(root, path, file)
                                                                             : std::string();
  };
  return options;
}

}
