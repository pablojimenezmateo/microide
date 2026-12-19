#include "mobile/HostsStore.h"

#include <cstddef>
#include <vector>

#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"

namespace microide::mobile {

std::optional<HostsList> LoadHosts(const std::filesystem::path& path, std::string* error) {
  persistence::PersistedRecordReaderError read_error = persistence::PersistedRecordReaderError::None;
  const auto file = persistence::PersistedRecordReader::ReadFile(path, &read_error);
  if (!file.has_value()) {
    if (read_error == persistence::PersistedRecordReaderError::NotFound) {
      return HostsList{};
    }
    if (error != nullptr) {
      *error = "The saved hosts could not be read";
    }
    return std::nullopt;
  }
  std::optional<HostsList> list = DecodeHostsRecord(file->body);
  if (!list.has_value() && error != nullptr) {
    *error = "The saved hosts are damaged";
  }
  return list;
}

bool SaveHosts(const std::filesystem::path& path, const HostsList& list, std::string* error) {
  std::vector<std::byte> body;
  persistence::PersistedRecordWriterError write_error = persistence::PersistedRecordWriterError::None;
  if (!EncodeHostsRecord(list, &body) ||
      !persistence::PersistedRecordWriter::WriteFile(path, body, 0, &write_error)) {
    if (error != nullptr) {
      *error = std::string("The hosts could not be saved (") +
               persistence::PersistedRecordWriterErrorName(write_error) + ")";
    }
    return false;
  }
  return true;
}

}
