#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_set>
#include <vector>

#include "project/remote/RemoteManifest.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

enum class UnrecordedFiles { All, NotIgnoredByGit };

class MirrorStore {
 public:
  struct RemoteContent {
    util::ContentHash hash;
    std::uint64_t size = 0;
    std::int64_t mtime_ns = 0;
    std::uint32_t mode = 0;
    ManifestEntryKind kind = ManifestEntryKind::File;
    std::string link_target;

    RemoteContent() = default;
    explicit RemoteContent(ManifestRow&& row)
        : hash(row.hash),
          size(row.size),
          mtime_ns(row.mtime_ns),
          mode(row.mode),
          kind(row.kind),
          link_target(std::move(row.link_target)) {}
    friend bool operator==(const RemoteContent&, const RemoteContent&) = default;
  };

  static constexpr std::size_t kMaxUnacknowledgedPushes = 8;

  struct Entry {
    RemoteContent remote;
    std::optional<util::ContentHash> base;
    bool has_remote = false;
    bool local_known = false;
    bool push_pending = false;
    bool conflict = false;
    bool local_only = false;
    std::uint64_t local_size = 0;
    std::int64_t local_mtime_ns = 0;
    std::int64_t local_ctime_ns = 0;
    std::uint64_t pushed_manifest = 0;
    std::string renamed_from;
    std::vector<util::ContentHash> unacknowledged;
    std::string blocked;

    friend bool operator==(const Entry&, const Entry&) = default;
  };

  enum class LocalState {
    Missing,
    MatchesBase,
    Differs,
  };

  explicit MirrorStore(std::filesystem::path directory, std::string_view tree_name = "tree");

  struct UserTree {
    std::filesystem::path tree;
    std::filesystem::path meta;
  };
  explicit MirrorStore(UserTree layout);

  static std::filesystem::path DefaultDirectory(std::string_view host, std::string_view host_root);

  static bool Remove(const std::filesystem::path& directory, std::string* error);
  const std::filesystem::path& directory() const { return directory_; }
  const std::filesystem::path& tree() const { return tree_; }
  const std::filesystem::path& meta() const { return meta_; }
  const std::string& meta_in_tree() const { return meta_in_tree_; }
  std::filesystem::path state_path() const { return meta_ / "state"; }
  std::filesystem::path state_log_path() const { return meta_ / "state.log"; }
  std::filesystem::path replaced_versions_path() const { return meta_ / "replaced-versions"; }
  void FreeTheHistoryFolderName() const;
  std::filesystem::path staging() const { return meta_ / "staging"; }

  struct PendingTreeOp {
    enum class Kind : std::uint8_t { CreateDirectory = 1, Rename = 2, Delete = 3 };
    Kind kind = Kind::Delete;
    std::string path;
    std::string new_path;
    friend bool operator==(const PendingTreeOp&, const PendingTreeOp&) = default;
  };

  struct Tally {
    std::size_t files = 0;
    std::size_t absent = 0;
    std::size_t stale = 0;
    std::size_t dirty = 0;
    std::size_t conflicts = 0;
    std::size_t blocked = 0;
    std::size_t remote = 0;
  };
  using PathSet = std::set<std::string, std::less<>>;
  struct Index {
    Tally tally;
    PathSet conflicts;
    PathSet blocked;
    PathSet unsent;

    void Count(const std::string& path, const Entry& entry, bool present);
  };

  struct Contents {
    std::map<std::string, Entry, std::less<>> entries;
    Index index;
    std::deque<PendingTreeOp> pending_tree_ops;
    std::map<std::string, util::ContentHash, std::less<>> pulled_unsaved;
    std::vector<std::pair<std::string, util::ContentHash>> pulled_unwritten;
    std::uint64_t manifest_id = 0;
    PathSet unsaved;
    std::string saved_tree_ops;
    std::uint64_t generation = 0;
    std::size_t base_bytes = 0;
    std::size_t log_bytes = 0;
    bool log_restart = false;
    std::vector<std::string> unrecorded;
  };

  bool Open(std::string* error);
  bool EnsureDirectories(std::string* error) const;
  std::optional<Contents> Load(std::string* error) const;
  enum class AsideReason : std::uint8_t { Damaged, OtherHub };
  std::optional<std::filesystem::path> SetStateAside(AsideReason reason, std::string* error) const;
  void Adopt(Contents contents);
  bool Save(std::string* error);
  bool SaveJournal(std::string* error) const;
  void NotePulled(std::string_view path, const util::ContentHash& hash);
  bool WritePulledHint() const;
  std::filesystem::path pulled_hint_path() const { return meta_ / "pulled"; }
  std::filesystem::path journal_path() const { return meta_ / "journal"; }

  std::deque<PendingTreeOp>& pending_tree_ops() { return pending_tree_ops_; }
  const std::deque<PendingTreeOp>& pending_tree_ops() const { return pending_tree_ops_; }


  const std::map<std::string, Entry, std::less<>>& entries() const { return entries_; }
  std::unordered_set<std::string> ContentNamedHere() const;
  const Entry* Find(std::string_view path) const;
  void Put(std::string_view path, Entry entry);
  bool Erase(std::string_view path);
  [[nodiscard]] static bool WaitsToPush(const Entry& entry) {
    return entry.push_pending && !entry.conflict && entry.blocked.empty();
  }
  [[nodiscard]] bool WaitsToPush(std::string_view path) const;
  struct Unpushed {
    enum class Kind : std::uint8_t { Save, CreateFolder, Rename, Delete };
    Kind kind = Kind::Save;
    std::string path;
    std::string new_path;
    bool operator==(const Unpushed&) const = default;
  };
  [[nodiscard]] std::vector<Unpushed> UnpushedPaths(const std::vector<PendingTreeOp>& tree_ops) const;
  struct Blocked {
    std::string path;
    std::string reason;
    bool operator==(const Blocked&) const = default;
  };
  [[nodiscard]] std::vector<Blocked> BlockedSaves() const;
  struct Conflict {
    std::string path;
    bool on_host = true;
    bool in_mirror = true;
    std::string renamed_from;
  };
  [[nodiscard]] std::vector<Conflict> ConflictDetails() const;
  const Tally& tally() const { return index_.tally; }
  const PathSet& conflicts() const { return index_.conflicts; }
  const PathSet& blocked() const { return index_.blocked; }
  const PathSet& unsent() const { return index_.unsent; }
  std::uint64_t manifest_id() const { return manifest_id_; }
  void set_manifest_id(std::uint64_t id) { manifest_id_ = id; }

  LocalState CheckLocal(std::string_view path, Entry& entry) const;
  using LocalCheckWanted = std::function<bool(std::string_view path, const Entry& entry)>;
  using LocalCheckSeen = std::function<bool(std::string_view path, const Entry& entry, LocalState state)>;
  struct LocalChange {
    std::string path;
    Entry checked;
    LocalState state = LocalState::MatchesBase;
  };
  [[nodiscard]] std::vector<LocalChange> LocalChanges(const LocalCheckWanted& wanted, const LocalCheckSeen& seen) const;
  struct LocalWork {
    std::size_t unsent = 0;
    std::size_t only_here = 0;
    std::string first;
    bool empty() const { return unsent == 0 && only_here == 0; }
  };
  LocalWork LocalWorkNotOnHost() const;
  std::vector<std::string> TakeUnrecordedFiles(UnrecordedFiles taken);
  void FindUnrecordedFiles();
  void RecordLocal(std::string_view path, Entry& entry) const;
  [[nodiscard]] bool TakeLocalIfItIsTheHosts(std::string_view path, Entry& entry) const;

  std::mutex& PathLock(std::string_view path);

 private:
  std::optional<Contents> LoadRecorded(std::string* error) const;
  void SweepTree(const std::map<std::string, Entry, std::less<>>* recorded, std::vector<std::string>* unrecorded) const;
  void ReplayStateLog(Contents& contents) const;
  bool SaveBase(std::string* error);
  bool AppendDelta(const std::string& tree_ops);
  std::filesystem::path directory_;
  std::filesystem::path tree_;
  std::filesystem::path meta_;
  bool user_tree_ = false;
  std::string meta_in_tree_;
  std::map<std::string, Entry, std::less<>> entries_;
  Index index_;
  std::deque<PendingTreeOp> pending_tree_ops_;
  mutable std::map<std::string, util::ContentHash, std::less<>> pulled_unsaved_;
  mutable std::vector<std::pair<std::string, util::ContentHash>> pulled_unwritten_;
  std::uint64_t manifest_id_ = 0;
  PathSet unsaved_;
  std::string saved_tree_ops_;
  std::uint64_t generation_ = 0;
  std::size_t base_bytes_ = 0;
  std::size_t log_bytes_ = 0;
  bool log_restart_ = false;
  std::vector<std::string> unrecorded_;
  std::string encoded_held_;
  std::string encoded_put_;
  std::array<std::mutex, 64> path_locks_;
};

}
