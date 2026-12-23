#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/NoteChanges.h"
#include "project/NotesLibrary.h"
#include "workspace/state/WorkspacePromptState.h"

namespace microide::workspace {

using project::notes::DescribeNoteNameRefusal;
using project::notes::QuotedNoteName;

struct NoteLabel {
  std::vector<std::string> folders;
  std::string name;
  [[nodiscard]] std::string_view Place() const;
};

[[nodiscard]] std::optional<NoteLabel> NoteLabelOf(const std::filesystem::path& note);
[[nodiscard]] std::string NotesFolderDisplay(std::string_view folder);
[[nodiscard]] std::string NotesNoMatchSentence(std::string_view filter);
[[nodiscard]] std::string NotesNamePromptDetail(PromptSurfaceState::Action action, const std::filesystem::path& path);

}
