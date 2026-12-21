#include "workspace/notes/NotesPlaceText.h"

#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace notes = project::notes;

std::string QuotedNoteName(std::string_view name) {
  std::string text = "“";
  text.append(name);
  text.append("”");
  return text;
}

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

std::string DescribeNoteNameRefusal(project::notes::NameRefusal refusal, std::string_view name, bool folder) {
  const std::string_view noun = folder ? "folder" : "note";
  switch (refusal) {
    case project::notes::NameRefusal::None:
      return {};
    case project::notes::NameRefusal::Empty:
      return "Type a name for the " + std::string(noun) + ".";
    case project::notes::NameRefusal::LeadingDot:
      return "A " + std::string(noun) + "'s name cannot start with a dot.";
    case project::notes::NameRefusal::Slash:
      return "A " + std::string(noun) + "'s name cannot contain a slash.";
    case project::notes::NameRefusal::ControlCharacter:
      return "A " + std::string(noun) + "'s name cannot contain a control character.";
    case project::notes::NameRefusal::Reserved:
      return "A folder cannot be named " + QuotedNoteName(name) + ": that name holds a folder's attachments.";
    case project::notes::NameRefusal::DuplicateNote:
      return "A note named " + QuotedNoteName(name) + " already exists here.";
    case project::notes::NameRefusal::DuplicateFolder:
      return "A folder named " + QuotedNoteName(name) + " already exists here.";
  }
  return {};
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
