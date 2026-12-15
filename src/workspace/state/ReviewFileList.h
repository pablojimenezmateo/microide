#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "util/TreeOrder.h"

namespace microide::workspace {

class ReviewFileList {
 public:
  ReviewFileList() = default;
  explicit ReviewFileList(std::vector<std::filesystem::path> files) {
    if (!files.empty()) {
      util::SortInTreeOrder(files);
      files_ = std::make_shared<const std::vector<std::filesystem::path>>(std::move(files));
    }
  }

  [[nodiscard]] std::span<const std::filesystem::path> paths() const {
    return files_ == nullptr ? std::span<const std::filesystem::path>{} : std::span(*files_);
  }
  [[nodiscard]] std::size_t size() const { return paths().size(); }
  [[nodiscard]] bool empty() const { return paths().empty(); }
  [[nodiscard]] const std::filesystem::path& operator[](std::size_t index) const { return paths()[index]; }
  [[nodiscard]] const std::filesystem::path* begin() const { return paths().data(); }
  [[nodiscard]] const std::filesystem::path* end() const { return paths().data() + paths().size(); }
  [[nodiscard]] bool SharesFilesWith(const ReviewFileList& other) const { return files_ == other.files_; }
  [[nodiscard]] std::optional<std::size_t> IndexOf(const std::filesystem::path& relative_path) const {
    const auto found = std::find(begin(), end(), relative_path);
    return found == end() ? std::nullopt : std::optional(static_cast<std::size_t>(found - begin()));
  }

 private:
  std::shared_ptr<const std::vector<std::filesystem::path>> files_;
};

}
