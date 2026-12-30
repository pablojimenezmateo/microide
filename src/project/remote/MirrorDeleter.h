#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/HeldDeletes.h"
#include "project/remote/HostRemovals.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/PathFailures.h"
#include "project/remote/RecentlyDeleted.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::project::remote {

void ForgetRemovedOnHost(const MirrorStore& store, const std::string& path,
                         const std::function<void(std::string_view, MirrorStore::Entry)>& put_entry,
                         const std::function<void(std::string_view)>& erase_entry);

class MirrorDeleter {
 public:
  struct Ledgers {
    RecentlyDeleted& recently_deleted;
    HeldDeletes& held_deletes;
    HostRemovals& removed_on_host;
    PathFailures& trash_failures;
  };

  struct Policy {
    std::function<bool(std::string_view path)> trash_pulled_delete;
    std::filesystem::path trash;
    std::function<HeldDeletes::TimePoint()> clock;
  };

  struct Engine {
    std::function<void(std::string_view, MirrorStore::Entry)> put_entry;
    std::function<void(std::string_view)> erase_entry;
    std::function<void(std::string)> set_error;
    std::function<void()> save;
    std::function<void()> list_pending;
    std::function<void()> publish_held_deletes;
    std::function<void(const std::vector<std::string>& paths)> materialized;
  };

  MirrorDeleter(RemoteWorkspace& workspace, MirrorStore& store, Ledgers ledgers, Policy policy, Engine engine);

  [[nodiscard]] bool DeleteTreeOnHost(const std::string& path);
  void DeleteHere(const std::vector<std::string>& paths, bool undoable);
  void Restore(std::vector<RecentlyDeleted::Item> restores);

 private:
  void TrashWhatCannotGoBack(const RecentlyDeleted::Item& item);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  RecentlyDeleted& recently_deleted_;
  HeldDeletes& held_deletes_;
  HostRemovals& removed_on_host_;
  PathFailures& trash_failures_;
  Policy policy_;
  Engine engine_;
};

}
