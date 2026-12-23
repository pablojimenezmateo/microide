#include "project/remote/MirrorRoutingWriteGate.h"

#include <algorithm>

#include "util/PathMatch.h"

namespace microide::project::remote {

void MirrorRoutingWriteGate::Register(const std::filesystem::path& tree, FileWriteGate& gate) {
  auto mirror = std::make_shared<Mirror>(tree.lexically_normal(), gate);
  std::lock_guard lock(mutex_);
  mirrors_.push_back(std::move(mirror));
}

MirrorRoutingWriteGate::AwaitWriters MirrorRoutingWriteGate::Unregister(const std::filesystem::path& tree) {
  const std::filesystem::path normal = tree.lexically_normal();
  std::lock_guard lock(mutex_);
  const auto known = std::find_if(mirrors_.begin(), mirrors_.end(),
                                  [&](const std::shared_ptr<Mirror>& mirror) { return mirror->tree == normal; });
  if (known == mirrors_.end()) {
    return [] {};
  }
  std::shared_ptr<Mirror> retired = std::move(*known);
  mirrors_.erase(known);
  return [retired = std::move(retired)] {
    std::unique_lock last_writer(retired->in_use);
    retired->gate = nullptr;
  };
}

std::shared_ptr<MirrorRoutingWriteGate::Mirror> MirrorRoutingWriteGate::MirrorOf(
    const std::filesystem::path& path) const {
  std::lock_guard lock(mutex_);
  std::shared_ptr<Mirror> best;
  for (const std::shared_ptr<Mirror>& mirror : mirrors_) {
    if (util::NormalizedPathEqualsOrWithin(path, mirror->tree) &&
        (best == nullptr || mirror->tree.native().size() > best->tree.native().size())) {
      best = mirror;
    }
  }
  return best;
}

template <typename Use>
auto MirrorRoutingWriteGate::WithGateFor(const std::filesystem::path& path, const Use& use) const {
  while (const std::shared_ptr<Mirror> mirror = MirrorOf(path)) {
    std::shared_lock in_use(mirror->in_use);
    if (mirror->gate != nullptr) {
      return use(*mirror->gate);
    }
  }
  return use(LocalFileWriteGate());
}

FileWriteGate::Result MirrorRoutingWriteGate::WriteText(const std::filesystem::path& path,
                                                        std::string_view text, const WriteExpectation& expect,
                                                        Signature signature) {
  return WithGateFor(path, [&](FileWriteGate& gate) { return gate.WriteText(path, text, expect, signature); });
}

FileWriteGate::TreeResult MirrorRoutingWriteGate::ApplyTreeOps(std::span<const TreeOp> ops) {
  std::filesystem::path mirrored;
  for (const TreeOp& op : ops) {
    for (const std::filesystem::path* path : {&op.path, &op.new_path}) {
      if (mirrored.empty() && !path->empty() && MirrorOf(*path) != nullptr) {
        mirrored = *path;
      }
    }
  }
  return WithGateFor(mirrored, [&](FileWriteGate& gate) { return gate.ApplyTreeOps(ops); });
}

void MirrorRoutingWriteGate::DisposeStaged(std::span<const std::filesystem::path> staged) {
  if (staged.empty()) {
    return;
  }
  WithGateFor(staged.front(), [&](FileWriteGate& gate) { gate.DisposeStaged(staged); });
}

bool MirrorRoutingWriteGate::IsReadOnly(const std::filesystem::path& path) const {
  return WithGateFor(path, [&](const FileWriteGate& gate) { return gate.IsReadOnly(path); });
}

bool MirrorRoutingWriteGate::MakeWritable(const std::filesystem::path& path) {
  return WithGateFor(path, [&](FileWriteGate& gate) { return gate.MakeWritable(path); });
}

}
