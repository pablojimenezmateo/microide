#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "project/FileWriteGate.h"

namespace microide::project::remote {

class MirrorStore;
class MirrorSyncEngine;

class MirrorWriteGate final : public FileWriteGate {
 public:
  using WriteSink = std::function<void(std::string relative)>;

  MirrorWriteGate(MirrorStore& store, MirrorSyncEngine& engine, WriteSink wrote = {})
      : store_(store), engine_(engine), wrote_(std::move(wrote)) {}

  [[nodiscard]] Result WriteText(const std::filesystem::path& path, std::string_view text,
                                 Signature signature = Signature::Skip,
                                 util::WriteTarget target = util::WriteTarget::Replace) override;
  [[nodiscard]] TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override;
  void DisposeStaged(std::span<const std::filesystem::path> staged) override;
  void NotifyApplied(std::span<const TreeOp> ops);
  void ExpectChanges(std::span<const std::filesystem::path> paths);
  void SettleChanges(std::span<const std::filesystem::path> paths);

  std::optional<std::string> MirrorRelative(const std::filesystem::path& path) const;
  std::optional<std::string> HostRelative(const std::filesystem::path& path) const;
  std::optional<std::string> UnsyncableTarget(const std::filesystem::path& path) const;

 private:
  struct HostPaths {
    std::vector<std::optional<std::string>> from;
    std::vector<std::optional<std::string>> to;
  };
  [[nodiscard]] HostPaths ResolveHostPaths(std::span<const TreeOp> ops) const;
  [[nodiscard]] std::vector<std::string> HostPathsOf(std::span<const std::filesystem::path> paths) const;
  [[nodiscard]] static std::vector<std::filesystem::path> TouchedPaths(std::span<const TreeOp> ops);
  void Replay(std::span<const TreeOp> ops, const HostPaths& host);

  MirrorStore& store_;
  MirrorSyncEngine& engine_;
  WriteSink wrote_;
};

}
