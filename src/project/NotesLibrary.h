#pragma once

#include <ctime>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "platform/Trash.h"

namespace microide::project::notes {

inline constexpr std::string_view kNoteExtension = ".md";
inline constexpr std::string_view kAttachmentsFolder = "attachments";
inline constexpr std::string_view kQuickNoteName = "notes";
inline constexpr std::string_view kGeneralFolder = "general";
inline constexpr std::string_view kProjectsFolder = "projects";

enum class ScopeKind { General, Project };

struct Scope {
  ScopeKind kind = ScopeKind::General;
  std::string project_key;

  friend bool operator==(const Scope&, const Scope&) = default;
};

const std::filesystem::path& NotesRoot();
std::filesystem::path ScopeFolder(const std::filesystem::path& notes_root, const Scope& scope);
std::filesystem::path AttachmentsFolder(const std::filesystem::path& scope_folder);
std::filesystem::path NotePath(const std::filesystem::path& scope_folder, std::string_view name);

std::optional<Scope> ScopeOf(const std::filesystem::path& path, const std::filesystem::path& notes_root);
std::optional<Scope> ScopeOf(const std::filesystem::path& path);
bool IsInNotes(const std::filesystem::path& path);
bool IsNoteFileName(std::string_view file_name);
bool IsNote(const std::filesystem::path& path, const std::filesystem::path& notes_root);
bool IsNote(const std::filesystem::path& path);

struct NoteEntry {
  std::string name;
  std::filesystem::file_time_type modified;

  bool operator==(const NoteEntry&) const = default;
};

enum class NameRefusal { None, Empty, LeadingDot, Slash, ControlCharacter, Duplicate };

NameRefusal ValidateNoteName(std::string_view name, std::span<const NoteEntry> scope_listing);

void SortNewestFirst(std::vector<NoteEntry>& notes);

std::vector<NoteEntry> ListScope(const std::filesystem::path& scope_folder, std::error_code* error = nullptr);

std::vector<std::string> ListProjectKeys(const std::filesystem::path& projects_folder);
std::string ProjectKeyName(std::string_view project_key);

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

[[nodiscard]] std::vector<std::string> OrphanedAttachments(const std::filesystem::path& scope_folder,
                                                           const std::filesystem::path& deleted_note,
                                                           std::span<const OpenNoteText> open_notes);

[[nodiscard]] platform::TrashOperationResult TrashNote(const std::filesystem::path& note_path);
[[nodiscard]] bool DiscardAttachment(const std::filesystem::path& stored);

[[nodiscard]] bool CreateNoteExclusive(const std::filesystem::path& note_path, std::error_code* error = nullptr);

[[nodiscard]] std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                                         const std::filesystem::path& source,
                                                         std::string_view desired_name,
                                                         std::error_code* error = nullptr);
[[nodiscard]] std::optional<std::string> StoreAttachment(const std::filesystem::path& attachments_folder,
                                                         std::span<const std::byte> bytes,
                                                         std::string_view desired_name,
                                                         std::error_code* error = nullptr);

}
