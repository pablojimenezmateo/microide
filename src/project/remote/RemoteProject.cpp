#include "project/remote/RemoteProject.h"

#include <span>
#include <utility>

#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"
#include "util/ByteCodec.h"

namespace microide::project::remote {
namespace {

constexpr std::uint64_t kRecordVersion = 1;

std::string TreeName(std::string_view host_root) {
  const std::filesystem::path root{std::string(host_root)};
  std::string name = root.filename().string();
  if (name.empty()) {
    name = root.parent_path().filename().string();
  }
  return name.empty() ? std::string("root") : name;
}

std::filesystem::path RecordPath(const std::filesystem::path& tree) {
  return tree.parent_path() / "meta" / "remote";
}

}

std::filesystem::path RemoteProject::DefaultTree(std::string_view host,
                                                 std::string_view host_root) {
  return MirrorStore(MirrorStore::DefaultDirectory(host, host_root), TreeName(host_root)).tree();
}

std::optional<RemoteProjectRecord> RemoteProject::ReadRecord(const std::filesystem::path& tree) {
  if (tree.empty() || !tree.has_parent_path()) {
    return std::nullopt;
  }
  const auto read = persistence::PersistedRecordReader::ReadFile(RecordPath(tree));
  if (!read.has_value()) {
    return std::nullopt;
  }
  const std::string_view body(reinterpret_cast<const char*>(read->body.data()), read->body.size());
  util::ByteReader in(body);
  const std::uint64_t version = in.Varint();
  RemoteProjectRecord record;
  record.host = std::string(in.Bytes(1024));
  record.host_root = std::string(in.Bytes(4096));
  if (in.failed() || version != kRecordVersion || record.host.empty() ||
      record.host_root.empty() || record.host_root.front() != '/') {
    return std::nullopt;
  }
  return record;
}

bool RemoteProject::WriteRecord(const std::filesystem::path& tree, const RemoteProjectRecord& record) {
  std::string body;
  util::PutVarint(body, kRecordVersion);
  util::PutBytes(body, record.host);
  util::PutBytes(body, record.host_root);
  return persistence::PersistedRecordWriter::WriteFile(
      RecordPath(tree),
      std::span<const std::byte>(reinterpret_cast<const std::byte*>(body.data()), body.size()), 0);
}

RemoteProject::RemoteProject(Config config, Listener listener)
    : config_(std::move(config)), listener_(std::move(listener)) {
  config_.engine.policy.unrecorded_files = UnrecordedFiles::NotIgnoredByGit;
  const std::string host = config_.session.target.Display();
  const std::string& root = config_.session.workspace_root;
  std::filesystem::path directory = config_.mirror_directory.empty()
                                        ? MirrorStore::DefaultDirectory(host, root)
                                        : config_.mirror_directory;
  store_ = std::make_unique<MirrorStore>(std::move(directory), TreeName(root));
  lock_ = config_.predecessor.lock != nullptr ? config_.predecessor.lock
                                              : std::make_shared<MirrorLock>(store_->meta());
}

RemoteProject::~RemoteProject() {
  session_.reset();
  ReleaseMirror();
}

void RemoteProject::ReleaseMirror() {
  if (session_ != nullptr) {
    session_->connection()->Close(kUserDisconnectReason);
  }
  std::lock_guard lock(mirror_mutex_);
  if (engine_) {
    engine_->Flush();
  }
  gate_.reset();
  engine_.reset();
  if (std::exchange(holds_mirror_, false)) {
    lock_->Release();
  }
}

RemoteProjectRecord RemoteProject::record() const {
  return RemoteProjectRecord{config_.session.target.Display(), config_.session.workspace_root};
}

bool RemoteProject::Open(std::string* error) {
  if (config_.session.workspace_root.empty() || config_.session.workspace_root.front() != '/') {
    *error = "a remote project's root must be an absolute path on the host";
    return false;
  }
  if (!store_->EnsureDirectories(error)) {
    return false;
  }
  switch (lock_->Take(error)) {
    case MirrorLock::Result::Held:
      holds_mirror_ = true;
      break;
    case MirrorLock::Result::HeldElsewhere:
      *error = kOpenInAnotherWindow;
      return false;
    case MirrorLock::Result::Failed:
      return false;
  }
  const RemoteProjectRecord mine = record();
  if (ReadRecord(store_->tree()) != std::optional(mine) && !WriteRecord(store_->tree(), mine)) {
    *error = "cannot write " + RecordPath(store_->tree()).string();
    return false;
  }
  session_ = std::make_unique<RemoteHostSession>(
      config_.session, [this](const RemoteHostSession::Status& status) { OnSessionStatus(status); });
  workspace_ = std::make_unique<RemoteWorkspace>(session_->connection());
  engine_ = std::make_unique<MirrorSyncEngine>(*workspace_, *store_, config_.engine,
                                               MirrorSyncEngine::Callbacks{
                                                   .changed =
                                                       [this]() {
                                                         if (listener_) {
                                                           listener_();
                                                         }
                                                       },
                                                   .materialized = {},
                                               });
  engine_->LoadStore(std::move(config_.predecessor));
  gate_ = std::make_unique<MirrorWriteGate>(*store_, *engine_);
  launcher_ = std::make_shared<RemoteProcessLauncher>(
      session_->connection(), RemotePathMap(store_->tree(), config_.session.workspace_root),
      RemoteProcessLauncher::Options{.description = "ssh " + mine.host,
                                     .terminal_credit_bytes = config_.terminal_credit_bytes,
                                     .terminal_prefetch_lines = config_.terminal_prefetch_lines,
                                     .host_file_cache = host_file_cache(),
                                     .host_label = mine.host});
  session_->Connect();
  return true;
}

ProjectLocality RemoteProject::locality() const {
  return ProjectLocality{.launcher = launcher_, .write_gate = gate_.get()};
}

void RemoteProject::AskForReports() {
  HostReports reports;
  bool native = false;
  if (workspace_->SubscribeWatch(engine_->WatchSink(), &native, &reports.changes_refused)) {
    reports.watch_native = native;
  }
  (void)workspace_->SubscribeGitStatus(config_.git_status_changed, &reports.git_status_refused);
  if (workspace_->connected()) {
    std::lock_guard lock(reports_mutex_);
    reports_ = std::move(reports);
  }
}

void RemoteProject::OnSessionStatus(const RemoteHostSession::Status& status) {
  if (status.state == RemoteHostSession::State::Ready) {
    std::lock_guard mirror(mirror_mutex_);
    if (engine_ != nullptr) {
      AskForReports();
      engine_->RescanLocalAndSync();
    }
  }
  if (listener_) {
    listener_();
  }
}

}
