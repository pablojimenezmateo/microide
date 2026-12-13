#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace microide::workspace {

class ReviewFileList {
 public:
  ReviewFileList() = default;
  explicit ReviewFileList(std::vector<std::filesystem::path> files)
      : files_(files.empty() ? nullptr
                             : std::make_shared<const std::vector<std::filesystem::path>>(std::move(files))) {}

  [[nodiscard]] std::span<const std::filesystem::path> paths() const {
    return files_ == nullptr ? std::span<const std::filesystem::path>{} : std::span(*files_);
  }
  [[nodiscard]] std::size_t size() const { return paths().size(); }
  [[nodiscard]] bool empty() const { return paths().empty(); }
  [[nodiscard]] const std::filesystem::path& operator[](std::size_t index) const { return paths()[index]; }
  [[nodiscard]] const std::filesystem::path* begin() const { return paths().data(); }
  [[nodiscard]] const std::filesystem::path* end() const { return paths().data() + paths().size(); }

 private:
  std::shared_ptr<const std::vector<std::filesystem::path>> files_;
};

}
