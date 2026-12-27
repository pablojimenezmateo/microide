#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/HostRemovals.h"
#include "project/remote/MirrorDeleter.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::project::remote {

struct LocalTreeOp {
  enum class Kind { CreateFile, CreateDirectory, Rename, Delete };
  Kind kind = Kind::CreateFile;
  std::string path;
  std::string new_path;
};

class MirrorTreeOps {
 public:
  struct Engine {
    std::function<MirrorStore::Entry(std::string_view)> entry_at;
    std::function<void(std::string_view, MirrorStore::Entry)> put_entry;
    std::function<void(std::string_view)> erase_entry;
    std::function<void(std::string)> set_error;
    std::function<void()> save;
  };

  MirrorTreeOps(RemoteWorkspace& workspace, MirrorStore& store, MirrorDeleter& deleter, HostRemovals& removed_on_host,
                Engine engine);

  void Record(const std::vector<LocalTreeOp>& ops);
  void Drain();
  [[nodiscard]] bool Covers(std::string_view path, bool as_source) const;

 private:
  bool TreeOpNow(const LocalTreeOp& op);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorDeleter& deleter_;
  HostRemovals& removed_on_host_;
  Engine engine_;
};

}
