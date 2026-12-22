#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <utility>
#include <vector>

#include "project/FileWriteGate.h"

namespace microide::project::remote {

class MirrorRoutingWriteGate final : public FileWriteGate {
 public:
  void Register(const std::filesystem::path& tree, FileWriteGate& gate);
  using AwaitWriters = std::function<void()>;
  [[nodiscard]] AwaitWriters Unregister(const std::filesystem::path& tree);

  [[nodiscard]] Result WriteText(const std::filesystem::path& path, std::string_view text,
                                 Signature signature = Signature::Skip,
                                 util::WriteTarget target = util::WriteTarget::Replace) override;
  [[nodiscard]] TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override;
  void DisposeStaged(std::span<const std::filesystem::path> staged) override;
  [[nodiscard]] bool IsReadOnly(const std::filesystem::path& path) const override;
  [[nodiscard]] bool MakeWritable(const std::filesystem::path& path) override;

 private:
  struct Mirror {
    explicit Mirror(std::filesystem::path root, FileWriteGate& writes) : tree(std::move(root)), gate(&writes) {}
    const std::filesystem::path tree;
    std::shared_mutex in_use;
    FileWriteGate* gate;
  };
  std::shared_ptr<Mirror> MirrorOf(const std::filesystem::path& path) const;
  template <typename Use>
  auto WithGateFor(const std::filesystem::path& path, const Use& use) const;

  mutable std::mutex mutex_;
  std::vector<std::shared_ptr<Mirror>> mirrors_;
};

}
