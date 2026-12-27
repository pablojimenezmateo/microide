#include "project/remote/HostCopies.h"

#include <system_error>
#include <utility>
#include <vector>

#include "project/remote/RemoteProtocol.h"
#include "project/remote/TreeFiles.h"

namespace microide::project::remote {

std::optional<RemoteWorkspace::FetchedObject> HostCopies::Current(const std::string& path, std::string* error) {
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects =
      workspace_.FetchObjectsSync({path}, Lane::Interactive, error);
  if (!objects.has_value() || objects->size() != 1) {
    if (error->empty()) {
      *error = "the host did not answer";
    }
    return std::nullopt;
  }
  RemoteWorkspace::FetchedObject& object = objects->front();
  if (object.missing) {
    *error = path + " no longer exists on the host";
    return std::nullopt;
  }
  if (!object.hash.has_value()) {
    *error = object.error;
    return std::nullopt;
  }
  return std::move(object);
}

std::optional<std::filesystem::path> HostCopies::Write(std::string_view subdir, const std::string& path,
                                                      std::string_view bytes, std::string* error) {
  const std::filesystem::path copies = store_.meta() / "host-copies" / subdir;
  std::error_code ec;
  std::filesystem::create_directories(copies, ec);
  const FileOpResult written = WriteTreeFile(copies, path, bytes, Precondition::Anything(), 0444);
  if (!written.ok()) {
    *error = written.error;
    return std::nullopt;
  }
  return copies / path;
}

std::optional<std::filesystem::path> HostCopies::OfHostFile(const std::string& host_path,
                                                            const std::filesystem::path& local_path,
                                                            std::string* error) {
  std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects = workspace_.ReadHostFileSync(host_path, error);
  if (!objects.has_value() || objects->size() != 1) {
    if (error->empty()) {
      *error = "the host did not answer";
    }
    return std::nullopt;
  }
  RemoteWorkspace::FetchedObject& object = objects->front();
  if (object.missing || !object.hash.has_value()) {
    *error = object.missing ? host_path + " does not exist on the host" : object.error;
    return std::nullopt;
  }
  std::error_code ec;
  std::filesystem::create_directories(local_path.parent_path(), ec);
  const FileOpResult written = WriteTreeFile(local_path.parent_path(), local_path.filename().string(),
                                             object.content, Precondition::Anything(), 0444);
  if (!written.ok()) {
    *error = written.error;
    return std::nullopt;
  }
  return local_path;
}

}
