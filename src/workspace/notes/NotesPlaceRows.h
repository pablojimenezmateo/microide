#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plugin/PluginHost.h"
#include "workspace/notes/NotesFolderListings.h"
#include "workspace/notes/NotesSearch.h"

namespace microide::workspace {

inline constexpr std::string_view kNotesRootEmptyRowId = "notes:empty";
inline constexpr std::string_view kNotesSyncLineRowId = "notes:sync";
inline constexpr std::string_view kNotesFolderRowIdPrefix = "notes-folder:";

[[nodiscard]] std::string NotesFolderRowId(std::string_view folder);

struct NotesSyncLine {
  std::string text;
  plugin::PluginHost::SidebarItem::Status status = plugin::PluginHost::SidebarItem::Status::None;
};

struct NoteReminderMark {
  plugin::PluginHost::SidebarItem::Mark mark = plugin::PluginHost::SidebarItem::Mark::None;
  std::string label;
};

using NoteReminderMarkOf = std::function<std::optional<NoteReminderMark>(const std::filesystem::path& note)>;

void AppendNotesTreeRows(std::vector<plugin::PluginHost::SidebarItem>& rows, const NotesFolderListings& listings,
                         const std::function<bool(std::string_view folder)>& expanded,
                         const NoteReminderMarkOf& reminder_mark);
void AppendNotesFilterRows(std::vector<plugin::PluginHost::SidebarItem>& rows, const NotesSearch::FilterTree& tree,
                           const NoteReminderMarkOf& reminder_mark);

}
