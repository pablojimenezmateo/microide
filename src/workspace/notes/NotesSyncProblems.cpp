#include "workspace/notes/NotesSyncProblems.h"

#include <algorithm>
#include <array>
#include <utility>

#include "project/remote/ServerStatusText.h"
#include "util/InvokeIfSet.h"
#include "workspace/services/BlockedSaveNotices.h"

namespace microide::workspace {

namespace {

std::string NoteName(const std::filesystem::path& path) { return path.stem().string(); }

using Kind = NotesSyncProblem::Kind;
using Tone = NotificationService::Tone;

struct KindSpec {
  Kind kind;
  std::string_view name;
  Tone tone;
  bool sticky;
  bool news;
  TreeContextTargetKind menu;
};

constexpr std::array kKinds = {
    KindSpec{Kind::HeldDeletes, "held", Tone::Warning, true, false, TreeContextTargetKind::NotesSyncHeld},
    KindSpec{Kind::BlockedSave, "save", Tone::Error, true, false, TreeContextTargetKind::NotesSyncSave},
    KindSpec{Kind::ConflictCopy, "copy", Tone::Warning, true, false, TreeContextTargetKind::NotesSyncCopy},
    KindSpec{Kind::UnreadableOnHub, "unreadable", Tone::Warning, false, false, TreeContextTargetKind::NotesSyncLine},
    KindSpec{Kind::RefusedHubPaths, "refused", Tone::Warning, false, true, TreeContextTargetKind::NotesSyncNews},
    KindSpec{Kind::TrashFailed, "trash", Tone::Error, false, true, TreeContextTargetKind::NotesSyncNews},
    KindSpec{Kind::VersionNotKept, "version", Tone::Error, false, true, TreeContextTargetKind::NotesSyncNews},
    KindSpec{Kind::StateSetAside, "set-aside", Tone::Warning, false, true, TreeContextTargetKind::NotesSyncNews},
    KindSpec{Kind::OtherHub, "other-hub", Tone::Info, false, true, TreeContextTargetKind::NotesSyncNews},
    KindSpec{Kind::ChangesRefused, "changes", Tone::Warning, false, true, TreeContextTargetKind::NotesSyncNews},
};

const KindSpec& SpecOf(Kind kind) {
  return *std::ranges::find(kKinds, kind, &KindSpec::kind);
}

NotificationService::Request NoticeOf(const std::vector<NotesSyncProblem>& problems) {
  const bool sticky = std::ranges::any_of(problems, [](const NotesSyncProblem& problem) { return SpecOf(problem.kind).sticky; });
  if (problems.size() == 1) {
    return {.tone = ToneOf(problems.front().kind),
            .key = std::string(kNotesSyncNoticeKey),
            .message = problems.front().message,
            .sticky = sticky,
            .actions = ActionsOf(problems.front())};
  }
  const bool failed = std::ranges::any_of(problems, [](const NotesSyncProblem& problem) { return ToneOf(problem.kind) == Tone::Error; });
  return {.tone = failed ? Tone::Error : Tone::Warning,
          .key = std::string(kNotesSyncNoticeKey),
          .message = "Notes sync needs you: " + std::to_string(problems.size()) + " things",
          .sticky = sticky,
          .actions = {NotificationAction{.label = "Show", .id = ActionId::ShowNotesSyncProblems}}};
}

}

std::vector<NotesSyncProblem> NotesSyncProblemsOf(const project::remote::NotesSyncLink::Status& status,
                                                  std::string_view host, const std::filesystem::path& notes,
                                                  const UnseenNoteCopies& unseen_copies) {
  std::vector<NotesSyncProblem> problems;
  if (status.held_deletes != 0) {
    problems.push_back({.kind = Kind::HeldDeletes,
                        .target = {},
                        .message = "The hub removed " + project::remote::FormatCount(status.held_deletes, "note", "notes") +
                                   " at once. Remove them here too?",
                        .notes = status.held_deletes});
  }
  for (const project::remote::NotesSyncLink::Blocked& save : status.blocked) {
    problems.push_back({.kind = Kind::BlockedSave,
                        .target = notes / save.path,
                        .message = BlockedSaveSentence(save.path, host, save.reason)});
  }
  for (const auto& [copy, note] : unseen_copies) {
    problems.push_back({.kind = Kind::ConflictCopy,
                        .target = copy,
                        .message = "This machine and the hub both changed " + NoteName(note) +
                                   ". The hub's text is in the note; this machine's is in " + NoteName(copy) + "."});
  }
  if (status.unreadable != 0) {
    problems.push_back({.kind = Kind::UnreadableOnHub,
                        .target = {},
                        .message = UnreadableOnHostSentence(status.unreadable, host, status.first_unreadable, "your notes"),
                        .notes = status.unreadable});
  }
  if (status.refused_hub_paths != 0) {
    problems.push_back({.kind = Kind::RefusedHubPaths,
                        .target = SpecOf(Kind::RefusedHubPaths).name,
                        .message = "The hub listed files inside its sync folder, such as " + status.first_refused_hub_path +
                                   "; nothing of them was written here."});
  }
  if (status.trash_failures != 0) {
    problems.push_back({.kind = Kind::TrashFailed,
                        .target = SpecOf(Kind::TrashFailed).name,
                        .message = project::remote::FormatCount(status.trash_failures, "note", "notes") +
                                   " removed on the hub could not be moved to the trash here: " + status.trash_error,
                        .notes = status.trash_failures});
  }
  if (status.unkept_versions != 0) {
    problems.push_back({.kind = Kind::VersionNotKept,
                        .target = SpecOf(Kind::VersionNotKept).name,
                        .message = project::remote::FormatCount(status.unkept_versions, "note", "notes") +
                                   (status.unkept_versions == 1 ? " was" : " were") +
                                   " not updated from the hub, because Note History could not keep the text here: " +
                                   status.unkept_version_error,
                        .notes = status.unkept_versions});
  }
  if (!status.state_set_aside.empty()) {
    problems.push_back({.kind = Kind::StateSetAside,
                        .target = status.state_set_aside,
                        .message = "The notes sync state could not be read. It was set aside in " + status.state_set_aside +
                                   " and the notes are linked again."});
  }
  if (!status.other_hub_set_aside.empty()) {
    problems.push_back({.kind = Kind::OtherHub,
                        .target = status.other_hub_set_aside,
                        .message = "These notes were last synced with another hub. That sync state was set aside in " +
                                   status.other_hub_set_aside + ", and the notes are linked with " + std::string(host) +
                                   " as new."});
  }
  if (!status.changes_refused.empty()) {
    problems.push_back({.kind = Kind::ChangesRefused,
                        .target = SpecOf(Kind::ChangesRefused).name,
                        .message = "The hub refused to report changes made there: " + status.changes_refused +
                                   ". They arrive only when notes sync connects again."});
  }
  return problems;
}

bool IsCovered(const NotesSyncProblem& problem, const std::vector<NotesSyncProblem>& known) {
  return std::ranges::any_of(known, [&problem](const NotesSyncProblem& earlier) {
    return earlier.kind == problem.kind && earlier.target == problem.target && earlier.notes >= problem.notes;
  });
}

void DismissedNews::Dismiss(const NotesSyncProblem& news) { dismissed_.push_back(news); }

void DismissedNews::TakeFrom(std::vector<NotesSyncProblem>& problems) {
  std::vector<NotesSyncProblem> still;
  std::erase_if(problems, [this, &still](const NotesSyncProblem& problem) {
    const bool dismissed = IsCovered(problem, dismissed_);
    if (dismissed) {
      still.push_back(problem);
    }
    return dismissed;
  });
  dismissed_ = std::move(still);
}

bool IsNews(Kind kind) { return SpecOf(kind).news; }

Tone ToneOf(Kind kind) { return SpecOf(kind).tone; }

TreeContextTargetKind MenuTargetOf(Kind kind) { return SpecOf(kind).menu; }

std::vector<NotificationAction> ActionsOf(const NotesSyncProblem& problem) {
  switch (problem.kind) {
    case Kind::HeldDeletes:
      return {NotificationAction{.label = "Delete Them", .id = ActionId::ApproveHeldNotes},
              NotificationAction{.label = "Keep Them", .id = ActionId::KeepHeldNotes}};
    case Kind::BlockedSave:
      return BlockedSaveActions(problem.target);
    case Kind::ConflictCopy:
      return {NotificationAction{.label = "Open Copy", .id = ActionId::OpenNote, .args = {problem.target.string()}}};
    default:
      return {};
  }
}

std::optional<NotificationAction> HarmlessActionOf(const NotesSyncProblem& problem) {
  if (problem.kind != Kind::BlockedSave && problem.kind != Kind::ConflictCopy) {
    return std::nullopt;
  }
  return ActionsOf(problem).front();
}

std::string NotesSyncProblemRowId(const NotesSyncProblem& problem) {
  std::string id(kNotesSyncLineRowId);
  id += ':';
  id += SpecOf(problem.kind).name;
  id += ':';
  id += problem.target.string();
  return id;
}

std::optional<NotesSyncProblem> NotesSyncProblemOfRow(std::string_view row_id) {
  if (!row_id.starts_with(kNotesSyncLineRowId)) {
    return std::nullopt;
  }
  row_id.remove_prefix(kNotesSyncLineRowId.size());
  for (const KindSpec& spec : kKinds) {
    const std::string_view name = spec.name;
    if (row_id.size() >= name.size() + 2 && row_id.front() == ':' && row_id.substr(1, name.size()) == name &&
        row_id[name.size() + 1] == ':') {
      return NotesSyncProblem{.kind = spec.kind, .target = row_id.substr(name.size() + 2), .message = {}};
    }
  }
  return std::nullopt;
}

void NotesSyncNotice::Publish(const std::vector<NotesSyncProblem>& problems, bool rows_shown,
                              const Operations& operations) {
  if (problems.empty() || rows_shown) {
    if (!told_.empty() || !problems.empty()) {
      util::InvokeIfSet(operations.dismiss, kNotesSyncNoticeKey);
    }
    told_ = problems;
    return;
  }
  if (problems == told_) {
    return;
  }
  const bool arrived = std::ranges::any_of(problems, [this](const NotesSyncProblem& problem) {
    return !IsCovered(problem, told_);
  });
  told_ = problems;
  if (arrived || (operations.shown && operations.shown(kNotesSyncNoticeKey))) {
    util::InvokeIfSet(operations.notify, NoticeOf(problems));
  }
}

}
