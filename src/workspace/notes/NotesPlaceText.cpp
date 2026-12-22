#include "workspace/notes/NotesPlaceText.h"

#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace notes = project::notes;

std::string NotesFolderDisplay(std::string_view folder) {
  if (folder.empty()) {
    return std::string(kNotesPlaceName);
  }
  std::string display;
  std::size_t start = 0;
  while (start <= folder.size()) {
    const std::size_t slash = folder.find('/', start);
    const std::size_t end = slash == std::string_view::npos ? folder.size() : slash;
    if (!display.empty()) {
      display.append(kHierarchySeparator);
    }
    display.append(folder.substr(start, end - start));
    start = end + 1;
  }
  return display;
}

std::string_view NoteLabel::Place() const {
  return folders.empty() ? kNotesPlaceName : std::string_view(folders.back());
}

std::optional<NoteLabel> NoteLabelOf(const std::filesystem::path& note) {
  const std::optional<std::string> folder = notes::NoteFolderOf(note);
  if (!folder.has_value()) {
    return std::nullopt;
  }
  NoteLabel label{.name = note.stem().string()};
  std::size_t start = 0;
  while (!folder->empty() && start <= folder->size()) {
    const std::size_t slash = folder->find('/', start);
    const std::size_t end = slash == std::string::npos ? folder->size() : slash;
    label.folders.push_back(folder->substr(start, end - start));
    start = end + 1;
  }
  return label;
}

std::string NotesNoMatchSentence(std::string_view filter) {
  return "No notes match " + QuotedNoteName(filter) + ".";
}

std::string NotesNamePromptDetail(PromptSurfaceState::Action action, const std::filesystem::path& path) {
  switch (action) {
    case PromptSurfaceState::Action::NewNote:
    case PromptSurfaceState::Action::NewNoteFolder:
      return "Create in " + NotesFolderDisplay(notes::NotesFolderOf(path).value_or(std::string())) + ".";
    case PromptSurfaceState::Action::RenameNote:
      return "Enter a new name for " + (notes::IsNote(path) ? path.stem().string() : path.filename().string()) + ".";
    default:
      return {};
  }
}

}
