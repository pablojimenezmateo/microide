#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "platform/Trash.h"
#include "project/FileWriteGate.h"
#include "project/NotesLibrary.h"

namespace microide::project::notes {

[[nodiscard]] std::string QuotedNoteName(std::string_view name);
[[nodiscard]] std::string DescribeNoteNameRefusal(NameRefusal refusal, std::string_view name, bool folder);

struct SyncedChanges {
  std::vector<FileWriteGate::TreeOp> ops;
  std::vector<std::filesystem::path> written;
};
[[nodiscard]] SyncedChanges ChangesOf(const NoteMove& moved);
void CarryHistory(const std::filesystem::path& root, const std::filesystem::path& from,
                  const std::filesystem::path& to);

using TrashMover = std::function<platform::TrashOperationResult(const std::filesystem::path& path)>;
struct TrashedNote {
  platform::TrashOperationResult result;
  std::vector<FileWriteGate::TreeOp> ops;
  std::vector<std::string> kept_attachments;
  std::vector<platform::TrashedPath> moved;
};
[[nodiscard]] TrashedNote TrashNoteWithAttachments(const std::filesystem::path& note,
                                                   std::span<const std::string> attachments, const TrashMover& trash);
[[nodiscard]] platform::TrashedPath MovedToTrash(const std::filesystem::path& from,
                                                 const platform::TrashOperationResult& result);

[[nodiscard]] SyncedChanges EverythingIn(const std::filesystem::path& folder);
struct RestoredFromTrash {
  std::string refusal;
  SyncedChanges changes;

  [[nodiscard]] bool ok() const { return refusal.empty(); }
};
[[nodiscard]] RestoredFromTrash RestoreTrashed(std::span<const platform::TrashedPath> moved);

struct TreeMatch {
  std::string folder;
  std::string name;
  std::filesystem::file_time_type modified;
  std::optional<std::string> line;
};
using NoteReader = std::function<bool(const std::filesystem::path& note, std::string& text)>;
[[nodiscard]] std::vector<TreeMatch> MatchNotes(std::vector<TreeNote> tree, const std::filesystem::path& root,
                                                std::string_view query, const NoteReader& read,
                                                const std::function<bool()>& stop = {});

}
