#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <span>
#include <string_view>
#include <utility>

#include "project/FileWriteGate.h"
#include "project/NoteHistory.h"

namespace microide::project {

class NoteHistoryGate final : public FileWriteGate {
 public:
  NoteHistoryGate(FileWriteGate& writes, std::filesystem::path notes_root, std::chrono::minutes interval)
      : writes_(writes), notes_root_(std::move(notes_root)), interval_(interval) {}

  void SetInterval(std::chrono::minutes interval) { interval_.store(interval, std::memory_order_relaxed); }

  [[nodiscard]] Result WriteText(const std::filesystem::path& path, std::string_view text,
                                 const WriteExpectation& expect, Signature signature = Signature::Skip) override;
  [[nodiscard]] TreeResult ApplyTreeOps(std::span<const TreeOp> ops) override { return writes_.ApplyTreeOps(ops); }
  void DisposeStaged(std::span<const std::filesystem::path> staged) override { writes_.DisposeStaged(staged); }
  [[nodiscard]] bool IsReadOnly(const std::filesystem::path& path) const override { return writes_.IsReadOnly(path); }
  [[nodiscard]] bool MakeWritable(const std::filesystem::path& path) override { return writes_.MakeWritable(path); }

 private:
  FileWriteGate& writes_;
  const std::filesystem::path notes_root_;
  std::atomic<std::chrono::minutes> interval_;
};

}
