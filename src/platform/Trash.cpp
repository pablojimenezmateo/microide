#include "platform/Trash.h"

#include "platform/AppDirectories.h"
#include "platform/FsOps.h"
#include "util/DurableFile.h"
#include "util/Hex.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>

namespace microide::platform {

namespace {

constexpr std::string_view kInfoExtension = ".trashinfo";
constexpr int kMoveAttempts = 16;
constexpr std::size_t kMaxTrashedNameBytes = NAME_MAX - kInfoExtension.size();
constexpr std::size_t kMaxExtensionBytes = 32;

TrashOperationResult Failure(std::string message) {
  return TrashOperationResult{
      .ok = false,
      .resulting_path = {},
      .error_message = std::move(message),
  };
}

TrashOperationResult Success(const std::filesystem::path& path) {
  return TrashOperationResult{
      .ok = true,
      .resulting_path = path,
      .error_message = {},
  };
}

std::string PercentEncodeTrashPath(const std::string& path) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(path.size());
  for (const unsigned char c : path) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                            c == '~' || c == '/';
    if (unreserved) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::string FormatDeletionTimestamp() {
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local_time{};
  localtime_r(&now, &local_time);
  std::ostringstream stream;
  stream << std::put_time(&local_time, "%Y-%m-%dT%H:%M:%S");
  return stream.str();
}

std::optional<std::chrono::system_clock::time_point> ParseDeletionTimestamp(const std::string& text) {
  std::tm local_time{};
  std::istringstream stream(text);
  stream >> std::get_time(&local_time, "%Y-%m-%dT%H:%M:%S");
  if (stream.fail()) {
    return std::nullopt;
  }
  local_time.tm_isdst = -1;
  return std::chrono::system_clock::from_time_t(std::mktime(&local_time));
}

std::optional<std::string> InfoValue(const std::string& info, std::string_view key) {
  std::istringstream lines(info);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with(key)) {
      return line.substr(key.size());
    }
  }
  return std::nullopt;
}

std::filesystem::path TrashInfoPathFor(const std::filesystem::path& trashed_path) {
  return trashed_path.parent_path().parent_path() / "info" / (trashed_path.filename().string() + std::string(kInfoExtension));
}

std::optional<TrashedPath> RecordOf(const std::filesystem::path& place) {
  const std::optional<std::string> info = util::ReadTextFile(TrashInfoPathFor(place));
  const std::optional<std::string> from = info.has_value() ? InfoValue(*info, "Path=") : std::nullopt;
  const std::optional<std::string> date = info.has_value() ? InfoValue(*info, "DeletionDate=") : std::nullopt;
  const auto deleted_at = date.has_value() ? ParseDeletionTimestamp(*date) : std::nullopt;
  if (!from.has_value() || !deleted_at.has_value()) {
    return std::nullopt;
  }
  return TrashedPath{.trashed = place, .deleted_from = util::PercentDecode(*from), .deleted_at = *deleted_at};
}

bool MakePrivateDirectory(const std::filesystem::path& directory) {
  std::error_code error;
  return ::mkdir(directory.c_str(), 0700) == 0 || std::filesystem::is_directory(directory, error);
}

TrashOperationResult ReservePlace(const std::filesystem::path& trash_root, const std::filesystem::path& deleted_from) {
  const std::filesystem::path trash_files = trash_root / "files";
  const std::filesystem::path trash_info = trash_root / "info";

  std::error_code error;
  std::filesystem::create_directories(trash_root.parent_path(), error);
  if (error || !MakePrivateDirectory(trash_root) || !MakePrivateDirectory(trash_files)) {
    return Failure("Failed to prepare the trash directory");
  }
  if (!MakePrivateDirectory(trash_info)) {
    return Failure("Failed to prepare trash metadata");
  }

  const std::string base_name =
      deleted_from.filename().string().empty() ? "item" : deleted_from.filename().string();
  const std::filesystem::path base_path(base_name);
  const bool has_extension = base_path.extension().string().size() <= kMaxExtensionBytes;
  const std::string stem = has_extension ? base_path.stem().string() : base_name;
  const std::string extension = has_extension ? base_path.extension().string() : std::string();

  for (int attempt = 1; attempt < 10000; ++attempt) {
    const std::string number = attempt == 1 ? std::string() : " " + std::to_string(attempt);
    const std::string candidate_name = util::FileNameWithin(stem, number + extension, kMaxTrashedNameBytes);
    std::error_code status_error;
    if (std::filesystem::symlink_status(trash_files / candidate_name, status_error).type() !=
        std::filesystem::file_type::not_found) {
      continue;
    }
    const std::filesystem::path candidate_info = trash_info / (candidate_name + std::string(kInfoExtension));
    const int fd = ::open(candidate_info.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
      if (errno == EEXIST) {
        continue;
      }
      return Failure("Failed to write trash metadata");
    }

    const std::string contents = std::string("[Trash Info]\n") + "Path=" +
                                 PercentEncodeTrashPath(deleted_from.generic_string()) + "\n" +
                                 "DeletionDate=" + FormatDeletionTimestamp() + "\n";
    const char* cursor = contents.data();
    std::size_t remaining = contents.size();
    bool write_ok = true;
    while (remaining > 0) {
      const ssize_t written = ::write(fd, cursor, remaining);
      if (written < 0) {
        if (errno == EINTR) {
          continue;
        }
        write_ok = false;
        break;
      }
      cursor += written;
      remaining -= static_cast<std::size_t>(written);
    }
    ::close(fd);
    if (!write_ok) {
      std::filesystem::remove(candidate_info, error);
      return Failure("Failed to write trash metadata");
    }

    return Success(trash_files / candidate_name);
  }
  return Failure("Failed to reserve a trash slot");
}

TrashOperationResult ReserveAndMove(const std::filesystem::path& trash_root, const std::filesystem::path& source,
                                    const std::filesystem::path& deleted_from) {
  for (int attempt = 0; attempt < kMoveAttempts; ++attempt) {
    TrashOperationResult place = ReservePlace(trash_root, deleted_from);
    if (!place.ok || MovePathNoOverwrite(source, place.resulting_path)) {
      return place;
    }
    ForgetTrashInfo(place.resulting_path);
    std::error_code error;
    if (std::filesystem::symlink_status(place.resulting_path, error).type() == std::filesystem::file_type::not_found) {
      return Failure("Failed to move the path to trash");
    }
  }
  return Failure("Failed to reserve a trash slot");
}

}

std::filesystem::path SystemTrashFolder() {
  const std::filesystem::path data_home = ResolveUserDirectory(UserDirectoryKind::Data);
  return data_home.empty() ? std::filesystem::path() : data_home / "Trash";
}

TrashOperationResult MovePathToTrashFolder(const std::filesystem::path& trash, const std::filesystem::path& path,
                                           const std::filesystem::path& deleted_from) {
  if (trash.empty()) {
    return Failure("Could not resolve the home directory for trash");
  }
  const std::filesystem::path normalized_path = NormalizeAbsolutePath(path);
  const std::filesystem::path normalized_origin = NormalizeAbsolutePath(deleted_from);
  if (normalized_path.empty()) {
    return Failure("No path was provided");
  }

  std::error_code error;
  const std::filesystem::file_status link_status =
      std::filesystem::symlink_status(normalized_path, error);
  if (error || link_status.type() == std::filesystem::file_type::not_found ||
      link_status.type() == std::filesystem::file_type::none) {
    return Failure("The path does not exist");
  }

  return ReserveAndMove(trash, normalized_path, normalized_origin.empty() ? normalized_path : normalized_origin);
}

TrashOperationResult ReserveTrashPlace(const std::filesystem::path& trash, const std::filesystem::path& deleted_from) {
  return trash.empty() ? Failure("Could not resolve the home directory for trash")
                       : ReservePlace(trash, NormalizeAbsolutePath(deleted_from));
}

bool TrashPlaceIsReserved(const std::filesystem::path& place) {
  std::error_code error;
  return std::filesystem::exists(TrashInfoPathFor(place), error) &&
         std::filesystem::symlink_status(place, error).type() == std::filesystem::file_type::not_found;
}

std::vector<TrashedPath> ListTrashFolder(const std::filesystem::path& trash) {
  std::vector<TrashedPath> items;
  std::error_code error;
  for (std::filesystem::directory_iterator it(trash / "files", error), end; !error && it != end; it.increment(error)) {
    if (std::optional<TrashedPath> item = RecordOf(it->path()); item.has_value()) {
      items.push_back(std::move(*item));
    }
  }
  return items;
}

std::optional<TrashedPath> TrashRecordOf(const std::filesystem::path& place) { return RecordOf(place); }

void RemoveAbandonedTrashStaging(const std::filesystem::path& trash) {
  std::vector<std::filesystem::path> abandoned;
  std::error_code error;
  for (std::filesystem::directory_iterator it(trash / "files", error), end; !error && it != end; it.increment(error)) {
    std::error_code ignored;
    if (util::TemporaryStagingIsAbandoned(it->path().filename().native()) &&
        !std::filesystem::exists(TrashInfoPathFor(it->path()), ignored)) {
      abandoned.push_back(it->path());
    }
  }
  for (const std::filesystem::path& staged : abandoned) {
    RemovePath(staged);
  }
}

std::vector<TrashedPath> ListTrashRecordsWithoutAFile(const std::filesystem::path& trash) {
  std::vector<TrashedPath> records;
  std::error_code error;
  for (std::filesystem::directory_iterator it(trash / "info", error), end; !error && it != end; it.increment(error)) {
    if (it->path().extension() != kInfoExtension) {
      continue;
    }
    const std::filesystem::path place = trash / "files" / it->path().stem();
    std::error_code status_error;
    if (std::filesystem::symlink_status(place, status_error).type() != std::filesystem::file_type::not_found) {
      continue;
    }
    if (std::optional<TrashedPath> record = RecordOf(place); record.has_value()) {
      records.push_back(std::move(*record));
    }
  }
  return records;
}

TrashOperationResult RestoreFromTrash(const TrashedPath& item, const std::filesystem::path& destination) {
  std::error_code error;
  std::filesystem::create_directories(destination.parent_path(), error);
  if (error) {
    return Failure("Its folder could not be made: " + error.message());
  }
  if (!MovePathNoOverwrite(item.trashed, destination)) {
    return Failure("It could not be moved out of the trash");
  }
  ForgetTrashInfo(item.trashed);
  return Success(destination);
}

void RemoveTrashedBefore(const std::filesystem::path& trash, std::chrono::system_clock::time_point cutoff) {
  for (const TrashedPath& item : ListTrashFolder(trash)) {
    std::error_code error;
    if (item.deleted_at < cutoff && std::filesystem::remove_all(item.trashed, error) > 0 && !error) {
      ForgetTrashInfo(item.trashed);
    }
  }
}

void ForgetTrashInfo(const std::filesystem::path& trashed_path) {
  std::error_code ignored;
  std::filesystem::remove(TrashInfoPathFor(trashed_path), ignored);
}

}
