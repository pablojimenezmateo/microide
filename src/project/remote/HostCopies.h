#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"

namespace microide::project::remote {

class HostCopies {
 public:
  HostCopies(RemoteWorkspace& workspace, const MirrorStore& store) : workspace_(workspace), store_(store) {}

  [[nodiscard]] std::optional<RemoteWorkspace::FetchedObject> Current(const std::string& path, std::string* error);
  [[nodiscard]] std::optional<std::filesystem::path> Write(std::string_view subdir, const std::string& path,
                                                           std::string_view bytes, std::string* error);
  [[nodiscard]] std::optional<std::filesystem::path> OfHostFile(const std::string& host_path,
                                                                const std::filesystem::path& local_path,
                                                                std::string* error);

 private:
  RemoteWorkspace& workspace_;
  const MirrorStore& store_;
};

}
