#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
    std::function<void(const std::string& path, const Precondition& local_as_read)> take_host;
    std::function<void(const std::string& path, const Precondition& local_as_read)> take_host_keeping_the_copy;
    std::function<void(const std::string& path, const std::optional<util::ContentHash>& host)> keep_local;
    std::function<bool(std::string_view path, const Precondition& expect)> keep_replaced;
    std::function<bool(const std::string& path, const MirrorStore::Entry& entry)> rename_on_host_first;
    std::function<bool(const std::string& path)> followed_a_host_rename;
    std::function<bool(std::string_view path)> refuses_host_path;
    std::function<void(const std::vector<std::string>& paths)> materialized;
    std::function<void(const std::string& path, const std::string& copy)> kept_twice;
  };

  MirrorConflictSettler(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects, Policy policy,
                        Engine engine);

  void Settle(const std::string& path);

 private:
  [[nodiscard]] bool WriteMerged(const std::string& path, const util::ContentHash& local, const std::string& merged);
  [[nodiscard]] std::optional<std::string> KeepLocalCopy(const std::string& path, const std::string& bytes);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorObjects& objects_;
  Policy policy_;
  Engine engine_;
};

}
