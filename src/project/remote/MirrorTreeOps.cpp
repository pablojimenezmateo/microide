#include "project/remote/MirrorTreeOps.h"

#include <utility>

#include "project/remote/RemoteProtocol.h"

namespace microide::project::remote {

MirrorTreeOps::MirrorTreeOps(RemoteWorkspace& workspace, MirrorStore& store, MirrorDeleter& deleter,
                             HostRemovals& removed_on_host, Engine engine)
    : workspace_(workspace),
      store_(store),
      deleter_(deleter),
      removed_on_host_(removed_on_host),
      engine_(std::move(engine)) {}

void MirrorTreeOps::Record(const std::vector<LocalTreeOp>& ops) {
  using Pending = MirrorStore::PendingTreeOp;
  for (const LocalTreeOp& op : ops) {
    switch (op.kind) {
      case LocalTreeOp::Kind::CreateFile: {
        MirrorStore::Entry entry = engine_.entry_at(op.path);
        entry.push_pending = true;
        engine_.put_entry(op.path, std::move(entry));
        break;
      }
      case LocalTreeOp::Kind::CreateDirectory:
        store_.pending_tree_ops().push_back(Pending{Pending::Kind::CreateDirectory, op.path, {}});
        break;
      case LocalTreeOp::Kind::Rename:
        store_.pending_tree_ops().push_back(Pending{Pending::Kind::Rename, op.path, op.new_path});
        break;
      case LocalTreeOp::Kind::Delete:
        store_.pending_tree_ops().push_back(Pending{Pending::Kind::Delete, op.path, {}});
        break;
    }
  }
}

void MirrorTreeOps::Drain() {
  for (;;) {
    auto& pending = store_.pending_tree_ops();
    if (pending.empty()) {
      return;
    }
    const MirrorStore::PendingTreeOp& front = pending.front();
    using Pending = MirrorStore::PendingTreeOp;
    LocalTreeOp op;
    op.kind = front.kind == Pending::Kind::CreateDirectory ? LocalTreeOp::Kind::CreateDirectory
              : front.kind == Pending::Kind::Rename        ? LocalTreeOp::Kind::Rename
                                                           : LocalTreeOp::Kind::Delete;
    op.path = front.path;
    op.new_path = front.new_path;
    if (!TreeOpNow(op)) {
      return;
    }
    pending.pop_front();
    engine_.save();
  }
}

bool MirrorTreeOps::TreeOpNow(const LocalTreeOp& op) {
  using TreeOp = RemoteWorkspace::TreeOp;
  using Status = RemoteWorkspace::WriteResult::Status;
  if (!IsSafeRelativePath(op.path) ||
      (op.kind == LocalTreeOp::Kind::Rename && !IsSafeRelativePath(op.new_path))) {
    return true;
  }
  if (op.kind == LocalTreeOp::Kind::CreateDirectory) {
    const auto result = workspace_.ApplyTreeOpSync(TreeOp::MakeDirectory, op.path, {},
                                                   Precondition::Anything());
    if (result.unreachable) {
      return false;
    }
    if (result.status == Status::Error) {
      engine_.set_error(result.error);
    }
    return true;
  }
  if (op.kind == LocalTreeOp::Kind::Delete) {
    return deleter_.DeleteTreeOnHost(op.path);
  }
  Precondition expect = Precondition::Anything();
  if (const MirrorStore::Entry* entry = store_.Find(op.path); entry != nullptr && entry->base.has_value()) {
    expect = Precondition::Of(*entry->base);
  }
  const auto result = workspace_.ApplyTreeOpSync(TreeOp::Rename, op.path, op.new_path, expect);
  if (result.unreachable) {
    return false;
  }
  const auto& entries = store_.entries();
  const std::string prefix = op.path + "/";
  std::vector<std::string> affected;
  for (auto it = entries.lower_bound(op.path);
       it != entries.end() && (it->first == op.path || it->first.rfind(prefix, 0) == 0); ++it) {
    affected.push_back(it->first);
  }
  if (result.status == Status::Ok) {
    removed_on_host_.Note(op.path, result.manifest_id);
    for (const std::string& path : affected) {
      const std::string renamed = op.new_path + path.substr(op.path.size());
      MirrorStore::Entry moved = engine_.entry_at(path);
      ForgetRemovedOnHost(store_, path, engine_.put_entry, engine_.erase_entry);
      const bool made_again = store_.Find(path) != nullptr;
      if (made_again) {
        moved.push_pending = store_.CheckLocal(renamed, moved) == MirrorStore::LocalState::Differs;
      }
      engine_.put_entry(renamed, std::move(moved));
    }
    return true;
  }
  if (result.status == Status::Error) {
    engine_.set_error(result.error);
    return true;
  }
  for (const std::string& path : affected) {
    MirrorStore::Entry moved = engine_.entry_at(path);
    moved.has_remote = false;
    moved.push_pending = false;
    moved.conflict = true;
    moved.renamed_from = path;
    engine_.put_entry(op.new_path + path.substr(op.path.size()), std::move(moved));
  }
  return true;
}

bool MirrorTreeOps::Covers(std::string_view path, bool as_source) const {
  using Pending = MirrorStore::PendingTreeOp;
  for (const Pending& op : store_.pending_tree_ops()) {
    const std::string_view root = as_source ? std::string_view(op.path) : std::string_view(op.new_path);
    if (root.empty() || (!as_source && op.kind != Pending::Kind::Rename)) {
      continue;
    }
    if (path == root || (path.size() > root.size() && path.starts_with(root) && path[root.size()] == '/')) {
      return true;
    }
  }
  return false;
}

}
