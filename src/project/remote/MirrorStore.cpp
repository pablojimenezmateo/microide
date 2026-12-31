#include "project/remote/MirrorStore.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <system_error>
#include <vector>

#include "persistence/PersistedRecordLog.h"
#include "persistence/PersistedRecordReader.h"
#include "persistence/SetFileAside.h"
#include "persistence/PersistedRecordWriter.h"
#include "platform/AppDirectories.h"
#include "platform/DirectoryWalk.h"
#include "platform/RuntimePaths.h"
#include "project/ProjectTraversalFilter.h"
#include "project/remote/TreeFiles.h"
#include "util/CrashPoint.h"
#include "util/ByteCodec.h"
#include "util/DurableFile.h"
#include "util/PerformanceCounters.h"
#include "util/PosixFd.h"
#include "util/TextFileIO.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace microide::project::remote {
namespace {

constexpr std::uint64_t kStateVersion = 6;
constexpr std::uint64_t kFirstVersionWithGeneration = 5;
constexpr std::uint64_t kDeltaVersion = 1;
constexpr std::size_t kMinLogBytesBeforeCompaction = 64 * 1024;
constexpr std::uint64_t kJournalVersion = 1;
constexpr std::uint64_t kPulledHintVersionRewritten = 1;
constexpr std::uint64_t kPulledHintVersion = 2;

enum EntryFlag : std::uint8_t {
  kHasRemote = 1u << 0,
  kHasBase = 1u << 1,
  kLocalKnown = 1u << 2,
  kPushPending = 1u << 3,
  kConflict = 1u << 4,
  kLocalOnly = 1u << 5,
  kRenamedFrom = 1u << 6,
  kUnacknowledged = 1u << 7,
};

std::uint64_t ZigZag(std::int64_t value) {
  return (static_cast<std::uint64_t>(value) << 1) ^ static_cast<std::uint64_t>(value >> 63);
}
std::int64_t UnZigZag(std::uint64_t value) {
  return static_cast<std::int64_t>(value >> 1) ^ -static_cast<std::int64_t>(value & 1);
}

constexpr std::size_t kMaxComponentLength = 64;

std::string Component(std::string_view text) {
  std::string out;
  for (const char c : text) {
    const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '.' || c == '-' || c == '_' || c == '@';
    out.push_back(safe ? c : '_');
  }
  if (out.empty() || out == "." || out == "..") {
    out = "_" + out;
  }
  return out.substr(0, kMaxComponentLength);
}

bool ReadsLikeAHostWithAPort(std::string_view host) {
  const std::size_t last_other = host.find_last_not_of("0123456789");
  return last_other != std::string_view::npos && last_other + 1 < host.size() && host[last_other] == '_';
}

std::string HostDirectoryName(std::string_view host) {
  std::string name = Component(host);
  if (host.size() > name.size() || ReadsLikeAHostWithAPort(host)) {
    constexpr std::size_t kHashDigits = 12;
    name.resize(std::min(name.size(), kMaxComponentLength - kHashDigits - 1));
    name += "-" + util::HashContent(host).Hex().substr(0, kHashDigits);
  }
  return name;
}

struct LocalStat {
  bool exists = false;
  bool regular = false;
  std::uint64_t size = 0;
  std::int64_t mtime_ns = 0;
  std::int64_t ctime_ns = 0;

  bool Trustworthy() const {
    return exists && regular && WallClockNowNs() - mtime_ns >= kRacySignatureWindowNs;
  }
};

LocalStat StatNoFollow(const std::filesystem::path& path) {
  LocalStat out;
  struct stat info {};
  if (::lstat(path.c_str(), &info) != 0) {
    return out;
  }
  out.exists = true;
  out.regular = S_ISREG(info.st_mode);
  out.size = static_cast<std::uint64_t>(info.st_size);
  out.mtime_ns = static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1'000'000'000 + info.st_mtim.tv_nsec;
  out.ctime_ns = static_cast<std::int64_t>(info.st_ctim.tv_sec) * 1'000'000'000 + info.st_ctim.tv_nsec;
  return out;
}

void EncodeEntry(const MirrorStore::Entry& entry, std::string& body) {
  std::uint8_t flags = 0;
  flags |= entry.has_remote ? kHasRemote : 0;
  flags |= entry.base.has_value() ? kHasBase : 0;
  flags |= entry.local_known ? kLocalKnown : 0;
  flags |= entry.push_pending ? kPushPending : 0;
  flags |= entry.conflict ? kConflict : 0;
  flags |= entry.local_only ? kLocalOnly : 0;
  flags |= entry.renamed_from.empty() ? 0 : kRenamedFrom;
  flags |= entry.unacknowledged.empty() ? 0 : kUnacknowledged;
  body.push_back(static_cast<char>(flags));
  if (entry.has_remote) {
    body.push_back(static_cast<char>(entry.remote.kind));
    util::PutVarint(body, entry.remote.size);
    util::PutVarint(body, entry.remote.mode);
    util::PutVarint(body, ZigZag(entry.remote.mtime_ns));
    if (entry.remote.kind == ManifestEntryKind::File) {
      body.append(entry.remote.hash.raw());
    } else if (entry.remote.kind == ManifestEntryKind::Symlink) {
      util::PutBytes(body, entry.remote.link_target);
    }
  }
  if (entry.base.has_value()) {
    body.append(entry.base->raw());
  }
  if (entry.local_known) {
    util::PutVarint(body, entry.local_size);
    util::PutVarint(body, ZigZag(entry.local_mtime_ns));
    util::PutVarint(body, ZigZag(entry.local_ctime_ns));
  }
  if (!entry.renamed_from.empty()) {
    util::PutBytes(body, entry.renamed_from);
  }
  if (!entry.unacknowledged.empty()) {
    util::PutVarint(body, entry.unacknowledged.size());
    for (const util::ContentHash& sent : entry.unacknowledged) {
      body.append(sent.raw());
    }
  }
}

void DecodeUnacknowledged(util::ByteReader& in, std::vector<util::ContentHash>& out) {
  const std::uint64_t count = in.Varint();
  if (count > MirrorStore::kMaxUnacknowledgedPushes) {
    in.Fail();
  }
  for (std::uint64_t i = 0; i < count && !in.failed(); ++i) {
    if (const auto sent = util::ContentHash::FromRaw(in.Raw(util::ContentHash::kBytes))) {
      out.push_back(*sent);
    }
  }
}

bool DecodeEntry(util::ByteReader& in, std::uint64_t version, MirrorStore::Entry& entry) {
  const auto flags = static_cast<std::uint8_t>(in.Le(1));
  if ((flags & kHasRemote) != 0) {
    entry.has_remote = true;
    const std::uint64_t kind = in.Le(1);
    entry.remote.kind = static_cast<ManifestEntryKind>(
        kind > static_cast<std::uint64_t>(ManifestEntryKind::Submodule) ? 0 : kind);
    entry.remote.size = in.Varint();
    entry.remote.mode = static_cast<std::uint32_t>(in.Varint() & 07777);
    entry.remote.mtime_ns = UnZigZag(in.Varint());
    if (entry.remote.kind == ManifestEntryKind::File) {
      if (const auto hash = util::ContentHash::FromRaw(in.Raw(util::ContentHash::kBytes))) {
        entry.remote.hash = *hash;
      }
    } else if (entry.remote.kind == ManifestEntryKind::Symlink) {
      entry.remote.link_target = std::string(in.Bytes(kMaxManifestPathBytes));
    }
  }
  if ((flags & kHasBase) != 0) {
    entry.base = util::ContentHash::FromRaw(in.Raw(util::ContentHash::kBytes));
  }
  if ((flags & kLocalKnown) != 0) {
    entry.local_known = true;
    entry.local_size = in.Varint();
    entry.local_mtime_ns = UnZigZag(in.Varint());
    if (version >= 3) {
      entry.local_ctime_ns = UnZigZag(in.Varint());
    } else {
      entry.local_known = false;
    }
  }
  entry.push_pending = (flags & kPushPending) != 0;
  entry.conflict = (flags & kConflict) != 0;
  entry.local_only = (flags & kLocalOnly) != 0;
  if ((flags & kRenamedFrom) != 0) {
    entry.renamed_from = std::string(in.Bytes(kMaxManifestPathBytes));
    if (!IsSafeRelativePath(entry.renamed_from)) {
      in.Fail();
    }
  }
  if ((flags & kUnacknowledged) != 0) {
    DecodeUnacknowledged(in, entry.unacknowledged);
  }
  return !in.failed();
}

void EncodeTreeOps(const std::deque<MirrorStore::PendingTreeOp>& ops, std::string& body) {
  util::PutVarint(body, ops.size());
  for (const MirrorStore::PendingTreeOp& op : ops) {
    body.push_back(static_cast<char>(op.kind));
    util::PutBytes(body, op.path);
    util::PutBytes(body, op.new_path);
  }
}

bool DecodeTreeOps(util::ByteReader& in, std::size_t limit, std::deque<MirrorStore::PendingTreeOp>& out) {
  using Op = MirrorStore::PendingTreeOp;
  const std::uint64_t count = in.Varint();
  for (std::uint64_t i = 0; i < count && !in.failed(); ++i) {
    if (i > limit) {
      return false;
    }
    Op op;
    const std::uint64_t kind = in.Le(1);
    op.path = std::string(in.Bytes(kMaxManifestPathBytes));
    op.new_path = std::string(in.Bytes(kMaxManifestPathBytes));
    if (kind < 1 || kind > 3 || !IsSafeRelativePath(op.path) ||
        (kind == 2 && !IsSafeRelativePath(op.new_path))) {
      return false;
    }
    op.kind = static_cast<Op::Kind>(kind);
    out.push_back(std::move(op));
  }
  return !in.failed();
}

bool WriteRecord(const std::filesystem::path& path, const std::string& body) {
  return persistence::PersistedRecordWriter::WriteFile(
      path, std::span<const std::byte>(reinterpret_cast<const std::byte*>(body.data()), body.size()),
      0);
}

}

MirrorStore::MirrorStore(std::filesystem::path directory, std::string_view tree_name)
    : directory_(std::move(directory)),
      tree_(directory_ / Component(tree_name == "meta" ? "meta_" : tree_name)),
      meta_(directory_ / "meta") {}

MirrorStore::MirrorStore(UserTree layout)
    : directory_(layout.tree.lexically_normal()),
      tree_(directory_),
      meta_(layout.meta.lexically_normal()),
      user_tree_(true) {
  const std::filesystem::path relative = meta_.lexically_relative(tree_);
  if (!relative.empty() && IsSafeRelativePath(relative.generic_string())) {
    meta_in_tree_ = relative.generic_string();
  }
}

bool MirrorStore::Remove(const std::filesystem::path& directory, std::string* error) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(directory / "meta" / "remote", ec)) {
    *error = directory.string() + " is not a mirror (no meta/remote record)";
    return false;
  }
  const std::filesystem::path aside = util::UniqueTemporaryPath(directory);
  std::filesystem::rename(directory, aside, ec);
  if (ec) {
    *error = "cannot remove " + directory.string() + ": " + ec.message();
    return false;
  }
  (void)util::FsyncDirectory(directory.parent_path());
  std::error_code ignored;
  std::filesystem::remove_all(aside, ignored);
  std::error_code listing;
  for (std::filesystem::directory_iterator it(directory.parent_path(), listing), end; !listing && it != end;
       it.increment(listing)) {
    if (util::TemporaryStagingIsAbandoned(it->path().filename().string()) && it->is_directory(ignored)) {
      std::filesystem::remove_all(it->path(), ignored);
    }
  }
  return true;
}

std::filesystem::path MirrorStore::DefaultDirectory(std::string_view host,
                                                    std::string_view host_root) {
  const std::filesystem::path root_path{std::string(host_root)};
  std::string basename = root_path.filename().string();
  if (basename.empty()) {
    basename = root_path.parent_path().filename().string();
  }
  const std::string slug = Component(basename.empty() ? "root" : basename) + "-" +
                           util::HashContent(host_root).Hex().substr(0, 12);
  return platform::ResolveAppDirectory(platform::UserDirectoryKind::Data, "microide") / "remote" /
         HostDirectoryName(host) / slug;
}

void MirrorStore::SweepTree(const std::map<std::string, Entry, std::less<>>* recorded,
                            std::vector<std::string>* unrecorded) const {
  util::AddPerformanceCounter(util::PerfCounterId::RemoteMirrorTreeWalks);
  std::vector<std::filesystem::path> abandoned;
  const auto sweep = [&](const std::filesystem::path& root, bool recording) {
    const std::string& root_text = root.native();
    const std::size_t prefix = root_text.size() + (root_text.ends_with('/') ? 0 : 1);
    (void)platform::WalkDirectoryTree(root, platform::WalkOptions{}, [&](const platform::WalkEntry& entry) {
      if (entry.type == platform::PathType::Directory && !entry.is_symlink) {
        return entry.path == meta_.native() ? platform::WalkAction::Prune : platform::WalkAction::Continue;
      }
      if (IsWriteTemporary(entry.name)) {
        if (entry.type == platform::PathType::RegularFile && !entry.is_symlink &&
            WriteTemporaryIsAbandoned(entry.name)) {
          abandoned.emplace_back(entry.path);
        }
        return platform::WalkAction::Continue;
      }
      if (recording && entry.path.size() > prefix) {
        const std::string_view relative = entry.path.substr(prefix);
        if (!recorded->contains(relative)) {
          unrecorded->emplace_back(relative);
        }
      }
      return platform::WalkAction::Continue;
    });
  };
  sweep(staging(), false);
  sweep(tree_, recorded != nullptr && unrecorded != nullptr);
  for (const std::filesystem::path& path : abandoned) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
  }
}

bool MirrorStore::EnsureDirectories(std::string* error) const {
  if (user_tree_) {
    std::error_code ec;
    std::filesystem::create_directories(tree_, ec);
    if (ec || !std::filesystem::is_directory(tree_, ec)) {
      *error = "cannot create the folder " + tree_.string();
      return false;
    }
  }
  const std::vector<std::filesystem::path> private_directories =
      user_tree_ ? std::vector<std::filesystem::path>{meta_, staging()}
                 : std::vector<std::filesystem::path>{directory_, tree_, meta_, staging()};
  for (const std::filesystem::path& dir : private_directories) {
    if (!platform::EnsureSecurePrivateDirectory(dir)) {
      *error = "cannot create the mirror directory " + dir.string();
      return false;
    }
  }
  return true;
}

bool MirrorStore::Open(std::string* error) {
  if (!EnsureDirectories(error)) {
    return false;
  }
  std::optional<Contents> contents = Load(error);
  if (!contents.has_value()) {
    Adopt(Contents{});
    return false;
  }
  Adopt(std::move(*contents));
  return true;
}

void MirrorStore::Index::Count(const std::string& path, const Entry& entry, bool present) {
  const auto count = [present](std::size_t& counter, bool counted) {
    if (counted) {
      counter += present ? 1 : static_cast<std::size_t>(-1);
    }
  };
  const auto list = [&](PathSet& set, bool listed) {
    if (!listed) {
      return;
    }
    if (present) {
      set.insert(path);
    } else {
      set.erase(path);
    }
  };
  const bool file = entry.has_remote && entry.remote.kind == ManifestEntryKind::File;
  const bool pullable = file && !entry.conflict && !entry.push_pending;
  const bool refused = entry.push_pending && !entry.blocked.empty();
  count(tally.remote, entry.has_remote);
  count(tally.files, file);
  count(tally.absent, pullable && !entry.base.has_value());
  count(tally.stale, pullable && entry.base.has_value() && *entry.base != entry.remote.hash);
  count(tally.dirty, WaitsToPush(entry));
  count(tally.conflicts, entry.conflict);
  count(tally.blocked, refused);
  list(conflicts, entry.conflict);
  list(blocked, refused);
  list(unsent, entry.push_pending);
}

void MirrorStore::Put(std::string_view path, Entry entry) {
  auto it = entries_.lower_bound(path);
  if (it != entries_.end() && it->first == path) {
    if (!(it->second == entry)) {
      encoded_held_.clear();
      encoded_put_.clear();
      EncodeEntry(it->second, encoded_held_);
      EncodeEntry(entry, encoded_put_);
      if (encoded_held_ != encoded_put_) {
        unsaved_.insert(it->first);
      }
    }
    index_.Count(it->first, it->second, false);
    it->second = std::move(entry);
  } else {
    it = entries_.emplace_hint(it, std::string(path), std::move(entry));
    unsaved_.insert(it->first);
  }
  index_.Count(it->first, it->second, true);
}

bool MirrorStore::Erase(std::string_view path) {
  const auto it = entries_.find(path);
  if (it == entries_.end()) {
    return false;
  }
  index_.Count(it->first, it->second, false);
  unsaved_.insert(it->first);
  entries_.erase(it);
  return true;
}

void MirrorStore::Adopt(Contents contents) {
  entries_ = std::move(contents.entries);
  index_ = std::move(contents.index);
  pending_tree_ops_ = std::move(contents.pending_tree_ops);
  pulled_unsaved_ = std::move(contents.pulled_unsaved);
  pulled_unwritten_ = std::move(contents.pulled_unwritten);
  manifest_id_ = contents.manifest_id;
  unsaved_ = std::move(contents.unsaved);
  saved_tree_ops_ = std::move(contents.saved_tree_ops);
  generation_ = contents.generation;
  base_bytes_ = contents.base_bytes;
  log_bytes_ = contents.log_bytes;
  log_restart_ = contents.log_restart;
  unrecorded_ = std::move(contents.unrecorded);
}

void MirrorStore::ReplayStateLog(Contents& contents) const {
  const persistence::PersistedLogRead log = persistence::PersistedRecordLog::Read(state_log_path());
  contents.log_bytes = log.intact_bytes;
  contents.log_restart = log.torn;
  for (const std::vector<std::byte>& record : log.records) {
    const std::string_view body(reinterpret_cast<const char*>(record.data()), record.size());
    util::ByteReader in(body);
    const std::uint64_t version = in.Varint();
    const std::uint64_t generation = in.Varint();
    if (in.failed() || version != kDeltaVersion || generation != contents.generation) {
      contents.log_restart = true;
      continue;
    }
    const std::uint64_t manifest_id = in.Varint();
    std::deque<PendingTreeOp> ops;
    const bool ops_ok = DecodeTreeOps(in, body.size(), ops);
    const std::uint64_t count = in.Varint();
    std::vector<std::pair<std::string, std::optional<Entry>>> changes;
    for (std::uint64_t i = 0; ops_ok && i < count && !in.failed() && i <= body.size(); ++i) {
      std::string path(in.Bytes(kMaxManifestPathBytes));
      std::optional<Entry> entry;
      if (in.Le(1) != 0 && !DecodeEntry(in, kStateVersion, entry.emplace())) {
        break;
      }
      if (!IsSafeRelativePath(path)) {
        in.Fail();
        break;
      }
      changes.emplace_back(std::move(path), std::move(entry));
    }
    if (!ops_ok || in.failed() || !in.at_end()) {
      contents.log_restart = true;
      break;
    }
    contents.manifest_id = manifest_id;
    contents.pending_tree_ops = std::move(ops);
    for (auto& [path, entry] : changes) {
      if (entry.has_value()) {
        contents.entries.insert_or_assign(std::move(path), std::move(*entry));
      } else {
        contents.entries.erase(path);
      }
    }
  }
}

std::optional<MirrorStore::Contents> MirrorStore::Load(std::string* error) const {
  std::optional<Contents> contents = LoadRecorded(error);
  SweepTree(contents.has_value() ? &contents->entries : nullptr, contents.has_value() ? &contents->unrecorded : nullptr);
  return contents;
}

std::vector<std::string> MirrorStore::TakeUnrecordedFiles(UnrecordedFiles taken) {
  std::vector<std::string> files = std::exchange(unrecorded_, {});
  if (taken == UnrecordedFiles::NotIgnoredByGit && !files.empty()) {
    ProjectTraversalFilter filter = ProjectTraversalFilter::OfGitIgnoreFiles(tree_);
    std::erase_if(files, [&](const std::string& relative) {
      return !filter.Includes(tree_ / relative, platform::PathType::RegularFile);
    });
  }
  return files;
}

void MirrorStore::FindUnrecordedFiles() {
  unrecorded_.clear();
  SweepTree(&entries_, &unrecorded_);
}

void MirrorStore::FreeTheHistoryFolderName() const {
  std::error_code ignored;
  const std::filesystem::path former = meta_ / "history";
  if (std::filesystem::is_regular_file(std::filesystem::symlink_status(former, ignored))) {
    std::filesystem::rename(former, replaced_versions_path(), ignored);
  }
}

std::optional<std::filesystem::path> MirrorStore::SetStateAside(AsideReason reason, std::string* error) const {
  const std::string_view label = reason == AsideReason::Damaged ? "damaged-" : "other-hub-";
  const std::filesystem::path aside = meta_ / (std::string(label) + persistence::AsideStamp());
  std::error_code ec;
  std::filesystem::create_directories(aside, ec);
  if (ec) {
    *error = "cannot set the sync state aside in " + aside.string() + ": " + ec.message();
    return std::nullopt;
  }
  for (const std::filesystem::path& file :
       {state_path(), persistence::PersistedRecordWriter::BackupPathFor(state_path()), state_log_path(),
        journal_path(), persistence::PersistedRecordWriter::BackupPathFor(journal_path()), pulled_hint_path()}) {
    std::filesystem::rename(file, aside / file.filename(), ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
      *error = "cannot set " + file.string() + " aside: " + ec.message();
      return std::nullopt;
    }
  }
  return aside;
}

std::optional<MirrorStore::Contents> MirrorStore::LoadRecorded(std::string* error) const {
  Contents contents;
  persistence::PersistedRecordReaderError read_error = persistence::PersistedRecordReaderError::None;
  const auto record = persistence::PersistedRecordReader::ReadFile(state_path(), &read_error);
  if (!record.has_value()) {
    if (read_error == persistence::PersistedRecordReaderError::NotFound) {
      return contents;
    }
    *error = "the mirror's state file " + state_path().string() +
             " is unreadable; move it aside to start this mirror over";
    return std::nullopt;
  }
  const std::string_view body(reinterpret_cast<const char*>(record->body.data()),
                              record->body.size());
  util::ByteReader in(body);
  const std::uint64_t version = in.Varint();
  contents.manifest_id = in.Varint();
  contents.generation = version >= kFirstVersionWithGeneration ? in.Varint() : 0;
  const std::uint64_t count = in.Varint();
  if (in.failed() || version < 1 || version > kStateVersion || count > body.size()) {
    *error = "the mirror's state file " + state_path().string() + " has an unknown format";
    return std::nullopt;
  }
  for (std::uint64_t i = 0; i < count && !in.failed(); ++i) {
    std::string path(in.Bytes(kMaxManifestPathBytes));
    Entry entry;
    if (!DecodeEntry(in, version, entry) || !IsSafeRelativePath(path)) {
      in.Fail();
      break;
    }
    contents.entries.emplace_hint(contents.entries.end(), std::move(path), std::move(entry));
  }
  if (version >= 2 && !in.failed() && !DecodeTreeOps(in, body.size(), contents.pending_tree_ops)) {
    in.Fail();
  }
  if (in.failed() || !in.at_end()) {
    *error = "the mirror's state file " + state_path().string() + " is truncated or corrupt";
    return std::nullopt;
  }
  contents.base_bytes = body.size();
  ReplayStateLog(contents);
  if (version < kStateVersion) {
    contents.log_restart = true;
  }
  EncodeTreeOps(contents.pending_tree_ops, contents.saved_tree_ops);
  const auto journal = persistence::PersistedRecordReader::ReadFile(journal_path());
  if (journal.has_value()) {
    const std::string_view jbody(reinterpret_cast<const char*>(journal->body.data()),
                                 journal->body.size());
    util::ByteReader jin(jbody);
    std::vector<std::string> pending;
    const bool version_ok = jin.Varint() == kJournalVersion;
    const std::uint64_t paths = jin.Varint();
    for (std::uint64_t i = 0; version_ok && i < paths && !jin.failed() && i <= jbody.size(); ++i) {
      std::string path(jin.Bytes(kMaxManifestPathBytes));
      if (!IsSafeRelativePath(path)) {
        jin.Fail();
        break;
      }
      pending.push_back(std::move(path));
    }
    std::deque<PendingTreeOp> ops;
    if (version_ok && !jin.failed() && DecodeTreeOps(jin, jbody.size(), ops) && jin.at_end()) {
      const PathSet pending_set(std::make_move_iterator(pending.begin()), std::make_move_iterator(pending.end()));
      for (auto& [path, entry] : contents.entries) {
        const bool journalled = pending_set.contains(path);
        if (entry.push_pending != journalled) {
          entry.push_pending = journalled;
          contents.unsaved.insert(path);
        }
      }
      for (const std::string& path : pending_set) {
        if (contents.entries.try_emplace(path).second) {
          contents.entries[path].push_pending = true;
          contents.unsaved.insert(path);
        }
      }
      contents.pending_tree_ops = std::move(ops);
    } else {
      *error = "the mirror's journal " + journal_path().string() + " is corrupt";
      return std::nullopt;
    }
  }
  if (const std::optional<std::string> hint = util::ReadTextFile(pulled_hint_path()); hint.has_value()) {
    util::ByteReader hin(*hint);
    std::vector<std::pair<std::string, util::ContentHash>> pulled;
    const std::uint64_t version = hin.Varint();
    const bool counted = version == kPulledHintVersionRewritten;
    const std::uint64_t count = counted ? hin.Varint() : std::numeric_limits<std::uint64_t>::max();
    bool whole = false;
    if (!hin.failed() && (counted || version == kPulledHintVersion)) {
      for (std::uint64_t i = 0; i < count && !hin.at_end() && i <= hint->size(); ++i) {
        std::string path(hin.Bytes(kMaxManifestPathBytes));
        const std::optional<util::ContentHash> hash =
            util::ContentHash::FromRaw(hin.Raw(util::ContentHash::kBytes));
        if (hin.failed() || !IsSafeRelativePath(path) || !hash.has_value()) {
          break;
        }
        pulled.emplace_back(std::move(path), *hash);
      }
      whole = hin.at_end() && !hin.failed();
    }
    for (auto& [path, hash] : pulled) {
      Entry& entry = contents.entries[path];
      if (entry.push_pending || util::HashFileContent(tree_ / path) == std::optional(hash)) {
        entry.base = hash;
        entry.local_known = false;
      }
      contents.unsaved.insert(path);
      contents.pulled_unsaved.insert_or_assign(path, hash);
    }
    if (counted || !whole) {
      std::error_code ignored;
      std::filesystem::remove(pulled_hint_path(), ignored);
      for (const auto& [path, hash] : contents.pulled_unsaved) {
        contents.pulled_unwritten.emplace_back(path, hash);
      }
    }
  }
  for (const auto& [path, entry] : contents.entries) {
    contents.index.Count(path, entry, true);
  }
  return contents;
}

void MirrorStore::NotePulled(std::string_view path, const util::ContentHash& hash) {
  pulled_unsaved_.insert_or_assign(std::string(path), hash);
  pulled_unwritten_.emplace_back(std::string(path), hash);
}

bool MirrorStore::WritePulledHint() const {
  if (pulled_unwritten_.empty()) {
    return true;
  }
  const util::UniqueFd fd(::open(pulled_hint_path().c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600));
  if (fd.Get() < 0) {
    return false;
  }
  std::string body;
  struct stat info {};
  if (::fstat(fd.Get(), &info) == 0 && info.st_size == 0) {
    util::PutVarint(body, kPulledHintVersion);
  }
  for (const auto& [path, hash] : pulled_unwritten_) {
    util::PutBytes(body, path);
    body.append(hash.raw());
  }
  for (std::size_t off = 0; off < body.size();) {
    const ssize_t n = ::write(fd.Get(), body.data() + off, body.size() - off);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  util::CrashPoint("mirror.hint-appended", pulled_hint_path().native());
  pulled_unwritten_.clear();
  return true;
}

bool MirrorStore::SaveJournal(std::string* error) const {
  std::string body;
  util::PutVarint(body, kJournalVersion);
  util::PutVarint(body, index_.unsent.size());
  for (const std::string& path : index_.unsent) {
    util::PutBytes(body, path);
  }
  EncodeTreeOps(pending_tree_ops_, body);
  if (!WriteRecord(journal_path(), body)) {
    *error = "cannot write the mirror's journal " + journal_path().string();
    return false;
  }
  if (!pulled_unsaved_.empty()) {
    (void)WritePulledHint();
  }
  return true;
}

bool MirrorStore::Save(std::string* error) {
  std::string tree_ops;
  EncodeTreeOps(pending_tree_ops_, tree_ops);
  const bool saved_before = base_bytes_ != 0;
  if (saved_before && !log_restart_ && unsaved_.empty() && pulled_unsaved_.empty() &&
      tree_ops == saved_tree_ops_) {
    return true;
  }
  const bool compact = !saved_before || log_restart_ || unsaved_.size() * 2 > entries_.size();
  if ((compact || !AppendDelta(tree_ops)) && !SaveBase(error)) {
    return false;
  }
  unsaved_.clear();
  saved_tree_ops_ = std::move(tree_ops);
  pulled_unsaved_.clear();
  pulled_unwritten_.clear();
  std::error_code ignored;
  std::filesystem::remove(pulled_hint_path(), ignored);
  return SaveJournal(error);
}

bool MirrorStore::AppendDelta(const std::string& tree_ops) {
  std::string body;
  util::PutVarint(body, kDeltaVersion);
  util::PutVarint(body, generation_);
  util::PutVarint(body, manifest_id_);
  body.append(tree_ops);
  util::PutVarint(body, unsaved_.size());
  for (const std::string& path : unsaved_) {
    util::PutBytes(body, path);
    const auto it = entries_.find(path);
    body.push_back(static_cast<char>(it != entries_.end() ? 1 : 0));
    if (it != entries_.end()) {
      EncodeEntry(it->second, body);
    }
  }
  const std::size_t framed = persistence::PersistedRecordLog::FramedBytes(body.size());
  if (log_bytes_ + framed > std::max(kMinLogBytesBeforeCompaction, base_bytes_ / 2)) {
    return false;
  }
  if (!persistence::PersistedRecordLog::Append(
          state_log_path(), std::span(reinterpret_cast<const std::byte*>(body.data()), body.size()))) {
    log_restart_ = true;
    return false;
  }
  log_bytes_ += framed;
  return true;
}

bool MirrorStore::SaveBase(std::string* error) {
  const std::uint64_t generation = generation_ + 1;
  std::string body;
  body.reserve(64 + entries_.size() * 96);
  util::PutVarint(body, kStateVersion);
  util::PutVarint(body, manifest_id_);
  util::PutVarint(body, generation);
  util::PutVarint(body, entries_.size());
  for (const auto& [path, entry] : entries_) {
    util::PutBytes(body, path);
    EncodeEntry(entry, body);
  }
  EncodeTreeOps(pending_tree_ops_, body);
  if (!WriteRecord(state_path(), body)) {
    *error = "cannot write the mirror's state file " + state_path().string();
    return false;
  }
  util::CrashPoint("mirror.state-compacted", state_path().native());
  generation_ = generation;
  base_bytes_ = body.size();
  std::error_code ignored;
  std::filesystem::remove(state_log_path(), ignored);
  log_bytes_ = 0;
  log_restart_ = false;
  return true;
}

const MirrorStore::Entry* MirrorStore::Find(std::string_view path) const {
  const auto it = entries_.find(path);
  return it == entries_.end() ? nullptr : &it->second;
}

std::vector<MirrorStore::LocalChange> MirrorStore::LocalChanges(const LocalCheckWanted& wanted,
                                                               const LocalCheckSeen& seen) const {
  std::vector<LocalChange> refreshed;
  for (const auto& [path, entry] : entries_) {
    if (!wanted(path, entry)) {
      continue;
    }
    Entry checked = entry;
    const LocalState state = CheckLocal(path, checked);
    if (!seen(path, entry, state)) {
      break;
    }
    if (checked != entry) {
      refreshed.push_back(LocalChange{.path = path, .checked = std::move(checked), .state = state});
    }
  }
  return refreshed;
}

MirrorStore::LocalState MirrorStore::CheckLocal(std::string_view path, Entry& entry) const {
  const std::filesystem::path local = tree_ / std::string(path);
  const LocalStat now = StatNoFollow(local);
  if (!now.exists) {
    return LocalState::Missing;
  }
  if (!entry.base.has_value() || !now.regular) {
    return LocalState::Differs;
  }
  if (entry.local_known && entry.local_size == now.size && entry.local_mtime_ns == now.mtime_ns &&
      entry.local_ctime_ns == now.ctime_ns) {
    return LocalState::MatchesBase;
  }
  std::uint64_t size = 0;
  const auto hash = util::HashFileContent(local, &size);
  if (hash.has_value() && *hash == *entry.base) {
    entry.local_known = now.Trustworthy();
    entry.local_size = now.size;
    entry.local_mtime_ns = now.mtime_ns;
    entry.local_ctime_ns = now.ctime_ns;
    return LocalState::MatchesBase;
  }
  return LocalState::Differs;
}

MirrorStore::LocalWork MirrorStore::LocalWorkNotOnHost() const {
  LocalWork work;
  const auto note = [&](std::size_t& count, std::string_view path) {
    ++count;
    if (work.first.empty()) {
      work.first = std::string(path);
    }
  };
  for (const auto& [path, entry] : entries_) {
    if (entry.push_pending || entry.conflict) {
      note(work.unsent, path);
    } else if (entry.local_only) {
      if (StatNoFollow(tree_ / path).exists) {
        note(work.only_here, path);
      }
    } else if (entry.remote.kind == ManifestEntryKind::File && entry.base.has_value()) {
      Entry probe = entry;
      if (CheckLocal(path, probe) == LocalState::Differs) {
        note(work.unsent, path);
      }
    }
  }
  work.unsent += pending_tree_ops_.size();
  for (const std::string& path : unrecorded_) {
    if (!entries_.contains(path)) {
      note(work.unsent, path);
    }
  }
  return work;
}

void MirrorStore::RecordLocal(std::string_view path, Entry& entry) const {
  const LocalStat now = StatNoFollow(tree_ / std::string(path));
  entry.local_known = now.Trustworthy();
  entry.local_size = now.size;
  entry.local_mtime_ns = now.mtime_ns;
  entry.local_ctime_ns = now.ctime_ns;
}

std::unordered_set<std::string> MirrorStore::ContentNamedHere() const {
  std::unordered_set<std::string> hashes;
  for (const auto& [path, entry] : entries_) {
    (void)path;
    if (entry.has_remote) {
      hashes.insert(entry.remote.hash.Hex());
    }
    if (entry.base.has_value()) {
      hashes.insert(entry.base->Hex());
    }
  }
  return hashes;
}

bool MirrorStore::TakeLocalIfItIsTheHosts(std::string_view path, Entry& entry) const {
  const std::filesystem::path local = tree_ / std::string(path);
  if (!StatNoFollow(local).regular || util::HashFileContent(local) != std::optional(entry.remote.hash)) {
    return false;
  }
  entry.push_pending = false;
  entry.blocked.clear();
  entry.conflict = false;
  entry.renamed_from.clear();
  entry.base = entry.remote.hash;
  RecordLocal(path, entry);
  return true;
}

bool MirrorStore::WaitsToPush(std::string_view path) const {
  const Entry* entry = Find(path);
  return entry != nullptr && WaitsToPush(*entry);
}

std::vector<MirrorStore::Unpushed> MirrorStore::UnpushedPaths(const std::vector<PendingTreeOp>& tree_ops) const {
  std::vector<Unpushed> unpushed;
  for (const std::string& path : unsent()) {
    if (WaitsToPush(path)) {
      unpushed.push_back(Unpushed{.kind = Unpushed::Kind::Save, .path = path, .new_path = {}});
    }
  }
  for (const PendingTreeOp& op : tree_ops) {
    unpushed.push_back(Unpushed{.kind = op.kind == PendingTreeOp::Kind::CreateDirectory ? Unpushed::Kind::CreateFolder
                                        : op.kind == PendingTreeOp::Kind::Rename        ? Unpushed::Kind::Rename
                                                                                        : Unpushed::Kind::Delete,
                                .path = op.path,
                                .new_path = op.new_path});
  }
  return unpushed;
}

std::vector<MirrorStore::Blocked> MirrorStore::BlockedSaves() const {
  std::vector<Blocked> saves;
  saves.reserve(blocked().size());
  for (const std::string& path : blocked()) {
    saves.push_back(Blocked{.path = path, .reason = Find(path)->blocked});
  }
  return saves;
}

std::vector<MirrorStore::Conflict> MirrorStore::ConflictDetails() const {
  std::vector<Conflict> details;
  details.reserve(conflicts().size());
  for (const std::string& path : conflicts()) {
    const Entry& entry = *Find(path);
    details.push_back(Conflict{.path = path, .on_host = entry.has_remote, .renamed_from = entry.renamed_from});
  }
  return details;
}

std::mutex& MirrorStore::PathLock(std::string_view path) {
  return path_locks_[std::hash<std::string_view>{}(path) % path_locks_.size()];
}

}
