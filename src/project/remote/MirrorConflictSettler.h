#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/HostCopies.h"
#include "project/remote/HostRemovals.h"
#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

struct ConflictSides {
  std::string path;
  std::optional<std::string> base;
  std::optional<std::string> local;
  std::optional<std::string> host;
};

struct Settlement {
  enum class Kind { Park, Merged, KeepBoth, KeepLocal, TakeHost };
  Kind kind = Kind::Park;
  std::string merged;
};

enum class Resolution { KeepLocal, TakeRemote };

struct MergeSides {
  std::filesystem::path base;
  std::filesystem::path host;
  util::ContentHash host_hash;
};

class MirrorConflictSettler {
 public:
  struct Policy {
    std::function<Settlement(const ConflictSides& sides)> settle_conflict;
    std::function<std::string(std::string_view path, int attempt)> name_conflict_copy;
  };

  struct Engine {
    std::function<void(std::string_view, MirrorStore::Entry)> put_entry;
    std::function<void(std::string_view)> erase_entry;
    std::function<void(std::string)> set_error;
    std::function<void()> save;
    std::function<void(std::string)> push_later;
    std::function<bool(std::string_view path, const Precondition& expect)> keep_replaced;
    std::function<bool(const std::string& path, const MirrorStore::Entry& entry)> rename_on_host_first;
    std::function<bool(const std::string& path)> followed_a_host_rename;
    std::function<bool(std::string_view path)> refuses_host_path;
    std::function<void(const std::vector<std::string>& paths)> materialized;
    std::function<void(const std::string& path, const std::string& copy)> kept_twice;
  };

  MirrorConflictSettler(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects, HostCopies& copies,
                        HostRemovals& removed_on_host, Policy policy, Engine engine);

  enum class Replaced { KeepsAVersion, IsKeptAsACopy };

  void Settle(const std::string& path);
  void Resolve(const std::string& path, Resolution resolution, const std::optional<Precondition>& expect_host,
               const std::function<void(std::string)>& failed);
  [[nodiscard]] std::optional<MergeSides> FetchMergeSides(const std::string& path, std::string* error);

 private:
  [[nodiscard]] std::optional<std::string> TryResolve(const std::string& path, Resolution resolution,
                                                      const std::optional<Precondition>& expect_host,
                                                      const Precondition& expect_local, Replaced replaced);
  void ResolveOrFail(const std::string& path, Resolution resolution, const std::optional<Precondition>& expect_host,
                     const Precondition& expect_local = Precondition::Anything(),
                     Replaced replaced = Replaced::KeepsAVersion);
  [[nodiscard]] bool WriteMerged(const std::string& path, const util::ContentHash& local, const std::string& merged);
  [[nodiscard]] std::optional<std::string> KeepLocalCopy(const std::string& path, const std::string& bytes);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorObjects& objects_;
  HostCopies& copies_;
  HostRemovals& removed_on_host_;
  Policy policy_;
  Engine engine_;
};

}
