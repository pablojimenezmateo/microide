#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "project/FileWriteService.h"
#include "workspace/CompareInput.h"
#include "workspace/services/NotificationService.h"

namespace microide::workspace {

class NoteVersions {
 public:
  struct Pick {
    std::filesystem::path version;
    std::string label;
  };
  struct Texts {
    CompareInput replaced;
    CompareInput current;
  };
  enum class Restore : std::uint8_t { AsCopy, Replace };
  struct Inputs {
    std::function<bool(const std::filesystem::path& notes_root, std::string_view relative, std::string_view text,
                       std::chrono::system_clock::time_point replaced)>
        keep_version;
    std::function<void(NotificationService::Tone tone, std::string message)> notify;
    std::function<void(const std::filesystem::path& note, const std::filesystem::path& copy)> restored_copy;
    std::function<void(const std::filesystem::path& note)> replaced;
  };

  NoteVersions(project::FileWriteService& writes, Inputs inputs);

  [[nodiscard]] static std::optional<std::filesystem::path> NoteOf(const std::filesystem::path& version);
  void List(const std::filesystem::path& note, std::function<void(std::vector<Pick>)> deliver);
  void Read(const std::filesystem::path& version, std::function<void(std::optional<Texts>)> deliver);
  void RestoreFrom(const std::filesystem::path& version, Restore how);

 private:
  void Dispatch(std::function<std::function<void()>()> job);

  project::FileWriteService& writes_;
  Inputs inputs_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

}
