#pragma once

#include <ctime>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "platform/Trash.h"

namespace microide::project::notes {

inline constexpr std::string_view kNoteExtension = ".md";
inline constexpr std::string_view kAttachmentsFolder = "attachments";
inline constexpr std::string_view kQuickNoteName = "notes";
inline constexpr std::string_view kSyncFolderName = ".sync";

[[nodiscard]] constexpr bool IsInSyncFolder(std::string_view relative) {
  return relative.starts_with(kSyncFolderName) &&
         (relative.size() == kSyncFolderName.size() || relative[kSyncFolderName.size()] == '/');
}

template <typename Predicate>
[[nodiscard]] constexpr bool AnyPathSegment(std::string_view path, Predicate predicate) {
  for (std::size_t start = 0;;) {
    const std::size_t slash = path.find('/', start);
    const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
    if (predicate(path.substr(start, end - start))) {
      return true;
    }
    if (slash == std::string_view::npos) {
      return false;
    }
    start = slash + 1;
  }
}

[[nodiscard]] constexpr bool IsInDotFolder(std::string_view relative) {
  const std::size_t last_slash = relative.rfind('/');
  return last_slash != std::string_view::npos &&
         AnyPathSegment(relative.substr(0, last_slash), [](std::string_view folder) { return folder.starts_with('.'); });
}

const std::filesystem::path& NotesRoot();
std::filesystem::path FolderPath(const std::filesystem::path& notes_root, std::string_view folder);
std::filesystem::path AttachmentsFolder(const std::filesystem::path& folder_path);
std::filesystem::path NotePath(const std::filesystem::path& folder_path, std::string_view name);
std::filesystem::path NotePath(const std::filesystem::path& notes_root, std::string_view folder, std::string_view name);

bool IsInNotes(const std::filesystem::path& path);
bool IsNoteFileName(std::string_view file_name);
[[nodiscard]] constexpr bool IsNotesFolderName(std::string_view name) {
  if (name.empty() || name.front() == '.' || name == kAttachmentsFolder) {
    return false;
  }
  for (const char c : name) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '/' || byte < 0x20 || byte == 0x7f) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr bool IsNotesFolderPath(std::string_view folder) {
  return !folder.empty() &&
         !AnyPathSegment(folder, [](std::string_view name) { return !IsNotesFolderName(name); });
}
bool IsNote(const std::filesystem::path& path, const std::filesystem::path& notes_root);
bool IsNote(const std::filesystem::path& path);
std::optional<std::string> NoteFolderOf(const std::filesystem::path& note, const std::filesystem::path& notes_root);
std::optional<std::string> NoteFolderOf(const std::filesystem::path& note);
std::optional<std::string> NotesFolderOf(const std::filesystem::path& folder, const std::filesystem::path& notes_root);
std::optional<std::string> NotesFolderOf(const std::filesystem::path& folder);
std::string ParentFolder(std::string_view folder);
std::string_view FolderName(std::string_view folder);
std::string ChildFolder(std::string_view parent, std::string_view name);
bool IsSameOrInsideFolder(std::string_view folder, std::string_view candidate);
std::string MovedFolder(std::string_view folder, std::string_view from, std::string_view to);

struct NoteEntry {
  std::string name;
  std::filesystem::file_time_type modified;

  bool operator==(const NoteEntry&) const = default;
};

struct FolderEntry {
  std::string name;

  bool operator==(const FolderEntry&) const = default;
};

struct FolderListing {
  std::vector<FolderEntry> folders;
  std::vector<NoteEntry> notes;

  bool operator==(const FolderListing&) const = default;
};

enum class NameRefusal {
  None,
  Empty,
  LeadingDot,
  Slash,
  Backslash,
  ControlCharacter,
  Reserved,
  DuplicateNote,
  DuplicateFolder
};

NameRefusal ValidateNoteName(std::string_view name, const FolderListing& folder_listing);
NameRefusal ValidateFolderName(std::string_view name, const FolderListing& folder_listing);

void SortNewestFirst(std::vector<NoteEntry>& notes);
void SortFoldersByName(std::vector<FolderEntry>& folders);

FolderListing ListFolder(const std::filesystem::path& folder_path, std::error_code* error = nullptr);

struct TreeNote {
  std::string folder;
  std::string name;
  std::filesystem::file_time_type modified;
};
std::vector<TreeNote> ListNoteTree(const std::filesystem::path& notes_root, const std::function<bool()>& stop = {});
std::vector<std::string> ListFolderTree(const std::filesystem::path& notes_root);
std::size_t CountNotesUnder(const std::filesystem::path& folder_path);

inline constexpr std::size_t kMatchLineWidth = 36;
std::optional<std::string> FirstMatchingLine(std::string_view text, std::string_view query,
                                             std::size_t width = kMatchLineWidth);

std::string AttachmentCandidate(std::string_view original_name, int n);
std::string PastedImageName(const std::tm& local_time);

enum class AttachmentOrigin { Dropped, Pasted };

bool IsImageAttachment(std::string_view stored_name);
std::string FormatAttachmentLink(std::string_view stored_name, AttachmentOrigin origin);
std::vector<std::string> CollectAttachmentLinks(std::string_view note_text);

struct OpenNoteText {
  std::filesystem::path path;
  std::string text;
};

[[nodiscard]] std::vector<std::string> OrphanedAttachments(const std::filesystem::path& folder_path,
                                                           const std::filesystem::path& deleted_note,
                                                           std::span<const OpenNoteText> open_notes);

[[nodiscard]] platform::TrashOperationResult TrashNote(const std::filesystem::path& trash,
                                                       const std::filesystem::path& note_path);
[[nodiscard]] bool DiscardAttachment(const std::filesystem::path& stored);

[[nodiscard]] bool CreateNoteExclusive(const std::filesystem::path& note_path, std::error_code* error = nullptr);
[[nodiscard]] bool CreateFolderExclusive(const std::filesystem::path& folder_path, std::error_code* error = nullptr);
[[nodiscard]] bool RenameEntryExclusive(const std::filesystem::path& from, const std::filesystem::path& to,
                                        std::error_code* error = nullptr);

struct AttachmentLink {
  std::size_t offset = 0;
  std::size_t length = 0;
  std::string name;
};
std::vector<AttachmentLink> FindAttachmentLinks(std::string_view note_text);
std::string RewriteAttachmentLinks(std::string_view note_text,
                                   std::span<const std::pair<std::string, std::string>> renamed);

struct NoteMove {
  std::filesystem::path from;
  std::filesystem::path to;
  std::vector<std::pair<std::string, std::string>> renamed_attachments;
  std::vector<std::string> copied_attachments;
  std::vector<std::string> removed_from_source;
  std::vector<std::string> left_in_source;
  bool rewrote_note = false;
};
struct NoteMoveResult {
  std::optional<NoteMove> moved;
  std::error_code error;
};
[[nodiscard]] NoteMoveResult MoveNote(const std::filesystem::path& note, const std::filesystem::path& destination_folder,
                                      std::span<const OpenNoteText> open_notes);

[[nodiscard]] std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                                         const std::filesystem::path& source,
                                                         std::string_view desired_name,
                                                         std::error_code* error = nullptr);
[[nodiscard]] std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                                         std::span<const std::byte> bytes,
                                                         std::string_view desired_name,
                                                         std::error_code* error = nullptr);

}
