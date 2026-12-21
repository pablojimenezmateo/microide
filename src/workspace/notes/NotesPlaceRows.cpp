#include "workspace/notes/NotesPlaceRows.h"

#include <utility>

namespace microide::workspace {

namespace notes = project::notes;

namespace {

constexpr std::string_view kNoNotesYet = "No notes yet.";
constexpr std::string_view kEmptyRowSuffix = ":empty";

using SidebarItem = plugin::PluginHost::SidebarItem;

SidebarItem FolderRow(const std::string& folder, int depth, bool collapsed) {
  return SidebarItem{.label = std::string(notes::FolderName(folder)),
                     .path = notes::FolderPath(notes::NotesRoot(), folder),
                     .id = NotesFolderRowId(folder),
                     .depth = depth,
                     .collapsible = true,
                     .collapsed = collapsed};
}

SidebarItem NoteRow(const std::string& folder, const std::string& name, const std::string* line, int depth,
                    const NoteReminderMarkOf& reminder_mark) {
  std::filesystem::path note = notes::NotePath(notes::NotesRoot(), folder, name);
  std::string row_id = note.string();
  std::optional<NoteReminderMark> reminder = reminder_mark ? reminder_mark(note) : std::optional<NoteReminderMark>{};
  const bool shows_reminder = reminder.has_value() && line == nullptr && !reminder->label.empty();
  return SidebarItem{.label = name,
                     .detail = line != nullptr ? *line : shows_reminder ? std::move(reminder->label) : std::string(),
                     .path = std::move(note),
                     .id = std::move(row_id),
                     .depth = depth,
                     .detail_trailing = shows_reminder,
                     .label_first = true,
                     .mark = reminder.has_value() ? reminder->mark : SidebarItem::Mark::None};
}

void AppendFolderRows(std::vector<SidebarItem>& rows, const std::string& folder, int depth,
                      const NotesFolderListings& listings, const std::function<bool(std::string_view)>& expanded,
                      const NoteReminderMarkOf& reminder_mark) {
  const NotesFolderListings::FolderListing* listing = listings.Listing(folder);
  if (listing == nullptr) {
    return;
  }
  for (const notes::FolderEntry& child : listing->folders) {
    const std::string child_folder = notes::ChildFolder(folder, child.name);
    const bool is_expanded = expanded(child_folder);
    rows.push_back(FolderRow(child_folder, depth, !is_expanded));
    if (!is_expanded) {
      continue;
    }
    const NotesFolderListings::FolderListing* child_listing = listings.Listing(child_folder);
    if (child_listing != nullptr && child_listing->folders.empty() && child_listing->notes.empty()) {
      rows.push_back(SidebarItem{.label = std::string(kNoNotesYet),
                                 .path = notes::FolderPath(notes::NotesRoot(), child_folder),
                                 .id = NotesFolderRowId(child_folder) + std::string(kEmptyRowSuffix),
                                 .depth = depth + 1,
                                 .empty_state = true});
      continue;
    }
    AppendFolderRows(rows, child_folder, depth + 1, listings, expanded, reminder_mark);
  }
  for (const notes::NoteEntry& note : listing->notes) {
    rows.push_back(NoteRow(folder, note.name, nullptr, depth, reminder_mark));
  }
}

}

std::string NotesFolderRowId(std::string_view folder) {
  std::string id(kNotesFolderRowIdPrefix);
  id.append(folder);
  return id;
}

void AppendNotesTreeRows(std::vector<SidebarItem>& rows, const NotesFolderListings& listings,
                         const std::function<bool(std::string_view folder)>& expanded,
                         const NoteReminderMarkOf& reminder_mark) {
  const NotesFolderListings::FolderListing* root = listings.Listing({});
  if (root == nullptr) {
    return;
  }
  if (root->folders.empty() && root->notes.empty()) {
    rows.push_back(SidebarItem{.label = std::string(kNoNotesYet),
                               .path = notes::NotesRoot(),
                               .id = std::string(kNotesRootEmptyRowId),
                               .depth = 0,
                               .empty_state = true});
    return;
  }
  AppendFolderRows(rows, {}, 0, listings, expanded, reminder_mark);
}

void AppendNotesFilterRows(std::vector<SidebarItem>& rows, const NotesSearch::FilterTree& tree,
                           const NoteReminderMarkOf& reminder_mark) {
  for (const NotesSearch::TreeEntry& entry : tree.entries) {
    if (entry.folder) {
      rows.push_back(FolderRow(entry.path, entry.depth, false));
    } else {
      rows.push_back(NoteRow(entry.path, entry.match->name,
                             entry.match->line.has_value() ? &*entry.match->line : nullptr, entry.depth,
                             reminder_mark));
    }
  }
}

}
