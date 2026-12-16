#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "util/TreeOrder.h"

namespace microide::workspace {

class ReviewFileList {
 public:
  ReviewFileList() = default;
  explicit ReviewFileList(std::vector<std::filesystem::path> files) {
    if (!files.empty()) {
      files_ = std::make_shared<const Files>(std::move(files));
    }
  }

  [[nodiscard]] std::span<const std::filesystem::path> paths() const {
    return files_ == nullptr ? std::span<const std::filesystem::path>{} : std::span(files_->paths);
  }
  [[nodiscard]] std::size_t size() const { return paths().size(); }
  [[nodiscard]] bool empty() const { return paths().empty(); }
  [[nodiscard]] const std::filesystem::path& operator[](std::size_t index) const { return paths()[index]; }
  [[nodiscard]] const std::filesystem::path* begin() const { return paths().data(); }
  [[nodiscard]] const std::filesystem::path* end() const { return paths().data() + paths().size(); }
  [[nodiscard]] bool SharesFilesWith(const ReviewFileList& other) const { return files_ == other.files_; }
  [[nodiscard]] std::optional<std::size_t> IndexOf(const std::filesystem::path& relative_path) const {
    if (files_ == nullptr) {
      return std::nullopt;
    }
    const auto found = files_->index.find(std::string_view(relative_path.native()));
    return found == files_->index.end() ? std::nullopt : std::optional(found->second);
  }

 private:
  struct Files {
    explicit Files(std::vector<std::filesystem::path> unsorted) : paths(std::move(unsorted)) {
      util::SortInTreeOrder(paths);
      paths.erase(std::unique(paths.begin(), paths.end(),
                              [](const std::filesystem::path& left, const std::filesystem::path& right) {
                                return left.native() == right.native();
                              }),
                  paths.end());
      index.reserve(paths.size());
      for (std::size_t position = 0; position < paths.size(); ++position) {
        index.emplace(std::string_view(paths[position].native()), position);
      }
    }
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;

    std::vector<std::filesystem::path> paths;
    std::unordered_map<std::string_view, std::size_t> index;
  };

  std::shared_ptr<const Files> files_;
};

}
