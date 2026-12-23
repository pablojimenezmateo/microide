#include "workspace/services/NotesSyncService.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

#include "project/NoteReminders.h"
#include "project/remote/ServerStatusText.h"
#include "util/InvokeIfSet.h"
#include "util/PathMatch.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

using Link = NotesSyncService::Link;

}

NotesSyncService::NotesSyncService(Operations operations) : operations_(std::move(operations)) {
  relay_->post = operations_.post;
}

NotesSyncService::~NotesSyncService() {
  Quit();
  link_.reset();
}

void NotesSyncService::Quit() {
  {
    std::lock_guard lock(relay_->mutex);
    relay_->post = nullptr;
  }
  if (link_ != nullptr) {
    util::InvokeIfSet(operations_.stop_routing, std::exchange(notes_, {}));
    link_->Quit();
  }
}

void NotesSyncService::Apply(std::string_view setting, std::string session_settings) {
  std::string wanted = util::TrimAsciiWhitespace(setting);
  if (wanted == setting_ && (setting_.empty() || session_settings == session_settings_)) {
    return;
  }
  Stop();
  setting_ = std::move(wanted);
  session_settings_ = std::move(session_settings);
  if (setting_.empty()) {
    util::InvokeIfSet(operations_.changed);
    return;
  }
  std::string error;
  const std::optional<project::remote::RemoteHostTarget> hub = project::remote::ParseRemoteHostTarget(setting_, &error);
  std::optional<Link::Config> config = hub.has_value() && operations_.link_config
                                           ? operations_.link_config(*hub)
                                           : std::optional<Link::Config>();
  if (!hub.has_value()) {
    invalid_ = std::string(kNotesSyncHostSetting) + " is not [user@]host[:port]: " + error;
  } else if (!config.has_value()) {
    invalid_ = "This machine has no notes folder to sync.";
  }
  if (!invalid_.empty()) {
    util::InvokeIfSet(operations_.changed);
    return;
  }
  host_ = hub->host;
  hub_ = hub->Display();
  notes_ = config->notes;
  config->after_previous = std::exchange(previous_gone_, nullptr);
  link_ = std::make_shared<Link>(std::move(*config), LinkCallbacks());
  util::InvokeIfSet(operations_.route_writes, notes_, link_->gate());
  link_->Start();
  Refresh();
}

bool NotesSyncService::FirstOutcomePending(std::string_view setting) const {
  if (util::TrimAsciiWhitespace(setting) != setting_) {
    return Wanted(setting);
  }
  return link_ != nullptr && status_.state == Link::State::Syncing;
}

void NotesSyncService::Stop() {
  if (link_ != nullptr) {
    util::InvokeIfSet(operations_.stop_routing, notes_);
    std::shared_ptr<Link> retired = std::exchange(link_, nullptr);
    retired->Retire();
    previous_gone_ = retired->Gone();
    if (operations_.retire) {
      operations_.retire(std::move(retired));
    }
  }
  unseen_copies_.clear();
  dismissed_news_.clear();
  status_ = Link::Status{};
  synced_at_.reset();
  invalid_.clear();
  host_.clear();
  FindProblems();
}

Link::Callbacks NotesSyncService::LinkCallbacks() {
  const auto relay = [relay = relay_](std::function<void()> on_shell_thread) {
    std::lock_guard lock(relay->mutex);
    if (relay->post) {
      relay->post(std::move(on_shell_thread));
    }
  };
  std::weak_ptr<int> alive = alive_;
  return Link::Callbacks{
      .changed =
          [this, relay, alive, posted = refresh_posted_]() {
            if (posted->exchange(true)) {
              return;
            }
            relay([this, alive, posted]() {
              posted->store(false);
              if (alive.lock() != nullptr) {
                Refresh();
              }
            });
          },
      .materialized =
          [this, relay, alive, notes = notes_](const std::vector<std::string>& paths) {
            std::vector<std::filesystem::path> changed;
            std::vector<std::filesystem::path> removed;
            for (const std::string& path : paths) {
              const std::filesystem::path absolute = notes / std::filesystem::path(path);
              std::error_code error;
              (std::filesystem::exists(absolute, error) ? changed : removed).push_back(absolute);
            }
            relay([this, alive, changed = std::move(changed), removed = std::move(removed)]() mutable {
              if (alive.lock() != nullptr && operations_.pulled) {
                operations_.pulled(std::move(changed), std::move(removed));
              }
            });
          },
      .kept_twice =
          [this, relay, alive, notes = notes_](const std::string& path, const std::string& copy) {
            relay([this, alive, note = notes / std::filesystem::path(path), copy = notes / std::filesystem::path(copy)]() {
              if (alive.lock() != nullptr) {
                KeptTwice(note, copy);
              }
            });
          },
  };
}

void NotesSyncService::Refresh() {
  if (link_ == nullptr) {
    return;
  }
  const bool was_synced = status_.state == Link::State::Synced;
  status_ = link_->status();
  if (status_.state == Link::State::Synced && !was_synced) {
    synced_at_ = std::chrono::duration_cast<std::chrono::seconds>(
                     std::chrono::system_clock::now().time_since_epoch())
                     .count();
  }
  FindProblems();
  util::InvokeIfSet(operations_.changed);
}

void NotesSyncService::FindProblems() {
  problems_ = NotesSyncProblemsOf(status_, host_, notes_, unseen_copies_);
  std::erase_if(problems_, [this](const NotesSyncProblem& problem) {
    return std::ranges::find(dismissed_news_, problem) != dismissed_news_.end();
  });
  notice_.Publish(problems_, operations_.problem_rows_shown && operations_.problem_rows_shown(),
                  NotesSyncNotice::Operations{
                      .notify = operations_.notify, .dismiss = operations_.dismiss, .shown = operations_.notice_shown});
}

void NotesSyncService::ProblemRowsOpened() { util::InvokeIfSet(operations_.dismiss, kNotesSyncNoticeKey); }

bool NotesSyncService::DismissNews(const std::filesystem::path& target) {
  const auto news = std::ranges::find_if(problems_, [&target](const NotesSyncProblem& problem) {
    return IsNews(problem.kind) && problem.target == target;
  });
  if (news == problems_.end()) {
    return false;
  }
  dismissed_news_.push_back(*news);
  FindProblems();
  util::InvokeIfSet(operations_.changed);
  return true;
}

bool NotesSyncService::SettleBlockedSaves(const std::filesystem::path& target, bool replace) {
  if (link_ == nullptr || notes_.empty()) {
    return false;
  }
  const std::string relative = target.lexically_normal().lexically_relative(notes_.lexically_normal()).generic_string();
  if (relative.empty() || util::RelativeTextClimbsOut(relative)) {
    return false;
  }
  return link_->SettleBlockedSaves(relative == "." ? std::string_view() : std::string_view(relative), replace);
}

void NotesSyncService::KeptTwice(const std::filesystem::path& note, const std::filesystem::path& copy) {
  unseen_copies_.insert_or_assign(copy, note);
  FindProblems();
  util::InvokeIfSet(operations_.changed);
}

bool NotesSyncService::WantsAttention(const std::filesystem::path& note) const {
  return !unseen_copies_.empty() && unseen_copies_.contains(note.lexically_normal());
}

void NotesSyncService::Seen(const std::filesystem::path& note) {
  if (unseen_copies_.empty()) {
    return;
  }
  const std::filesystem::path normal = note.lexically_normal();
  if (unseen_copies_.erase(normal) != 0) {
    FindProblems();
    util::InvokeIfSet(operations_.changed);
  }
}

void NotesSyncService::Wrote(const std::filesystem::path& path) {
  if (link_ != nullptr) {
    link_->Wrote(path);
  }
}

void NotesSyncService::Applied(std::span<const project::FileWriteGate::TreeOp> ops) {
  if (link_ != nullptr) {
    link_->Applied(ops);
  }
}

void NotesSyncService::ExpectChanges(std::vector<std::filesystem::path> paths) const {
  if (link_ != nullptr) {
    link_->ExpectChanges(std::move(paths));
  }
}

void NotesSyncService::SettleChanges(std::vector<std::filesystem::path> paths) {
  if (link_ != nullptr) {
    link_->SettleChanges(std::move(paths));
  }
}

void NotesSyncService::PushWaiting() {
  if (link_ == nullptr) {
    return;
  }
  if (operations_.after_pending_writes) {
    operations_.after_pending_writes([link = link_]() { link->PushWaiting(); });
  } else {
    link_->PushWaiting();
  }
}

void NotesSyncService::SyncNow() {
  if (link_ != nullptr) {
    link_->SyncNow();
  }
}

bool NotesSyncService::ServerStopped(std::string_view hub, std::string reason) {
  if (link_ == nullptr || hub != hub_) {
    return false;
  }
  link_->ServerStopped(std::move(reason));
  return true;
}

bool NotesSyncService::Reconnect(std::string_view hub) {
  if (link_ == nullptr || hub != hub_) {
    return false;
  }
  link_->SyncNow();
  return true;
}

void NotesSyncService::Rescan() {
  if (link_ != nullptr) {
    link_->Rescan();
  }
}

void NotesSyncService::KeepHeldDeletes() {
  if (link_ != nullptr) {
    link_->KeepHeldDeletes();
  }
}

void NotesSyncService::ApproveHeldDeletes() {
  if (link_ != nullptr) {
    link_->ApproveHeldDeletes();
  }
}

std::string NotesSyncService::LineText(const Link::Status& status, std::string_view host,
                                       std::string_view synced_at) {
  switch (status.state) {
    case Link::State::Synced: {
      std::string text = "Synced with " + std::string(host);
      if (!synced_at.empty()) {
        text += std::string(kFactSeparator) + std::string(synced_at);
      }
      if (!status.blocked.empty()) {
        text += std::string(kFactSeparator) + project::remote::FormatCount(status.blocked.size(), "save", "saves") + " refused";
      }
      return text;
    }
    case Link::State::Syncing:
      return "Syncing\xE2\x80\xA6";
    case Link::State::Offline: {
      std::string text = "Offline";
      if (status.held) {
        text += std::string(kFactSeparator) + status.reason;
      }
      if (status.waiting != 0) {
        text += std::string(kFactSeparator) + project::remote::FormatCount(status.waiting, "change", "changes") + " waiting";
      }
      return text;
    }
    case Link::State::Stopped:
      return status.reason;
  }
  return {};
}

std::string_view NotesSyncService::StateName(Link::State state) {
  switch (state) {
    case Link::State::Synced:
      return "synced";
    case Link::State::Syncing:
      return "syncing";
    case Link::State::Offline:
      return "offline";
    case Link::State::Stopped:
      return "stopped";
  }
  return {};
}

std::string NotesSyncService::SyncedAtLabel() const {
  if (!synced_at_.has_value()) {
    return {};
  }
  const std::int64_t now =
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return project::notes::LocalTimeLabel(*synced_at_, now);
}

std::optional<NotesSyncService::Line> NotesSyncService::StatusLine() const {
  if (!On()) {
    return std::nullopt;
  }
  if (!invalid_.empty()) {
    return Line{.state = Link::State::Stopped, .text = invalid_, .waiting = 0};
  }
  return Line{.state = status_.state,
              .text = LineText(status_, host_, SyncedAtLabel()),
              .waiting = status_.waiting,
              .reason = status_.reason};
}

}
